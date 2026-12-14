"""Specialize separate Lite kernels for the exact 640x360 to 1280x720 path."""
import struct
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
    assert changed > 0, changed
    return changed


def encode(header, code):
    words = header.copy()
    for x in code:
        words.extend([(len(x)<<16)|x[0], *x[1:]])
    return struct.pack('<%dI'%len(words),*words)


def unpack_pairs(data):
    # In optimized SSA the original code extracts each half separately,
    # converts it to float, builds a vec2 and converts it back to f16vec2.
    # Both components already occupy the desired two lanes of one word.
    h, code = decode(data)
    scalars = {x[2]:x[3] for x in code if x[0]==43}
    types = {x[1]:x for x in code if x[0] in (21,22,23)}
    defs = {x[2]:x for x in code if x[0] in (12,80,81,194,199)}
    def lane(arg, op, value):
        extract = defs.get(arg)
        if not extract or extract[0]!=81 or extract[4:]!=[0]: return None
        unpack = defs.get(extract[3])
        if not unpack or unpack[0]!=12 or unpack[4]!=62: return None
        shift = defs.get(unpack[5])
        if not shift or shift[0]!=op or scalars.get(shift[4])!=value: return None
        return shift[3]
    replaced = 0
    for x in code:
        if x[0]!=115: continue
        t = types[x[1]]
        if t[0]!=23 or t[3]!=2 or types[t[2]][2]!=16: continue
        pair = defs.get(x[3])
        if not pair or pair[0]!=80 or len(pair)!=5: continue
        word = lane(pair[3],199,65535)
        if word is None or word!=lane(pair[4],194,16): continue
        x[:] = [124,x[1],x[2],word]
        replaced += 1
    print('Lite paired FP16 unpack',replaced)
    return encode(h,code)


def retile(code, index, h):
    # The pinned K1 and K2 lane mapping places eight 2x2 quads per
    # row. Each 64-lane group covers 16x4 instead of 16x16. No shared
    # state, barriers or cross-quad operations in these two kernels.
    assert not any(x[0] in (224,225) or (x[0]==59 and x[3]==4) for x in code)
    local = code[code.index([16,2,17,256,1,1])]
    local[3] = 64
    uint, vec, stride, sixteen = (45,48,70,69) if index==9 else (103,106,128,127)
    assert [43,uint,sixteen,16] in code
    i = code.index([44,vec,stride,sixteen,sixteen])
    code[i][-1] = h[3]
    code.insert(i,[43,uint,h[3],4])
    h[3] += 1


def specialize(data, index, tile=False):
    # L4OptConsts. Keep jitter, exposure, reset and motion fully dynamic.
    h, code = decode(data)
    members = {0:(1/1280,1/720), 1:(2.,2.), 2:(.5,.5), 5:(1280.,720.),
               8:1280, 9:720, 11:640, 12:360, 15:0}
    ubo, = [x[2] for x in code if x[0]==59 and x[3]==2]
    scalar = {x[2]:x[3] for x in code if x[0]==43}
    pointer = {x[2]:tuple(scalar[a] for a in x[4:]) for x in code if x[0]==65 and x[3]==ubo}
    types = {x[1]:x for x in code if x[0] in (21,22,23)}
    added, lookup = [], {}
    def const(ty, value):
        if (ty,value) in lookup:
            return lookup[ty,value]
        t = types[ty]
        if t[0]==23:
            assert t[3]==len(value)
            op, args = 44, [const(t[2],v) for v in value]
        else:
            assert t[2]==32
            op, args = 43, [struct.unpack('<I',struct.pack('<f',value))[0] if t[0]==22 else value]
        new = h[3]
        h[3] += 1
        added.append([op,ty,new,*args])
        lookup[ty,value] = new
        return new
    count = 0
    for x in code:
        if x[0]!=61 or x[3] not in pointer: continue
        field,*component = pointer[x[3]]
        if field not in members: continue
        val = members[field]
        if component: val = val[component[0]]
        x[:] = [83,x[1],x[2],const(x[1],val)]
        count += 1
    if index in (9,13):
        retile(code,index,h)
        dots = direct_dot(code)
        print('Signed dots',index,dots)
    print('Specialized geometry loads',index,count)
    assert count >= 2
    i = next(i for i,x in enumerate(code) if x[0]==54)
    code[i:i] = added
    if tile and index!=9:
        from lite_tile import cache_hdr
        cache_hdr(h,code,index)
    return encode(h,code)


def build(folder):
    for name,index in [('perf',0),('perf',9),('perf',13),('tile',0),('tile',9),('tile',13)]:
        dest = folder/(name+'%d.spv'%index)
        dest.write_bytes(specialize((folder/('%04d.spv'%index)).read_bytes(),index,name=='tile'))
        validate = ['spirv-val','--target-env','vulkan1.3',str(dest)]
        subprocess.run(validate,check=True)
        subprocess.run(['spirv-opt','--target-env=vulkan1.3','-O','--compact-ids',
                        str(dest),'-o',str(dest)],check=True)
        subprocess.run(validate,check=True)
        if index==0:
            dest.write_bytes(unpack_pairs(dest.read_bytes()))
            subprocess.run(['spirv-opt','--target-env=vulkan1.3','--eliminate-dead-code-aggressive',
                            '--compact-ids',str(dest),'-o',str(dest)],check=True)
            subprocess.run(validate,check=True)

        if index==9 and name=='tile':
            # The four signed-byte extracts share one unmodified storage word.
            h,code=decode(dest.read_bytes())
            seen={}
            hits=0
            for x in code:
                if x[0] in (248,62,224,225,99,57):
                    seen.clear()
                if x[0]!=61 or len(x)!=4: continue
                key=x[1],x[3]
                if key in seen:
                    x[:]=[83,x[1],x[2],seen[key]]
                    hits+=1
                else: seen[key]=x[2]
            print('Lite K1 repeated reads',hits)
            dest.write_bytes(encode(h,code))
            subprocess.run(validate,check=True)
