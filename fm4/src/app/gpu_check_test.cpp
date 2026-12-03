// Unit test of the start-up graphics check's rules (app\gpu_check_rules.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_gpu_check_test
//   out\fm4\fm4_gpu_check_test.exe        (exit code 0 = every case passed)
#include <cstdio>
#include <string>

#include "app/gpu_check_rules.h"

using namespace fm4::gpu_check;

namespace {

int g_failed = 0;

const char* OutcomeName(Outcome o) {
  switch (o) {
    case Outcome::kRun: return "run";
    case Outcome::kSwitchQuietly: return "switch quietly";
    case Outcome::kSwitchAndTell: return "switch and tell";
    case Outcome::kRefuse: return "refuse";
  }
  return "?";
}

void Expect(const char* what, bool ok) {
  if (ok) return;
  ++g_failed;
  std::printf("FAIL %s\n", what);
}

void Expect(const char* what, const std::string& got, const std::string& want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s:\n  got  \"%s\"\n  want \"%s\"\n", what, got.c_str(), want.c_str());
}

void ExpectDecision(const char* what, const Decision& got, Outcome outcome, Api use, Api failed) {
  if (got.outcome == outcome && got.use == use && got.failed == failed) return;
  ++g_failed;
  std::printf("FAIL %s: got %s / use %s / failed %s, want %s / use %s / failed %s\n", what, OutcomeName(got.outcome),
              ApiName(got.use), ApiName(got.failed), OutcomeName(outcome), ApiName(use), ApiName(failed));
}

// The Windows build with both APIs.
Inputs Windows(Choice choice, bool d3d12_ok, bool vulkan_ok) {
  Inputs in;
  in.choice = choice;
  in.d3d12_built = true;
  in.vulkan_built = true;
  in.d3d12_ok = d3d12_ok;
  in.vulkan_ok = vulkan_ok;
  return in;
}

// The Linux build: Vulkan alone.
Inputs Linux(Choice choice, bool vulkan_ok) {
  Inputs in;
  in.choice = choice;
  in.vulkan_built = true;
  in.vulkan_ok = vulkan_ok;
  return in;
}

VulkanCaps FullVulkan() {
  VulkanCaps c;
  c.loader = c.device = true;
  c.api = VulkanVersion(1, 3) | 280;
  c.dynamic_rendering = c.synchronization2 = c.timeline_semaphore = c.buffer_device_address = true;
  c.vulkan_memory_model = c.shader_draw_parameters = c.demote_to_helper = c.null_descriptor = true;
  return c;
}

D3d12Caps FullD3d12() {
  D3d12Caps c;
  c.runtime = c.device = true;
  c.feature_level = 0xc200;
  c.shader_model = 0x68;
  c.binding_tier = 3;
  return c;
}

}  // namespace

