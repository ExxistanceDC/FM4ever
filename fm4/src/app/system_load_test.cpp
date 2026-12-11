// Unit test of the log's [load] line (app\system_load_math.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_system_load_test
//   out\fm4\fm4_system_load_test.exe        (exit code 0 = every case passed)
#include <cmath>
#include <cstdio>
#include <string>

#include "app/system_load_math.h"

using namespace fm4::system_load;

namespace {

int g_failed = 0;

void Expect(const char* what, double got, double want) {
  if (std::fabs(got - want) < 1e-9) return;
  ++g_failed;
  std::printf("FAIL %s: got %.6f, want %.6f\n", what, got, want);
}
void Expect(const char* what, const std::string& got, const std::string& want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s:\n  got  \"%s\"\n  want \"%s\"\n", what, got.c_str(), want.c_str());
}
void Expect(const char* what, bool got, bool want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %d, want %d\n", what, int(got), int(want));
}

void TestCpu() {
  // 8 logical processors, 10 s: 80 s of time in all; 60 s busy; FM4ever 20 s (25 % of the PC).
  CpuTimes a{1000, 5000, 300};
  CpuTimes b{1000 + 60, 5000 + 80, 300 + 20};
  CpuUse use = CpuPercent(a, b);
  Expect("cpu system", use.system, 75.0);
  Expect("cpu process", use.process, 25.0);
  // No time passed, or a counter went back: unknown.
  use = CpuPercent(a, a);
  Expect("cpu no time system", use.system, -1.0);
  Expect("cpu no time process", use.process, -1.0);
  use = CpuPercent(b, a);
  Expect("cpu backwards", use.system, -1.0);
  // FM4ever's counter back (can't happen; kept unknown) while the system's is fine.
  use = CpuPercent(CpuTimes{0, 0, 50}, CpuTimes{10, 20, 40});
  Expect("cpu process back: system", use.system, 50.0);
  Expect("cpu process back: process", use.process, -1.0);
  // Rounding past 100 is held at 100.
  use = CpuPercent(CpuTimes{0, 0, 0}, CpuTimes{10, 10, 11});
  Expect("cpu process capped", use.process, 100.0);
}

void TestProcStat() {
  uint64_t busy = 0, total = 0;
  Expect("proc stat ok", ParseProcStatCpu("cpu  100 20 30 400 50 6 7 8 9 10", &busy, &total), true);
  Expect("proc stat total", double(total), 621.0);  // the first eight; guest is inside user
  Expect("proc stat busy", double(busy), 171.0);    // all but idle 400 and iowait 50
  Expect("proc stat old kernel ok", ParseProcStatCpu("cpu 1 2 3 4", &busy, &total), true);
  Expect("proc stat old kernel busy", double(busy), 6.0);
  Expect("proc stat cpu0 refused", ParseProcStatCpu("cpu0 1 2 3 4", &busy, &total), false);
  Expect("proc stat short refused", ParseProcStatCpu("cpu  1 2", &busy, &total), false);

  uint64_t ticks = 0;
  // A name with spaces and a ')' in it; utime 1500, stime 250 (fields 14, 15).
  const char* stat = "4242 (FM4 (ever) x) S 1 4242 4242 0 -1 4194560 100 0 0 0 1500 250 0 0 20 0 30 0 99 1 2\n";
  Expect("proc self stat ok", ParseProcSelfStat(stat, &ticks), true);
  Expect("proc self stat ticks", double(ticks), 1750.0);
  Expect("proc self stat cut short", ParseProcSelfStat("1 (x) S 1 2 3", &ticks), false);
  Expect("proc self stat no name", ParseProcSelfStat("garbage", &ticks), false);
}

