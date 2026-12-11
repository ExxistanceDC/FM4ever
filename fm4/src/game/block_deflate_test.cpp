// Unit test of the race-time database blocks' native deflate (block_deflate_core.h): round trips of
// database-like, text, zero, random (incompressible) and mixed inputs at every size up to a block and over, in the
// room the game gives (its CCompressionStream: length * 1.001 + 12), the worst case, too little room, the fallback
// (a stream that fails its check) and many blocks on several threads at once. Each stream is also inflated with a
// second, independent decoder here (a plain RFC 1951 reader), not only miniz's own.
//   cmake --build out\fm4 --target fm4_block_deflate_test, then out\fm4\fm4_block_deflate_test.exe [dump folder]
// With a folder, some streams and their inputs are written there (stream-<n>.bin, input-<n>.bin) for a check with
// another inflater (Python's zlib, wbits -15).
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "game/block_deflate_core.h"

using fm4::block_deflate::Compress;
using fm4::block_deflate::Result;

namespace {

int g_failures = 0;
#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
      ++g_failures;                                                     \
    }                                                                   \
  } while (0)

// A small independent inflater (RFC 1951), for the round trips: no window limit beyond the output itself.
class Inflater {
 public:
  Inflater(const uint8_t* in, size_t n) : in_(in), n_(n) {}
  bool Run(std::vector<uint8_t>* out) {
    for (;;) {
      int final = Bits(1);
      int type = Bits(2);
      if (bad_) return false;
      if (type == 0) {
        pos_bits_ = (pos_bits_ + 7) & ~size_t(7);
        int len = Bits(16), nlen = Bits(16);
        if (bad_ || (len ^ 0xFFFF) != nlen) return false;
        for (int i = 0; i < len; ++i) out->push_back(uint8_t(Bits(8)));
      } else if (type == 1 || type == 2) {
        std::vector<int> lit(288), dist(32);
        if (type == 1) {
          for (int i = 0; i < 288; ++i) lit[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
          for (int i = 0; i < 30; ++i) dist[i] = 5;
        } else if (!Dynamic(&lit, &dist)) {
          return false;
        }
        Huff hl(lit), hd(dist);
        for (;;) {
          int sym = Decode(hl);
          if (bad_ || sym < 0) return false;
          if (sym < 256) {
            out->push_back(uint8_t(sym));
          } else if (sym == 256) {
            break;
          } else {
            static const int lbase[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
                                        67, 83, 99, 115, 131, 163, 195, 227, 258};
            static const int lext[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
            static const int dbase[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                                        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
            static const int dext[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11,
                                       12, 12, 13, 13};
            sym -= 257;
            if (sym >= 29) return false;
            int len = lbase[sym] + Bits(lext[sym]);
            int ds = Decode(hd);
            if (bad_ || ds < 0 || ds >= 30) return false;
            size_t d = size_t(dbase[ds] + Bits(dext[ds]));
            if (bad_ || d > out->size() || d > 32768) return false;
            max_distance = std::max(max_distance, d);
            for (int i = 0; i < len; ++i) out->push_back((*out)[out->size() - d]);
          }
        }
      } else {
        return false;
      }
      if (final) return !bad_;
    }
  }
  size_t max_distance = 0;

 private:
  struct Huff {
    std::vector<int> count = std::vector<int>(16), symbol;
    explicit Huff(const std::vector<int>& lengths) {
      for (int l : lengths) ++count[l];
      count[0] = 0;
      std::vector<int> offs(16);
      for (int i = 1; i < 16; ++i) offs[i] = offs[i - 1] + count[i - 1];
      symbol.resize(lengths.size());
      for (size_t s = 0; s < lengths.size(); ++s) {
        if (lengths[s]) symbol[offs[lengths[s]]++] = int(s);
      }
    }
  };
  int Bits(int n) {
    int v = 0;
    for (int i = 0; i < n; ++i) {
      if (pos_bits_ / 8 >= n_) {
        bad_ = true;
        return 0;
      }
      v |= ((in_[pos_bits_ / 8] >> (pos_bits_ % 8)) & 1) << i;
      ++pos_bits_;
    }
    return v;
  }
  int Decode(const Huff& h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; ++len) {
      code |= Bits(1);
      int c = h.count[len];
      if (code - c < first) return h.symbol[index + (code - first)];
      index += c;
      first += c;
      first <<= 1;
      code <<= 1;
    }
    return -1;
  }
  bool Dynamic(std::vector<int>* lit, std::vector<int>* dist) {
    int hlit = Bits(5) + 257, hdist = Bits(5) + 1, hclen = Bits(4) + 4;
    static const int order[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    std::vector<int> cl(19);
    for (int i = 0; i < hclen; ++i) cl[order[i]] = Bits(3);
    Huff hc(cl);
    std::vector<int> lengths;
    while (int(lengths.size()) < hlit + hdist) {
      int sym = Decode(hc);
      if (bad_ || sym < 0) return false;
      if (sym < 16) {
        lengths.push_back(sym);
      } else {
        int rep = 0, val = 0;
        if (sym == 16) {
          if (lengths.empty()) return false;
          val = lengths.back();
          rep = 3 + Bits(2);
        } else if (sym == 17) {
          rep = 3 + Bits(3);
        } else {
          rep = 11 + Bits(7);
        }
        for (int i = 0; i < rep; ++i) lengths.push_back(val);
      }
    }
    if (int(lengths.size()) != hlit + hdist) return false;
    lit->assign(lengths.begin(), lengths.begin() + hlit);
    lit->resize(288);
    dist->assign(lengths.begin() + hlit, lengths.end());
    dist->resize(32);
    return true;
  }
  const uint8_t* in_;
  size_t n_;
  size_t pos_bits_ = 0;
  bool bad_ = false;
};

size_t GameRoom(size_t n) { return size_t(double(n) * 1.001) + 12; }

std::vector<uint8_t> Make(int kind, size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::vector<uint8_t> v(n);
  switch (kind) {
    case 0:  // zeros
      break;
    case 1:  // random: incompressible
      for (auto& b : v) b = uint8_t(rng());
      break;
    case 2: {  // text
      const char* words[] = {"Career_Garage ", "PurchasedParts ", "INSERT ", "Ferrari ", "Nordschleife ", "0.115087 "};
      size_t i = 0;
      while (i < n) {
        const char* w = words[rng() % 6];
        for (size_t k = 0; w[k] && i < n; ++k) v[i++] = uint8_t(w[k]);
      }
      break;
    }
    case 3: {  // SQLite-page-like: 1 KB pages with headers, cell pointers, small records and free space
      for (size_t p = 0; p < n; p += 1024) {
        for (size_t i = p; i < std::min(n, p + 1024); ++i) {
          const size_t o = i - p;
          v[i] = o < 8 ? uint8_t(0x0D + o) : o < 200 ? uint8_t(rng() % 4 ? 0 : rng()) : uint8_t(o % 7 ? (rng() & 0x0F) : 0x2B);
        }
      }
      break;
    }
    default:  // mixed: random stretches inside text-like data
      for (size_t i = 0; i < n; ++i) v[i] = (i / 4096) % 3 == 1 ? uint8_t(rng()) : uint8_t('A' + (i * 7 + i / 64) % 26);
      break;
  }
  return v;
}

bool RoundTrip(const std::vector<uint8_t>& in, size_t room, std::vector<uint8_t>* stream = nullptr) {
  std::vector<uint8_t> dst(room + 64, 0xCC);
  size_t out = 0;
  const Result r = Compress(in.data(), in.size(), dst.data(), room, &out);
  if (r != Result::kOk) {
    std::printf("  size %zu room %zu: %s\n", in.size(), room, fm4::block_deflate::ResultName(r));
    return false;
  }
  if (out > room) return false;
  for (size_t i = room; i < dst.size(); ++i) {
    if (dst[i] != 0xCC) return false;  // nothing written past the room
  }
  std::vector<uint8_t> back;
  Inflater inf(dst.data(), out);
  if (!inf.Run(&back) || back != in) return false;
  if (stream) stream->assign(dst.begin(), dst.begin() + out);
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string dump = argc > 1 ? argv[1] : "";
  // Round trips at sizes up to a block (0x20000) and over, in the game's room.
  const size_t sizes[] = {1, 2, 3, 7, 100, 1000, 4095, 4096, 4097, 32767, 32768, 32769, 65536, 100000, 131071, 131072,
                          131073, 262144, 1048576};
  int dumped = 0;
  for (int kind = 0; kind < 5; ++kind) {
    for (size_t n : sizes) {
      const auto in = Make(kind, n, uint32_t(kind * 1000 + n));
      std::vector<uint8_t> stream;
      const bool ok = RoundTrip(in, GameRoom(n), &stream);
      if (!ok) std::printf("FAIL round trip kind %d size %zu\n", kind, n);
      CHECK(ok);
      if (ok && !dump.empty() && n >= 1000 && dumped < 40) {
        std::ofstream(dump + "/stream-" + std::to_string(dumped) + ".bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(stream.data()), std::streamsize(stream.size()));
        std::ofstream(dump + "/input-" + std::to_string(dumped) + ".bin", std::ios::binary)
            .write(reinterpret_cast<const char*>(in.data()), std::streamsize(in.size()));
        ++dumped;
      }
    }
  }
  // The worst case: incompressible blocks of the game's size, many seeds, in exactly the game's room.
  size_t worst = 0;
  for (uint32_t seed = 0; seed < 200; ++seed) {
    const auto in = Make(1, 131072, seed + 77);
    std::vector<uint8_t> stream;
    CHECK(RoundTrip(in, GameRoom(in.size()), &stream));
    worst = std::max(worst, stream.size());
  }
  std::printf("worst case: 131072 random bytes -> %zu (the game's room %zu)\n", worst, GameRoom(131072));
  CHECK(worst <= GameRoom(131072));
  // Too little room: kTooBig, and nothing written past it.
  {
    const auto in = Make(1, 131072, 5);
    std::vector<uint8_t> dst(1000 + 64, 0xCC);
    size_t out = 123;
    CHECK(Compress(in.data(), in.size(), dst.data(), 1000, &out) == Result::kTooBig);
    CHECK(out == 0);
    bool clean = true;
    for (size_t i = 1000; i < dst.size(); ++i) clean = clean && dst[i] == 0xCC;
    CHECK(clean);
  }
  // The fallback: a stream that does not come back is refused.
  {
    const auto in = Make(3, 131072, 9);
    std::vector<uint8_t> dst(GameRoom(in.size()));
    size_t out = 1;
    CHECK(Compress(in.data(), in.size(), dst.data(), dst.size(), &out, true) == Result::kMismatch);
    CHECK(out == 0);
  }
  // The window: no distance over 32 KB (the game's inflater keeps 0x8000 bytes).
  {
    const auto in = Make(4, 131072, 3);
    std::vector<uint8_t> dst(GameRoom(in.size()));
    size_t out = 0;
    CHECK(Compress(in.data(), in.size(), dst.data(), dst.size(), &out) == Result::kOk);
    std::vector<uint8_t> back;
    Inflater inf(dst.data(), out);
    CHECK(inf.Run(&back) && back == in);
    std::printf("longest distance used: %zu\n", inf.max_distance);
    CHECK(inf.max_distance <= 32768);
  }
  // Many blocks on several threads at once (the race load packs on four job threads).
  {
    std::atomic<int> bad{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 6; ++t) {
      threads.emplace_back([t, &bad] {
        for (int i = 0; i < 300; ++i) {
          const auto in = Make((t + i) % 5, 131072 - size_t(i % 3) * 1000, uint32_t(t * 100000 + i));
          if (!RoundTrip(in, GameRoom(in.size()))) bad.fetch_add(1);
        }
      });
    }
    for (auto& th : threads) th.join();
    CHECK(bad.load() == 0);
  }
  std::printf(g_failures ? "%d FAILURES\n" : "all passed\n", g_failures);
  return g_failures ? 1 : 0;
}
