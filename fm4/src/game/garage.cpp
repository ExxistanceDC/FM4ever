// Garage car limit (roadmap: raise the garage car limit).
//
// FM4 allows 550 cars and 55,000 purchased parts. Neither is a container size: the garage is the
// SQLite table <prefix>Career_Garage of the profile database, and the numbers are a budget that
// keeps the saved database inside its fixed 6 MiB PlayerDatabase slot. fm4_garage_limit raises the
// car limit (550-2000; 550 = the Xbox 360) and scales the parts budget with it (100 per car).
// Where the game enforces them (default.xex 0.0.4.8, all from FM4ever's own analysis):
//   sub_823F2A70  "garage full": rows (SELECT COUNT, sub_823F29C0) + queued cars (this+0x44..0x48,
//                 8-byte entries) >= 550 (`li r10, 0x226` at 0x823F2A98). Every add-car path goes
//                 through it (core add sub_82431BD8, dealership, rewards, auction gate, ...).
//                 Hooked here as a whole function: when it says full at 550, recount against the
//                 limit.
//   sub_82508A88  dealership multi-buy: free = 550 - count (`subfic r31, r3, 0x226` at
//                 0x82508AA4). Mid-asm hook FM4GarageMultiBuyLimit (fm4\config\hooks.toml).
//   sub_8240FDA8  once per profile load: purchased parts > 50,000 -> warning popup flag
//                 (profile+0x10C), > 55,000 -> trim spare parts down to 49,000 (profile+0x10D).
//                 Mid-asm hook FM4GaragePartsLimit lowers the count it compares by
//                 100 x limit - 55,000, which moves all three thresholds with the limit.
// The save slot itself is not changed. CConstantMaxSizeStream ("cmss", vtable 0x821585AC) writes
// each profile file into a fixed-capacity slot (this+0x24; PlayerDatabase 0x600000) and silently
// clamps writes past it (Write = sub_8296A2C8, vtable slot 13), so an oversize save "succeeds" and
// then fails its HMAC on the next load. The hooks below log every truncation as an error, and the
// size of every PlayerDatabase save against the slot (measured: 2000 cars with 200,000 parts, all
// tuned, use 53-66% of it).
// A value outside 550-2000 in the config is rejected by the cvar range check and leaves 550.
//
// Debug only (test profiles): fm4_debug_garage_fill adds cars through the game's own add-car path
// right after the player loads its profile, so the limit can be tested without buying 2000 cars.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>
#include "app/dev_tools.h"
#include "game/block_deflate.h"
#include "game/garage.h"
#include "game/guest_call.h"
#include "game/save_timing.h"
#include "game/stutter_log.h"

REXCVAR_DEFINE_INT32(fm4_garage_limit, 550, "FM4",
                     "Enhancement: the most cars the garage holds (550-2000; 550 = the Xbox 360). "
                     "The purchased-parts budget follows at 100 parts per car (55,000 at 550)")
    .range(550, 2000);
FM4_DEV_CVAR_INT32(fm4_debug_garage_fill, 0, "FM4",
                   "Debug, test profiles only (user_data_root data/user-test): at profile load, "
                   "add cars through the game's own add-car path until the garage holds this "
                   "many (past the limit: the game refuses the rest), then save. 0 = off")
    .range(0, 2100)
    .debug_only();
FM4_DEV_CVAR_STRING(fm4_debug_garage_fill_cars, "", "FM4",
                    "Debug, test profiles only (user_data_root data/user-test...): at profile load, add "
                    "these cars (Data_Car ids, comma-separated) through the game's own add-car path, "
                    "stock, then save (the re-rate test). Empty = off");
FM4_DEV_CVAR_BOOL(fm4_debug_garage_fill_heavy, false, "FM4",
                  "Debug: cars added by fm4_debug_garage_fill also get 100 purchased parts each "
                  "(within the parts budget) and random tuning: the save-size model's worst case")
    .debug_only();
FM4_DEV_CVAR_BOOL(fm4_debug_save_check, false, "FM4",
                  "Test aid: every PlayerDatabase save is logged with a digest of the bytes "
                  "written ([save check] save N), and fm4_debug_garage_fill's save is made "
                  "three times; with fm4_debug_save_timing_off in a second run from the "
                  "same profile, the digests compare the saves with and without the timing hooks")
    .debug_only();
FM4_DEV_CVAR_STRING(fm4_debug_save_check_dir, "", "FM4",
                    "Test aid: with fm4_debug_save_check, each PlayerDatabase save's "
                    "written bytes are kept in this folder as save-<n>.bin (scratch only)")
    .debug_only();

FM4_DEV_CVAR_INT32(fm4_debug_race_save_test, 0, "FM4",
                   "Test: this many seconds after a race load packs the profile database, the game's "
                   "thread saves it once (sub_8242CBA8 on the frame hook's own registers, as the tuning "
                   "screen's save runs), test profiles only (user_data_root data/user-test...). 0 = off")
    .range(0, 600)
    .debug_only();