void TestGpuInstances() {
  GpuInstance i;
  Expect("engine name ok", ParseGpuInstance("pid_10528_luid_0x00000000_0x0000DDC8_phys_0_eng_11_engtype_Copy", &i), true);
  Expect("engine pid", double(i.pid), 10528.0);
  Expect("engine adapter", std::string(i.adapter), "luid_0x00000000_0x0000DDC8_phys_0");
  Expect("engine engine", std::string(i.engine), "eng_11");
  Expect("process memory ok", ParseGpuInstance("pid_7_luid_0x00000000_0x0000DDC8_phys_0", &i), true);
  Expect("process memory engine", std::string(i.engine), "");
  Expect("adapter memory ok", ParseGpuInstance("luid_0x00000000_0x00011DDA_phys_0", &i), true);
  Expect("adapter memory pid", double(i.pid), 0.0);
  Expect("adapter memory adapter", std::string(i.adapter), "luid_0x00000000_0x00011DDA_phys_0");
  Expect("junk refused", ParseGpuInstance("_Total", &i), false);
  Expect("pid without digits refused", ParseGpuInstance("pid__luid_0x0_0x1_phys_0", &i), false);

  const std::string a = "luid_0x00000000_0x0000DDC8_phys_0", b = "luid_0x00000000_0x00011DDA_phys_0";
  const uint32_t us = 100;
  // FM4ever on a, a little on b (a probe device); someone else on a.
  const CounterValues memory = {{"pid_100_" + a, 2.0e9}, {"pid_100_" + b, 1.0e6}, {"pid_200_" + a, 5.0e9}};
  Expect("our adapter", OurAdapter(memory, us), a);
  Expect("our adapter none", OurAdapter(memory, 300), "");

  const CounterValues engines = {
      {"pid_100_" + a + "_eng_0_engtype_3D", 70.0},   // FM4ever 3D 70
      {"pid_200_" + a + "_eng_0_engtype_3D", 20.0},   // another program 3D 20 -> 3D 90
      {"pid_100_" + a + "_eng_1_engtype_Copy", 5.0},  // copy 5 + 30 = 35
      {"pid_300_" + a + "_eng_1_engtype_Copy", 30.0},
      {"pid_300_" + a + "_eng_4_engtype_VideoDecode", 95.0},  // busier than 3D, nobody's but another's
      {"pid_100_" + b + "_eng_0_engtype_3D", 99.0},          // the other adapter: left out
  };
  GpuBusy busy = EngineBusy(engines, us, a);
  Expect("gpu system = busiest engine", busy.system, 95.0);
  Expect("gpu ours = our busiest engine", busy.process, 70.0);
  // An engine shared past 100 (rounding in the counters) is held at 100.
  busy = EngineBusy({{"pid_100_" + a + "_eng_0_engtype_3D", 80.0}, {"pid_200_" + a + "_eng_0_engtype_3D", 30.0}}, us, a);
  Expect("gpu capped", busy.system, 100.0);
  busy = EngineBusy(engines, us, "luid_0x0_0x0_phys_0");
  Expect("gpu unknown adapter", busy.system, -1.0);

  const CounterValues adapter_memory = {{a, 9.0e9}, {b, 1.0e8}};
  Expect("adapter sum", AdapterSum(adapter_memory, a), 9.0e9);
  Expect("our sum", AdapterSum(memory, a, us), 2.0e9);
}

