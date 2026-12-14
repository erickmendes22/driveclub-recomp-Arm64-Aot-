"""Lower the pinned Lite post-convolution block to a signed QNN graph."""
import hashlib
import struct
from lite_post import decode


def layers(blob):
    if hashlib.sha256(blob).hexdigest() != '249810588f49bb61c187fee8072735876d71ad74e0820ee8785da3a6403605f5':
        raise ValueError('K1 module changed')
    _, ops = decode(blob)
    nodes = {x[2]:x for x in ops if x[0] in (43,80,128,130,198,245,4452)}
    dots = [x for x in ops if x[0]==4452]
    assert len(dots)==832
    # Lower each linear accumulator independently. Follow the interior
    # branch for each of nine taps. Skipped taps are zero padding.
    def expression(i, terms, sign=1):
        x=nodes[i]
        if x[0]==43:
            return sign*struct.unpack('<i',struct.pack('<I',x[3]))[0]
        if x[0]==245:
            return expression(x[5],terms,sign)
        if x[0] in (128,130):
            return expression(x[3],terms,sign)+expression(x[4],terms,sign if x[0]==128 else -sign)
        assert x[0]==4452 and sign==1
        xor=nodes[x[4]]
        assert xor[0]==198 and nodes[xor[4]][3]==0x80808080
        w=struct.unpack('<4b',struct.pack('<I',nodes[x[3]][3]))
        terms.append((x[2],xor[3],w))
        return 128*sum(w)
    result=[]
    for start,groups,k,channels in [(3588,4,3,16),(3768,8,1,16),(4517,4,1,32)]:
        out=groups*4
        weights=[0]*(k*k*channels*out)
        biases=[]
        roots=[n for j in range(groups) for n in nodes[start+j*({3588:32,3768:85,4517:155}[start])][3:]]
        for oc,root in enumerate(roots):
            terms=[]
            biases.append(expression(root,terms))
            terms.sort()
            assert len(terms)==k*k*channels//4
            for tap in range(k*k):
                block=terms[tap*channels//4:(tap+1)*channels//4]
                # K1 packs all four lanes low byte first. Its two 1x1
                # convolutions issue packed inputs in descending order.
                block.sort(key=lambda x:x[1])
                assert len(set(x[1] for x in block))==channels//4
                for j,(_,_,word) in enumerate(block):
                    for lane,v in enumerate(word):
                        weights[(tap*channels+j*4+lane)*out+oc]=v
        result.append((weights,biases))
    return result


def graph(folder, mode, probe, head=None):
    parsed=layers((folder/'0009.spv').read_bytes())
    data=(folder/'fsr412_lite_zc_s8.wpack').read_bytes()
    header=struct.Struct('<Q10Iff2I')
    tensor=struct.Struct('<7IfiII')
    op=struct.Struct('<10I')
    h=list(header.unpack_from(data))
    assert h[2:10]==[362,642,16,362,642,16,64,33] and h[13]==63
    t=[tensor.unpack_from(data,1120+i*44) for i in range(64)]
    pos=1120+64*44
    ops=[op.unpack_from(data,pos+40*i) for i in range(33)]
    payload=bytearray(data[pos+33*40:])
    assert len(payload)==h[-1] and ops[-1]==(9,62,0,0,1,63,1,1,1,1)
    assert t[62][1:9]==(7,1,360,640,16,4,2.,0)
    # Consume the last unpadded tensor. Keep the original graph untouched.
    t.pop()
    ops.pop()
    def add(kind,dims,scale,raw=b''):
        i=len(t)
        t.append((i,kind,*dims,*([0]*(4-len(dims))),len(dims),scale,0,len(payload) if raw else 0,len(raw)))
        payload.extend(raw)
        return i
    def node(kind,inputs,out,params=()):
        ops.append((kind,*inputs,*([0]*(3-len(inputs))),len(inputs),out,*params,*([0]*(4-len(params)))))
        return out
    height,width = (32,32) if probe else (360,640)
    src_id=62
    if probe:
        # Diagnostic graph outputs the three stages in a single 64-channel tensor.
        t.clear()
        ops.clear()
        payload.clear()
        src_id=add(5,[1,height,width,16],2.)
        h[2:5]=[height,width,16]
        h[10]=src_id
        h[11]=2.
    def feature(ch,kind=7):
        return add(kind,[1,height,width,ch],2.)
    def conv(src,part,k,ci,co,div,final=False):
        w,b=parsed[part]
        if final:
            # roundEven((acc + 32 * shortcut) / 64) in one requantization.
            w=w+[32*int(i==j) for i in range(16) for j in range(16)]
        assert len(w)==k*k*ci*co and len(b)==co
        # Exact ties to even for integer accumulator x:
        # floor((x+3D/2-1)/(2D)) + floor((x+D/2)/(2D)).
        # Each term changes at alternate thresholds. Saturate on the sum.
        if mode == 'even':
            shifts=(div//2-1,-div//2)
            denom=2*div
            mult=1
        else:
            # Odd numerators put both branches strictly between ties even
            # when the backend rounds half values differently.
            src=node(4,[src,src],feature(2*ci),[3])
            w=[v for start in range(0,len(w),ci*co)
               for v in w[start:start+ci*co]*2]
            ci*=2
            shifts=(div-1,1-div)
            denom=4*div
            mult=2
        wt=add(8,[k,k,ci,co],1/denom,struct.pack('<%db'%len(w),*w))
        halves=[]
        for shift in shifts:
            values=[mult*v+shift for v in b]
            bias=add(4,[co],2/denom,struct.pack('<%di'%co,*values))
            halves.append(node(1,[src,wt,bias],feature(co),[1,k//2]))
        return node(3,halves,feature(co,6 if final and not probe and not head else 7))
    first=conv(src_id,0,3,16,16,256)
    second=conv(first,1,1,16,32,256)
    relu=node(2,[second],feature(32))
    cat=node(4,[relu,src_id],feature(48),[3])
    last=conv(cat,2,1,48,16,64,True)
    h[13]=node(4,[first,relu,last],feature(64,6),[3]) if probe else last
    h[5:8]=[height,width,64 if probe else 16]
    if head:
        # Convert signed features to unsigned 16-bit with 7 fractional bits.
        # (x*128 * w + bias*128)/128 is exactly the K2 integer dot.
        w,b=head
        def wide(kind,channels):
            i=add(kind,[1,height,width,channels],2/128)
            row=list(t[i])
            row[8]=-32768
            t[i]=tuple(row)
            return i
        inp=node(7,[last],wide(10,16))
        filt=add(8,[1,1,16,32],1/128,struct.pack('<512b',*w))
        bias=add(4,[32],2/16384,struct.pack('<32i',*(128*v for v in b)))
        h[13]=node(1,[inp,filt,bias],wide(11,32),[1,0])
        h[7]=32
        h[12]=2/128
    h[8:10]=[len(t),len(ops)]
    h[-1]=len(payload)
    output=header.pack(*h)+data[64:1120]+b''.join(tensor.pack(*x) for x in t)+b''.join(op.pack(*x) for x in ops)+payload
    name='k1_'+mode+('_probe' if probe else '')+'_v2.wpack'
    if head:
        name='k2_'+mode+'_v1.wpack'
    (folder/name).write_bytes(output)


def build(folder):
    from lite_k2 import weights
    head=weights((folder/'perf13.spv').read_bytes())
    for mode in ('even','odd'):
        graph(folder,mode,False,head)
        for probe in (False,True):
            graph(folder,mode,probe)
    parsed=layers((folder/'0009.spv').read_bytes())
    # Reference coefficients for the device-side test before switching graphs.
    with (folder.parent.parent/'layer/dc_k1_weights.inc').open('w') as f:
        for i,(w,b) in enumerate(parsed+[head]):
            for name,typ,a in [('w','int8_t',w),('b','int32_t',b)]:
                f.write('static const %s dc_%s%d[] = {%s};\n'%(typ,name,i,','.join(map(str,a))))
