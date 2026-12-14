// Unit test of DLSS's render preset rule (exec\dlss_preset.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_dlss_preset_test
//   out\fm4\fm4_dlss_preset_test.exe        (exit code 0 = every case passed)
#include <cstdio>
#include <string>

#include "exec/dlss_preset.h"

using namespace renderer::exec::dlss_preset;

namespace {

int g_failed = 0, g_cases = 0;

void Expect(const char* what, bool ok) {
  ++g_cases;
  if (ok) return;
  ++g_failed;
  std::printf("FAIL %s\n", what);
}

void ExpectClass(const char* what, uint32_t device, GpuClass want) {
  ++g_cases;
  const GpuClass got = ClassifyNvidiaDevice(device);
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s (0x%04X): got %s, want %s\n", what, unsigned(device), GpuClassName(got), GpuClassName(want));
}

Inputs Nvidia(uint32_t device, const char* version) {
  Inputs in;
  in.have_ids = true;
  in.vendor_id = kNvidiaVendor;
  in.device_id = device;
  in.dll_version = version;
  return in;
}

void ExpectChoice(const char* what, const Inputs& in, char preset, const char* log_part) {
  ++g_cases;
  const Choice c = Choose(in);
  const bool ok = c.preset == preset && c.log.find(log_part) != std::string::npos;
  if (ok) return;
  ++g_failed;
  std::printf("FAIL %s: got preset %c, log \"%s\"; want preset %c, log with \"%s\"\n", what, c.preset ? c.preset : '-',
              c.log.c_str(), preset ? preset : '-', log_part);
}

}  // namespace