REX_EXTERN(__imp__sub_823F2A70);  // garage full?
REX_EXTERN(__imp__sub_8240FDA8);  // parts budget check at profile load
REX_EXTERN(__imp__sub_8296A2C8);  // CConstantMaxSizeStream::Write
REX_EXTERN(__imp__sub_8296B2A0);  // CConstantMaxSizeStream destructor
REX_EXTERN(__imp__sub_82436328);  // player: load profile, bind the garage
REX_EXTERN(sub_8242CBA8);         // save the profile
REX_EXTERN(sub_823F29C0);         // garage row count
REX_EXTERN(sub_82405E38);         // profile -> its table prefix (std::string)
REX_EXTERN(sub_82334380);         // std::string destructor (this, 1, 0)
REX_EXTERN(sub_82432FC0);         // add a car to the garage
REX_EXTERN(sub_823EAC98);         // profile: enable saving (profile+0x1A)

namespace {

constexpr int32_t kConsoleLimit = 550;
constexpr int32_t kMaxLimit = 2000;
constexpr uint32_t kConsoleParts = 55000;  // the trim threshold at 550 cars
constexpr uint32_t kPartsPerCar = kConsoleParts / kConsoleLimit;
constexpr uint32_t kDatabaseGlobal = 0x82DC44B4;  // the profile database connection
constexpr uint32_t kPlayerDatabaseSlot = 0x600000;
constexpr uint32_t kCmssMagic = 0x636D7373;  // "cmss"

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

void Store32(uint8_t* base, uint32_t address, uint32_t value) {
  value = __builtin_bswap32(value);
  std::memcpy(base + address, &value, 4);
}

int32_t Limit() {
  const int32_t limit = std::clamp(REXCVAR_GET(fm4_garage_limit), kConsoleLimit, kMaxLimit);
  static std::atomic<int32_t> logged{kConsoleLimit};
  if (logged.exchange(limit) != limit) {
    const uint32_t parts = uint32_t(limit) * kPartsPerCar;
    REXLOG_INFO("[garage] limit {} cars (Xbox 360: {}); parts budget {}: warning above {}, spare "
                "parts trimmed above {} down to {}",
                limit, kConsoleLimit, parts, parts - 5000, parts, parts - 6000);
  }
  return limit;
}

// Calls into guest code from a hook with its own registers. Small scratch slots live on the guest
// stack below the hooked call's frame (free: the hooked function would use it itself); text (SQL)
// goes to the system heap, so deep add-car calls keep the stack they expect.
class Guest {
 public:
  Guest(PPCContext& parent, uint8_t* base) : base_(base) {
    ctx_.r13 = parent.r13;
    ctx_.fpscr = parent.fpscr;
    scratch_top_ = (parent.r1.u32 - 0x200) & ~0xFu;
    scratch_ = scratch_top_;
    ctx_.r1.u32 = scratch_top_ - kScratchBytes - 0x100;
  }
  ~Guest() {
    for (uint32_t block : heap_) rex::system::kernel_state()->memory()->SystemHeapFree(block);
  }
  Guest(const Guest&) = delete;
  Guest& operator=(const Guest&) = delete;

  uint8_t* base() const { return base_; }

  uint32_t Call(PPCFunc* fn, std::initializer_list<uint32_t> args) {
    PPCRegister* regs[] = {&ctx_.r3, &ctx_.r4, &ctx_.r5, &ctx_.r6, &ctx_.r7, &ctx_.r8, &ctx_.r9,
                           &ctx_.r10};
    size_t i = 0;
    for (uint32_t a : args) regs[i++]->u64 = a;
    const uint32_t r1 = ctx_.r1.u32;
    fm4::guest::ThreadRegisters keep(ctx_);  // the hook's own registers left as they were
    fn(ctx_, base_);
    ctx_.r1.u32 = r1;
    return ctx_.r3.u32;
  }

  uint32_t CallVirtual(uint32_t object, uint32_t offset, std::initializer_list<uint32_t> args) {
    const uint32_t fn = Load32(base_, Load32(base_, object) + offset);
    return Call(rex::runtime::ResolveIndirectFunction(fn), args);
  }

  // A byte of the caller's frame as the callee sees it (stack arguments: callee r1 + offset).
  void StackByte(uint32_t offset, uint8_t value) { base_[ctx_.r1.u32 + offset] = value; }

  uint32_t Slot(uint32_t value = 0) {
    scratch_ = (scratch_ - 8) & ~0x7u;
    Store32(base_, scratch_, value);
    return scratch_;
  }
  uint32_t Alloc(uint32_t bytes) {
    scratch_ = (scratch_ - bytes) & ~0xFu;
    std::memset(base_ + scratch_, 0, bytes);
    return scratch_;
  }
  void Reset() { scratch_ = scratch_top_; }