void TestDrm() {
  const char* fdinfo =
      "pos:\t0\nflags:\t02100002\nmnt_id:\t26\nino:\t1095\n"
      "drm-driver:\tamdgpu\ndrm-client-id:\t17\ndrm-pdev:\t0000:04:00.0\npasid:\t32789\n"
      "drm-memory-vram:\t524288 KiB\ndrm-memory-gtt: \t2097152 KiB\ndrm-memory-cpu: \t0 KiB\n"
      "amd-memory-visible-vram:\t524288 KiB\n"
      "drm-engine-gfx:\t5000000000 ns\ndrm-engine-compute:\t10000000 ns\ndrm-engine-dec:\t0 ns\n";
  DrmClient c;
  Expect("fdinfo ok", ParseDrmFdinfo(fdinfo, &c), true);
  Expect("fdinfo driver", c.driver, "amdgpu");
  Expect("fdinfo pdev", c.pdev, "0000:04:00.0");
  Expect("fdinfo id", double(c.id), 17.0);
  Expect("fdinfo vram", double(c.vram_kib), 524288.0);
  Expect("fdinfo gtt", double(c.gtt_kib), 2097152.0);
  Expect("fdinfo gfx", double(c.engine_ns["gfx"]), 5e9);
  Expect("fdinfo engines", double(c.engine_ns.size()), 3.0);
  // Newer kernels: drm-resident-*, sizes in MiB or bytes, an engine's capacity.
  Expect("fdinfo resident ok",
         ParseDrmFdinfo("drm-driver: amdgpu\ndrm-client-id: 3\ndrm-resident-vram: 2 MiB\ndrm-resident-gtt: 4096\n"
                        "drm-engine-capacity-gfx: 2\ndrm-engine-gfx: 7 ns\n",
                        &c),
         true);
  Expect("fdinfo resident vram", double(c.vram_kib), 2048.0);
  Expect("fdinfo resident gtt", double(c.gtt_kib), 4.0);
  Expect("fdinfo capacity", double(c.capacity["gfx"]), 2.0);
  Expect("fdinfo capacity not an engine", double(c.engine_ns.count("capacity-gfx")), 0.0);
  Expect("not drm", ParseDrmFdinfo("pos:\t0\nflags:\t0\n", &c), false);

  // 10 s: client 17's gfx went 5 s busier (50 %), compute 1 s; client 18 is new with 2 s gfx (counts from 0).
  const double wall = 10e9;
  EngineTimes before = {{{17, "gfx"}, 5000000000ull}, {{17, "compute"}, 0}};
  EngineTimes after = {{{17, "gfx"}, 10000000000ull}, {{17, "compute"}, 1000000000ull}, {{18, "gfx"}, 2000000000ull}};
  Expect("drm busy", DrmBusyPercent(before, after, {}, wall), 70.0);
  // gfx with 2 rings: 7 s of 20 s.
  Expect("drm busy capacity", DrmBusyPercent(before, after, {{"gfx", 2}}, wall), 35.0);
  Expect("drm no time", DrmBusyPercent(before, after, {}, 0.0), -1.0);
  Expect("drm no clients", DrmBusyPercent(before, {}, {}, wall), -1.0);
  // A client whose count went back (a reused id) adds nothing.
  Expect("drm back", DrmBusyPercent(after, before, {}, wall), 0.0);
}

void TestLine() {
  Report r;
  Expect("line empty", FormatLine(r), "");
  r.cpu = {85.4, 40.2};
  r.gpu = {97.0, 90.0};
  r.dedicated_used = 9.1;
  r.dedicated_total = 12.0;
  r.dedicated_ours = 2.04;
  r.shared_used = 0.4;
  r.shared_ours = 0.1;
  Expect("line full", FormatLine(r),
         "system CPU 85 % (FM4ever 40 %), GPU 97 % (FM4ever 90 %), GPU memory 9.1 of 12.0 GB (FM4ever 2.0), "
         "shared 0.4 GB (FM4ever 0.1)");
  Report cpu_only;
  cpu_only.cpu = {12.0, 3.0};
  Expect("line cpu only", FormatLine(cpu_only), "system CPU 12 % (FM4ever 3 %)");
  // Linux without amdgpu's sysfs: FM4ever's own GPU use only; memory without the card's size.
  Report ours_only;
  ours_only.cpu = {50.0, 20.0};
  ours_only.gpu = {-1.0, 60.0};
  ours_only.dedicated_ours = 1.5;
  Expect("line ours only", FormatLine(ours_only),
         "system CPU 50 % (FM4ever 20 %), GPU - (FM4ever 60 %), GPU memory - (FM4ever 1.5)");
  Report no_total;
  no_total.dedicated_used = 3.24;
  Expect("line no total", FormatLine(no_total), "GPU memory 3.2 GB");
}

}  // namespace

int main() {
  TestCpu();
  TestProcStat();
  TestGpuInstances();
  TestDrm();
  TestLine();
  if (g_failed) {
    std::printf("%d failed\n", g_failed);
    return 1;
  }
  std::printf("all passed\n");
  return 0;
}
