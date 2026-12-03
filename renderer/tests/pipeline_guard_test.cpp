// The pipeline store's crash guard: a build left in flight is on the crash list at the
// next open, a finished one is not; the list survives restarts, a cleared key leaves it; a key
// stamped otherwise is forgotten; the slots are shared between threads and run out safely.
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "exec/pipeline_guard.h"

using renderer::exec::PipelineGuard;
using renderer::exec::PipelineKey;
using renderer::exec::PipelineStore;
namespace fs = std::filesystem;

namespace {

constexpr PipelineStore::KeyStamp kStamp = {0x20260226, 1};

struct TempDir {
  fs::path path;
  TempDir() {
    std::random_device random;
    path = fs::temp_directory_path() /
           ("fm4-pipeline-guard-test-" + std::to_string(random()) + std::to_string(random()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code error;
    fs::remove_all(path, error);
  }
};

PipelineKey Key(uint64_t n) {
  PipelineKey key;
  key.vertex_shader_hash = 0x3000 + n;
  key.pixel_shader_hash = 0x4000 + n;
  key.raster = PipelineKey::kRasterPixelShader | 3;
  key.targets[0].format = 10;
  key.targets[0].write_mask = 0xF;
  return key;
}

}  // namespace

TEST_CASE("a build left in flight is on the crash list at the next open, a finished one is not") {
  TempDir dir;
  {
    PipelineGuard guard;
    REQUIRE(guard.Open(dir.path, kStamp));
    CHECK(guard.crashed_count() == 0);
    CHECK(fs::file_size(dir.path / PipelineGuard::kInFlightFile) == PipelineGuard::kFileSize);
    const int done = guard.Begin(Key(1), true);
    REQUIRE(done >= 0);
    guard.End(done);
    REQUIRE(guard.Begin(Key(2), true) >= 0);  // never ended: the process "crashed"
    {
      const PipelineGuard::Scope scope(&guard, Key(3), false);
    }
  }
  CHECK_FALSE(fs::exists(dir.path / PipelineGuard::kCrashFile));  // written at the next open
  {
    PipelineGuard guard;
    REQUIRE(guard.Open(dir.path, kStamp));
    REQUIRE(guard.found_in_flight().size() == 1);
    CHECK(guard.found_in_flight()[0] == Key(2));
    CHECK(guard.Crashed(Key(2)));
    CHECK_FALSE(guard.Crashed(Key(1)));
    CHECK_FALSE(guard.Crashed(Key(3)));
    CHECK(fs::exists(dir.path / PipelineGuard::kCrashFile));
  }
  {
    // The slots were freed at that open; the list stays.
    PipelineGuard guard;
    REQUIRE(guard.Open(dir.path, kStamp));
    CHECK(guard.found_in_flight().empty());
    CHECK(guard.Crashed(Key(2)));
    CHECK(guard.crashed_count() == 1);
    // The list is a key file: the shipped list's reader takes it.
    std::vector<PipelineKey> keys;
    std::string report;
    REQUIRE(PipelineStore::ReadKeyFile(dir.path / PipelineGuard::kCrashFile, kStamp, keys, report));
    REQUIRE(keys.size() == 1);
    CHECK(keys[0] == Key(2));
  }
}

TEST_CASE("a key built again comes off the crash list") {
  TempDir dir;
  {
    PipelineGuard guard;
    REQUIRE(guard.Open(dir.path, kStamp));
    REQUIRE(guard.Begin(Key(5), true) >= 0);
    REQUIRE(guard.Begin(Key(6), false) >= 0);
  }
  {
    PipelineGuard guard;
    REQUIRE(guard.Open(dir.path, kStamp));
    CHECK(guard.crashed_count() == 2);
    CHECK(guard.Cleared(Key(5)));
    CHECK_FALSE(guard.Cleared(Key(5)));
    CHECK_FALSE(guard.Cleared(Key(7)));
    CHECK(guard.Crashed(Key(6)));
  }
  {
    PipelineGuard guard;
    REQUIRE(guard.Open(dir.path, kStamp));
    CHECK_FALSE(guard.Crashed(Key(5)));
    CHECK(guard.Crashed(Key(6)));
    CHECK(guard.Cleared(Key(6)));
  }
  CHECK_FALSE(fs::exists(dir.path / PipelineGuard::kCrashFile));  // an empty list is no file
}

TEST_CASE("keys of another translator or derivation version are forgotten") {
  TempDir dir;
  {
    PipelineGuard guard;
    REQUIRE(guard.Open(dir.path, kStamp));
    REQUIRE(guard.Begin(Key(8), true) >= 0);
  }
  {
    PipelineGuard guard;
    REQUIRE(guard.Open(dir.path, kStamp));
    CHECK(guard.Crashed(Key(8)));
    REQUIRE(guard.Begin(Key(9), true) >= 0);  // left in flight under the old stamp
  }
  PipelineGuard guard;
  REQUIRE(guard.Open(dir.path, {kStamp.modification_version + 1, kStamp.derivation_version}));
  CHECK(guard.crashed_count() == 0);
  CHECK(guard.found_in_flight().empty());
}

TEST_CASE("a damaged in-flight file or slot is ignored") {
  TempDir dir;
  {
    PipelineGuard guard;
    REQUIRE(guard.Open(dir.path, kStamp));
    REQUIRE(guard.Begin(Key(10), true) >= 0);
    REQUIRE(guard.Begin(Key(11), true) >= 0);
  }
  {
    // One byte of Key(10)'s slot (wherever the thread's claim put it): its check fails.
    std::fstream file(dir.path / PipelineGuard::kInFlightFile,
                      std::ios::binary | std::ios::in | std::ios::out);
    bool found = false;
    for (uint32_t i = 0; i < PipelineGuard::kSlots && !found; ++i) {
      const std::streamoff at = std::streamoff(PipelineGuard::kHeaderSize + i * sizeof(PipelineGuard::Slot));
      PipelineGuard::Slot slot;
      file.seekg(at);
      file.read(reinterpret_cast<char*>(&slot), sizeof(slot));
      if (slot.state != PipelineGuard::kInFlight || !(slot.key == Key(10))) continue;
      file.seekp(at + 16 + 3);
      file.put(char(0x5A));
      found = true;
    }
    REQUIRE(found);
  }
  {
    PipelineGuard guard;
    REQUIRE(guard.Open(dir.path, kStamp));
    REQUIRE(guard.found_in_flight().size() == 1);
    CHECK(guard.Crashed(Key(11)));
    REQUIRE(guard.Begin(Key(12), true) >= 0);
  }
  // A file of another size (another format): nothing taken from it, and it is made anew.
  fs::resize_file(dir.path / PipelineGuard::kInFlightFile, 100);
  PipelineGuard guard;
  REQUIRE(guard.Open(dir.path, kStamp));
  CHECK(guard.found_in_flight().empty());
  CHECK(guard.crashed_count() == 1);
  CHECK(fs::file_size(dir.path / PipelineGuard::kInFlightFile) == PipelineGuard::kFileSize);
}

TEST_CASE("builds on many threads take their own slots, and the slots run out safely") {
  TempDir dir;
  {
    PipelineGuard guard;
    REQUIRE(guard.Open(dir.path, kStamp));
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < 8; ++t) {
      threads.emplace_back([&guard, t] {
        for (uint64_t n = 0; n < 2000; ++n) {
          const PipelineGuard::Scope scope(&guard, Key(t * 10000 + n), true);
        }
      });
    }
    for (std::thread& thread : threads) thread.join();
    // Every slot taken: a build past them is unguarded, never wrong.
    std::vector<int> held;
    for (uint32_t i = 0; i < PipelineGuard::kSlots; ++i) {
      held.push_back(guard.Begin(Key(100000 + i), true));
      REQUIRE(held.back() >= 0);
    }
    CHECK(guard.Begin(Key(200000), true) == -1);
    guard.End(-1);
    for (int slot : held) guard.End(slot);
  }
  PipelineGuard guard;
  REQUIRE(guard.Open(dir.path, kStamp));
  CHECK(guard.found_in_flight().empty());
}

TEST_CASE("without a mapped file nothing is guarded") {
  PipelineGuard guard;
  CHECK(guard.Begin(Key(1), true) == -1);
  guard.End(-1);
  guard.End(3);
  CHECK_FALSE(guard.Crashed(Key(1)));
}