  // A NUL-terminated copy of `text` in guest memory, freed with this object.
  uint32_t Text(std::string_view text) {
    const uint32_t block =
        rex::system::kernel_state()->memory()->SystemHeapAlloc(uint32_t(text.size() + 1));
    if (!block) return 0;
    heap_.push_back(block);
    std::memcpy(base_ + block, text.data(), text.size());
    base_[block + text.size()] = 0;
    return block;
  }

 private:
  static constexpr uint32_t kScratchBytes = 0x200;
  PPCContext ctx_{};
  uint8_t* base_;
  uint32_t scratch_top_ = 0, scratch_ = 0;
  std::vector<uint32_t> heap_;
};

// SQL on the profile database through the game's connection ([0x82DC44B4], as the garage count
// sub_823F29C0 does): vtable +0x18 prepares and runs a statement (r3 = out statement, r5 = text);
// the statement's +0x48 (r4-r6 = 0) reads the first column of the first row as an integer, +0x8
// releases it. A DELETE / INSERT / UPDATE runs on prepare (the game's own deletes only release it).
uint32_t Prepare(Guest& g, std::string_view sql) {
  uint8_t* base = g.base();
  const uint32_t db = Load32(base, kDatabaseGlobal);
  const uint32_t text = g.Text(sql);
  if (!db || !text) return 0;
  const uint32_t slot = g.Slot();
  g.CallVirtual(db, 0x18, {slot, db, text});
  const uint32_t statement = Load32(base, slot);
  g.Reset();
  return statement;
}

bool Exec(Guest& g, std::string_view sql) {
  const uint32_t statement = Prepare(g, sql);
  if (!statement) {
    REXLOG_WARN("[garage] SQL failed: {}", sql.substr(0, 160));
    return false;
  }
  g.CallVirtual(statement, 0x8, {statement});
  return true;
}

int64_t QueryInt(Guest& g, std::string_view sql) {
  const uint32_t statement = Prepare(g, sql);
  if (!statement) {
    REXLOG_WARN("[garage] SQL failed: {}", sql.substr(0, 160));
    return -1;
  }
  const int32_t value = int32_t(g.CallVirtual(statement, 0x48, {statement, 0, 0, 0}));
  g.CallVirtual(statement, 0x8, {statement});
  return value;
}

// The profile's table prefix (the game builds "<prefix>Career_Garage" etc. from it).
std::string Prefix(Guest& g, uint32_t profile) {
  uint8_t* base = g.base();
  const uint32_t str = g.Alloc(0x20);
  g.Call(sub_82405E38, {str, profile});
  const uint32_t size = Load32(base, str + 0x10);
  const uint32_t capacity = Load32(base, str + 0x14);
  const uint32_t data = capacity >= 16 ? Load32(base, str) : str;
  std::string prefix(reinterpret_cast<const char*>(base + data), std::min<uint32_t>(size, 256));
  g.Call(sub_82334380, {str, 1, 0});
  g.Reset();
  return prefix;
}

// Garage rows, purchased parts, and the rows of the online-sync change log (<prefix>ChangeTracking,
// filled by triggers on the career tables; a save marks pending rows with a transaction id,
// sub_82418A00, and hands them on afterwards, sub_8242AE50), which is saved with the rest.
struct Counts {
  int64_t cars = -1;
  int64_t parts = -1;
  int64_t changes = -1;
};

Counts Count(Guest& g, const std::string& prefix) {
  return {QueryInt(g, fmt::format("SELECT COUNT() FROM {}Career_Garage", prefix)),
          QueryInt(g, fmt::format("SELECT COUNT(GarageId) FROM {}Career_PurchasedParts", prefix)),
          QueryInt(g, fmt::format("SELECT COUNT() FROM {}ChangeTracking", prefix))};
}

bool IsTestUserData() {
  std::string root = rex::cvar::GetFlagByName("user_data_root");
  for (char& c : root) c = c == '\\' ? '/' : char(std::tolower(static_cast<unsigned char>(c)));
  while (!root.empty() && root.back() == '/') root.pop_back();
  // data\user-test or a scratch copy of it, data\user-test-<name> (the re-rate proof); never data\user.
  const size_t at = root.rfind("/data/user-test");
  return at != std::string::npos &&
         (at + 15 == root.size() || (root[at + 15] == '-' && root.find('/', at + 15) == std::string::npos));
}

// The Tuning_* columns of Career_Garage (the game's untuned value is -1.0).
constexpr const char* kTuningColumns[] = {
    "frontTirePressure", "rearTirePressure", "finalDriveRatio", "firstGear", "secondGear",
    "thirdGear", "fourthGear", "fifthGear", "sixthGear", "seventhGear", "eighthGear",
    "frontCamber", "rearCamber", "frontToe", "rearToe", "frontCaster", "frontSwaybar",
    "rearSwaybar", "frontSpring", "rearSpring", "frontRideHeight", "rearRideHeight",
    "frontDampingStiffness", "rearDampingStiffness", "frontBumpRatio", "rearBumpRatio",
    "frontDownforce", "rearDownforce", "brakeBalance", "brakePressure", "frontAccel", "rearAccel",
    "frontDecel", "rearDecel", "centerTorque"};

// Debug fill: cars added as the game's "no installed car" fallback adds one (sub_82433548):
// sub_82432FC0(&car, garage, car id, 1, &garage id, 2, &null, 0), stack byte +0x57 = 0 (no
// new-car notification). Every add passes the garage-full test, so at the Xbox 360 limit the
// game refuses the 551st car.
bool DebugFill(Guest& g, uint32_t profile, uint32_t garage, int32_t target) {
  uint8_t* base = g.base();
  if (!IsTestUserData()) {
    REXLOG_WARN("[garage] fm4_debug_garage_fill ignored: only for user_data_root data/user-test");
    return false;
  }
  if (!garage || Load32(base, garage) != profile) {
    REXLOG_WARN("[garage] debug fill: no garage for profile {:08X} (garage {:08X})", profile,
                garage);
    return false;
  }
  const std::string prefix = Prefix(g, profile);
  const Counts before = Count(g, prefix);
  if (before.cars < 0 || before.cars >= target) {
    REXLOG_INFO("[garage] debug fill: the garage already holds {} cars (target {})", before.cars,
                target);
    return false;
  }
  const std::string eligible = "FROM Data_Car WHERE IsDrivable=1 AND IsUnicorn=0 AND ContentId=0";
  const int64_t models = QueryInt(g, "SELECT COUNT() " + eligible);
  if (models <= 0) {
    REXLOG_WARN("[garage] debug fill: no car models to add");
    return false;
  }
  const int64_t max_id_before =
      QueryInt(g, fmt::format("SELECT COALESCE(MAX(Id), 0) FROM {}Career_Garage", prefix));
  const auto start = std::chrono::steady_clock::now();
  std::vector<uint32_t> car_ids;
  int64_t added = 0;
  const int64_t wanted = target - before.cars;
  for (int64_t i = 0; i < wanted; ++i) {
    const size_t model = size_t(i % models);
    if (model >= car_ids.size()) {
      car_ids.push_back(uint32_t(QueryInt(
          g, fmt::format("SELECT Id {} ORDER BY Id LIMIT 1 OFFSET {}", eligible, model))));
    }
    const uint32_t car = g.Slot(), garage_id = g.Slot(), donor = g.Slot();
    g.StackByte(0x57, 0);
    g.Call(sub_82432FC0, {car, garage, car_ids[model], 1, garage_id, 2, donor, 0});
    const uint32_t car_object = Load32(base, car);
    const uint32_t id = Load32(base, garage_id);
    g.Reset();
    if (car_object) g.CallVirtual(car_object, 0x8, {car_object});
    if (!id) {
      REXLOG_INFO("[garage] debug fill: the game refused car {} (garage full at the limit of {})",
                  before.cars + added + 1, Limit());
      break;
    }
    ++added;
  }
  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  if (added > 0 && REXCVAR_GET(fm4_debug_garage_fill_heavy)) {
    const int64_t budget = int64_t(Limit()) * kPartsPerCar;
    const int64_t per_car = std::clamp<int64_t>((budget - before.parts) / added, 0, 100);
    if (per_car > 0) {
      Exec(g, fmt::format("INSERT INTO {0}Career_PurchasedParts (GarageId, PartEnum, PartId, "
                          "ManufacturerId, PricePaid) SELECT g.Id, x.Id % 45, abs(random()) % "
                          "3000, abs(random()) % 100, abs(random()) % 50000 FROM {0}Career_Garage "
                          "AS g, (SELECT Id FROM Data_Car ORDER BY Id LIMIT {1}) AS x WHERE g.Id > "
                          "{2}",
                          prefix, per_car, max_id_before));
    }
    std::string set;
    for (const char* column : kTuningColumns) {
      set += fmt::format("{}Tuning_{} = (abs(random()) % 100000) / 1000.0", set.empty() ? "" : ", ",
                         column);
    }
    Exec(g, fmt::format("UPDATE {}Career_Garage SET {} WHERE Id > {}", prefix, set, max_id_before));
  }
  const Counts after = Count(g, prefix);
  REXLOG_INFO("[garage] debug fill: added {} cars in {:.1f} s ({} models{}): {} -> {} cars, {} -> "
              "{} parts, {} -> {} change-log rows",
              added, seconds, car_ids.size(),
              REXCVAR_GET(fm4_debug_garage_fill_heavy) ? ", heavy" : "", before.cars, after.cars,
              before.parts, after.parts, before.changes, after.changes);
  return added > 0;
}

// fm4_debug_garage_fill_cars: the named cars added as the debug fill adds its cars, stock.
bool DebugFillCars(Guest& g, uint32_t profile, uint32_t garage, const std::string& list) {
  uint8_t* base = g.base();
  if (!IsTestUserData()) {
    REXLOG_WARN("[garage] fm4_debug_garage_fill_cars ignored: only for user_data_root data/user-test");
    return false;
  }
  if (!garage || Load32(base, garage) != profile) return false;
  const std::string prefix = Prefix(g, profile);
  int64_t added = 0;
  size_t at = 0;
  while (at < list.size()) {
    size_t end = list.find(',', at);
    if (end == std::string::npos) end = list.size();
    const std::string word = list.substr(at, end - at);
    at = end + 1;
    char* stop = nullptr;
    const unsigned long id = std::strtoul(word.c_str(), &stop, 10);
    if (word.empty() || (stop && *stop && *stop != ' ') || id == 0 ||
        QueryInt(g, fmt::format("SELECT COUNT() FROM Data_Car WHERE Id = {}", id)) != 1) {
      REXLOG_WARN("[garage] debug fill: no car '{}'", word);
      continue;
    }
    const uint32_t car = g.Slot(), garage_id = g.Slot(), donor = g.Slot();
    g.StackByte(0x57, 0);
    g.Call(sub_82432FC0, {car, garage, uint32_t(id), 1, garage_id, 2, donor, 0});
    const uint32_t car_object = Load32(base, car);
    const uint32_t gid = Load32(base, garage_id);
    g.Reset();
    if (car_object) g.CallVirtual(car_object, 0x8, {car_object});
    REXLOG_INFO("[garage] debug fill: car {} {}", id, gid ? fmt::format("added as garage car {}", gid) : "refused");
    if (gid) ++added;
  }
  REXLOG_INFO("[garage] debug fill: {} named cars added, {} cars now", added,
              QueryInt(g, fmt::format("SELECT COUNT() FROM {}Career_Garage", prefix)));
  return added > 0;
}

// fm4_debug_save_check: the debug fill's save made three times, and every PlayerDatabase
// save of the session logged with a digest of the bytes written to its stream ([save check] save N),
// its image kept in fm4_debug_save_check_dir when that is set. Two runs from copies of the same profile,
// one with fm4_debug_save_timing_off, compare save by save: equal digests = the timing hooks leave the
// saved bytes as they are.
void SaveCheck(Guest& g, uint32_t profile) {
  uint32_t saved[3] = {};
  for (uint32_t& s : saved) s = g.Call(sub_8242CBA8, {profile});
  REXLOG_INFO("[save check] the fill's three saves: {} {} {} (timing hooks {})", saved[0], saved[1], saved[2],
              fm4::save_timing::TimingOff() ? "passing through" : "timing");
}

// Profile save streams, per open CConstantMaxSizeStream written to: the furthest byte written
// (payload offset; the file's own length field only ever grows, see the destructor hook) and the
// bytes the slot refused. With fm4_debug_save_check: the digest (FNV-1a 64 over each write's file
// offset and bytes) and the image of what was written.
struct StreamStats {
  uint64_t end = 0;
  uint64_t refused = 0;
  uint32_t truncations_logged = 0;
  uint64_t digest = 0xCBF29CE484222325ull;
  uint64_t digested = 0;
  std::vector<uint8_t> image;
};

void Digest(StreamStats& stats, uint32_t position, const uint8_t* data, uint32_t bytes) {
  constexpr uint64_t kPrime = 0x100000001B3ull;
  uint64_t h = stats.digest;
  for (int i = 0; i < 4; ++i) h = (h ^ ((position >> (8 * i)) & 0xFF)) * kPrime;
  for (uint32_t i = 0; i < bytes; ++i) h = (h ^ data[i]) * kPrime;
  stats.digest = h;
  stats.digested += bytes;
  if (!REXCVAR_GET(fm4_debug_save_check_dir).empty()) {
    if (stats.image.size() < size_t(position) + bytes) stats.image.resize(size_t(position) + bytes);
    std::memcpy(stats.image.data() + position, data, bytes);
  }
}

// The development build's [save check] line of a PlayerDatabase save, and its image file.
void LogSaveCheck(const StreamStats& stats) {
  static std::atomic<uint32_t> saves{0};
  const uint32_t n = saves.fetch_add(1) + 1;
  std::string kept;
  if (const std::string dir = REXCVAR_GET(fm4_debug_save_check_dir); !dir.empty() && !stats.image.empty()) {
    const std::string path = fmt::format("{}/save-{}.bin", dir, n);
    if (FILE* f = std::fopen(path.c_str(), "wb")) {
      std::fwrite(stats.image.data(), 1, stats.image.size(), f);
      std::fclose(f);
      kept = ", kept as " + path;
    }
  }
  REXLOG_INFO("[save check] save {}: digest {:016X} over {} bytes written (payload end {}), timing hooks {}{}", n,
              stats.digest, stats.digested, stats.end,
              fm4::save_timing::TimingOff() ? "passing through" : "timing", kept);
}
std::mutex g_streams_mutex;
std::unordered_map<uint32_t, StreamStats> g_streams;

double Percent(uint64_t part, uint64_t whole) { return whole ? 100.0 * double(part) / whole : 0.0; }

std::atomic<int32_t> g_cars{-1};  // fm4::garage::CarsInGarage
std::atomic<uint32_t> g_profile{0};  // the last profile loaded (sub_8240FDA8's), for fm4_debug_race_save_test

}  // namespace

