/*  YabaSanshiro -- libretro: generator for VkShaderBlobs.h.

    Compiles the GLSL corpus with the same shaderc options the renderer uses and
    writes the prebuilt SPIR-V table.  The libretro CMakeLists builds this tool
    with the host compiler and runs it on the corpus that
    collect_vk_shader_texts.cpp writes into the build tree:

      c++ -O2 -std=c++17 -o <build>/aot/gen_vk_shader_blobs \
          gen_vk_shader_blobs.cpp -lshaderc_shared
      <build>/aot/gen_vk_shader_blobs <corpus-dir> <build>/aot/VkShaderBlobs.h

    (It can also be run by hand on a YAB_VK_SHADERDUMP directory from a device
    or a desktop run.)  The file name is <stage>-<key>.glsl, and the key is
    recomputed here and compared, so a rename or an edit of the text cannot
    silently produce a table entry that the runtime will never ask for.

    Keep the compile options below in sync with ShaderManager::getOrCompileShader
    and FramebufferRenderer::compileShader: same optimization level, same target
    environment.  They are the only thing that makes build-time SPIR-V equal to
    what the runtime would have produced.
*/

#include "shaderc/shaderc.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using std::string;
using std::vector;

struct Entry {
  uint64_t key;
  int stage;
  vector<uint32_t> words;
};

static uint64_t fnv1a(const char * p, size_t n) {
  uint64_t h = 1469598103934665603ULL;
  for (size_t i = 0; i < n; i++) {
    h ^= (uint64_t)(unsigned char)p[i];
    h *= 1099511628211ULL;
  }
  return h;
}

static bool readFile(const string & path, vector<char> & out) {
  std::ifstream f(path, std::ios::ate | std::ios::binary);
  if (!f.is_open()) return false;
  size_t size = (size_t)f.tellg();
  out.resize(size);
  f.seekg(0);
  f.read(out.data(), size);
  f.close();
  return true;
}

