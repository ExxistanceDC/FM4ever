// FM4ever Setup, the DLSS line:
// FM4ever ships no nvngx_dlss.dll. The player picks NVIDIA's own; setup checks it and copies it into
// the data root's dlss\ (fm4setup/dlss.h), where the game looks first. No GUI here: unit-tested.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace fm4setup {

enum class DlssVerdict {
  kOk,          // an NVIDIA-signed DLSS Super Resolution DLL, its signature checked
  kUnverified,  // signed by NVIDIA, but the certificate could not be checked here (offline): allowed
  kMissing,     // no such file (or not a regular file)
  kTooBig,      // over 200 MB
  kNotDll,      // not a 64-bit Windows DLL
  kOtherDlss,   // NVIDIA's frame generation / ray reconstruction / neural rendering DLL, not the upscaler
  kNotDlss,     // a DLL, but not NVIDIA DLSS
  kNotSigned,   // no signature, or not NVIDIA's, or a damaged one: NGX would refuse it
};

struct DlssFileCheck {
  DlssVerdict verdict = DlssVerdict::kMissing;
  std::string version;  // its file version, "310.9.1"
  std::string label;    // "NVIDIA DLSS 4.5" (fm4setup::DlssLabel)
  std::string problem;  // for the player, when not usable
  std::string detail;   // technical: the signer, the trust result, the version strings
  bool usable() const { return verdict == DlssVerdict::kOk || verdict == DlssVerdict::kUnverified; }
};

// The checks on a picked file: a 64-bit PE DLL of at most 200 MB, its version resource (NVIDIA's
// DLSS, not one of its other DLLs - by the file name and the description), and its Authenticode
// signature (WinVerifyTrust without network retrieval, signer "NVIDIA Corporation"). Linux:
// CheckDlssLinuxFile (below); elsewhere kNotDll.
DlssFileCheck CheckDlssFile(const std::filesystem::path& file);

// Copies `file` into folder\nvngx_dlss.dll (the folder made), through a temporary name and a rename,
// so an earlier one is replaced whole or not at all. The picked file stays where it was. Linux:
// ImportDlssLinuxFile.
bool ImportDlssFile(const std::filesystem::path& file, const std::filesystem::path& folder, std::string* error);

// Deletes folder\nvngx_dlss.dll (only that file) and the folder when it is then empty. Linux:
// RemoveDlssLinuxFiles.
bool RemoveDlssFile(const std::filesystem::path& folder, std::string* error);

// Whether DLSS can run on this PC at all: an NVIDIA graphics card (vendor id 0x10DE: Windows' DXGI,
// Linux's /sys/class/drm). `why` for the player when not.
bool DlssPossibleHere(std::string* why);

// Linux: NVIDIA's DLSS library keeps its version in its name, libnvidia-ngx-dlss.so.<version>
// (lib/Linux_x86_64/rel of NVIDIA's DLSS repository), and NGX finds it by that name. CheckDlssFile,
// ImportDlssFile and RemoveDlssFile take these there; the Linux forms below are built on every system,
// so the tests run everywhere.
// The checks: an ELF 64-bit x86-64 shared object of at most 200 MB named libnvidia-ngx-dlss.so.<version>
// (NVIDIA's other libraries - frame generation, ray reconstruction - refused by their names). No signature
// check here: NGX checks NVIDIA's signature when it loads the library.
DlssFileCheck CheckDlssLinuxFile(const std::filesystem::path& file);
// Copies the library into `folder` under its own name (through a temporary name and a rename), makes it
// executable, then removes any other libnvidia-ngx-dlss.so.* there: one DLSS library in the folder.
bool ImportDlssLinuxFile(const std::filesystem::path& file, const std::filesystem::path& folder, std::string* error);
// Deletes every libnvidia-ngx-dlss.so.* in `folder` (only those) and the folder when it is then empty.
bool RemoveDlssLinuxFiles(const std::filesystem::path& folder, std::string* error);
// The DLSS file in `folder`: Windows folder\nvngx_dlss.dll, Linux its libnvidia-ngx-dlss.so.<version>.
// Empty: none.
std::filesystem::path InstalledDlssFile(const std::filesystem::path& folder);

// DLSS frame generation's files: FM4ever ships none of them either. The player picks
// NVIDIA's frame-generation plugin, sl.dlss_g.dll, from the bin\x64 folder of NVIDIA's Streamline
// SDK release (the version FM4ever's own Streamline is built from, kDlssgPluginVersion); its model,
// nvngx_dlssg.dll, is taken from the same folder. Both are checked (64-bit DLLs, what their version
// resources say, NVIDIA's signature) and copied into the DLSS folder, where the game's Streamline
// looks for them (gpu\streamline.cpp).
inline constexpr const char* kDlssgPluginName = "sl.dlss_g.dll";
inline constexpr const char* kDlssgModelName = "nvngx_dlssg.dll";
inline constexpr const char* kDlssgPluginVersion = "2.14";  // major.minor; any build of it
inline constexpr const char* kDlssgDownload = "github.com/NVIDIA-RTX/Streamline/releases";

struct DlssgFilesCheck {
  DlssVerdict verdict = DlssVerdict::kMissing;  // kOk, kUnverified (signed, not checked offline) or why not
  std::string plugin_version;  // sl.dlss_g.dll's, "2.14.1"
  std::string model_version;   // nvngx_dlssg.dll's, "310.9.1"
  std::string problem;         // for the player, when not usable
  std::string detail;          // technical
  bool usable() const { return verdict == DlssVerdict::kOk || verdict == DlssVerdict::kUnverified; }
};

// The checks on a picked sl.dlss_g.dll (or nvngx_dlssg.dll: the pair is the same folder's) and the
// other file beside it.
DlssgFilesCheck CheckDlssgFiles(const std::filesystem::path& picked);
// The pair beside `picked` into `folder` (each through a temporary name and a rename).
bool ImportDlssgFiles(const std::filesystem::path& picked, const std::filesystem::path& folder,
                      std::string* error);
// Deletes folder\sl.dlss_g.dll and folder\nvngx_dlssg.dll (only those) and the folder when it is
// then empty.
bool RemoveDlssgFiles(const std::filesystem::path& folder, std::string* error);

}  // namespace fm4setup