int32_t fm4::garage::CarsInGarage() { return g_cars.load(std::memory_order_relaxed); }

void fm4::garage::CountRows(PPCContext& ctx, uint8_t* base, uint32_t profile, int64_t* cars,
                            int64_t* parts, int64_t* changes) {
  Guest g(ctx, base);
  const Counts counts = Count(g, Prefix(g, profile));
  *cars = counts.cars;
  *parts = counts.parts;
  *changes = counts.changes;
}

// fm4_debug_race_save_test: the in-race save of GitHub issue 91 without the menus. The tuning
// screen's apply ends in sub_824351C8, which calls the database's save sub_8242CBA8 on the game thread's
// own registers; this calls the same (hooked) entry the same way, on the frame hook's registers, once the
// race load has kept the database packed for the given seconds (block_deflate.cpp's race-time budget
// hook). Saving is switched on first as the debug fill does (a scripted run may not have confirmed the
// storage). The frame hook's registers are put back afterwards. With fm4_debug_guest_registers_kept_off
// this reproduces 0.7.6: the save hook's row count runs the game's inflater on these registers.
void fm4::garage::RaceSaveTest(PPCContext& ctx, uint8_t* base) {
#if FM4EVER_DEV_TOOLS
  static std::atomic<bool> done{false};
  const int32_t after = REXCVAR_GET(fm4_debug_race_save_test);
  if (after <= 0 || done.load(std::memory_order_relaxed)) return;
  const double packed = fm4::block_deflate::SecondsSinceRaceBudget();
  if (packed < double(after)) return;
  done.store(true, std::memory_order_relaxed);
  const uint32_t profile = g_profile.load(std::memory_order_relaxed);
  if (!IsTestUserData() || !profile) {
    REXLOG_WARN("[garage] race save test: not run ({})", profile ? "only for user_data_root data/user-test"
                                                                 : "no profile loaded");
    return;
  }
  const PPCContext saved = ctx;
  const bool saving = base[profile + 0x1A] != 0;
  if (!saving) {
    ctx.r3.u64 = profile;
    sub_823EAC98(ctx, base);
    ctx = saved;
  }
  REXLOG_INFO("[garage] race save test: the database packed for {:.1f} s; saving profile {:08X} on the frame "
              "hook's registers (r1 {:08X}){}",
              packed, profile, ctx.r1.u32, saving ? "" : ", saving switched on first");
  ctx.r3.u64 = profile;
  ctx.lr = 0x82435200;  // as sub_824351C8's call
  sub_8242CBA8(ctx, base);
  const uint32_t result = ctx.r3.u32;
  ctx = saved;
  REXLOG_INFO("[garage] race save test: the save returned {} ({})", result, result ? "saved" : "not saved");
#else
  (void)ctx, (void)base;
#endif
}

