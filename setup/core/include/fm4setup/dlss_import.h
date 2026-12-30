// FM4ever Setup, the DLSS line:
// FM4ever ships no nvngx_dlss.dll. The player picks NVIDIA's own; setup checks it and copies it into
// the data root's dlss\ (fm4setup/dlss.h), where the game looks first. No GUI here: unit-tested.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace fm4setup {

enum class DlssVerdict {
  kOk,          // an NVIDIA-signed DLSS Super Resolution DLL, its signature checked
  kUnverified,  // signed by NVIDIA, but the certificate could not be checked here (offline): allowed
  kMissing,     // no such file (or not a regular file)
  kTooBig,      // over 200 MB
  kNotDll,      // not a 64-bit Windows DLL (Linux: not a 64-bit Linux library)
  kOtherDlss,   // NVIDIA's frame generation / ray reconstruction / neural rendering DLL, not the upscaler
  kNotDlss,     // a DLL, but not NVIDIA DLSS
  kNotSigned,   // no signature, or not NVIDIA's, or a damaged one: NGX would refuse it
};

// Whose DLSS file is meant: each system has its own (Windows nvngx_dlss.dll, Linux
// libnvidia-ngx-dlss.so.<version>). The functions below take this system's unless told otherwise, which only
// the tests do: so the Linux path runs whole on every system, but for the Windows one's signature check.
enum class DlssSystem { kWindows, kLinux, kOther };
#if defined(_WIN32)
inline constexpr DlssSystem kDlssSystemHere = DlssSystem::kWindows;
#elif defined(__linux__)
inline constexpr DlssSystem kDlssSystemHere = DlssSystem::kLinux;
#else
inline constexpr DlssSystem kDlssSystemHere = DlssSystem::kOther;
#endif

struct DlssFileCheck {
  DlssVerdict verdict = DlssVerdict::kMissing;
  std::string version;  // its file version, "310.9.1"
  std::string label;    // "NVIDIA DLSS 4.5" (fm4setup::DlssLabel)
  std::string problem;  // for the player, when not usable
  std::string detail;   // technical: the signer, the trust result, the version strings
  bool usable() const { return verdict == DlssVerdict::kOk || verdict == DlssVerdict::kUnverified; }
};

// The checks on a picked file. Windows: a 64-bit PE DLL of at most 200 MB, its version resource (NVIDIA's
// DLSS, not one of its other DLLs - by the file name and the description), and its Authenticode
// signature (WinVerifyTrust without network retrieval, signer "NVIDIA Corporation"). Linux:
// CheckDlssLinuxFile (below), nothing of Windows' first; elsewhere kNotDll.
DlssFileCheck CheckDlssFile(const std::filesystem::path& file, DlssSystem system = kDlssSystemHere);

// Copies `file` into folder\nvngx_dlss.dll (the folder made), through a temporary name and a rename,
// so an earlier one is replaced whole or not at all. The picked file stays where it was. Linux:
// ImportDlssLinuxFile.
bool ImportDlssFile(const std::filesystem::path& file, const std::filesystem::path& folder, std::string* error,
                    DlssSystem system = kDlssSystemHere);

// Deletes folder\nvngx_dlss.dll (only that file) and the folder when it is then empty. Linux:
// RemoveDlssLinuxFiles.
bool RemoveDlssFile(const std::filesystem::path& folder, std::string* error, DlssSystem system = kDlssSystemHere);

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
std::filesystem::path InstalledDlssFile(const std::filesystem::path& folder, DlssSystem system = kDlssSystemHere);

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

