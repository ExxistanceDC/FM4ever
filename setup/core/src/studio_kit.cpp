// FM4ever Setup: The Photo Studio from its kit (see studio_kit.h). The same steps as the reference assembler,
// a development tool, and the same bytes: Forza zips in fzip.write_zip's layout, an entry packed
// with FM4's LZX (native\fm4lzxenc.c, chain 32, nice 96) when over 256 bytes and smaller so, an entry copied from a
// source zip with that zip's own body and method.
#include "fm4setup/studio_kit.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

#include "fm4setup/install_layout.h"
#include "fm4setup/json.h"
#include "fm4setup/sha1.h"
#include "fm4setup/sha256.h"
#include "miniz.h"

extern "C" {
int fm4lzx_decompress(const uint8_t* src, size_t src_size, uint8_t* out, size_t out_size, int window_bits,
                      int32_t* stats, char* err, size_t err_size);
size_t fm4lzx_compress_bound(size_t n);
int fm4lzx_compress(const uint8_t* src, size_t n, uint8_t* out, size_t out_cap, size_t* out_size, int chain, int nice,
                    char* err, size_t err_size);
}

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

constexpr int kMethodLzx = 21;
constexpr int kWindowBits = 17;      // FM4's archives: a 128 KB window (fzip.WINDOW_BITS)
constexpr size_t kLzxMinSize = 256;  // fzip.LZX_MIN_SIZE: entries this small stay stored
constexpr int kLzxChain = 32, kLzxNice = 96;  // fzip.LZX_CHAIN / LZX_NICE
constexpr uint16_t kDosTime = 0x0000, kDosDate = 0x4D21;  // fzip.DOS_TIME / DOS_DATE: 2018-09-01 00:00

using Bytes = std::vector<uint8_t>;

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string Hex(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s(n * 2, '0');
  for (size_t i = 0; i < n; ++i) {
    s[2 * i] = d[p[i] >> 4];
    s[2 * i + 1] = d[p[i] & 15];
  }
  return s;
}

std::string Sha256Hex(const uint8_t* p, size_t n) {
  Sha256 h;
  h.Update(p, n);
  const Sha256Digest d = h.Final();
  return Hex(d.data(), d.size());
}

// a '/'-separated relative path of the kit's as a native path
fs::path RelPath(const std::string& s) { return PathFromUtf8(s).make_preferred(); }

uint32_t Crc32(const uint8_t* p, size_t n) { return uint32_t(mz_crc32(MZ_CRC32_INIT, p, n)); }

bool ReadFile(const fs::path& p, Bytes& out) {
  std::ifstream f(LongPath(p), std::ios::binary);
  if (!f) return false;
  f.seekg(0, std::ios::end);
  const std::streamoff n = f.tellg();
  if (n < 0) return false;
  f.seekg(0);
  out.resize(size_t(n));
  return n == 0 || bool(f.read(reinterpret_cast<char*>(out.data()), n));
}

bool WriteFile(const fs::path& p, const uint8_t* data, size_t n) {
  std::error_code ec;
  fs::create_directories(LongPath(p.parent_path()), ec);
  std::ofstream f(LongPath(p), std::ios::binary | std::ios::trunc);
  if (!f) return false;
  if (n) f.write(reinterpret_cast<const char*>(data), std::streamsize(n));
  f.close();
  return bool(f);
}

// root / rel, each part matched without regard to case when the exact one isn't there (a Linux file system).
fs::path FindNoCase(const fs::path& root, const std::string& rel) {
  fs::path p = root;
  std::error_code ec;
  std::stringstream parts(rel);
  std::string part;
  while (std::getline(parts, part, '/')) {
    if (part.empty()) continue;
    fs::path q = p / PathFromUtf8(part);
    if (!fs::exists(LongPath(q), ec)) {
      const std::string want = Lower(part);
      bool found = false;
      for (fs::directory_iterator it(LongPath(p), ec), end; !ec && it != end; it.increment(ec)) {
        if (Lower(PathToUtf8(it->path().filename())) == want) {
          q = p / it->path().filename();
          found = true;
          break;
        }
      }
      if (!found) return {};
    }
    p = q;
  }
  return p;
}