int main(int argc, char ** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <dump-dir> [VkShaderBlobs.h]\n", argv[0]);
    return 2;
  }
  bool strict = false;
  int argi = 1;
  for (; argi < argc && strncmp(argv[argi], "--", 2) == 0; argi++) {
    if (strcmp(argv[argi], "--strict") == 0) strict = true;
  }
  if (argi >= argc) {
    fprintf(stderr, "usage: %s [--strict] <dump-dir> [VkShaderBlobs.h]\n", argv[0]);
    return 2;
  }
  const string dir = argv[argi];
  const string out_path = (argi + 1 < argc) ? argv[argi + 1] : "VkShaderBlobs.h";

  vector<string> files;
  {
    std::error_code ec;
    for (const auto & de : std::filesystem::directory_iterator(dir, ec)) {
      const string name = de.path().filename().string();
      if (name.size() > 5 && name.compare(name.size() - 5, 5, ".glsl") == 0)
        files.push_back(de.path().string());
    }
    if (ec) {
      fprintf(stderr, "cannot list %s: %s\n", dir.c_str(), ec.message().c_str());
      return 1;
    }
  }
  if (files.empty()) {
    fprintf(stderr, "no .glsl files in %s\n", dir.c_str());
    return 1;
  }
  std::sort(files.begin(), files.end());

  shaderc::Compiler compiler;
  vector<Entry> entries;
  size_t total_words = 0;
  int failed = 0;
  int failed_non_compute = 0;

  for (const string & path : files) {
    vector<char> text;
    if (!readFile(path, text)) {
      fprintf(stderr, "%s: cannot read\n", path.c_str());
      failed++;
      continue;
    }
    /* <stage>-<key>.glsl */
    const string base = path.substr(path.find_last_of('/') + 1);
    int stage = -1;
    unsigned long long claimed = 0;
    if (sscanf(base.c_str(), "%d-%16llx.glsl", &stage, &claimed) != 2 ||
        stage < 0) {
      fprintf(stderr, "%s: name is not <stage>-<key>.glsl\n", base.c_str());
      failed++;
      continue;
    }
    uint64_t key = fnv1a(text.data(), text.size());
    if (key != (uint64_t)claimed) {
      fprintf(stderr, "%s: key mismatch (file %016llx, text %016llx)\n",
              base.c_str(), claimed, (unsigned long long)key);
      failed++;
      continue;
    }

    shaderc::CompileOptions options;
    options.SetOptimizationLevel(shaderc_optimization_level_performance);
    options.SetTargetEnvironment(shaderc_target_env_vulkan,
                                 shaderc_env_version_vulkan_1_1);
    options.SetTargetSpirv(shaderc_spirv_version_1_3);

    shaderc::SpvCompilationResult result = compiler.CompileGlslToSpv(
        text.data(), text.size(), (shaderc_shader_kind)stage, path.c_str(),
        options);
    if (result.GetNumErrors() != 0) {
      if (stage == 2) {
        /* Expected for the RBG cross product; see below. */
        fprintf(stderr, "%s: dropped (RBG pairing does not type-check)\n",
                base.c_str());
      } else {
        fprintf(stderr, "%s: %s\n", base.c_str(),
                result.GetErrorMessage().c_str());
      }
      failed++;
      /* The RBG enumeration writes the whole base x colour x dot cross
         product, and some of those pairings are not valid GLSL; dropping them
         is what that enumeration is for.  Every other stage is a text the
         renderer really compiles, so a failure there must stop the build. */
      if (stage != 2) failed_non_compute++;
      continue;
    }

    Entry e;
    e.key = key;
    e.stage = stage;
    e.words.assign(result.cbegin(), result.cend());
    total_words += e.words.size();
    entries.push_back(std::move(e));
  }

  std::sort(entries.begin(), entries.end(), [](const Entry & a, const Entry & b) {
    if (a.key != b.key) return a.key < b.key;
    return a.stage < b.stage;
  });

  std::ofstream out(out_path);
  if (!out.is_open()) {
    fprintf(stderr, "cannot write %s\n", out_path.c_str());
    return 1;
  }
  out << "/*  YabaSanshiro -- libretro: prebuilt SPIR-V table.\n"
         "\n"
         "    GENERATED FILE, do not edit by hand: the generator compiles every\n"
         "    text that YAB_VK_SHADERDUMP collected and rewrites this header.\n"
         "    See VkShaderAot.h.\n"
         "\n"
         "    Layout: kVkShaderBlobData holds the SPIR-V words of every entry,\n"
         "    back to back, and kVkShaderBlobIndex points into it.  The index is\n"
         "    sorted by key, then by stage, so the lookup can binary search it.\n"
         "*/\n"
         "\n"
         "#ifndef YAB_VK_SHADER_BLOBS_H\n"
         "#define YAB_VK_SHADER_BLOBS_H\n"
         "\n"
         "#include <stdint.h>\n"
         "\n"
         "typedef struct VkShaderBlobEntry {\n"
         "  uint64_t key;\n"
         "  uint32_t stage;\n"
         "  uint32_t offset;   /* first word in kVkShaderBlobData */\n"
         "  uint32_t words;\n"
         "} VkShaderBlobEntry;\n"
         "\n";

  out << "#define VK_SHADER_BLOB_COUNT " << entries.size() << "\n\n";
  out << "static const uint32_t kVkShaderBlobData["
      << (total_words == 0 ? 1 : total_words) << "] = {\n";
  for (const Entry & e : entries) {
    for (size_t i = 0; i < e.words.size(); i++) {
      if (i % 8 == 0) out << "  ";
      out << "0x" << std::hex << e.words[i] << std::dec << "u,";
      if (i % 8 == 7 || i + 1 == e.words.size()) out << "\n";
    }
  }
  if (entries.empty()) out << "  0u,\n";
  out << "};\n\n";

  out << "static const VkShaderBlobEntry kVkShaderBlobIndex["
      << (entries.empty() ? 1 : entries.size()) << "] = {\n";
  uint32_t offset = 0;
  for (const Entry & e : entries) {
    out << "  { 0x" << std::hex << e.key << std::dec << "u, " << e.stage
        << ", " << offset << ", " << e.words.size() << " },\n";
    offset += (uint32_t)e.words.size();
  }
  if (entries.empty()) out << "  { 0, 0, 0, 0 },\n";
  out << "};\n"
         "\n"
         "#endif /* YAB_VK_SHADER_BLOBS_H */\n";
  out.close();

  printf("%u shader(s), %u word(s) of SPIR-V (%.1f KiB), %d discarded -> %s\n",
         (unsigned)entries.size(), (unsigned)total_words,
         total_words * 4.0 / 1024.0, failed, out_path.c_str());
  /* A dump may contain combinations that were never valid GLSL: the RBG
     enumeration writes the whole cross product, and some pairings of a base
     program with a colour snippet do not type-check.  They are dropped, which
     is what the list above is for.  --strict turns a single drop into a
     failure, for a dump that is supposed to be all real shaders. */
  if (strict && failed != 0) return 1;
  if (failed_non_compute != 0) {
    fprintf(stderr, "%d non-compute shader(s) failed to compile\n",
            failed_non_compute);
    return 1;
  }
  return 0;
}