// --- NVIDIA's files downloaded from NVIDIA's GitHub, on the request ---------------------------
//
// The DLSS page's "Download from NVIDIA", beside the file pickers (which stay for any file a player brings): the
// files the page would otherwise import, fetched only from the pinned release of NVIDIA's own repositories (no
// mirror; HttpsDownload's host rules, github.com and *.githubusercontent.com), checked against the SHA-256 pinned
// here, then through the importer's own checks and copy (CheckDlssFile / ImportDlssFile, CheckDlssgFiles /
// ImportDlssgFiles), so a downloaded file ends where an imported one does, in the same state. Nothing downloads
// until the button is pressed, and nothing of NVIDIA's is in FM4ever's repository, release or installer.
//
// The pins follow the SDKs FM4ever is built with (bootstrap\toolchain.json "dlss" and "streamline"); setup's unit
// test holds them to it: the DLSS pins to bootstrap\toolchain.lock.json's hashes of the same files, the Streamline
// version to toolchain.json's and to kDlssgPluginVersion. To move them with a new SDK:
//   DLSS        the tag in both addresses, the Linux file's name, kNvidiaDlssVersion, each file's size and SHA-256
//               (the lock file's hashes once bootstrap\Install-Toolchain.ps1 has fetched the new SDK; the sizes
//               from the files in Tools\dlss), and the licence address.
//   Streamline  the release zip's address, size and SHA-256 (GitHub's release page lists the zip's digest), and
//               each entry's size and SHA-256 (the files in the zip's bin/x64 folder), kNvidiaDlssgModelVersion
//               (nvngx_dlssg.dll's file version), kDlssgPluginVersion when its major.minor moves, and the licence
//               address.
// then the unit test (fm4ever_setup_tests), and one real download with fm4ever_update_tool nvidia-dlss /
// nvidia-dlssg.
struct NvidiaFilePin {
  const char* name;    // the file's name as the importer takes it
  const char* url;     // where it is downloaded from: the file itself, or the zip it is in (entry)
  const char* entry;   // its name in that zip; null: url is the file
  uint64_t size;       // its size (uncompressed)
  const char* sha256;  // lower-case hex
};
struct NvidiaZipPin {
  const char* url;
  uint64_t size;
  const char* sha256;  // the whole zip's, lower-case hex
};

// NVIDIA DLSS SDK 310.9.1 (github.com/NVIDIA/DLSS, tag v310.9.1): the files in its lib/<system>/rel folders.
inline constexpr const char* kNvidiaDlssVersion = "310.9.1";
inline constexpr NvidiaFilePin kNvidiaDlssWindows = {
    "nvngx_dlss.dll", "https://raw.githubusercontent.com/NVIDIA/DLSS/v310.9.1/lib/Windows_x86_64/rel/nvngx_dlss.dll",
    nullptr, 58956912, "3975567b8943c53acce397f2b72380092f84f162d00b0d2c7d08a1025c563983"};
inline constexpr NvidiaFilePin kNvidiaDlssLinux = {
    "libnvidia-ngx-dlss.so.310.9.1",
    "https://raw.githubusercontent.com/NVIDIA/DLSS/v310.9.1/lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.310.9.1", nullptr,
    59481944, "7561f16cab74e2b7ccf791bf44bb9cc43abb44bcf78f33c5663520ad4e857e02"};
inline constexpr const char* kNvidiaDlssLicence = "https://github.com/NVIDIA/DLSS/blob/v310.9.1/LICENSE.txt";

// NVIDIA Streamline SDK 2.14.1 (github.com/NVIDIA-RTX/Streamline, release v2.14.1): frame generation's plugin and
// model are only in the release's zip (276 MB). Its two entries are read by byte ranges (about 4 MB); the whole zip
// only when the server won't send ranges.
inline constexpr const char* kNvidiaStreamlineVersion = "2.14.1";
inline constexpr NvidiaZipPin kNvidiaStreamlineZip = {
    "https://github.com/NVIDIA-RTX/Streamline/releases/download/v2.14.1/streamline-sdk-v2.14.1.zip", 275994000,
    "92c4d954631a1710da86ca3fa8d5034f2b9503838c95fc4ae977ae149319781b"};
inline constexpr NvidiaFilePin kNvidiaDlssgPlugin = {
    "sl.dlss_g.dll", kNvidiaStreamlineZip.url, "bin/x64/sl.dlss_g.dll", 636032,
    "f4a6b2b14dcc0b1485989e430d3b4e3a44ac1800b92ba1ad74f476e64fb2b09c"};