uint16_t U16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t U32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
void Put16(Bytes& b, uint16_t v) {
  b.push_back(uint8_t(v));
  b.push_back(uint8_t(v >> 8));
}
void Put32(Bytes& b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i)));
}

// A Forza zip read whole: its entries (stored or LZX) by name.
struct SourceZip {
  struct Entry {
    std::string name;
    uint16_t method = 0;
    uint32_t crc = 0;
    uint64_t csize = 0, usize = 0, data_off = 0;
  };
  Bytes data;
  std::vector<Entry> entries;

  bool Parse(std::string* error) {
    const size_t n = data.size();
    if (n < 22) return Fail(error, "too short for a zip");
    size_t eocd = std::string::npos;
    for (size_t i = n - 22 + 1; i-- > (n > 22 + 65535 ? n - 22 - 65535 : 0);) {
      if (U32(&data[i]) == 0x06054B50) {
        eocd = i;
        break;
      }
    }
    if (eocd == std::string::npos) return Fail(error, "no zip directory");
    const uint16_t count = U16(&data[eocd + 10]);
    size_t at = U32(&data[eocd + 16]);
    for (uint16_t k = 0; k < count; ++k) {
      if (at + 46 > n || U32(&data[at]) != 0x02014B50) return Fail(error, "a damaged zip directory");
      Entry e;
      e.method = U16(&data[at + 10]);
      e.crc = U32(&data[at + 16]);
      e.csize = U32(&data[at + 20]);
      e.usize = U32(&data[at + 24]);
      const uint16_t nlen = U16(&data[at + 28]), xlen = U16(&data[at + 30]), clen = U16(&data[at + 32]);
      const uint32_t lho = U32(&data[at + 42]);
      if (at + 46 + nlen > n) return Fail(error, "a damaged zip directory");
      e.name.assign(reinterpret_cast<const char*>(&data[at + 46]), nlen);
      if (size_t(lho) + 30 > n || U32(&data[lho]) != 0x04034B50) return Fail(error, "a damaged entry: " + e.name);
      e.data_off = uint64_t(lho) + 30 + U16(&data[lho + 26]) + U16(&data[lho + 28]);
      if (e.data_off + e.csize > n) return Fail(error, "a cut entry: " + e.name);
      entries.push_back(std::move(e));
      at += 46 + size_t(nlen) + xlen + clen;
    }
    return true;
  }

  const Entry* Find(const std::string& name) const {
    const std::string want = Lower(name);
    for (const Entry& e : entries) {
      if (Lower(e.name) == want) return &e;
    }
    return nullptr;
  }

  static bool Fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
  }
};

bool Unpack(int method, const uint8_t* body, size_t body_size, uint64_t size, Bytes& out, std::string* error) {
  out.assign(size_t(size), 0);
  if (method == 0) {
    if (body_size != size) {
      if (error) *error = "a stored body of the wrong size";
      return false;
    }
    if (size) std::memcpy(out.data(), body, size_t(size));
    return true;
  }
  if (method != kMethodLzx) {
    if (error) *error = "compression method " + std::to_string(method);
    return false;
  }
  char err[256] = {};
  if (fm4lzx_decompress(body, body_size, out.data(), out.size(), kWindowBits, nullptr, err, sizeof err) != 0) {
    if (error) *error = std::string("LZX: ") + err;
    return false;
  }
  return true;
}

// An entry as fzip.write_zip(method=21) packs it: (crc, method, body).
struct Packed {
  uint32_t crc = 0;
  int method = 0;
  Bytes body;
};