int main() {
  // GRAPHICS API's values.
  Expect("any", ParseChoice("any") == Choice::kAny);
  Expect("empty is any (before the plugin registers gpu_backend)", ParseChoice("") == Choice::kAny);
  Expect("d3d12", ParseChoice("d3d12") == Choice::kD3d12);
  Expect("vulkan", ParseChoice("vulkan") == Choice::kVulkan);
  Expect("an unknown value is any", ParseChoice("metal") == Choice::kAny);

  // The API tried first.
  Expect("any on Windows: Direct3D 12", Preferred(Choice::kAny, true, true) == Api::kD3d12);
  Expect("vulkan on Windows", Preferred(Choice::kVulkan, true, true) == Api::kVulkan);
  Expect("vulkan without Vulkan built: Direct3D 12", Preferred(Choice::kVulkan, true, false) == Api::kD3d12);
  Expect("any on Linux: Vulkan", Preferred(Choice::kAny, false, true) == Api::kVulkan);
  Expect("d3d12 on Linux: Vulkan", Preferred(Choice::kD3d12, false, true) == Api::kVulkan);
  Expect("nothing built", Preferred(Choice::kAny, false, false) == Api::kNone);

  // Windows: everything works.
  ExpectDecision("any, both pass", Decide(Windows(Choice::kAny, true, true)), Outcome::kRun, Api::kD3d12, Api::kNone);
  ExpectDecision("vulkan, both pass", Decide(Windows(Choice::kVulkan, true, true)), Outcome::kRun, Api::kVulkan,
                 Api::kNone);
  ExpectDecision("d3d12 passes, Vulkan not checked", Decide(Windows(Choice::kD3d12, true, false)), Outcome::kRun,
                 Api::kD3d12, Api::kNone);
  // "any" and Direct3D 12 fails: Vulkan, quietly.
  ExpectDecision("any, D3D12 fails, Vulkan passes", Decide(Windows(Choice::kAny, false, true)), Outcome::kSwitchQuietly,
                 Api::kVulkan, Api::kD3d12);
  // A choice that fails: the other, with the message.
  ExpectDecision("d3d12 chosen, fails, Vulkan passes", Decide(Windows(Choice::kD3d12, false, true)),
                 Outcome::kSwitchAndTell, Api::kVulkan, Api::kD3d12);
  ExpectDecision("vulkan chosen, fails, D3D12 passes", Decide(Windows(Choice::kVulkan, true, false)),
                 Outcome::kSwitchAndTell, Api::kD3d12, Api::kVulkan);
  // Neither: refused.
  ExpectDecision("any, both fail", Decide(Windows(Choice::kAny, false, false)), Outcome::kRefuse, Api::kNone,
                 Api::kD3d12);
  ExpectDecision("vulkan chosen, both fail", Decide(Windows(Choice::kVulkan, false, false)), Outcome::kRefuse,
                 Api::kNone, Api::kVulkan);
  // Windows without the Vulkan renderer: no switch.
  {
    Inputs in = Windows(Choice::kAny, false, true);
    in.vulkan_built = false;
    ExpectDecision("D3D12 fails, Vulkan not built", Decide(in), Outcome::kRefuse, Api::kNone, Api::kD3d12);
    in.choice = Choice::kVulkan;
    in.d3d12_ok = true;
    ExpectDecision("vulkan chosen, not built: Direct3D 12 runs", Decide(in), Outcome::kRun, Api::kD3d12, Api::kNone);
  }
  // FM4ever's renderer off: nothing enforced.
  {
    Inputs in = Windows(Choice::kAny, false, false);
    in.enforce = false;
    ExpectDecision("renderer off, both fail", Decide(in), Outcome::kRun, Api::kD3d12, Api::kNone);
  }

  // Linux: Vulkan alone.
  ExpectDecision("Linux passes", Decide(Linux(Choice::kAny, true)), Outcome::kRun, Api::kVulkan, Api::kNone);
  ExpectDecision("Linux fails", Decide(Linux(Choice::kAny, false)), Outcome::kRefuse, Api::kNone, Api::kVulkan);
  ExpectDecision("Linux, d3d12 saved (a Windows settings file): Vulkan, no message",
                 Decide(Linux(Choice::kD3d12, true)), Outcome::kRun, Api::kVulkan, Api::kNone);
  ExpectDecision("Linux, d3d12 saved, Vulkan fails", Decide(Linux(Choice::kD3d12, false)), Outcome::kRefuse,
                 Api::kNone, Api::kVulkan);
  ExpectDecision("nothing built", Decide(Inputs{}), Outcome::kRefuse, Api::kNone, Api::kNone);

  // Direct3D 12's requirements.
  {
    D3d12Caps c = FullD3d12();
    Expect("RTX-class passes", D3d12Problem(c), "");
    c.shader_model = 0x60;
    c.binding_tier = 1;
    c.feature_level = 0xb000;
    Expect("feature level 11_0, shader model 6.0, tier 1 passes", D3d12Problem(c), "");
    c.shader_model = 0x51;
    Expect("shader model 5.1 fails", D3d12Problem(c), "the driver has no shader model 6.0");
    c.device = false;
    Expect("no device", D3d12Problem(c), "no graphics adapter makes a Direct3D 12 device at feature level 11_0");
    c.runtime = false;
    Expect("no d3d12.dll", D3d12Problem(c), "no Direct3D 12 on this system (d3d12.dll)");
  }
  Expect("feature level 12_2", FeatureLevelText(0xc200), "12_2");
  Expect("feature level 11_0", FeatureLevelText(0xb000), "11_0");
  Expect("shader model 6.0", ShaderModelText(0x60), "6.0");
  Expect("shader model 6.8", ShaderModelText(0x68), "6.8");
  Expect("shader model 5.1", ShaderModelText(0x51), "5.1");

  // Vulkan's requirements.
  {
    VulkanCaps c = FullVulkan();
    Expect("full Vulkan 1.3 passes", VulkanMissing(c).empty());
    Expect("version text", VulkanVersionText(c.api), "1.3.280");
    c.api = VulkanVersion(1, 2) | 199;
    Expect("Vulkan 1.2", Joined(VulkanMissing(c)), "Vulkan 1.3 (the driver has 1.2.199)");
    c = FullVulkan();
    c.null_descriptor = false;
    c.timeline_semaphore = false;
    Expect("two features missing", Joined(VulkanMissing(c)), "timeline semaphores, VK_EXT_robustness2 null descriptors");
    c = FullVulkan();
    c.loader = false;
    Expect("no loader", Joined(VulkanMissing(c)), "a Vulkan driver");
    c = FullVulkan();
    c.device = false;
    Expect("no device", Joined(VulkanMissing(c)), "a Vulkan graphics device");
  }

  // The simulated failures.
  {
    const Simulation s = ParseSimulation("no_sm6, vulkan_old;bogus");
    Expect("no_sm6 parsed", s.no_sm6 && !s.no_d3d12);
    Expect("vulkan_old parsed", s.vulkan_old && !s.vulkan_feature);
    Expect("unknown word kept", s.unknown.size() == 1 && s.unknown[0] == "bogus");
    Expect("empty is no simulation", !ParseSimulation("").Any());
    D3d12Caps d = FullD3d12();
    VulkanCaps v = FullVulkan();
    Simulate(s, &d, &v);
    Expect("no_sm6 -> 5.1", D3d12Problem(d), "the driver has no shader model 6.0");
    Expect("vulkan_old -> 1.2", Joined(VulkanMissing(v)), "Vulkan 1.3 (the driver has 1.2.0)");
    d = FullD3d12();
    v = FullVulkan();
    Simulate(ParseSimulation("no_d3d12,vulkan_feature"), &d, &v);
    Expect("no_d3d12", D3d12Problem(d), "no graphics adapter makes a Direct3D 12 device at feature level 11_0");
    Expect("vulkan_feature", Joined(VulkanMissing(v)), "VK_EXT_robustness2 null descriptors");
  }

  // The messages.
  Expect("Windows refusal", RefusalText(true, "NVIDIA GeForce GTX 580"),
         "FM4ever can't run on this graphics card or driver: NVIDIA GeForce GTX 580.\n\n"
         "It needs DirectX 12 with Shader Model 6.0 (a GeForce GTX 750 Ti or GTX 900, Radeon RX 400, Intel HD Graphics "
         "500 series or newer) on Windows 10 or 11. Updating the graphics driver may help.");
  Expect("Windows refusal, no card", RefusalText(true, "").substr(0, 52),
         "FM4ever can't run on this graphics card or driver.\n\n");
  Expect("Linux refusal", RefusalText(false, "AMD Radeon HD 6450 (TURKS)"),
         "FM4ever can't run on this graphics card or driver: AMD Radeon HD 6450 (TURKS).\n\n"
         "It needs Vulkan 1.3 (a GeForce GTX 750 Ti or GTX 900, Radeon RX 400, Intel HD Graphics 500 series or newer). "
         "Updating the graphics driver may help.");
  Expect("switch to Direct3D 12", SwitchText(Api::kVulkan, Api::kD3d12, "NVIDIA GeForce GTX 680"),
         "FM4ever can't use VULKAN on this graphics card or driver: NVIDIA GeForce GTX 680.\n\n"
         "It starts with DIRECT3D 12 instead. Choose DIRECT3D 12 in PC GRAPHICS > GRAPHICS API to stop this message.");
  Expect("switch to Vulkan", SwitchText(Api::kD3d12, Api::kVulkan, ""),
         "FM4ever can't use DIRECT3D 12 on this graphics card or driver.\n\n"
         "It starts with VULKAN instead. Choose VULKAN in PC GRAPHICS > GRAPHICS API to stop this message.");

  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
