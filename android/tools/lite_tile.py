"""Workgroup HDR reuse for the pinned 2x Lite kernels. All arithmetic stays FP32."""
def cache_hdr(h, code, index):
    pre = index == 0
    assert index in (0,13)
    # IDs refer to the pinned modules prior to spirv-opt. Each pre group handles
    # two adjacent 16x16 output tiles. K2 handles 16x4 low-resolution pixels.
    if pre:
        u,s,sv,flt,rgb,rgba,img = 476,499,509,496,528,512,507
        zero,zero2,exp_tex,src,ubo,ptr,member = 510,511,6,7,5,514,513
        gain,one,normalize = 532,531,533
        width,lanes,steps,pad_x,dx,dy = 12,256,1,2,8,8
        placement = code.index([225,493,586])
        lane = 617
    else:
        u,s,sv,flt,rgb,rgba,img = 103,111,115,108,160,143,140
        zero,zero2,exp_tex,src,ubo,ptr,member = 133,142,7,8,3,145,144
        gain,one,normalize = 163,162,164
        width,lanes,steps,pad_x,dx,dy = 24,64,3,4,16,4
        placement = code.index([174,130,393,392,370])
        lane = 372
    def alloc():
        v=h[3]
        h[3]+=1
        return v
    decl,body=[],[]
    def op(inst,typ,*args):
        ident=alloc()
        body.append([inst,typ,ident,*args])
        return ident
    nums={}
    def uint(x):
        if x not in nums:
            nums[x]=alloc()
            decl.append([43,u,nums[x],x])
        return nums[x]
    length=uint(lanes*steps)
    array,ap,vp,shared=[alloc() for _ in range(4)]
    decl.extend([[28,array,rgb,length],[32,ap,4,array],[32,vp,4,rgb],[59,ap,shared,4]])
    next(x for x in code if x[0]==15).append(shared)
    xmax,ymax,hi=alloc(),alloc(),alloc()
    decl.extend([[43,s,xmax,639],[43,s,ymax,359],[44,sv,hi,xmax,ymax]])
    def origin(gx,gy):
        return (op(130,u,op(132,u,gx,uint(dx)),uint(pad_x)),
                op(130,u,op(132,u,gy,uint(dy)),uint(2)))
    if pre:
        gx,gy=[op(61,u,op(65,488,4,axis)) for axis in (487,493)]
    else:
        gx,gy=[op(81,u,388,k) for k in (0,1)]
    ox,oy=origin(gx,gy)
    e=op(95,rgba,op(61,img,exp_tex),zero2,2,zero)
    scale=op(136,flt,op(81,flt,e,0),op(61,flt,op(65,ptr,ubo,member)))
    texture=op(61,img,src)
    for k in range(steps):
        i=lane if not k else op(128,u,lane,uint(lanes*k))
        x=op(128,u,ox,op(137,u,i,uint(width)))
        y=op(128,u,oy,op(134,u,i,uint(width)))
        at=op(80,sv,op(124,s,x),op(124,s,y))
        pos=op(12,sv,1,45,at,zero2,hi)
        raw=op(95,rgba,texture,pos,2,zero)
        col=op(79,rgb,raw,raw,0,1,2)
        v=op(142,rgb,op(142,rgb,col,scale),gain)
        v=op(142,rgb,op(12,rgb,1,28,op(129,rgb,one,v)),normalize)
        if not pre: v=op(12,rgb,1,80,v,166)
        body.append([62,op(65,vp,shared,i),v])
    # Pre already has a workgroup barrier after its weight preload.
    if not pre: body.append([224,uint(2),uint(2),uint(264)])
    code[placement:placement]=body
    body=[]
    if pre:
        ox,oy=origin(3471,3474)
        i=code.index([80,490,3478,3472,3477])
        code[i:i]=body
    loads={x[2] for x in code if x[0]==61 and x[3]==src}
    hits=[j for j,x in enumerate(code) if x[0]==95 and x[3] in loads and x[2] < 5000
          and (x[2] in (3554,3573,3592,3609) if pre else x[2] < 1650)]
    assert len(hits)==(4 if pre else 24)
    for j in reversed(hits):
        body=[]
        coord=code[j][4]
        final=code[j+7]
        assert final[0]==(142 if pre else 12) and final[1]==rgb
        x,y=[op(124,u,op(81,s,coord,k)) for k in (0,1)]
        row=op(132,u,op(130,u,y,oy),uint(width))
        offset=op(128,u,row,op(130,u,x,ox))
        body.append([61,rgb,final[2],op(65,vp,shared,offset)])
        code[j:j+8]=body
    start=next(i for i,x in enumerate(code) if x[0]==54)
    code[start:start]=decl