bool PackEntry(const Bytes& data, bool stored, Packed& out, std::string* error) {
  out.crc = Crc32(data.data(), data.size());
  out.method = 0;
  if (!stored && data.size() > kLzxMinSize) {
    Bytes buf(fm4lzx_compress_bound(data.size()));
    size_t size = 0;
    char err[256] = {};
    const int rc = fm4lzx_compress(data.data(), data.size(), buf.data(), buf.size(), &size, kLzxChain, kLzxNice, err, sizeof err);
    if (rc < 0) {
      if (error) *error = std::string("LZX: ") + err;
      return false;
    }
    if (rc == 0 && size < data.size()) {
      buf.resize(size);
      out.method = kMethodLzx;
      out.body = std::move(buf);
      return true;
    }
  }
  out.body = data;
  return true;
}

// Runs n jobs on `jobs` threads; false when one failed (its message in *error).
bool RunJobs(size_t n, int jobs, const std::function<bool(size_t, std::string*)>& job, std::string* error) {
  std::atomic<size_t> next{0};
  std::atomic<bool> failed{false};
  std::mutex mu;
  auto worker = [&] {
    for (size_t i; !failed && (i = next++) < n;) {
      std::string e;
      if (!job(i, &e)) {
        std::lock_guard<std::mutex> lock(mu);
        if (!failed.exchange(true) && error) *error = e;
      }
    }
  };
  const int t = std::max(1, std::min<int>(jobs, int(n)));
  std::vector<std::thread> threads;
  for (int k = 1; k < t; ++k) threads.emplace_back(worker);
  worker();
  for (std::thread& th : threads) th.join();
  return !failed;
}

bool ReadOp(const JsonValue& v, KitOp& op) {
  if (!v.IsArray() || v.array.size() < 4 || !v.array[0].IsString()) return false;
  if (v.array[0].string == "s" && v.array.size() == 5) {
    op.from_source = true;
    op.source = v.array[1].string;
    op.entry = v.array[2].string;
    op.offset = uint64_t(v.array[3].number);
    op.length = uint64_t(v.array[4].number);
    return true;
  }
  if (v.array[0].string == "k" && v.array.size() == 4) {
    op.piece = int(v.array[1].number);
    op.offset = uint64_t(v.array[2].number);
    op.length = uint64_t(v.array[3].number);
    return true;
  }
  return false;
}

bool ReadFileSpec(const JsonValue& v, KitFile& f, bool in_zip) {
  f.name = v.Str("name");
  f.size = uint64_t(v.Num("size"));
  f.crc32 = uint32_t(v.Num("crc32"));
  if (const JsonValue* parts = v.Find("parts"); parts && parts->IsArray()) {
    f.kind = KitFile::Kind::kParts;
    for (const JsonValue& o : parts->array) {
      KitOp op;
      if (!ReadOp(o, op)) return false;
      f.parts.push_back(std::move(op));
    }
  } else if (v.Find("same_as")) {
    f.kind = KitFile::Kind::kSameAs;
    f.same_as = int(v.Num("same_as", -1));
  } else if (v.Find("piece")) {
    f.kind = KitFile::Kind::kPiece;
    f.piece = int(v.Num("piece", -1));
  } else if (v.Find("source")) {
    f.source = v.Str("source");
    f.entry = v.Str("entry");
    f.kind = in_zip ? KitFile::Kind::kZipEntry : KitFile::Kind::kSource;
  } else {
    return false;
  }
  return true;
}

// The kit's pieces and the player's files, read once.
class Assembler {
 public:
  Assembler(const StudioKit& kit, const fs::path& game) : kit_(kit), game_(game) {}

