"""Fuse the pinned 720p K1 and K2 pixel kernels and lower their INT8 dot products."""
import struct
import hashlib
import subprocess


def decode(data):
    w = struct.unpack('<%dI' % (len(data)//4), data)
    i, code = 5, []
    while i < len(w):
        size, op = divmod(w[i], 65536)
        assert size and i+size <= len(w)
        code.append([op, *w[i+1:i+size]])
        i += size
    return list(w[:5]), code


def direct_dot(code):
    # SUDot(w, x ^ 0x80808080) == SDot(w, x) + 128 * sum(w_i).
    # Only lower single-use chains with a matching final bias subtraction.
    constants = {x[2]: x[3] for x in code if x[0] == 43}
    defs = {x[2]: x for x in code if x[0] in (198, 4452, 128)}
    uses = {}
    for x in code:
        if x[0] in (62, 99, 249, 250):
            operands = x[1:]
        elif x[0] in (248, 246, 247):
            continue
        else:
            operands = x[3:]
        for arg in operands:
            uses[arg] = uses.get(arg, 0) + 1
    changed = 0
    for end in code:
        if end[0] != 130 or end[4] not in constants:
            continue
        current = end[3]
        terms, bias = [], 0
        while current in defs and defs[current][0] == 128 and uses[current] == 1:
            add = defs[current]
            dot = defs.get(add[3])
            if not dot or dot[0] != 4452 or uses[dot[2]] != 1:
                break
            xor = defs.get(dot[4])
            if not xor or xor[0] != 198 or constants.get(xor[4]) != 0x80808080 or uses[xor[2]] != 1:
                break
            weights = struct.unpack('<4b', struct.pack('<I', constants[dot[3]]))
            bias += sum(weights) * 128
            terms.append((dot, xor))
            current = add[4]
        if terms and bias & 0xffffffff == constants[end[4]]:
            for dot, xor in terms:
                # A packed signed dot needs the signed scalar type, preserving bits.
                xor[:] = [124, dot[1], xor[2], xor[3]]
                dot[0] = 4450
            end[:] = [83, end[1], end[2], end[3]]  # OpCopyObject
            changed += len(terms)
    assert changed >= 800, changed
    return changed


def fuse(k1, k2):
    # IDs below are part of a pinned ABI. Fail closed on a different module.
    assert hashlib.sha256(k1).hexdigest() == '249810588f49bb61c187fee8072735876d71ad74e0820ee8785da3a6403605f5'
    assert hashlib.sha256(k2).hexdigest() == '58f81c93e8d1825179610adcbe03c61a0c6c223c6e235e520a73d855788a21ca'
    _, a = decode(k1)
    h, b = decode(k2)
    assert [x for x in a if x[0] in (15,16)] == [x for x in b if x[0] in (15,16)]
    # Both compute the same lane-swizzled 16x16 coordinates in %14 and
    # access 4*(y*640+x)+[0..3]. Reuse the K2 bounds guard and coordinate.
    body = a[a.index([248,1240])+1:next(i for i,x in enumerate(a) if x[:3]==[65,60,5037])]
    stores = [x[2] for x in a if x[0]==62 and x[1] in (5044,5046,5048,5050)]
    assert stores == [4571,4726,4881,5036]
    ids = {1:1, 6:6, 14:14, 1240:395, 1215:370, 45:103, 48:106, 50:108, 51:109, 53:111,
           57:115, 60:118, 71:129, 72:130, 73:131, 74:132, 79:159, 95:147,
           100:138, 856:143}
    ids.update(zip(stores, [405,408,411,414]))
    def tr(n):
        if n not in ids:
            ids[n] = h[3]
            h[3] += 1
        return ids[n]
    extra = [[23,tr(852),103,4], [32,tr(853),7,tr(852)]]
    local = []
    for x in a:
        if x[0]==43:
            extra.append([43,ids[x[1]],tr(x[2]),x[3]])
        if x[0]==44:
            extra.append([44,ids[x[1]],*map(tr,x[2:])])
        if x[0]==59 and x[3]==7 and x[2]!=14:
            local.append([59,ids[x[1]],tr(x[2]),7])
    merged = []
    for x in body:
        # Literal operands are not IDs.
        literal = {12:{4}, 79:{5,6}, 247:{2}, 4452:{5}}.get(x[0],set())
        merged.append([x[0], *(v if i in literal else tr(v) for i,v in enumerate(x[1:],1))])
    start = b.index([248,395])+1
    stop = b.index([61,103,414,413])+1
    b[start:stop] = merged
    i = b.index([248,357])+1
    b[i:i] = local
    i = next(i for i,x in enumerate(b) if x[0]==54)
    b[i:i] = extra
    print('Lite direct signed dots',direct_dot(b))
    words = h[:]
    for x in b:
        words.extend([(len(x)<<16)|x[0], *x[1:]])
    return struct.pack('<%dI'%len(words),*words)


def build(folder):
    dest = folder/'post.spv'
    dest.write_bytes(fuse((folder/'0009.spv').read_bytes(),(folder/'0013.spv').read_bytes()))
    subprocess.run(['spirv-val','--target-env','vulkan1.3',str(dest)],check=True)
    subprocess.run(['spirv-opt','--target-env=vulkan1.3','--eliminate-local-single-block',
                    '--eliminate-local-single-store','--ssa-rewrite','--simplify-instructions',
                    '--redundancy-elimination','--eliminate-dead-code-aggressive','--compact-ids',
                    str(dest),'-o',str(dest)],check=True)
    subprocess.run(['spirv-val','--target-env','vulkan1.3',str(dest)],check=True)
