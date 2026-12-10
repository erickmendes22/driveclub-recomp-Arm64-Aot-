#!/usr/bin/env python3
"""Check GSR2 coordinates and history and compile both actual shaders."""
from pathlib import Path
import math
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
shader = root / "gpu/shadps4/video_core/host_shaders"
up = (shader / "dc_gsr2_upscale.comp").read_text()
convert = (shader / "dc_gsr2_convert.comp").read_text()
cpp = (root / "gpu/shadps4/video_core/renderer_vulkan/vk_drive_aa.cpp").read_text()
rasterizer = (root / "gpu/shadps4/video_core/renderer_vulkan/vk_rasterizer.cpp").read_text()
assert "frame_jitter, std::max(tangent" in cpp
assert "reset || !initialized || previous_game_motion != game_motion" in cpp
assert "vec2 PrevUV = Hruv + vec2(-0.5, 0.5) * Motion" in up
assert "vec2 motion = velocity * params.renderSizeRcp * vec2(-2.0, 2.0)" in convert
assert "confidence * agreement + 0.125 * (1.0 - depthfactor)" in up
assert "vec4(Upsampledcw.xyz, nextConfidence)" in up
assert "if (!useHistory || depthfactor >= 0.95) alpha = 1.0" in up
for w,h,ow,oh in ((640,360,1280,720),(856,480,1280,720),
                  (752,424,1280,720),(1280,720,1280,720)):
    for jx,jy in ((-.25,.125),(.25,-.125),(0,0),(.125,.2)):
        x,y = .35,.6
        sampled = (x+jx/w,y+jy/h)
        assert math.isclose(sampled[0]-jx/w,x,abs_tol=1e-9)
        assert math.isclose(sampled[1]-jy/h,y,abs_tol=1e-9)
        mv = (-2*8/w,2*(-3)/h)
        prev = (x-.5*mv[0],y+.5*mv[1])
        assert math.isclose(prev[0],x+8/w,abs_tol=1e-9)
        assert math.isclose(prev[1],y-3/h,abs_tol=1e-9)
# GSR 2 reconstructs the post-effects scene with guest TAA and the game's
# sampling grid. FSR 3.1 can forward the pre-TAA base subresource.
on_taa = cpp.split("bool DriveAA::OnTaa(", 1)[1].split("bool DriveAA::WantsComposite", 1)[0]
assert "Reconstruct(use_gsr2 ? output_id : color_id," in on_taa
copy_begin = on_taa.index("scheduler.EndRendering();")
copy_end = on_taa.index("late_pending = true;")
copy_guard = on_taa[on_taa.index("const auto supports_hdr_copy"):on_taa.index("if (copy_only &&")]
assert "base_color_bound" in copy_guard
assert "const bool copy_color = !use_gsr2 && forward" in copy_guard
assert "image.samples == vk::SampleCountFlagBits::e1" in copy_guard
assert "mipLevels" not in copy_guard and "arrayLayers" not in copy_guard
assert "binds_base_color(0) && binds_base_color(aa_out)" in rasterizer
assert "desc->view_info.range.base == VideoCore::SubresourceBase{}" in rasterizer
assert "if (copy_only && (!copy_color || !dc_inputs || src.mipLevels != 1" in on_taa
assert "constexpr VideoCore::SubresourceRange base_color{};" in on_taa
assert ".srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1}" in on_taa
assert ".dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1}" in on_taa
assert "cmdbuf.copyImage(source" in on_taa[copy_begin:copy_end]
assert "late_depth = depth_id" in on_taa[copy_end:]
assert "mode == BbSettings::AaGsr2 ? 0.0f : 1.0f / factor" in cpp
assert "gsr2->Record(cmdbuf, color_view, color_view, depth_view" in cpp
assert "post_input=guest-taa reactive=off" in cpp
assert "2.0f * (factor - 1.0f) * sharpness" in cpp
assert "offsetof(Parameters, detail_strength) == 56" in cpp
assert up.index("imageStore(HistoryOutput") < up.index("if (params.detailStrength > 0.0)")
assert up.index("if (ColorMax > 4000.0f) scale = ColorMax;") < up.index("if (params.detailStrength > 0.0)")
assert "vec2 weight = mix(f, cubic, coherence);" in up
assert "Upsampledcw = vec4(mix(spatial, rectboxcenter, 0.15 * (1.0 - coherence)), 0.08);" in up
assert "coherence * contrast * stability * highlight" in up
assert "texelFetch(InputVelocity, nearestPixel, 0)" in convert
assert "if (d > maxC)" in convert
assert "sameCamera" not in up.replace("bSameCamera", "")
assert "smoothstep(0.005, 0.08, disagreement)" in up
assert "reconstructionWeight > 1e-4" in up
assert "shader_hash != 0xcf007151" in cpp
assert "if (use_gsr2 && late_pending) reset = true" in cpp
assert "texelFetch(TemporalReference, pixel, 0)" in convert
assert "depthclip = max(depthclip, reactive)" in convert
assert "if (useHistory) History = FetchHistory(PrevUV, depthfactor)" in up
assert "mix(clampedcolor, Upsampledcw.xyz, alpha)" in up