  bool LoadSources(bool check, std::string* error) {
    for (const KitSource& s : kit_.sources) {
      const fs::path p = FindNoCase(game_, s.path);
      Bytes& b = files_[s.id];
      if (p.empty() || !ReadFile(p, b)) {
        *error = "Disc 1's file " + s.path + " isn't in the installed game";
        return false;
      }
      if (check && (b.size() != s.size || ToHex(Sha1::Of(b.data(), b.size())) != s.sha1)) {
        *error = "Disc 1's file " + s.path + " differs from the expected one";
        return false;
      }
      if (Lower(s.path).size() > 4 && Lower(s.path).compare(Lower(s.path).size() - 4, 4, ".zip") == 0) {
        SourceZip& z = zips_[s.id];
        z.data = b;
        std::string why;
        if (!z.Parse(&why)) {
          *error = s.path + ": " + why;
          return false;
        }
      }
    }
    return true;
  }

  bool LoadPieces(std::string* error) {
    pieces_.resize(kit_.pieces.size());
    raw_.resize(kit_.pieces.size());
    for (size_t i = 0; i < kit_.pieces.size(); ++i) {
      const KitPiece& pc = kit_.pieces[i];
      if (!ReadFile(kit_.dir / PathFromUtf8(pc.file), raw_[i]) || raw_[i].size() != pc.packed) {
        *error = "setup's file " + pc.file + " is missing or damaged";
        return false;
      }
    }
    return true;
  }

  // Unpacks the pieces and the source zip entries the outputs read (on `jobs` threads).
  bool Prepare(bool stored, int jobs, std::string* error) {
    std::vector<std::function<bool(std::string*)>> work;
    for (size_t i = 0; i < kit_.pieces.size(); ++i) {
      work.push_back([this, i](std::string* e) {
        const KitPiece& pc = kit_.pieces[i];
        if (!Unpack(pc.method, raw_[i].data(), raw_[i].size(), pc.size, pieces_[i], e)) {
          *e = pc.file + ": " + *e;
          return false;
        }
        if (Sha256Hex(pieces_[i].data(), pieces_[i].size()) != pc.sha256) {
          *e = "setup's file " + pc.file + " is damaged";
          return false;
        }
        return true;
      });
    }
    std::map<std::pair<std::string, std::string>, bool> want;
    auto need = [&](const std::string& src, const std::string& entry) {
      if (!entry.empty()) want[{src, Lower(entry)}] = true;
    };
    for (const KitOutput& o : kit_.outputs) {
      for (const KitFile& f : o.zip ? o.entries : std::vector<KitFile>{o.file}) {
        for (const KitOp& op : f.parts) {
          if (op.from_source) need(op.source, op.entry);
        }
        if (f.kind == KitFile::Kind::kZipEntry && stored) need(f.source, f.entry);
      }
    }
    for (const auto& [key, _] : want) entries_[key];
    for (auto& [key, bytes] : entries_) {
      const std::pair<std::string, std::string> k = key;
      Bytes* dst = &bytes;
      work.push_back([this, k, dst](std::string* e) {
        auto z = zips_.find(k.first);
        const SourceZip::Entry* en = z == zips_.end() ? nullptr : z->second.Find(k.second);
        if (!en) {
          *e = "Disc 1's archive has no " + k.second;
          return false;
        }
        if (!Unpack(en->method, &z->second.data[size_t(en->data_off)], size_t(en->csize), en->usize, *dst, e)) return false;
        if (Crc32(dst->data(), dst->size()) != en->crc) {
          *e = "Disc 1's " + k.second + " is damaged";
          return false;
        }
        return true;
      });
    }
    return RunJobs(work.size(), jobs, [&](size_t i, std::string* e) { return work[i](e); }, error);
  }