int main() {
  // Device ids from each generation (NVIDIA's list, dlss_preset.h).
  ExpectClass("TITAN RTX", 0x1E02, GpuClass::kTuring);
  ExpectClass("RTX 2080 Ti", 0x1E07, GpuClass::kTuring);
  ExpectClass("RTX 2060", 0x1F08, GpuClass::kTuring);
  ExpectClass("RTX 2070 laptop", 0x1F50, GpuClass::kTuring);
  ExpectClass("GTX 1660 Ti (TU116)", 0x2182, GpuClass::kTuring);
  ExpectClass("A100", 0x20B0, GpuClass::kAmpere);
  ExpectClass("RTX 3090", 0x2204, GpuClass::kAmpere);
  ExpectClass("RTX A6000", 0x2230, GpuClass::kAmpere);
  ExpectClass("RTX 3080 Ti laptop (GA103)", 0x2420, GpuClass::kAmpere);
  ExpectClass("RTX 3070", 0x2484, GpuClass::kAmpere);
  ExpectClass("RTX 3060", 0x2503, GpuClass::kAmpere);
  ExpectClass("RTX 2050 (GA107)", 0x25A9, GpuClass::kAmpere);
  ExpectClass("RTX A500 embedded", 0x25FB, GpuClass::kAmpere);
  ExpectClass("H100 (Hopper, FP8)", 0x2330, GpuClass::kAdaOrNewer);
  ExpectClass("RTX 4090", 0x2684, GpuClass::kAdaOrNewer);
  ExpectClass("RTX 4060", 0x2882, GpuClass::kAdaOrNewer);
  ExpectClass("RTX 3050 A laptop (an Ada chip)", 0x2822, GpuClass::kAdaOrNewer);
  ExpectClass("B200", 0x2901, GpuClass::kAdaOrNewer);
  ExpectClass("RTX 5090", 0x2B85, GpuClass::kAdaOrNewer);
  ExpectClass("RTX 5080", 0x2C02, GpuClass::kAdaOrNewer);
  // Unknown ids: older cards, gaps, ids past the table.
  ExpectClass("GTX 1080 Ti (Pascal)", 0x1B06, GpuClass::kUnknown);
  ExpectClass("TITAN V (Volta)", 0x1D81, GpuClass::kUnknown);
  ExpectClass("gap 0x2000", 0x2000, GpuClass::kUnknown);
  ExpectClass("gap 0x2100", 0x2100, GpuClass::kUnknown);
  ExpectClass("past the table", 0x3000, GpuClass::kUnknown);

  // DLL versions.
  Expect("310.2.1 has K", VersionAtLeast("310.2.1", 310, 2, 1));
  Expect("310.2.1.0 has K", VersionAtLeast("310.2.1.0", 310, 2, 1));
  Expect("310.9.16 has K", VersionAtLeast("310.9.16", 310, 2, 1));
  Expect("311.0.0 has K", VersionAtLeast("311.0.0", 310, 2, 1));
  Expect("310.2.0 has no K", !VersionAtLeast("310.2.0", 310, 2, 1));
  Expect("310.1.0 has no K", !VersionAtLeast("310.1.0", 310, 2, 1));
  Expect("3.8.10 has no K", !VersionAtLeast("3.8.10", 310, 2, 1));
  Expect("empty has no K", !VersionAtLeast("", 310, 2, 1));
  Expect("garbage has no K", !VersionAtLeast("abc", 310, 2, 1));

  // The choice: K on RTX 20 / 30 with a DLL that has it; otherwise none.
  ExpectChoice("2080 Ti, DLSS 4.5", Nvidia(0x1E07, "310.9.16"), 'K', "GPU Turing (RTX 20) (PCI device id 0x1E07)");
  ExpectChoice("2080 Ti, DLSS 4.5, log", Nvidia(0x1E07, "310.9.16"), 'K', "DLL 310.9.16: preset K asked for");
  ExpectChoice("3070, 310.2.1", Nvidia(0x2484, "310.2.1"), 'K', "GPU Ampere (RTX 30)");
  ExpectChoice("3070, 310.1.0", Nvidia(0x2484, "310.1.0"), 0, "none: the DLL's default (it has no preset K");
  ExpectChoice("3070, DLSS 3.7", Nvidia(0x2484, "3.7.20"), 0, "none: the DLL's default (it has no preset K");
  ExpectChoice("3070, unreadable version", Nvidia(0x2484, ""), 0, "DLL version unknown: none");
  ExpectChoice("5080", Nvidia(0x2C02, "310.9.1"), 0, "GPU RTX 40 or newer (PCI device id 0x2C02), DLL 310.9.1: none: the DLL's default");
  ExpectChoice("4090", Nvidia(0x2684, "310.9.16"), 0, "none: the DLL's default");
  ExpectChoice("unknown id", Nvidia(0x3000, "310.9.16"), 0, "none: the DLL's default (card not recognised)");
  {
    Inputs in = Nvidia(0x1E07, "310.9.16");
    in.vendor_id = 0x1002;
    ExpectChoice("not NVIDIA", in, 0, "PCI vendor 0x1002, not NVIDIA");
  }
  {
    Inputs in = Nvidia(0x1E07, "310.9.16");
    in.have_ids = false;
    ExpectChoice("no ids", in, 0, "the adapter's PCI ids not read");
  }

  // FM4_DEBUG_DLSS_GPU_CLASS stands in for the card's class.
  {
    Inputs in = Nvidia(0x2C02, "310.9.1");
    in.debug_class = "ampere";
    in.debug_class_name = "FM4_DEBUG_DLSS_GPU_CLASS";
    ExpectChoice("5080 forced Ampere", in, 'K', "GPU Ampere (RTX 30) (forced by FM4_DEBUG_DLSS_GPU_CLASS)");
    in.debug_class = "Turing";
    ExpectChoice("5080 forced Turing", in, 'K', "GPU Turing (RTX 20)");
    in.debug_class = "ada";
    in.device_id = 0x1E07;
    ExpectChoice("2080 Ti forced Ada", in, 0, "GPU RTX 40 or newer (forced");
    in.debug_class = "unknown";
    ExpectChoice("2080 Ti forced unknown", in, 0, "card not recognised");
    in.debug_class = "pascal";
    ExpectChoice("not a class: the ids decide", in, 'K', "PCI device id 0x1E07");
    in.debug_class = "ampere";
    in.dll_version = "310.1.0";
    ExpectChoice("forced Ampere, old DLL", in, 0, "older than 310.2.1");
  }

  // FM4_DEBUG_DLSS_PRESET overrides everything, as earlier.
  {
    Inputs in = Nvidia(0x2C02, "310.9.1");
    in.debug_preset = "K";
    in.debug_preset_name = "FM4_DEBUG_DLSS_PRESET";
    ExpectChoice("5080, debug K", in, 'K', "preset K asked for in every quality mode (FM4_DEBUG_DLSS_PRESET)");
    in.device_id = 0x1E07;
    in.debug_preset = "M";
    ExpectChoice("2080 Ti, debug M", in, 'M', "preset M asked for");
    in.dll_version = "3.7.20";
    in.debug_preset = "J";
    ExpectChoice("old DLL, debug J", in, 'J', "preset J asked for");
    in.debug_preset = "";
    ExpectChoice("empty debug preset: the rule", in, 0, "older than 310.2.1");
  }
  Expect("K's NGX value", Choose(Nvidia(0x1E07, "310.9.16")).value() == 11u);
  Expect("M's NGX value", [] {
    Inputs in = Nvidia(0x2C02, "310.9.1");
    in.debug_preset = "M";
    return Choose(in).value() == 13u;
  }());
  Expect("none's NGX value", Choose(Nvidia(0x2C02, "310.9.1")).value() == 0u);

  // The model NGX's log names, messages as DLL 310.7.128 writes them.
  {
    SeenModel k, j, u, other, none;
    Expect("K's training set", ModelFromNgxMessage("[NgxDltss::CreateDlssInstance:3097] Dltss training set is : \n"
                                                   "garrulous_pillbug_424_weightsdesc\n", &k) && k.letter == 'K');
    Expect("J's training set", ModelFromNgxMessage("Dltss training set is : ochre_eagle_519_weightsdesc", &j) &&
                                   j.letter == 'J');
    Expect("M / L's unified mode",
           ModelFromNgxMessage("[NGXDLAA::CreateDlssInstance:2151] DLSS-D Mode \nNVSDK_NGX_DLSS_Denoise_Mode_DLUnified (1)",
                               &u) && u.letter == 'U');
    Expect("denoise mode off names nothing",
           !ModelFromNgxMessage("DLSS-D Mode \nNVSDK_NGX_DLSS_Denoise_Mode_Off (0)", &none));
    Expect("an unknown training set", ModelFromNgxMessage("Dltss training set is : brave_newt_1_weightsdesc", &other) &&
                                          other.letter == 0 && other.text.find("brave_newt_1") != std::string::npos);
    const auto overridden = [](const std::string& line) { return line.find("driver override") != std::string::npos; };
    Expect("default K at Quality, K seen", !overridden(ModelLine(k, 0, 2)));
    Expect("default M at Performance, unified seen", !overridden(ModelLine(u, 0, 0)));
    Expect("default K at Quality, unified seen: an override", overridden(ModelLine(u, 0, 2)));
    Expect("K asked at Performance, K seen", !overridden(ModelLine(k, 'K', 0)));
    Expect("K asked, J seen: an override", overridden(ModelLine(j, 'K', 2)));
    Expect("M asked, unified seen", !overridden(ModelLine(u, 'M', 2)));
    Expect("nothing seen: no claim", !overridden(ModelLine(none, 'K', 2)) &&
                                         ModelLine(none, 'K', 2).find("not named") != std::string::npos);
    Expect("the line", ModelLine(k, 0, 2) ==
                           "DLSS model in use: K (NGX's training set garrulous_pillbug_424); asked: none (the DLL's "
                           "default, K for this mode)");
  }

  std::printf("%d of %d cases passed\n", g_cases - g_failed, g_cases);
  return g_failed ? 1 : 0;
}