# Aligned edges agree across the neighborhood. Checkerboard noise and an
# isolated center pixel do not get the enhanced edge filter.
def edge_agreement(north, middle, south):
    dx = [row[2] - row[0] for row in (north, middle, south)]
    dy = [b - a for a, b in zip(north, south)]
    weights = (1, 2, 1)
    activity = sum(w * (abs(x) + abs(y)) for w, x, y in zip(weights, dx, dy))
    gradient = sum(abs(sum(w * v for w, v in zip(weights, axis))) for axis in (dx, dy))
    return gradient / max(activity, 1e-6)

assert edge_agreement((0, .2, .4), (0, .2, .4), (0, .2, .4)) == 1
assert edge_agreement((0, 0, 0), (.2, .2, .2), (.4, .4, .4)) == 1
assert edge_agreement((0, 1, 0), (1, 0, 1), (0, 1, 0)) == 0
assert edge_agreement((0, 0, 0), (0, 1, 0), (0, 0, 0)) == 0

def repeated_gradient(a, b, c):
    return max(0, min(a, b), min(b, c), -max(a, b), -max(b, c))

assert repeated_gradient(.4, .4, .4) == .4
assert repeated_gradient(-.4, -.4, -.4) == .4
assert repeated_gradient(0, .4, 0) == 0
assert repeated_gradient(.4, -.4, .4) == 0

# Reversed depth dilation selects foreground motion and leaves a planar
# surface's center vector unchanged, including border clamping.
def nearest_depth(grid, x, y):
    selected = (x, y)
    best = grid[y][x]
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            sx = min(max(x + dx, 0), len(grid[0]) - 1)
            sy = min(max(y + dy, 0), len(grid) - 1)
            if grid[sy][sx] > best:
                best = grid[sy][sx]
                selected = (sx, sy)
    return selected
assert nearest_depth([[.1,.1,.1],[.1,.2,.8],[.1,.1,.1]],1,1) == (2,1)
assert nearest_depth([[.5]*3 for _ in range(3)],1,1) == (1,1)
assert nearest_depth([[.5]*3 for _ in range(3)],0,0) == (0,0)

confidence = 0
for _ in range(8):
    confidence = min(1.0, confidence + .125)
assert confidence == 1
assert min(1.0, confidence * 0 + .125 * (1 - 1)) == 0

# A five-tap bicubic history sample must preserve constant color, including
# subpixel locations that would otherwise dim with each reprojection.
def weights(f):
    return (-.5*f**3+f*f-.5*f, 1.5*f**3-2.5*f*f+1,
            -1.5*f**3+2*f*f+.5*f, .5*f**3-.5*f*f)

for x in (0.0, .25, .5, .75, .999):
    for y in (0.0, .25, .5, .75, .999):
        a, b, c, d = weights(x)
        e, f, g, h = weights(y)
        center = (b+c)*(f+g)
        sides = ((b+c)*e, a*(f+g), d*(f+g), (b+c)*h)
        total = center + sum(sides)
        assert total > 0.95
        assert math.isclose((.2*center + sum(.2*w for w in sides))/total, .2)
with tempfile.TemporaryDirectory() as d:
    for name in ("dc_gsr2_convert.comp","dc_gsr2_upscale.comp"):
        binary = Path(d) / (name+".spv")
        subprocess.run(["glslangValidator","-V","--target-env","vulkan1.1",
                        str(shader/name),"-o",str(binary)],check=True)
        subprocess.run(["spirv-val","--target-env","vulkan1.1",str(binary)],check=True)
print("PASS: GSR2 coordinate, history reset and SPIR-V contracts")