// Garage full? (r3 = garage) -> r3 = 0/1. At the Xbox 360 limit the game's own answer stands;
// above it, a garage the game calls full is recounted against fm4_garage_limit.
REX_HOOK_RAW(sub_823F2A70) {
  const uint32_t garage = ctx.r3.u32;
  __imp__sub_823F2A70(ctx, base);
  const int32_t limit = Limit();
  if (limit == kConsoleLimit || ctx.r3.u32 == 0) return;
  ctx.r3.u64 = garage;
  sub_823F29C0(ctx, base);
  const uint32_t rows = ctx.r3.u32;
  const int32_t queued = int32_t(Load32(base, garage + 0x48) - Load32(base, garage + 0x44)) >> 3;
  const uint32_t cars = rows + uint32_t(queued);
  g_cars.store(int32_t(cars), std::memory_order_relaxed);
  const bool full = cars >= uint32_t(limit);
  ctx.r3.u64 = full ? 1 : 0;
  static std::atomic<int> logged{0};
  if (logged.fetch_add(1) < 3) {
    REXLOG_INFO("[garage] {} cars ({} queued): {} (limit {})", cars, queued,
                full ? "full" : "room left", limit);
  }
}

// Dealership multi-buy, after `subfic r31, r3, 0x226` at 0x82508AA4: r31 = free slots
// (limit - count, signed like the game's).
void FM4GarageMultiBuyLimit(PPCRegister& r3, PPCRegister& r31) {
  const int32_t limit = Limit();
  if (limit == kConsoleLimit) return;
  r31.u64 = uint64_t(int64_t(limit)) - r3.u64;
}