inline constexpr NvidiaFilePin kNvidiaDlssgModel = {
    "nvngx_dlssg.dll", kNvidiaStreamlineZip.url, "bin/x64/nvngx_dlssg.dll", 7460976,
    "ff6e90eb78b827927dff5b4ecc6b1c870c2e9bca29ed9f48c7d348cc9e170b82"};
inline constexpr const char* kNvidiaDlssgModelVersion = "310.9.1";
inline constexpr const char* kNvidiaDlssgLicence =
    "https://github.com/NVIDIA-RTX/Streamline/blob/v2.14.1/external/ngx-sdk/license.txt";

// A system's DLSS pin: Windows' DLL, Linux's library; null elsewhere (no DLSS).
const NvidiaFilePin* NvidiaDlssPinHere(DlssSystem system = kDlssSystemHere);

// The working folder a download uses inside the DLSS folder; removed when the download ends, however it ends.
inline constexpr const char* kNvidiaDownloadFolder = ".download";

enum class NvidiaDownloadOutcome {
  kAdded,         // downloaded, checked and copied into the DLSS folder
  kCancelled,     // stopped: nothing changed
  kOffline,       // NVIDIA's GitHub couldn't be reached
  kFailed,        // the transfer failed on the way (a stall, a reset, a reply that isn't the file, a certificate)
  kWrongFile,     // what arrived isn't the pinned file (its size, the zip's CRC, its SHA-256)
  kNotSigned,     // the importer's checks refused it (NVIDIA's signature, what the file says it is)
  kDisk,          // it couldn't be written: the disk is full, most likely
  kCopyFailed,    // the importer's copy into the folder failed (detail; a running game holding the file, say)
  kNotAvailable,  // no HTTPS on this system
};
const char* NvidiaDownloadOutcomeName(NvidiaDownloadOutcome outcome);  // one word, for the log

struct NvidiaDownloadResult {
  NvidiaDownloadOutcome outcome = NvidiaDownloadOutcome::kFailed;
  std::string message;  // for the player; empty for kAdded and kCancelled
  std::string detail;   // for the log
  uint64_t bytes = 0;   // received
};

class DownloadTransport;
struct NvidiaDownloadOptions {
  const std::atomic<bool>* cancel = nullptr;
  std::function<void(uint64_t done, uint64_t total)> progress;  // total 0: not known yet
  // Tests and the development tool only; FM4ever-Setup.exe sets none of these. Another transport, other pins, any
  // https host as the first address (its redirects still held to the rules), the whole zip instead of its ranges,
  // a change made to a downloaded file before its checks, and another system's DLSS file.
  DlssSystem system = kDlssSystemHere;
  DownloadTransport* transport = nullptr;
  const NvidiaFilePin* dlss_pin = nullptr;
  const NvidiaZipPin* zip_pin = nullptr;
  const NvidiaFilePin* plugin_pin = nullptr;
  const NvidiaFilePin* model_pin = nullptr;
  bool any_first_host = false;
  bool whole_zip = false;
  std::function<void(const std::filesystem::path& file)> tamper;
};

// DLSS: this system's pinned file into folder (Windows nvngx_dlss.dll, Linux libnvidia-ngx-dlss.so.<version>).
// The folder keeps what it had unless the download is added whole: the file is downloaded into
// folder\.download, checked, then put in place by ImportDlssFile (a temporary name and a rename).
NvidiaDownloadResult DownloadNvidiaDlss(const std::filesystem::path& folder, const NvidiaDownloadOptions& options = {});
// Frame generation (Windows): the pinned sl.dlss_g.dll and nvngx_dlssg.dll out of Streamline's release zip, likewise
// (ImportDlssgFiles).
NvidiaDownloadResult DownloadNvidiaDlssg(const std::filesystem::path& folder, const NvidiaDownloadOptions& options = {});

// Whether "Download from NVIDIA" would give something the folder lacks: nothing usable there, or a version older
// than the pinned one. installed: the folder's file's version ("" when none is usable).
bool NvidiaDownloadOffered(std::string_view installed, std::string_view pinned);

}  // namespace fm4setup
