// c++ -std=c++20 -O2 -Wall -Wextra -Werror tests/test_android_prepare_options.cpp -o out/test-android-prepare-options
// Uses the public patch catalogue and synthetic ELF/PSF bytes only. No game
// executable, module bytes or private fixture needed.
#include "../launcher/prepare.cpp"
#include "../android/src/main/cpp/performance_options.h"
#include <cassert>
#include <cstdlib>
#include <iostream>

namespace {
constexpr uint64_t image_size = 32u * 1024u * 1024u;
constexpr uint64_t internal_width = 0x016d0544 - kPatchBase;
constexpr uint64_t internal_height = 0x016d0554 - kPatchBase;
constexpr uint64_t output_width = 0x00b54c1b - kPatchBase;
constexpr uint64_t output_height = 0x00b54c21 - kPatchBase;
constexpr uint64_t fixed_tick = 0x01762801 - kPatchBase;
constexpr uint64_t delta_tick = 0x01184800 - kPatchBase;
constexpr uint64_t blur_offset = 0x00a109f3 - kPatchBase;

template <typename T> void Store(Bytes& bytes, size_t at, T value) {
  assert(at <= bytes.size() && sizeof(value) <= bytes.size() - at);
  std::memcpy(bytes.data() + at, &value, sizeof(value));
}

template <typename F> void Reject(F function, const char* reason) {
  try { function(); }
  catch (const std::runtime_error& error) {
    assert(std::string(error.what()).find(reason) != std::string::npos);
    return;
  }
  assert(!"invalid profile/patch was accepted");
}

std::vector<std::pair<uint64_t, Bytes>> Decode(const Bytes& compiled) {
  assert(compiled.size() >= 24 && !std::memcmp(compiled.data(), "BBPATCH2", 8));
  assert(Rd<uint64_t>(compiled, 8) == kPatchBase);
  size_t at = 24;
  std::vector<std::pair<uint64_t, Bytes>> writes;
  for (uint64_t i = 0; i < Rd<uint64_t>(compiled, 16); ++i) {
    const uint64_t offset = Rd<uint64_t>(compiled, at), size = Rd<uint64_t>(compiled, at + 8);
    at += 16;
    assert(offset <= image_size && size <= image_size - offset);
    writes.emplace_back(offset, SubBytes(compiled, at, size));
    at += size;
  }
  assert(at == compiled.size());
  return writes;
}

PatchEntry AlwaysFixture() {
  PatchEntry entry;
  entry.name = "Synthetic required fix";
  entry.app_version = "01.28";
  entry.app_elf = "eboot.bin";
  entry.always = true;
  entry.lines.push_back({"bytes", "0x00400600", "dec0adde", Fnv1a64(Bytes(4, 0))});
  return entry;
}

bool Named(const std::vector<PatchEntry>& list, const char* name) {
  return std::any_of(list.begin(), list.end(), [&](const auto& e) { return e.name == name; });
}

void Selection(const std::vector<PatchEntry>& catalogue) {
  // Real Always entries stay selected even for original 30 FPS. Their public
  // signatures are not manufactured from a game to make this fixture pass.
  auto original = AndroidPatchSelection(catalogue, {});
  size_t always_count = 0;
  for (const auto& entry : catalogue) if (entry.always) {
    ++always_count;
    assert(Named(original, entry.name.c_str()));
  }
  assert(always_count && original.size() == always_count);
  assert(!Named(original, "60 FPS with deltatime")); // XML default_on is not the Android default.

  auto synthetic = catalogue;
  std::erase_if(synthetic, [](const auto& entry) { return entry.always; });
  synthetic.push_back(AlwaysFixture());
  SelfFile self;
  self.elf.assign(image_size, 0);
  self.ph.push_back(Ph{.type = 1, .flags = 5, .filesz = image_size, .memsz = image_size});
  for (auto [offset, value] : {std::pair{internal_width, 1920u}, {internal_height, 1080u},
                             {output_width, 1920u}, {output_height, 1080u}})
    Store(self.elf, size_t(offset), value);
  const auto input = self.elf;
  std::set<std::string> identities;
  unsigned cases = 0;
  for (int mode : {0, 1, 2, 3}) for (int cap : {40, 45, 60, 90, 120})
    for (int internal : {540, 720, 900, 1080}) for (int output : {720, 1080}) for (bool blur : {false, true}) {
      if (mode != 3 && cap != 60) continue;
      const PreparePatchOptions options{mode, internal, output, blur, cap};
      const auto key = PreparePatchOptionsIdentity(options);
      assert(key.ends_with('\n') && key.size() < 256 && identities.insert(key).second);
      AndroidPerformance::Options runtime;
      assert(AndroidPerformance::Parse(key, runtime) && runtime.Key() == key);
      assert(runtime.FrameLimit() == (mode == 3 ? cap : mode == 2 ? 1000 : mode == 1 ? 60 : 30));
      const auto selected = AndroidPatchSelection(synthetic, options);
      assert(Named(selected, "60 FPS with fixed tickrate") == (mode == 1));
      assert(Named(selected, "60 FPS with deltatime") == (mode == 2 || mode == 3));
      assert(!Named(selected, "Disable Photomode Processing") && !Named(selected, "Remove Photomode Camera Limits"));
      const auto compiled = CompilePatches(selected, nullptr, self, image_size, true);
      auto patched = self.elf;
      for (const auto& [offset, bytes] : Decode(compiled))
        std::memcpy(patched.data() + offset, bytes.data(), bytes.size());
      assert(Rd<uint32_t>(patched, internal_width) == unsigned(internal * 16 / 9));
      assert(Rd<uint32_t>(patched, internal_height) == unsigned(internal));
      assert(Rd<uint32_t>(patched, output_width) == unsigned(output * 16 / 9));
      assert(Rd<uint32_t>(patched, output_height) == unsigned(output));
      assert(patched[fixed_tick] == (mode == 1 ? 0x67 : 0));
      assert(patched[delta_tick] == (mode == 2 || mode == 3 ? 0xb8 : 0));
      assert(patched[blur_offset] == (blur ? 0x31 : 0));
      assert(Rd<uint32_t>(patched, 0x600) == 0xdeadc0de);
      assert(self.elf == input);
      ++cases;
    }
  assert(cases == 128);

  PreparePatchOptions invalid;
  invalid.frame_mode = 4;
  Reject([&] { AndroidPatchSelection(synthetic, invalid); }, "frame-rate");
  invalid = {}; invalid.internal_height = 800;
  Reject([&] { PreparePatchOptionsIdentity(invalid); }, "internal resolution");
  invalid = {}; invalid.output_height = 540;
  Reject([&] { PreparePatchOptionsIdentity(invalid); }, "output resolution");
  for (int cap : {0, 30, 46, 144, 1000}) {
    invalid = {}; invalid.frame_mode = 3; invalid.variable_fps_limit = cap;
    Reject([&] { PreparePatchOptionsIdentity(invalid); }, "frame-rate limit");
  }
  auto missing = synthetic;
  std::erase_if(missing, [](const auto& entry) { return entry.name == "60 FPS with fixed tickrate"; });
  Reject([&] { AndroidPatchSelection(missing, {1, 1080, 1080, false}); }, "missing");
  auto duplicate = synthetic;
  duplicate.push_back(*std::find_if(synthetic.begin(), synthetic.end(), [](const auto& e) {
    return e.name == "60 FPS with fixed tickrate";
  }));
  Reject([&] { AndroidPatchSelection(duplicate, {1, 1080, 1080, false}); }, "Duplicate");
  auto bad_resolution = synthetic;
  for (auto& entry : bad_resolution) if (entry.name == "720p [1280x720] Internal resolution")
    entry.lines[0].value += "z";
  Reject([&] { AndroidPatchSelection(bad_resolution, {0, 540, 1080, false}); }, "resolution patch layout");

  const auto reject_patch = [&](PatchEntry entry, const char* reason) {
    Reject([&] { (void)CompilePatches({entry}, nullptr, self, image_size, true); }, reason);
  };
  auto bad = AlwaysFixture(); bad.app_version = "01.27"; reject_patch(bad, "version");
  bad = AlwaysFixture(); bad.app_elf = "libc.prx"; reject_patch(bad, "executable");
  bad = AlwaysFixture(); bad.lines.clear(); reject_patch(bad, "no byte writes");
  bad = AlwaysFixture(); bad.lines[0].type = "float"; reject_patch(bad, "write type");
  bad = AlwaysFixture(); bad.lines[0].address = "0x00400600junk"; reject_patch(bad, "invalid address");
  bad = AlwaysFixture(); bad.lines[0].address = "0xffffffffffffffffffff"; reject_patch(bad, "invalid address");
  bad = AlwaysFixture(); bad.lines[0].address = "0xffffffffffffffff"; reject_patch(bad, "outside");
  bad = AlwaysFixture(); bad.lines[0].value = "abc"; reject_patch(bad, "byte count");
  bad = AlwaysFixture(); bad.lines[0].value = "00zz"; reject_patch(bad, "hexadecimal");
  bad = AlwaysFixture(); bad.lines[0].hash = "0000000000000000"; reject_patch(bad, "signature");
  bad = AlwaysFixture(); bad.lines.push_back({"bytes", "0x00400601", "ff", ""});
  reject_patch(bad, "conflicting");
  auto overlap = AlwaysFixture(); overlap.name = "Synthetic conflict";
  overlap.lines = {{"bytes", "0x00400602", "ff", ""}};
  Reject([&] { CompilePatches({AlwaysFixture(), overlap}, nullptr, self, image_size, true); }, "conflicting");
  assert(self.elf == input);
  std::cout << "PASS: 128 exclusive profiles, matching runtime caps/identities, 16:9 dimensions, strict catalogue checks\n";
}

void Photomode(const std::vector<PatchEntry>& catalogue) {
  const char* processing = "Disable Photomode Processing";
  const char* camera = "Remove Photomode Camera Limits";
  auto synthetic = catalogue;
  std::erase_if(synthetic, [](const auto& entry) { return entry.always; });
  synthetic.push_back(AlwaysFixture());
  SelfFile self;
  self.elf.assign(image_size, 0);
  self.ph.push_back(Ph{.type = 1, .flags = 5, .filesz = image_size, .memsz = image_size});
  const PreparePatchOptions all{3, 1080, 1080, false, 45, true, true};
  const auto guarded = AndroidPatchSelection(synthetic, all);
  for (const auto& entry : guarded) if (entry.name == processing || entry.name == camera) {
    assert(entry.app_version == "01.28" && entry.app_elf == "eboot.bin");
    assert(!entry.always && entry.lines.size() == (entry.name == camera ? 3 : 1));
    for (const auto& line : entry.lines) assert(line.hash.size() == 16);
  }
  Reject([&] { CompilePatches(guarded, nullptr, self, image_size, true); }, "signature mismatch");
  // Only this synthetic copy receives synthetic original signatures. The public
  // catalogue above must reject this zero-filled ELF, not accept game guesses.
  for (auto& entry : synthetic) if (entry.name == processing || entry.name == camera)
    for (auto& line : entry.lines) line.hash = Fnv1a64(Bytes(HexBytes(line.value).size(), 0));
  const std::pair<uint64_t, Bytes> camera_writes[] = {
      {0x0175c8dc - kPatchBase, {0x28, 0x6b, 0x6e, 0x4e}},
      {0x010e9098 - kPatchBase, {0xe9, 0x15, 0x02, 0x00, 0x00, 0x90}},
      {0x010e8d96 - kPatchBase, {0xeb, 0x3d}}};
  std::set<std::string> identities;
  for (unsigned mask = 0; mask < 4; ++mask) {
    auto options = all;
    options.disable_photomode_processing = mask & 1;
    options.free_photomode_camera = mask & 2;
    const auto key = PreparePatchOptionsIdentity(options);
    assert(identities.insert(key).second);
    AndroidPerformance::Options runtime;
    assert(AndroidPerformance::Parse(key, runtime) && runtime.Key() == key);
    assert(runtime.disable_photomode_processing == options.disable_photomode_processing);
    assert(runtime.free_photomode_camera == options.free_photomode_camera);
    const auto selected = AndroidPatchSelection(synthetic, options);
    assert(Named(selected, processing) == options.disable_photomode_processing);
    assert(Named(selected, camera) == options.free_photomode_camera);
    auto patched = self.elf;
    for (const auto& [offset, bytes] : Decode(CompilePatches(selected, nullptr, self, image_size, true)))
      std::memcpy(patched.data() + offset, bytes.data(), bytes.size());
    assert(Rd<uint16_t>(patched, 0x009bdd65 - kPatchBase) == (options.disable_photomode_processing ? 0x9090 : 0));
    for (const auto& [offset, bytes] : camera_writes)
      assert(SubBytes(patched, offset, bytes.size()) == (options.free_photomode_camera ? bytes : Bytes(bytes.size(), 0)));
    assert(!Named(selected, "Disable Photomode Free Camera Collision"));
  }
  assert(self.elf == Bytes(image_size, 0));
  std::cout << "PASS: optional photomode writes, distinct cache identities and executable signature rejection\n";
}

void GraphicsEffects(const std::vector<PatchEntry>& catalogue) {
  auto synthetic = catalogue;
  std::erase_if(synthetic, [](const auto& entry) { return entry.always; });
  SelfFile self;
  self.elf.assign(image_size, 0);
  self.ph.push_back(Ph{.type = 1, .flags = 5, .filesz = image_size, .memsz = image_size});
  constexpr const char* names[] = {"Disable screen-space reflections", "Disable heat haze",
                                   "Disable the additional FXAA pass", "Disable lens dust",
                                   "Disable ambient occlusion volumes"};
  PreparePatchOptions options;
  options.graphics_patches = 31;
  const auto guarded = AndroidPatchSelection(synthetic, options);
  assert(guarded.size() == std::size(names));
  for (const auto& entry : guarded) {
    assert(entry.app_version == "01.28" && entry.app_elf == "eboot.bin");
    assert(!entry.always && entry.lines.size() == 1 && entry.lines.front().hash.size() == 16);
  }
  Reject([&] { CompilePatches(guarded, nullptr, self, image_size, true); }, "signature mismatch");

  for (auto& entry : synthetic) for (const auto* name : names) {
    if (entry.name == name) entry.lines.front().hash = Fnv1a64(Bytes(15, 0));
  }
  std::set<std::string> identities;
  for (int mask = 0; mask <= 31; ++mask) {
    options.graphics_patches = mask;
    const auto key = PreparePatchOptionsIdentity(options);
    assert(identities.insert(key).second);
    AndroidPerformance::Options runtime;
    assert(AndroidPerformance::Parse(key, runtime) && runtime.graphics_patches == mask);
    const auto selected = AndroidPatchSelection(synthetic, options);
    auto aot = options;
    aot.native_aot = true;
    assert(AndroidPatchSelection(synthetic, aot).empty());
    for (size_t i = 0; i < std::size(names); ++i) assert(Named(selected, names[i]) == bool(mask & (1 << i)));
    const auto writes = Decode(CompilePatches(selected, nullptr, self, image_size, true));
    assert(writes.size() == selected.size());
    for (const auto& [offset, data] : writes) {
      (void)offset;
      assert(data.size() == 15 && data[12] == 0x31 && data[13] == 0xc0 && data[14] == 0x90);
    }
  }
  assert(self.elf == Bytes(image_size, 0));
  std::cout << "PASS: five independent visual effects with original-byte guards\n";
}

Bytes Metadata(const std::string& title, const std::string& version) {
  const std::string keys("TITLE_ID\0APP_VER\0", 17);
  const std::string values = title + '\0' + version + '\0';
  Bytes result(52, 0);
  std::memcpy(result.data(), "\0PSF", 4);
  Store(result, 8, uint32_t(52)); Store(result, 12, uint32_t(52 + keys.size()));
  Store(result, 16, uint32_t(2)); Store(result, 20, uint32_t(0x02040000));
  Store(result, 24, uint32_t(title.size() + 1)); Store(result, 28, uint32_t(title.size() + 1));
  Store(result, 36, uint32_t(0x02040009)); Store(result, 40, uint32_t(version.size() + 1));
  Store(result, 44, uint32_t(version.size() + 1)); Store(result, 48, uint32_t(title.size() + 1));
  result.insert(result.end(), keys.begin(), keys.end());
  result.insert(result.end(), values.begin(), values.end());
  return result;
}

Bytes SyntheticElf(bool main) {
  Bytes elf(0x3000, 0);
  const uint8_t magic[] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
  std::memcpy(elf.data(), magic, sizeof(magic));
  Store(elf, 18, uint16_t(62)); Store(elf, 24, uint64_t(0x400)); Store(elf, 32, uint64_t(64));
  Store(elf, 54, uint16_t(56)); Store(elf, 56, uint16_t(4));
  const Ph ph[] = {{1, 5, 0, 0, 0, elf.size(), main ? image_size : 0x4000, 0x1000},
                   {2, 4, 0x1000, 0x1000, 0, 9 * 16, 9 * 16, 8},
                   {0x61000000, 4, 0x2000, 0x2000, 0, 1, 1, 1},
                   {0x61000001, 4, 0x2100, 0x2100, 0, 0x40, 0x40, 8}};
  size_t at = 64;
  for (const auto& p : ph) {
    Store(elf, at, p.type); Store(elf, at + 4, p.flags); Store(elf, at + 8, p.offset);
    Store(elf, at + 16, p.vaddr); Store(elf, at + 24, p.paddr); Store(elf, at + 32, p.filesz);
    Store(elf, at + 40, p.memsz); Store(elf, at + 48, p.align); at += 56;
  }
  at = 0x1000;
  for (uint64_t tag : {0x61000035, 0x61000037, 0x61000039, 0x6100003f,
                      0x61000029, 0x6100002d, 0x6100002f, 0x61000031}) {
    Store(elf, at, tag); Store(elf, at + 8, uint64_t(tag == 0x61000037)); at += 16;
  }
  return elf;
}

std::string SyntheticCatalogue(std::vector<PatchEntry> catalogue) {
  std::erase_if(catalogue, [](const auto& e) { return e.always; });
  catalogue.push_back(AlwaysFixture());
  std::string xml = "<Patch><TitleID><ID>CUSA00093</ID><ID>CUSA00003</ID></TitleID>";
  for (const auto& e : catalogue) {
    xml += "<Metadata Name=\"" + e.name + "\" AppVer=\"" + e.app_version + "\" AppElf=\"" + e.app_elf +
           "\" isEnabled=\"" + (e.default_on ? "true" : "false") + "\" Always=\"" + (e.always ? "true" : "false") + "\">";
    for (const auto& line : e.lines) {
      const std::string hash = e.name == "Disable Photomode Processing" || e.name == "Remove Photomode Camera Limits"
              ? Fnv1a64(Bytes(HexBytes(line.value).size(), 0)) : line.hash;
      xml += "<Line Type=\"" + line.type + "\" Address=\"" + line.address + "\" Value=\"" + line.value +
             "\" OriginalHash=\"" + hash + "\"/>";
    }
    xml += "</Metadata>";
  }
  return xml + "</Patch>";
}

void Generations(const std::vector<PatchEntry>& catalogue) {
  auto pattern = (fs::temp_directory_path() / "driveclub-prepare-test-XXXXXX").string();
  char* directory = mkdtemp(pattern.data());
  assert(directory);
  const fs::path root = directory, update = root / "update", base = root / "base";
  const fs::path work_a = root / "generation-a", work_b = root / "generation-b", patch = root / "patches.xml";
  const auto elf = SyntheticElf(true), module = SyntheticElf(false);
  auto current = elf;
  constexpr char build[] = "PM.01.28.1.2";
  std::memcpy(current.data() + 0x2a00, build, sizeof(build));
  WriteFile(update / "eboot.bin", current);
  WriteFile(update / "sce_sys/param.sfo", Metadata("CUSA00093", "01.28"));
  WriteFile(base / "game000.dat", Bytes{'s', 'y', 'n', 't', 'h', 'e', 't', 'i', 'c'});
  for (const auto& src : kModules) if (!src.on_load) WriteFile(update / (std::string(src.folder) + src.name), module);
  const auto xml = SyntheticCatalogue(catalogue);
  WriteFile(patch, Bytes(xml.begin(), xml.end()));
  std::string reported_build;
  const auto progress = [&](int stage, const std::string& message) {
    if (stage == 8) reported_build = message;
  };
  const PreparePatchOptions original, tuned{3, 540, 720, true, 45, true, true};
  auto run = [&](const fs::path& work, const PreparePatchOptions& options) {
    return PrepareGame(update, base, work, patch, false, progress, &options);
  };
  assert(run(work_a, original).empty());
  const auto before = ReadFile(work_a / "prep/patches.bin");
  const auto marker = ReadFile(work_a / "prep/android-options.txt");
  assert(std::string(marker.begin(), marker.end()) == PreparePatchOptionsIdentity(original));
  assert(!run(work_a, tuned).empty()); // An active generation is immutable.
  assert(!PrepareGame(update, base, work_a, patch, true, progress, &tuned).empty());
  assert(ReadFile(work_a / "prep/patches.bin") == before);
  assert(ReadFile(work_a / "prep/android-options.txt") == marker);
  assert(run(work_b, tuned).empty());
  const auto changed = ReadFile(work_b / "prep/android-options.txt");
  assert(std::string(changed.begin(), changed.end()) == PreparePatchOptionsIdentity(tuned) && changed != marker);
  assert(ReadFile(work_b / "prep/patches.bin") != before);
  assert(ReadFile(update / "eboot.bin") == current);
  for (const auto& src : kModules) if (!src.on_load)
    assert(ReadFile(update / (std::string(src.folder) + src.name)) == module);

  assert(fs::remove(update / "logiWheel.prx"));
  assert(run(root / "android-without-wheel", original).empty());
  assert(PrepareGame(update, base, root / "desktop-without-wheel", patch, false, progress).find("logiWheel.prx") != std::string::npos);
  assert(fs::remove(update / "libtbb.prx"));
  assert(run(root / "android-without-tbb", original).find("libtbb.prx") != std::string::npos);
  WriteFile(update / "libtbb.prx", module);
  WriteFile(update / "logiWheel.prx", module);

  WriteFile(update / "sce_sys/param.sfo", Metadata("CUSA99999", "01.28"));
  assert(!run(root / "other-title", original).empty());
  WriteFile(update / "sce_sys/param.sfo", Metadata("CUSA00093", "01.27"));
  assert(run(root / "stale-sfo", original).empty());
  assert(reported_build == build);
  assert(DriveclubEbootBuild(update / "eboot.bin") == build);
  assert(FolderIsVersion128(update));
  WriteFile(update / "sce_sys/param.sfo", Metadata("CUSA00093", "01.28"));
  auto older = current;
  older[0x2a00 + 7] = '7';
  WriteFile(update / "eboot.bin", older);
  assert(!FolderIsVersion128(update));
  assert(run(root / "other-version", original).find("PM.01.27.1.2") != std::string::npos);
  assert(reported_build == "PM.01.27.1.2");
  WriteFile(update / "eboot.bin", elf);
  assert(!FolderIsVersion128(update));
  assert(!run(root / "no-build-marker", original).empty());
  assert(reported_build.empty());
  WriteFile(update / "eboot.bin", current);
  WriteFile(update / "sce_sys/param.sfo", Metadata("CUSA00003", "01.28"));
  assert(run(root / "supported-eu", original).empty());

  auto damaged = xml;
  const auto fixture = damaged.find("Name=\"Synthetic required fix\"");
  assert(fixture != damaged.npos);
  const auto at = damaged.find("OriginalHash=\"" + Fnv1a64(Bytes(4, 0)), fixture);
  assert(at != damaged.npos);
  damaged[at + std::strlen("OriginalHash=\"")] = '0';
  WriteFile(patch, Bytes(damaged.begin(), damaged.end()));
  const auto bad_work = root / "bad-signature";
  assert(run(bad_work, original).find("signature mismatch") != std::string::npos);
  assert(!fs::exists(bad_work / "prep/boot-linked.bin") && !fs::exists(bad_work / "prep/android-options.txt"));
  WriteFile(patch, Bytes(xml.begin(), xml.end()));

  // Simulate an I/O failure between publishing patches and the completion key.
  // The old generation survives; the new one has no valid completion marker.
  const auto failed = root / "failed-publication";
  const auto error = PrepareGame(update, base, failed, patch, false, [&](int step, const std::string&) {
    if (step == 5) fs::create_directories(failed / "prep/android-options.txt");
  }, &tuned);
  assert(!error.empty() && fs::is_regular_file(failed / "prep/patches.bin"));
  assert(!fs::is_regular_file(failed / "prep/android-options.txt"));
  for (const auto& entry : fs::directory_iterator(failed / "prep"))
    assert(entry.path().filename().string().find(".tmp-") == std::string::npos);
  assert(ReadFile(work_a / "prep/patches.bin") == before && ReadFile(work_a / "prep/android-options.txt") == marker);
  assert(ReadFile(update / "eboot.bin") == current);
  fs::remove_all(root);
  std::cout << "PASS: new-generation identity, title/version checks, atomic completion failure and unchanged source files\n";
}
} // namespace

int main() {
  const auto bytes = ReadFile("patches/DriveClub.xml");
  const auto catalogue = ParsePatches(std::string(bytes.begin(), bytes.end()));
  Selection(catalogue);
  Photomode(catalogue);
  GraphicsEffects(catalogue);
  Generations(catalogue);
}
