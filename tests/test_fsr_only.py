#!/usr/bin/env python3
"""Regression guard for the Android FSR-only renderer and legacy preset migration."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
java = root / "android/src/main/java/org/driveclub/port"
vk = root / "gpu/shadps4/video_core/renderer_vulkan"
settings = (java / "PerformanceSettings.java").read_text()
dialog = (java / "PerformanceSettingsDialog.java").read_text()
bridge = (root / "android/src/main/cpp/runtime_bridge.cpp").read_text()
cpp = (vk / "vk_drive_aa.cpp").read_text()
header = (vk / "vk_drive_aa.h").read_text()
rasterizer = (vk / "vk_rasterizer.cpp").read_text()
cmake = (root / "gpu/CMakeLists.txt").read_text()

assert "new String[7]" in settings
assert '"FSR 3.1", preset' in settings
assert settings.count("FSR 4.1.2 Lite") == 2
assert "options.output_height == 720" in bridge
assert '"GSR 2", preset' not in settings
assert "this.fsrMode = canonicalFsrMode(fsrMode)" in settings
assert "fsrSelection(render.fsrMode)" in dialog
assert "fsrModeForSelection(fsr.getSelectedItemPosition()," in dialog
assert "preset.getSelectedItemPosition()" in dialog
assert "6 + (fsr_mode - 9) / 2" in bridge
assert "fsr_mode % 2 == 0" in bridge
assert 'fsr_mode == 0 ? "off" : "fsr3"' in bridge
assert "fsr_mode += fsr_native_aa - 1" in bridge
assert "options.disable_motion_blur" in bridge
assert "gsr2" not in cpp.lower()
assert "gsr2" not in header.lower()
assert "dc_gsr2" not in cmake.lower()
assert "AaGsr2" not in rasterizer
assert "const float default_jitter = 1.0f / factor;" in cpp
assert "Reconstruct(color_id, depth_id, output_id, jitter, false)" in cpp
assert "const bool copy_color = forward && base_color_bound" in cpp
assert "binds_base_color(0) && binds_base_color(aa_out)" in rasterizer
assert "desc->view_info.range.base == VideoCore::SubresourceBase{}" in rasterizer
assert "if (*view.image_view != handle) continue;" in rasterizer
assert "range.base == VideoCore::SubresourceBase{}" in rasterizer
assert "range.extent.layers == 1" in rasterizer
assert "(slot == 0 || range.extent.levels == 1)" in rasterizer
assert "if (copy_only && (!copy_color || !dc_inputs ||" in cpp
assert "src.extent != vk::Extent3D{w, h, 1} || dst.extent != src.extent" in cpp
assert ".srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1}" in cpp
assert "ffxVkPortableUpscaleContextCreate" in cpp
assert not (root / "gpu/shadps4/video_core/host_shaders/dc_gsr2_convert.comp").exists()
assert not (root / "gpu/shadps4/video_core/host_shaders/dc_gsr2_upscale.comp").exists()
print("PASS: FSR-only Android selector, native route and pre-TAA forwarding")
