// The pipeline store on disk: round trip in first-sight order, duplicates, a torn tail, a bad
// record, a key file of another version, and a second process getting it read-only. The shipped key
// list: its header, read beside a store holding the file, missing or of another stamp,
// duplicates and a bad record.
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "exec/pipeline_store.h"

using renderer::exec::PipelineKey;
using renderer::exec::PipelineKeyHash;
using renderer::exec::PipelineStore;
namespace fs = std::filesystem;

namespace {

constexpr PipelineStore::KeyStamp kStamp = {0x20260226, 1};

// A fresh folder, removed afterwards.
struct TempDir {
  fs::path path;
  TempDir() {
    std::random_device random;
    path = fs::temp_directory_path() /
           ("fm4-pipeline-store-test-" + std::to_string(random()) + std::to_string(random()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code error;
    fs::remove_all(path, error);
  }
};

PipelineKey Key(uint64_t n) {
  PipelineKey key;
  key.vertex_shader_hash = 0x1000 + n;
  key.pixel_shader_hash = 0x2000 + n;
  key.raster = PipelineKey::kRasterPixelShader | 3;
  key.targets[0].format = 28;
  key.targets[0].write_mask = 0xF;
  return key;
}

std::vector<uint32_t> Ucode(uint32_t seed, uint32_t dwords) {
  std::vector<uint32_t> ucode(dwords);
  for (uint32_t i = 0; i < dwords; ++i) ucode[i] = seed * 2654435761u + i;
  return ucode;
}

void Append(const fs::path& file, const std::vector<uint8_t>& bytes) {
  std::ofstream(file, std::ios::binary | std::ios::app)
      .write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
}

// Two shaders (a vertex and a pixel one with the same hash) and three keys.
void Fill(PipelineStore& store) {
  const auto vs = Ucode(1, 24), ps = Ucode(2, 12);
  REQUIRE(store.AddShader(0xABCD, 0, vs.data(), uint32_t(vs.size())));
  REQUIRE(store.AddShader(0xABCD, 1, ps.data(), uint32_t(ps.size())));
  REQUIRE_FALSE(store.AddShader(0xABCD, 1, ps.data(), uint32_t(ps.size())));  // duplicate
  for (uint64_t n = 0; n < 3; ++n) REQUIRE(store.AddKey(Key(n)));
  REQUIRE_FALSE(store.AddKey(Key(1)));  // duplicate
  store.Flush();
}

}  // namespace

TEST_CASE("pipeline keys compare and hash by their bytes") {
  const PipelineKey a = Key(1);
  PipelineKey b = a;
  CHECK(a == b);
  CHECK(PipelineKeyHash{}(a) == PipelineKeyHash{}(b));
  b.targets[3].op_alpha = 1;
  CHECK_FALSE(a == b);
  CHECK(PipelineKeyHash{}(a) != PipelineKeyHash{}(b));
}

TEST_CASE("the store keeps shaders and keys in first-sight order across a restart") {
  TempDir dir;
  {
    PipelineStore store;
    REQUIRE(store.Open(dir.path, kStamp));
    CHECK(store.keys().empty());
    CHECK_FALSE(store.read_only());
    Fill(store);
    CHECK(store.added_keys() == 3);
    CHECK(store.added_shaders() == 2);
  }
  PipelineStore store;
  REQUIRE(store.Open(dir.path, kStamp));
  REQUIRE(store.shaders().size() == 2);
  CHECK(store.shaders()[0].hash == 0xABCD);
  CHECK(store.shaders()[0].stage == 0);
  CHECK(store.shaders()[0].ucode == Ucode(1, 24));
  CHECK(store.shaders()[1].stage == 1);
  CHECK(store.shaders()[1].ucode == Ucode(2, 12));
  CHECK(store.HasShader(0xABCD, 1));
  CHECK_FALSE(store.HasShader(0xABCE, 0));
  REQUIRE(store.keys().size() == 3);
  for (uint64_t n = 0; n < 3; ++n) CHECK(store.keys()[n] == Key(n));
  CHECK(store.added_keys() == 0);
  CHECK(fs::file_size(dir.path / PipelineStore::kKeyFile) == 32 + 3 * 96);
}

TEST_CASE("a torn tail is cut at load and later records follow the good ones") {
  TempDir dir;
  {
    PipelineStore store;
    REQUIRE(store.Open(dir.path, kStamp));
    Fill(store);
  }
  const uint64_t shader_size = fs::file_size(dir.path / PipelineStore::kShaderFile);
  Append(dir.path / PipelineStore::kKeyFile, std::vector<uint8_t>(50, 0x5A));
  Append(dir.path / PipelineStore::kShaderFile, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25});
  {
    PipelineStore store;
    REQUIRE(store.Open(dir.path, kStamp));
    CHECK(store.keys().size() == 3);
    CHECK(store.shaders().size() == 2);
    CHECK(store.open_report().find("cut") != std::string::npos);
    CHECK(fs::file_size(dir.path / PipelineStore::kKeyFile) == 32 + 3 * 96);
    CHECK(fs::file_size(dir.path / PipelineStore::kShaderFile) == shader_size);
    REQUIRE(store.AddKey(Key(7)));
    store.Flush();
  }
  PipelineStore store;
  REQUIRE(store.Open(dir.path, kStamp));
  REQUIRE(store.keys().size() == 4);
  CHECK(store.keys()[3] == Key(7));
}

TEST_CASE("a record failing its check ends the file there") {
  TempDir dir;
  {
    PipelineStore store;
    REQUIRE(store.Open(dir.path, kStamp));
    Fill(store);
  }
  {
    // One byte of the second key.
    std::fstream file(dir.path / PipelineStore::kKeyFile, std::ios::binary | std::ios::in | std::ios::out);
    file.seekp(32 + 96 + 5);
    file.put(char(0x77));
  }
  PipelineStore store;
  REQUIRE(store.Open(dir.path, kStamp));
  REQUIRE(store.keys().size() == 1);
  CHECK(store.keys()[0] == Key(0));
  CHECK(fs::file_size(dir.path / PipelineStore::kKeyFile) == 32 + 96);
}

TEST_CASE("a key file of another version is set aside and the shaders are kept") {
  TempDir dir;
  {
    PipelineStore store;
    REQUIRE(store.Open(dir.path, kStamp));
    Fill(store);
  }
  PipelineStore store;
  REQUIRE(store.Open(dir.path, PipelineStore::KeyStamp{kStamp.modification_version, 2}));
  CHECK(store.keys().empty());
  CHECK(store.shaders().size() == 2);
  CHECK(fs::exists(dir.path / (std::string(PipelineStore::kKeyFile) + ".stale")));
  CHECK(store.open_report().find("aside") != std::string::npos);
  CHECK(fs::file_size(dir.path / PipelineStore::kKeyFile) == 32);
}

std::vector<uint8_t> ReadBytes(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

TEST_CASE("the key file header is the documented 32 bytes") {
  const std::vector<uint8_t> header = PipelineStore::KeyFileHeader({0x20260226, 7});
  const std::vector<uint8_t> expected = {'F', 'M', '4', 'P', 'K', 'E', 'Y', 0,    1, 0, 0, 0,
                                         88,  0,   0,   0,   0x26, 0x02, 0x26, 0x20, 7, 0, 0, 0,
                                         0,   0,   0,   0,   0,    0,    0,    0};
  CHECK(header == expected);
}

TEST_CASE("a key list reads like a store's key file, while the store holds it") {
  TempDir dir;
  PipelineStore store;
  REQUIRE(store.Open(dir.path, kStamp));
  Fill(store);
  std::vector<PipelineKey> keys;
  std::string report;
  REQUIRE(PipelineStore::ReadKeyFile(dir.path / PipelineStore::kKeyFile, kStamp, keys, report));
  REQUIRE(keys.size() == 3);
  for (uint64_t n = 0; n < 3; ++n) CHECK(keys[n] == Key(n));
  CHECK(report == "3 pipeline keys");
}

TEST_CASE("a key list that is missing or of another stamp gives no keys") {
  TempDir dir;
  std::vector<PipelineKey> keys = {Key(5)};
  std::string report;
  CHECK_FALSE(PipelineStore::ReadKeyFile(dir.path / "none.fm4pkey", kStamp, keys, report));
  CHECK(keys.empty());
  {
    PipelineStore store;
    REQUIRE(store.Open(dir.path, kStamp));
    Fill(store);
  }
  const fs::path file = dir.path / PipelineStore::kKeyFile;
  CHECK_FALSE(PipelineStore::ReadKeyFile(file, {kStamp.modification_version + 1, 1}, keys, report));
  CHECK(keys.empty());
  CHECK_FALSE(PipelineStore::ReadKeyFile(file, {kStamp.modification_version, 2}, keys, report));
  CHECK(report.find("another") != std::string::npos);
  // Not a key file at all.
  const fs::path other = dir.path / "other.fm4pkey";
  Append(other, {'F', 'M', '4', 'P', 'U', 'C', 'D', 0});
  CHECK_FALSE(PipelineStore::ReadKeyFile(other, kStamp, keys, report));
}

TEST_CASE("a key list keeps its keys up to a torn or bad record, each once") {
  TempDir dir;
  {
    PipelineStore store;
    REQUIRE(store.Open(dir.path, kStamp));
    Fill(store);
  }
  const std::vector<uint8_t> bytes = ReadBytes(dir.path / PipelineStore::kKeyFile);
  REQUIRE(bytes.size() == 32 + 3 * 96);
  // header, keys 0 1 2, key 1 again, key 0 with a bad check, key 2 (after the bad record), a torn
  // record.
  std::vector<uint8_t> list(bytes.begin(), bytes.end());
  list.insert(list.end(), bytes.begin() + 32 + 96, bytes.begin() + 32 + 2 * 96);
  std::vector<uint8_t> bad(bytes.begin() + 32, bytes.begin() + 32 + 96);
  bad[95] ^= 1;
  list.insert(list.end(), bad.begin(), bad.end());
  list.insert(list.end(), bytes.begin() + 32 + 2 * 96, bytes.end());
  list.insert(list.end(), bytes.begin() + 32, bytes.begin() + 32 + 40);
  const fs::path file = dir.path / "list.fm4pkey";
  Append(file, list);
  std::vector<PipelineKey> keys;
  std::string report;
  REQUIRE(PipelineStore::ReadKeyFile(file, kStamp, keys, report));
  REQUIRE(keys.size() == 3);
  for (uint64_t n = 0; n < 3; ++n) CHECK(keys[n] == Key(n));
  CHECK(report.find("bad record at byte " + std::to_string(32 + 4 * 96)) != std::string::npos);
}

TEST_CASE("a second holder of the store gets it read-only") {
  TempDir dir;
  PipelineStore first;
  REQUIRE(first.Open(dir.path, kStamp));
  Fill(first);
  {
    PipelineStore second;
    REQUIRE(second.Open(dir.path, kStamp));
    CHECK(second.read_only());
    CHECK(second.keys().size() == 3);
    CHECK(second.AddKey(Key(9)));  // kept in memory only
    second.Flush();
  }
  REQUIRE(first.AddKey(Key(8)));
  first.Flush();
  CHECK(fs::file_size(dir.path / PipelineStore::kKeyFile) == 32 + 4 * 96);
}