  bool Build(const KitFile& f, Bytes& out, std::string* error) const {
    out.clear();
    switch (f.kind) {
      case KitFile::Kind::kPiece:
        if (f.piece < 0 || size_t(f.piece) >= pieces_.size()) return Bad(error);
        out = pieces_[size_t(f.piece)];
        break;
      case KitFile::Kind::kSource: {
        auto it = files_.find(f.source);
        if (it == files_.end()) return Bad(error);
        out = it->second;
        break;
      }
      case KitFile::Kind::kParts:
        out.reserve(size_t(f.size));
        for (const KitOp& op : f.parts) {
          const Bytes* from = nullptr;
          if (op.from_source) {
            if (op.entry.empty()) {
              auto it = files_.find(op.source);
              from = it == files_.end() ? nullptr : &it->second;
            } else {
              auto it = entries_.find({op.source, Lower(op.entry)});
              from = it == entries_.end() ? nullptr : &it->second;
            }
          } else if (op.piece >= 0 && size_t(op.piece) < pieces_.size()) {
            from = &pieces_[size_t(op.piece)];
          }
          if (!from || op.offset + op.length > from->size()) return Bad(error);
          out.insert(out.end(), from->begin() + std::ptrdiff_t(op.offset), from->begin() + std::ptrdiff_t(op.offset + op.length));
        }
        break;
      default:
        return Bad(error);
    }
    if (out.size() != f.size) return Bad(error);
    return true;
  }

  // A zip's entries packed, in order.
  bool PackZip(const KitOutput& o, bool stored, int jobs, std::vector<Packed>& packed, std::string* error) const {
    packed.assign(o.entries.size(), Packed{});
    const bool ok = RunJobs(o.entries.size(), jobs, [&](size_t i, std::string* e) {
      const KitFile& f = o.entries[i];
      Packed& p = packed[i];
      if (f.kind == KitFile::Kind::kSameAs) return true;
      if (f.kind == KitFile::Kind::kZipEntry) {
        if (stored) {
          auto it = entries_.find({f.source, Lower(f.entry)});
          if (it == entries_.end()) return Bad(e);
          return PackEntry(it->second, true, p, e);
        }
        auto z = zips_.find(f.source);
        const SourceZip::Entry* en = z == zips_.end() ? nullptr : z->second.Find(f.entry);
        if (!en) return Bad(e);
        p.crc = en->crc;
        p.method = en->method;
        p.body.assign(z->second.data.begin() + std::ptrdiff_t(en->data_off),
                      z->second.data.begin() + std::ptrdiff_t(en->data_off + en->csize));
        return true;
      }
      if (f.kind == KitFile::Kind::kPiece && !stored) {
        if (f.piece < 0 || size_t(f.piece) >= raw_.size()) return Bad(e);
        p.crc = kit_.pieces[size_t(f.piece)].crc32;
        p.method = kit_.pieces[size_t(f.piece)].method;
        p.body = raw_[size_t(f.piece)];
        return true;
      }
      Bytes data;
      if (!Build(f, data, e)) {
        *e = f.name + ": " + *e;
        return false;
      }
      return PackEntry(data, stored, p, e);
    }, error);
    if (!ok) return false;
    for (size_t i = 0; i < o.entries.size(); ++i) {
      const KitFile& f = o.entries[i];
      if (f.kind == KitFile::Kind::kSameAs) {
        if (f.same_as < 0 || size_t(f.same_as) >= i) return Bad(error);
        packed[i] = packed[size_t(f.same_as)];
      }
      if (packed[i].crc != f.crc32) {
        *error = f.name + ": its CRC-32 is not the expected one";
        return false;
      }
    }
    return true;
  }

  static bool Bad(std::string* error) {
    if (error && error->empty()) *error = "the kit's list doesn't match its files";
    return false;
  }

 private:
  const StudioKit& kit_;
  fs::path game_;
  std::map<std::string, Bytes> files_;
  std::map<std::string, SourceZip> zips_;
  std::vector<Bytes> raw_, pieces_;
  std::map<std::pair<std::string, std::string>, Bytes> entries_;
};

