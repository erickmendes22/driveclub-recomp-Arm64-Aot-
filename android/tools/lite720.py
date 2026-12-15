"""Build the Android 720p NeuralScale Lite tier from pinned v6 inputs."""
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tarfile
import urllib.request

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / 'out/android-lite'
ASSETS = OUT / 'assets'
CACHE = OUT / 'source'
PINS = json.loads(Path(__file__).with_name('lite-pins.json').read_text())
BANNER = 'The412Banner/Bannerlator/8c19d0876b65e382fc9cb8b186ac9f108c7ab2b7/app/src/main/cpp/neuralscale/'
NEURAL = 'michaelisomer-cyber/Winlator-NeuralScale/6d102e3386093368311ae5a1592a44b04d535591/app/src/main/assets/fsr4/'

def source(name):
    p = CACHE / name
    if not p.exists():
        base = NEURAL if name.startswith('fsr412_lite/') else BANNER
        with urllib.request.urlopen('https://raw.githubusercontent.com/' + base + name, timeout=60) as r:
            data = r.read()
    else:
        data = p.read_bytes()
    if hashlib.sha1(b'blob %d\0' % len(data) + data).hexdigest() != PINS[name]:
        raise ValueError('Unexpected git blob ' + name)
    if not p.exists():
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
    return data

# The shipped v6 blobs already have page-aligned offsets, unlike the raw SDK dumps.
hi = 642 * 362
lo = 322 * 182
align = lambda n: (n + 4095) & ~4095
out = align(2 * hi * 16)
stride = align(out + hi * 16)
values = {15392: 642*16, 8342464: hi*16, 16687104: out, 7712: 322*16,
          4195328: lo*32, 521404: hi, 131104: lo, 1042944: out//16,
          1174048: out//16+lo, 960:640, 540:360, 962:642, 961:641, 541:361,
          480:320, 270:180, 482:322, 481:321, 271:181,
          **{2097664+i: lo*16+i for i in range(0,16,4)}}
# Only geometry constants, never embedded convolution weights or postpass biases.
patches = {
    0:[15392,8342464], 1:[15392,8342464,961,541],
    2:[960,540,962,521404,7712,2097664,16687104],
    3:[15392,8342464,961,541], 4:[7712,2097664,4195328,16687104,481,271],
    5:[480,270,482,7712,1042944,1174048,2097664,2097668,2097672,2097676],
    6:[7712,2097664,4195328,481,271],
    7:[480,270,482,960,540,962,15392,131104,521404,16687104],
    8:[15392,8342464,16687104,961,541], 9:[15392,8342464,16687104,960], 10:[], 13:[960]
}