// Parts budget at profile load, before `mr r11, r3` at 0x8240FEC4: r3 = purchased parts.
// The game warns above 50,000, trims above 55,000 and trims down to 49,000; lowering the
// count by 100 x limit - 55,000 moves the three to budget - 5,000, budget and budget -
// 6,000. Bought parts are never trimmed away: a save that holds more than the limit's
// budget (bought under a higher limit, before the limit was lowered or the settings reset)
// keeps them all, the budget taken as what the save holds, up to the highest limit's
// (200,000 at 2000 cars, which the save slot holds). Such a save gets the game's warning;
// above the highest budget the game's own trim still keeps the save inside its slot.
static uint32_t PartsBudget(int32_t limit, uint32_t parts) {
  constexpr uint32_t kMaxBudget = uint32_t(kMaxLimit) * kPartsPerCar;
  const uint32_t budget = uint32_t(limit) * kPartsPerCar;
  return parts > budget ? std::min(parts, kMaxBudget) : budget;
}

void FM4GaragePartsLimit(PPCRegister& r3) {
  const int32_t limit = Limit();
  const uint32_t parts = r3.u32;
  const uint32_t budget = PartsBudget(limit, parts);
  if (budget != kConsoleParts) {
    const uint32_t shift = budget - kConsoleParts;
    r3.u64 = parts > shift ? parts - shift : 0;
  }
  REXLOG_INFO("[garage] profile load: {} purchased parts, budget {}{}", parts, budget,
              budget != uint32_t(limit) * kPartsPerCar ? " (the save's own, above the limit's: none trimmed)" : "");
}