// fzip.write_zip's layout: local headers version 10, flags 0, no extra; central records made-by 10 with one extra
// field 0x1123 (the entry data's offset); no comment.
Bytes ForzaZip(const std::vector<KitFile>& entries, const std::vector<Packed>& packed) {
  size_t total = 22;
  for (size_t i = 0; i < entries.size(); ++i) total += 30 + 46 + 8 + 2 * entries[i].name.size() + packed[i].body.size();
  Bytes out, central;
  out.reserve(total);
  for (size_t i = 0; i < entries.size(); ++i) {
    const KitFile& f = entries[i];
    const Packed& p = packed[i];
    const uint32_t lho = uint32_t(out.size());
    Put32(out, 0x04034B50);
    Put16(out, 10);
    Put16(out, 0);
    Put16(out, uint16_t(p.method));
    Put16(out, kDosTime);
    Put16(out, kDosDate);
    Put32(out, p.crc);
    Put32(out, uint32_t(p.body.size()));
    Put32(out, uint32_t(f.size));
    Put16(out, uint16_t(f.name.size()));
    Put16(out, 0);
    out.insert(out.end(), f.name.begin(), f.name.end());
    const uint32_t data_off = uint32_t(out.size());
    out.insert(out.end(), p.body.begin(), p.body.end());
    Put32(central, 0x02014B50);
    Put16(central, 10);
    Put16(central, 10);
    Put16(central, 0);
    Put16(central, uint16_t(p.method));
    Put16(central, kDosTime);
    Put16(central, kDosDate);
    Put32(central, p.crc);
    Put32(central, uint32_t(p.body.size()));
    Put32(central, uint32_t(f.size));
    Put16(central, uint16_t(f.name.size()));
    Put16(central, 8);
    Put16(central, 0);
    Put16(central, 0);
    Put16(central, 0);
    Put32(central, 0);
    Put32(central, lho);
    central.insert(central.end(), f.name.begin(), f.name.end());
    Put16(central, 0x1123);
    Put16(central, 4);
    Put32(central, data_off);
  }
  const uint32_t cd_off = uint32_t(out.size());
  out.insert(out.end(), central.begin(), central.end());
  Put32(out, 0x06054B50);
  Put16(out, 0);
  Put16(out, 0);
  Put16(out, uint16_t(entries.size()));
  Put16(out, uint16_t(entries.size()));
  Put32(out, uint32_t(central.size()));
  Put32(out, cd_off);
  Put16(out, 0);
  return out;
}

}  // namespace

uint64_t StudioKit::InstalledBytes() const {
  uint64_t n = 0;
  for (const KitOutput& o : outputs) n += o.size;
  return n;
}

fs::path StudioKitFolder(const fs::path& exe_dir, const std::string& key) {
  return exe_dir / "convert" / "bundle" / "data" / "mods" / "homespaces" / "kit" / PathFromUtf8(key);
}