def shader(index, data):
    words = list(struct.unpack('<%dI' % (len(data)//4), data))
    types, found = {}, set()
    pos = 5
    while pos < len(words):
        size, op = divmod(words[pos], 65536)
        if not size or pos + size > len(words):
            raise ValueError('Bad SPIR-V instruction')
        if op == 21 and words[pos+2] == 32:
            types[words[pos+1]] = words[pos+3]
        if op == 43 and size == 4 and words[pos+1] in types:
            old = words[pos+3]
            if old in patches[index]:
                found.add(old)
                words[pos+3] = values[old]
        pos += size
    if found != set(patches[index]):
        raise ValueError((index, found))
    return struct.pack('<%dI' % len(words), *words)

def network(data):
    b = bytearray(data)
    hdr = struct.unpack_from('<16I', b)
    if hdr[3:9] != (542,962,16)*2 or hdr[2] != 1:
        raise ValueError('Unexpected WPK layout')
    struct.pack_into('<6I', b, 12, *((362,642,16)*2))
    shapes = {(542,962):(362,642), (540,960):(360,640), (270,480):(180,320)}
    pos = 64 + 1056
    for i in range(hdr[9]):
        shape = struct.unpack_from('<4I', b, pos+8)
        if shape[1:3] in shapes:
            struct.pack_into('<2I', b, pos+12, *shapes[shape[1:3]])
        pos += 44
    slices = 0
    for i in range(hdr[10]):
        if struct.unpack_from('<4I', b, pos+24) == (1,541,1,961):
            struct.pack_into('<4I', b, pos+24, 1,361,1,641)
            slices += 1
        pos += 40
    if slices != 1 or pos+hdr[-1] != len(b) or data[pos:] != b[pos:]:
        raise ValueError('Unexpected WPK payload')
    return b

def native(name, data):
    s = data.decode()
    if name.endswith('fsr412_lite.c'):
        s = s.replace('1080p','720p').replace('L4_SLOTS         = 4u','L4_SLOTS         = 12u')
        for old,new in [(1920,1280),(1080,720),(960,640),(540,360),(480,320),(270,180)]:
            s = re.sub(r'\b%d(u?)\b' % old, lambda m:str(new)+m[1],s)
        for a,b in [('15u, 9u','10u, 6u'),('120u, 68u','80u, 45u'),('94u, 1u','63u, 1u'),
                    ('30u, 135u','20u, 90u'),('47u, 1u','32u, 1u'),('8u, 180u','5u, 180u'),
                    ('60u, 34u','40u, 23u')]:
            if '{'+a+', 1u}' not in s: raise ValueError(a)
            s = s.replace('{'+a+', 1u}', '{'+b+', 1u}')
        s = s.replace('v81/fsr412_lite_', 'cache720/fsr412_lite_')
        # Match a diagnostic readback to the exact K1/K2 source, including async HTP.
        for before, after in [
            ('struct WlFsr412Lite {', 'struct WlFsr412Lite {\n    VkImage post_input;'),
            ('VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {',
             'VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {'),
            ('int wl_fsr412_lite_dispatch(', 'VkImage dc_lite_post_input(WlFsr412Lite *c) { return c->post_input; }\nint wl_fsr412_lite_dispatch('),
            ('    uint32_t rw = frame->render_w, rh = frame->render_h;', '    c->post_input = color_img;\n    uint32_t rw = frame->render_w, rh = frame->render_h;'),
            ('if (prev_ready && c->npu_color_copy[prev].view) {',
             'if (prev_ready && c->npu_color_copy[prev].view) {\n            c->post_input = c->npu_color_copy[prev].img;')
        ]:
            if s.count(before) != 1: raise ValueError('Lite capture source: ' + before)
            s = s.replace(before, after)
    if name.endswith('fsr412_lite.h'):
        s = s.replace('typedef struct WlFsr412Lite WlFsr412Lite;',
                      'typedef struct WlFsr412Lite WlFsr412Lite;\nVkImage dc_lite_post_input(WlFsr412Lite *c);')
    if name.endswith('fsr4_qnn.h'):
        for old,new in [(8342464,hi*16),(16687104,out),(25030656,stride)]:
            s = s.replace(str(old)+'u',str(new)+'u')
    from lite_runtime import tune
    return tune(name, s).encode()

def stage(validate=True):
    for name in PINS:
        data = source(name)
        if name.startswith('layer/'):
            dest = OUT / name
            data = native(name,data)
        elif name.startswith('LICENSES/'):
            dest = ASSETS / 'licenses/NeuralScale' / Path(name).name
        else:
            dest = ASSETS / name
            if name.endswith('.spv'): data = shader(int(dest.stem),data)
            if name.endswith('.wpack'): data = network(data)
        dest.parent.mkdir(parents=True,exist_ok=True)
        dest.write_bytes(data)
        if validate and name.endswith('.spv'):
            subprocess.run(['spirv-val','--target-env','vulkan1.3',str(dest)],check=True)
    from lite_post import build
    build(ASSETS / "fsr412_lite")
    from lite_k1 import build as build_k1
    build_k1(ASSETS / "fsr412_lite")
    from lite_k2 import build as build_k2
    build_k2(ASSETS / "fsr412_lite")
    # Resolve through the selected Vulkan driver, never through the system loader.
    dispatch = (OUT/'layer/fsr4_pipeline.h').read_text()
    with (OUT/'layer/dispatch.inc').open('w') as f:
        for proc,field in re.findall(r'PFN_vk(\w+)\s+(\w+);',dispatch):
            if proc.endswith('EXT'): continue
            f.write(f'd.{field} = VULKAN_HPP_DEFAULT_DISPATCHER.vk{proc};\n')
    print('Lite 1280x720, HTP IO bytes',hi*16,'output offset',out,'slot',stride)

def zstd():
    archive = CACHE/'zstd.tar.gz'
    if not archive.exists():
        with urllib.request.urlopen('https://github.com/facebook/zstd/releases/download/v1.5.7/zstd-1.5.7.tar.gz',timeout=90) as r:
            archive.write_bytes(r.read())
    if hashlib.sha256(archive.read_bytes()).hexdigest() != 'eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3':
        raise ValueError('zstd checksum')
    with tarfile.open(archive) as tar:
        for m in tar:
            if m.isfile() and m.name.startswith('zstd-1.5.7/') and '..' not in Path(m.name).parts:
                tar.extract(m, OUT, filter='data')
    shutil.copy(OUT/'zstd-1.5.7/LICENSE',ASSETS/'licenses/zstd-LICENSE.txt')

def zerofg():
    # Build official sources, including prebuilt SPIR-V, at one immutable revision.
    revision = 'f96473f90a7ba2e74ec79ab7419fe55b6d248c68'
    root = OUT / 'zerofg'
    if not root.exists():
        subprocess.run(['git','init','-q',str(root)],check=True)
    def git(*args):
        return subprocess.check_output(['git','-C',str(root),*args],text=True).strip()
    if not (root/'.git'/'HEAD').read_text().strip() == revision:
        git('fetch','--depth=1','https://github.com/ZeroFGLabs/ZeroFG.git',revision)
        git('checkout','--detach',revision)
    if git('rev-parse','HEAD') != revision or git('status','--porcelain'):
        raise ValueError('ZeroFG source mismatch')
    dest=ASSETS/'licenses/ZeroFG'
    dest.mkdir(parents=True,exist_ok=True)
    for item in root.iterdir():
        if item.is_file() and item.name.startswith(('LICENSE','NOTICE','COPYING')):
            shutil.copy(item,dest/item.name)
    (dest/'source.txt').write_text('ZeroFG 1.3.0\nhttps://github.com/ZeroFGLabs/ZeroFG/tree/'+revision+'\n')

if __name__ == '__main__':
    stage()
    zstd()
    zerofg()