// The parts budget check, once per profile load (r3 = profile, on the loading thread, with the
// profile database open); returns 1 when it trimmed, and the caller then saves the profile
// (sub_8242CBA8).
REX_HOOK_RAW(sub_8240FDA8) {
  const uint32_t profile = ctx.r3.u32;
  __imp__sub_8240FDA8(ctx, base);
  g_profile.store(profile, std::memory_order_relaxed);
  Guest g(ctx, base);
  const std::string prefix = Prefix(g, profile);
  // The garage's cars, for GARAGE LIMIT's note on the settings page (one count).
  const int64_t cars = QueryInt(g, fmt::format("SELECT COUNT() FROM {}Career_Garage", prefix));
  g_cars.store(int32_t(cars), std::memory_order_relaxed);
  // The other counts are for the log line only: no more queries through the game's connection
  // without it.
  const auto* logger = rex::GetLoggerRaw(rex::log::core());
  if (!logger || !logger->should_log(spdlog::level::info)) return;
  Counts counts = Count(g, prefix);
  counts.cars = cars;
  REXLOG_INFO("[garage] profile loaded: {} cars, {} purchased parts, {} change-log rows (limit {}); "
              "parts warning {}, trim {}",
              counts.cars, counts.parts, counts.changes, Limit(),
              base[profile + 0x10C] ? "set" : "no", base[profile + 0x10D] ? "done" : "no");
}

// The player loads its profile (r3 = player): the profile (player+0x9C) through sub_824356B0,
// then, the first time, the garage (player+0xA0, 0x54 bytes) bound to it by sub_824278B8 (+0 the
// profile, +4 "<prefix>Career_Garage"). Returns 0 on success. The debug fill runs after it, on the
// same thread, then saves the profile as the game does after a parts trim.
REX_HOOK_RAW(sub_82436328) {
  const uint32_t player = ctx.r3.u32;
  __imp__sub_82436328(ctx, base);
  const int32_t fill = REXCVAR_GET(fm4_debug_garage_fill);
  const std::string fill_cars = REXCVAR_GET(fm4_debug_garage_fill_cars);
  if ((fill <= 0 && fill_cars.empty()) || ctx.r3.u32 != 0) return;
  const uint32_t profile = Load32(base, player + 0x9C);
  const uint32_t garage = Load32(base, player + 0xA0);
  Guest g(ctx, base);
  if (!profile) return;
  const bool filled = fill > 0 && DebugFill(g, profile, garage, fill);
  const bool named = !fill_cars.empty() && DebugFillCars(g, profile, garage, fill_cars);
  if (!filled && !named) return;
  // Saving is enabled once the player's storage is confirmed (sub_823EAC98, from the front-end
  // flow), which a scripted test run may not reach.
  g.Call(sub_823EAC98, {profile});
  if (REXCVAR_GET(fm4_debug_save_check)) {
    SaveCheck(g, profile);
    return;
  }
  const uint32_t saved = g.Call(sub_8242CBA8, {profile});
  REXLOG_INFO("[garage] debug fill: profile save {}", saved ? "done" : "refused");
}