bool LoadStudioKit(const fs::path& dir, StudioKit& out, std::string* error) {
  out = StudioKit{};
  out.dir = dir;
  Bytes text;
  if (!ReadFile(dir / "manifest.json", text)) {
    if (error) *error = "no " + PathToUtf8(dir / "manifest.json");
    return false;
  }
  JsonValue root;
  std::string why;
  if (!ParseJson(std::string_view(reinterpret_cast<const char*>(text.data()), text.size()), root, &why) || !root.IsObject()) {
    if (error) *error = "manifest.json: " + why;
    return false;
  }
  if (int(root.Num("format")) != 1) {
    if (error) *error = "manifest.json: a kit format this setup doesn't read";
    return false;
  }
  out.package = Lower(root.Str("package"));
  auto bad = [&](const std::string& what) {
    if (error) *error = "manifest.json: " + what;
    return false;
  };
  if (const JsonValue* s = root.Find("sources"); s && s->IsArray()) {
    for (const JsonValue& v : s->array) {
      out.sources.push_back({v.Str("id"), v.Str("path"), Lower(v.Str("sha1")), uint64_t(v.Num("size"))});
    }
  }
  if (const JsonValue* p = root.Find("pieces"); p && p->IsArray()) {
    for (const JsonValue& v : p->array) {
      KitPiece pc;
      pc.file = v.Str("file");
      pc.sha256 = Lower(v.Str("sha256"));
      pc.size = uint64_t(v.Num("size"));
      pc.packed = uint64_t(v.Num("packed"));
      pc.method = int(v.Num("method"));
      pc.crc32 = uint32_t(v.Num("crc32"));
      if (pc.file.empty() || pc.file.find_first_of("/\\") != std::string::npos || pc.file[0] == '.') return bad("a piece's name");
      out.pieces.push_back(std::move(pc));
    }
  }
  if (const JsonValue* o = root.Find("outputs"); o && o->IsArray()) {
    for (const JsonValue& v : o->array) {
      KitOutput ko;
      ko.path = v.Str("path");
      ko.size = uint64_t(v.Num("size"));
      ko.sha256 = Lower(v.Str("sha256"));
      // only below the package's folder or its header: never anywhere else in the content store
      const std::string lp = Lower(ko.path);
      const bool in_pkg = lp.rfind("00000002/" + out.package + "/", 0) == 0;
      const bool header = lp == "headers/00000002/" + out.package + ".header";
      if (out.package.empty() || (!in_pkg && !header) || lp.find("..") != std::string::npos || lp.find('\\') != std::string::npos) {
        return bad("an output outside the package: " + ko.path);
      }
      if (const JsonValue* z = v.Find("zip"); z && z->IsArray()) {
        ko.zip = true;
        ko.stored_size = uint64_t(v.Num("stored_size"));
        ko.stored_sha256 = Lower(v.Str("stored_sha256"));
        for (const JsonValue& e : z->array) {
          KitFile f;
          if (!ReadFileSpec(e, f, true)) return bad("an entry of " + ko.path);
          ko.entries.push_back(std::move(f));
        }
      } else if (!ReadFileSpec(v, ko.file, false)) {
        return bad(ko.path);
      }
      out.outputs.push_back(std::move(ko));
    }
  }
  if (out.outputs.empty() || out.pieces.empty()) return bad("no outputs");
  return true;
}

bool AssembleStudio(const StudioKit& kit, const fs::path& game_root, const fs::path& out_root,
                    const StudioAssembleOptions& options, std::string* error) {
  std::string why;
  auto say = [&](double f, const char* what) {
    if (options.progress) options.progress(f, what);
  };
  auto cancelled = [&] { return options.cancel && options.cancel->load(); };
  Assembler a(kit, game_root);
  say(0.0, "reading Disc 1's files");
  if (!a.LoadSources(options.check_sources, &why) || !a.LoadPieces(&why)) {
    if (error) *error = why;
    return false;
  }
  if (cancelled()) return false;
  say(0.2, "reading the room's pieces");
  if (!a.Prepare(options.stored, options.jobs, &why)) {
    if (error) *error = why;
    return false;
  }
  size_t done = 0;
  for (const KitOutput& o : kit.outputs) {
    if (cancelled()) return false;
    Bytes data;
    if (o.zip) {
      say(0.3 + 0.6 * double(done) / double(kit.outputs.size()), "putting the room together");
      std::vector<Packed> packed;
      if (!a.PackZip(o, options.stored, options.jobs, packed, &why)) {
        if (error) *error = o.path + ": " + why;
        return false;
      }
      data = ForzaZip(o.entries, packed);
    } else if (!a.Build(o.file, data, &why)) {
      if (error) *error = o.path + ": " + why;
      return false;
    }
    const uint64_t want_size = o.zip && options.stored ? o.stored_size : o.size;
    const std::string& want = o.zip && options.stored ? o.stored_sha256 : o.sha256;
    if (data.size() != want_size || Sha256Hex(data.data(), data.size()) != want) {
      if (error) *error = o.path + " came out different from the expected file";
      return false;
    }
    if (!WriteFile(out_root / RelPath(o.path), data.data(), data.size())) {
      if (error) *error = "writing " + PathToUtf8(out_root / RelPath(o.path)) + " failed";
      return false;
    }
    ++done;
  }
  say(1.0, "done");
  return true;
}

