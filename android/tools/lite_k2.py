"""Split the pinned K2 at its 32 integer accumulators."""
import hashlib
import struct
import subprocess
from lite_post import decode, encode, retile


def weights(blob):
    # Recover the four packed SDots and signed bias for each output.
    _, ops = decode(blob)
    c = {x[2]: x[3] for x in ops if x[0] == 43}
    d = {x[2]: x for x in ops if x[0] in (128, 4450, 124)}
    roots = [r for x in ops if x[:2] == [80,38] for r in x[3:]]
    assert len(roots) == 32
    w, b = [], []
    for r in roots:
        row = []
        for load in (269,266,263,260):
            _, ty, _, dot, r = d[r]
            op, _, _, weight, source, fmt = d[dot]
            assert (ty,op,fmt,d[source][3]) == (23,4450,0,load)
            row[:0] = struct.unpack('<4b', struct.pack('<I',c[weight]))
        w.append(row)
        b.append(struct.unpack('<i',struct.pack('<I',c[r]))[0])
    # Only the final sigmoid of each quad can exceed the 16-bit range.
    for i,row in enumerate(w):
        assert i%8 == 7 or 128*sum(map(abs,row))+abs(b[i]) <= 32767
    return [a for col in zip(*w) for a in col], b


def compose(blob):
    assert hashlib.sha256(blob).hexdigest() == '58f81c93e8d1825179610adcbe03c61a0c6c223c6e235e520a73d855788a21ca'
    h, ops = decode(blob)
    retile(ops,13,h)
    result, constants = [], []
    def alloc():
        h[3] += 1
        return h[3]-1
    def emit(op,ty,*args):
        r=alloc()
        result.append([op,ty,r,*args])
        return r
    def u(v):
        r=alloc()
        constants.append([43,103,r,v])
        return r
    # Keep dynamic render size, history, jitter and every image operation.
    # Each pixel now holds 16 words, each word two offset-binary U16 lanes.
    group=0
    removed=set()
    offset=u(32768)
    mask=u(65535)
    for x in ops:
        if x[:2]==[111,143]:
            assert x[2]==[759,833,1121,1195,1742,1816,2104,2178][group]
            # The pinned block also stores intermediates to local variables.
            # Remove the complete four-channel producer, including those stores,
            # instead of depending on the optimizer to eliminate them.
            block=result[-82:]
            assert block[0][:2]==[198,111] and block[-1][0]==62
            assert sum(v[0]==4452 for v in block)==16
            assert all(v[0] in (198,4452,128,130,65,61,62) for v in block)
            removed.update(v[2] for v in block if v[0]!=62)
            del result[-82:]
            if not group:
                base=emit(132,103,402,127)
            lanes=[]
            for index in (2*group,2*group+1):
                addr=emit(128,103,base,u(index))
                word=emit(61,103,emit(65,138,6,133,addr))
                for raw in (emit(199,103,word,mask),emit(194,103,word,127)):
                    lanes.append(emit(124,111,emit(130,103,raw,offset)))
            x[3]=emit(80,131,*lanes)
            group+=1
        result.append(x)
    assert group==8 and len(removed)==544
    result=[x for x in result if not (x[0] in (5,71) and x[1] in removed)]
    assert not any(x[0] in (4450,4452) for x in result)
    pos=next(i for i,x in enumerate(result) if x[0]==54)
    result[pos:pos]=constants
    return encode(h,result)


def compact_pre(blob):
    # Workgroups with odd Y immediately return. Launch only the even rows.
    h,ops=decode(blob)
    i=ops.index([61,24,170,169])
    assert ops[i+1:i+3]==[[137,24,171,170,34],[171,27,172,171,32]]
    assert [43,24,34,2] in ops and [43,24,37,1] in ops
    ops[i:i+2]=[[61,24,h[3],169],[196,24,170,h[3],37],[83,24,171,32]]
    h[3]+=1
    return encode(h,ops)


def build(folder):
    for name,blob in [('htp13.spv',compose((folder/'0013.spv').read_bytes())),
                      ('compact0.spv',compact_pre((folder/'perf0.spv').read_bytes()))]:
        dest=folder/name
        dest.write_bytes(blob)
        check=['spirv-val','--target-env','vulkan1.3',str(dest)]
        subprocess.run(check,check=True)
        subprocess.run(['spirv-opt','--target-env=vulkan1.3','-O','--compact-ids',
                        str(dest),'-o',str(dest)],check=True)
        subprocess.run(check,check=True)
        if name=='htp13.spv':
            _,ops=decode(dest.read_bytes())
            assert not any(x[0] in (4450,4452) for x in ops)
