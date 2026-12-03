// First-run preparation of the user's game dumps (see prepare.cpp).
#pragma once

#include <cstdint>
#include <vector>
#include <filesystem>
#include <functional>
#include <string>

// The format of work/prep/boot-linked.bin: a game prepared in another format is prepared again.
constexpr char kBootFormat[] = "BBPROBE6";

// Android profiles are explicit and mutually exclusive. They apply to a new
// preparation generation, never to the user's executable or an active image.
// Values are also the Java/JNI contract; changing these requires a schema bump.
struct PreparePatchOptions {
  int frame_mode = 0;       // 0: original 30; 1: fixed 60; 2: unlocked; 3: capped deltatime
  int internal_height = 1080; // 540, 720, 900 or 1080; all 16:9
  int output_height = 1080;   // 720 or 1080; all 16:9, including menus/HUD
  bool disable_motion_blur = false; // Existing patch also disables depth of field.
  int variable_fps_limit = 60; // 40, 45, 60, 90 or 120; only mode 3 uses this limit.
  bool disable_photomode_processing = false;
  bool free_photomode_camera = false;
  bool native_aot = false; // Android ARM64 compilation uses native masked-memory hooks.
  int graphics_patches = 0; // bits: 1 SSR, 2 heat haze, 4 extra FXAA, 8 lens dust, 16 ambient occlusion volumes
};

// Exact content of prep/android-options.txt, including its final newline.
// Throws std::runtime_error for an invalid profile. The Java cache and runtime
// must compare this complete identity, not infer settings from file existence.
std::string PreparePatchOptionsIdentity(const PreparePatchOptions& options);

enum class UpdateMetadata { invalid, other_title, other_version, driveclub_128 };
// Inspect an SFO obtained from a document provider without opening a game executable.
UpdateMetadata InspectUpdateMetadata(const std::vector<uint8_t>& bytes);

// Converts the update dump (and the base dump's modules) into the runtime image under `work`:
//   work/prep/boot-linked.bin, content.bin, patches.bin, eboot.elf, image.meta
// With patches_only the image is reused and only patches.bin is rebuilt.
// Returns an empty string on success, otherwise a message for the user.
// progress(step, text) is called with step 0..6.
// Whether a param.sfo says the game is version 1.28 (its APP_VER or VERSION field).
bool SfoIsVersion128(const std::filesystem::path& param_sfo);

// Read the build marker from the loadable SELF/ELF image, independent of param.sfo.
std::string DriveclubEbootBuild(const std::filesystem::path& eboot);

// Whether eboot.bin holds a Driveclub 1.28 executable.
bool FolderIsVersion128(const std::filesystem::path& folder);

// One text or number field of a param.sfo ("" when it is missing or the file cannot be read).
std::string SfoField(const std::filesystem::path& param_sfo, const char* key);

std::string PrepareGame(const std::filesystem::path& update, const std::filesystem::path& base,
                        const std::filesystem::path& work, const std::filesystem::path& patch_xml, bool patches_only,
                        const std::function<void(int, const std::string&)>& progress,
                        const PreparePatchOptions* options = nullptr);