fs::path StudioPackageFolder(const Layout& layout, const std::string& package) {
  return ContentStore(layout) / "00000002" / PathFromUtf8(Lower(package));
}

fs::path StudioHeaderPath(const Layout& layout, const std::string& package) {
  return ContentStore(layout) / "Headers" / "00000002" / PathFromUtf8(Lower(package) + ".header");
}

bool StudioInstalled(const Layout& layout, const std::string& package) {
  std::error_code ec;
  return !package.empty() && fs::is_directory(LongPath(StudioPackageFolder(layout, package)), ec) &&
         fs::is_regular_file(LongPath(StudioHeaderPath(layout, package)), ec);
}

bool InstallStudio(const StudioKit& kit, const Layout& layout, const StudioAssembleOptions& options, std::string* error) {
  const fs::path store = ContentStore(layout);
  // beside the content store's title folder's 00000002 (never inside it: the game reads every folder there)
  const fs::path stage = store / (".fm4new-" + kit.package);
  std::error_code ec;
  fs::remove_all(LongPath(stage), ec);
  if (!AssembleStudio(kit, layout.paths.game, stage, options, error)) {
    fs::remove_all(LongPath(stage), ec);
    if (error && error->empty()) *error = "stopped";
    return false;
  }
  const fs::path pkg = StudioPackageFolder(layout, kit.package);
  const fs::path hdr = StudioHeaderPath(layout, kit.package);
  const fs::path new_pkg = stage / "00000002" / PathFromUtf8(kit.package);
  const fs::path new_hdr = stage / "Headers" / "00000002" / PathFromUtf8(kit.package + ".header");
  const fs::path old = stage / "old";
  const fs::path old_pkg = old / "package", old_hdr = old / "header";
  fs::create_directories(LongPath(old), ec);
  fs::create_directories(LongPath(pkg.parent_path()), ec);
  fs::create_directories(LongPath(hdr.parent_path()), ec);
  // The installed package and header aside (into the staging folder, on the same drive), the new ones in; on any
  // failure everything goes back as it was and the staging is removed.
  const bool had_pkg = fs::exists(LongPath(pkg), ec);
  const bool had_hdr = fs::exists(LongPath(hdr), ec);
  std::string why;
  bool pkg_aside = false, hdr_aside = false, pkg_in = false;
  auto step = [&](const fs::path& from, const fs::path& to, const char* what) {
    std::error_code e;
    fs::rename(LongPath(from), LongPath(to), e);
    if (e) why = std::string(what) + ": " + e.message();
    return !e;
  };
  bool ok = (!had_pkg || (pkg_aside = step(pkg, old_pkg, "the installed room couldn't be moved aside"))) &&
            (!had_hdr || (hdr_aside = step(hdr, old_hdr, "the installed room's header couldn't be moved aside"))) &&
            (pkg_in = step(new_pkg, pkg, "the room couldn't be put in place")) &&
            step(new_hdr, hdr, "the room's header couldn't be written");
  if (!ok) {
    if (pkg_in) fs::remove_all(LongPath(pkg), ec);
    if (pkg_aside) fs::rename(LongPath(old_pkg), LongPath(pkg), ec);
    if (hdr_aside) fs::rename(LongPath(old_hdr), LongPath(hdr), ec);
    if (error) *error = why;
  }
  fs::remove_all(LongPath(stage), ec);
  return ok;
}

bool RemoveStudio(const Layout& layout, const std::string& package, std::string* error) {
  std::error_code ec;
  fs::remove_all(LongPath(StudioPackageFolder(layout, package)), ec);
  if (ec) {
    if (error) *error = "the room couldn't be removed: " + ec.message();
    return false;
  }
  fs::remove(LongPath(StudioHeaderPath(layout, package)), ec);
  return true;
}

}  // namespace fm4setup