// CConstantMaxSizeStream::Write(this, buffer, bytes) -> bytes written: clamps to the room left in
// the slot. A shortfall means the file is truncated: the save will fail its HMAC at the next load.
// The room left is the stream's vtable slot 10 (sub_82968ED8: capacity + 8 - file position), which
// Write itself asks first; asked here too, it gives the position the bytes go to.
REX_HOOK_RAW(sub_8296A2C8) {
  fm4::save_timing::Scope timing(fm4::save_timing::kWrite);  // the save's file write
  const uint32_t stream = ctx.r3.u32;
  const uint32_t buffer = ctx.r4.u32;
  const bool open = base[stream + 0x30] != 0;
  uint32_t position = 0;
  if (open) {
    const uint64_t r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64;
    const uint32_t room_fn = Load32(base, Load32(base, stream) + 0x28);
    rex::runtime::ResolveIndirectFunction(room_fn)(ctx, base);
    position = Load32(base, stream + 0x24) + 8 - ctx.r3.u32;
    ctx.r3.u64 = r3;
    ctx.r4.u64 = r4;
    ctx.r5.u64 = r5;
  }
  const int32_t requested = ctx.r5.s32;
  __imp__sub_8296A2C8(ctx, base);
  if (!open) return;
  fm4::stutter::NoteSaveWrite();  // counted for the [stutter] line
  const int32_t written = std::max(ctx.r3.s32, 0);
  std::lock_guard lock(g_streams_mutex);
  StreamStats& stats = g_streams[stream];
  if (REXCVAR_GET(fm4_debug_save_check) && written > 0) {  // development build
    Digest(stats, position, base + buffer, uint32_t(written));
  }
  const uint64_t end = uint64_t(position) + uint32_t(written);  // file offset; payload from 8
  if (end > 8) stats.end = std::max<uint64_t>(stats.end, end - 8);
  if (written < requested) {
    stats.refused += uint64_t(requested - written);
    if (stats.truncations_logged++ < 3) {
      REXLOG_ERROR("[garage] PROFILE SAVE TRUNCATED: a {}-byte save slot refused {} of {} bytes at "
                   "offset {}. This save will not load; restore a backup",
                   Load32(base, stream + 0x24), requested - written, requested, position);
    }
  }
}

// CConstantMaxSizeStream destructor: the save's size against its slot. The file's length field
// (this+0x2C) is not that size: opening an existing file adopts its length, and writes only raise
// it (sub_829691B0), so it is the largest save the file has held.
REX_HOOK_RAW(sub_8296B2A0) {
  fm4::save_timing::Scope timing(fm4::save_timing::kWrite);  // the save's file close
  const uint32_t stream = ctx.r3.u32;
  const bool cmss = Load32(base, stream + 0x28) == kCmssMagic;
  const uint32_t capacity = Load32(base, stream + 0x24);
  const uint32_t length = Load32(base, stream + 0x2C);
  StreamStats stats;
  bool written = false;
  {
    std::lock_guard lock(g_streams_mutex);
    auto it = g_streams.find(stream);
    if (it != g_streams.end()) {
      stats = it->second;
      written = true;
      g_streams.erase(it);
    }
  }
  __imp__sub_8296B2A0(ctx, base);
  if (!cmss) return;
  if (written && stats.refused) {
    REXLOG_ERROR("[garage] PROFILE SAVE TRUNCATED: {} bytes did not fit the {}-byte slot. This "
                 "save will not load; restore a backup",
                 stats.refused, capacity);
    return;
  }
  if (written) {
    const double percent = Percent(stats.end, capacity);
    if (percent >= 75.0) {
      REXLOG_WARN("[garage] profile file saved: {} bytes = {:.1f}% of its {}-byte slot", stats.end,
                  percent, capacity);
    } else if (capacity == kPlayerDatabaseSlot) {
      REXLOG_INFO("[garage] profile database saved: {} bytes = {:.2f}% of the 6 MiB slot (largest "
                  "save in the file: {} bytes)",
                  stats.end, percent, length);
    }
    if (capacity == kPlayerDatabaseSlot) {
      fm4::save_timing::NoteDatabaseBytes(stats.end);
      if (REXCVAR_GET(fm4_debug_save_check)) LogSaveCheck(stats);
    }
  } else if (capacity == kPlayerDatabaseSlot) {
    // A profile load opens the file several times: one line per length seen.
    static std::atomic<uint32_t> last_read{0};
    if (last_read.exchange(length) == length) return;
    REXLOG_INFO("[garage] profile database opened: largest save in the file {} bytes = {:.2f}% of "
                "the 6 MiB slot",
                length, Percent(length, capacity));
  }
}
