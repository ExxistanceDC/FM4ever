// FM4ever Setup: the DLSS line's checks and copy (see dlss_import.h).
#include "fm4setup/dlss_import.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <system_error>
#include <vector>

#include "fm4setup/dlss.h"
#include "fm4setup/https_download.h"
#include "fm4setup/install_layout.h"
#include "fm4setup/release_partial.h"
#include "fm4setup/sha256.h"
#include "fm4setup/zip.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dxgi.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>

#include "fm4setup/dlss_file.h"
#endif

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

constexpr uint64_t kMaxBytes = 200ull << 20;

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool Has(const std::string& lower_text, const char* lower_word) {
  return lower_text.find(lower_word) != std::string::npos;
}

// A 64-bit Windows DLL by its headers: MZ, PE\0\0, machine x64, the DLL flag.
bool IsPeDll64(const fs::path& file, std::string* detail) {
  std::ifstream f(file, std::ios::binary);
  std::vector<unsigned char> head(64 * 1024);
  f.read(reinterpret_cast<char*>(head.data()), std::streamsize(head.size()));
  const size_t n = size_t(f.gcount());
  auto u16 = [&](size_t at) { return at + 2 <= n ? uint32_t(head[at] | head[at + 1] << 8) : 0u; };
  auto u32 = [&](size_t at) { return at + 4 <= n ? (u16(at) | u16(at + 2) << 16) : 0u; };
  if (n < 64 || head[0] != 'M' || head[1] != 'Z') {
    *detail = "no MZ header";
    return false;
  }
  const size_t pe = u32(0x3C);
  if (pe + 24 > n || head[pe] != 'P' || head[pe + 1] != 'E' || head[pe + 2] || head[pe + 3]) {
    *detail = "no PE header";
    return false;
  }
  const uint32_t machine = u16(pe + 4), characteristics = u16(pe + 22);
  char text[96];
  std::snprintf(text, sizeof(text), "machine 0x%04X, characteristics 0x%04X", machine, characteristics);
  *detail = text;
  return machine == 0x8664 && (characteristics & 0x2000) != 0;  // IMAGE_FILE_MACHINE_AMD64, IMAGE_FILE_DLL
}

#ifdef _WIN32
std::string Utf8(const wchar_t* s) {
  if (!s || !*s) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
  if (n <= 1) return {};
  std::string out(size_t(n - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), n, nullptr, nullptr);
  return out;
}

// The signer's name in the file's embedded signature (its leaf certificate's subject), whether or
// not the certificate chain checks out; empty without a signature.
std::string SignerName(const fs::path& file) {
  HCERTSTORE store = nullptr;
  HCRYPTMSG msg = nullptr;
  DWORD encoding = 0, content = 0, format = 0;
  if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, file.c_str(), CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                        CERT_QUERY_FORMAT_FLAG_BINARY, 0, &encoding, &content, &format, &store, &msg, nullptr)) {
    return {};
  }
  std::string name;
  DWORD size = 0;
  if (CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &size) && size) {
    std::vector<unsigned char> buffer(size);
    auto* signer = reinterpret_cast<CMSG_SIGNER_INFO*>(buffer.data());
    if (CryptMsgGetParam(msg, CMSG_SIGNER_INFO_PARAM, 0, signer, &size)) {
      CERT_INFO id = {};
      id.Issuer = signer->Issuer;
      id.SerialNumber = signer->SerialNumber;
      if (PCCERT_CONTEXT cert = CertFindCertificateInStore(store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0,
                                                           CERT_FIND_SUBJECT_CERT, &id, nullptr)) {
        wchar_t text[256] = {};
        if (CertGetNameStringW(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, text, DWORD(std::size(text)))) {
          name = Utf8(text);
        }
        CertFreeCertificateContext(cert);
      }
    }
  }
  CryptMsgClose(msg);
  CertCloseStore(store, 0);
  return name;
}

// WinVerifyTrust on the file: no revocation check and no network fetches (a certificate it would
// have to download is reported, not waited for).
LONG VerifyTrust(const fs::path& file) {
  WINTRUST_FILE_INFO fi = {};
  fi.cbStruct = sizeof(fi);
  fi.pcwszFilePath = file.c_str();
  WINTRUST_DATA wd = {};
  wd.cbStruct = sizeof(wd);
  wd.dwUIChoice = WTD_UI_NONE;
  wd.fdwRevocationChecks = WTD_REVOKE_NONE;
  wd.dwUnionChoice = WTD_CHOICE_FILE;
  wd.pFile = &fi;
  wd.dwStateAction = WTD_STATEACTION_VERIFY;
  wd.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE;
  GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
  const LONG result = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wd);
  wd.dwStateAction = WTD_STATEACTION_CLOSE;
  WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &wd);
  return result;
}
#endif

}  // namespace

DlssFileCheck CheckDlssFile(const fs::path& file, DlssSystem system) {
  // Before anything about Windows' DLL: earlier the DLL check came first, so every library was refused on Linux.
  if (system == DlssSystem::kLinux) return CheckDlssLinuxFile(file);
  DlssFileCheck c;
  if (system == DlssSystem::kOther) {
    c.verdict = DlssVerdict::kNotDll;
    c.problem = "DLSS works on Windows and Linux only.";
    return c;
  }
  std::error_code ec;
  if (!fs::is_regular_file(file, ec)) {
    c.verdict = DlssVerdict::kMissing;
    c.problem = "The file couldn't be read.";
    return c;
  }
  const uint64_t bytes = fs::file_size(file, ec);
  if (ec || bytes > kMaxBytes) {
    c.verdict = DlssVerdict::kTooBig;
    c.problem = "This file is too big to be NVIDIA's DLSS file.";
    c.detail = std::to_string(bytes) + " bytes";
    return c;
  }
  std::string pe;
  if (!IsPeDll64(file, &pe)) {
    c.verdict = DlssVerdict::kNotDll;
    c.problem = "This isn't a 64-bit Windows DLL, so it can't be NVIDIA's DLSS file.";
    c.detail = pe;
    return c;
  }
#ifdef _WIN32
  DlssFileInfo info;
  ReadDlssFileInfo(file, &info);
  c.version = info.version;
  c.label = DlssLabel(info.version);
  c.detail = "file version " + (info.version.empty() ? std::string("none") : info.version) + "; product \"" +
             info.product_name + "\"; description \"" + info.file_description + "\"; original name \"" +
             info.original_filename + "\"; " + pe;
  // NVIDIA's other DLSS libraries, by the file name or what the version resource says. Their own
  // names: nvngx_dlssg.dll (frame generation), nvngx_dlssd.dll (ray reconstruction),
  // nvngx_dlssnr.dll (DLSS 5, neural rendering).
  const std::string name = Lower(PathToUtf8(file.filename()));
  const std::string strings = Lower(info.product_name + " | " + info.file_description + " | " + info.original_filename);
  auto other = [&](const char* tag, const char* words1, const char* words2) {
    return Has(name, tag) || Has(strings, tag) || Has(strings, words1) || Has(strings, words2);
  };
  if (other("dlssnr", "neural render", "dlss-nr")) {
    c.verdict = DlssVerdict::kOtherDlss;
    c.problem = "This is NVIDIA's DLSS 5 (neural rendering) file, not the DLSS upscaler FM4ever uses. "
                "Choose nvngx_dlss.dll.";
    return c;
  }
  if (other("dlssg", "frame generation", "dlss-g")) {
    c.verdict = DlssVerdict::kOtherDlss;
    c.problem = "This is NVIDIA's frame generation file, not the DLSS upscaler. Choose nvngx_dlss.dll.";
    return c;
  }
  if (other("dlssd", "ray reconstruction", "dlss-rr")) {
    c.verdict = DlssVerdict::kOtherDlss;
    c.problem = "This is NVIDIA's ray reconstruction file, not the DLSS upscaler. Choose nvngx_dlss.dll.";
    return c;
  }
  const bool dlss = Has(strings, "deep learning supersampling") || Has(strings, "dlss");
  if (!dlss || info.version.empty()) {
    c.verdict = DlssVerdict::kNotDlss;
    c.problem = "This isn't NVIDIA's DLSS file. Choose nvngx_dlss.dll from NVIDIA's DLSS download.";
    return c;
  }
  // The signature: NGX loads only NVIDIA-signed files, so an unsigned or changed one would never run.
  const std::string signer = SignerName(file);
  const LONG trust = VerifyTrust(file);
  char code[16];
  std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(trust));
  c.detail += "; signer \"" + signer + "\"; WinVerifyTrust " + code;
  const bool nvidia = Lower(signer) == "nvidia corporation";
  if (!nvidia || trust == LONG(TRUST_E_NOSIGNATURE) || trust == LONG(TRUST_E_BAD_DIGEST) ||
      trust == LONG(TRUST_E_SUBJECT_NOT_TRUSTED) || trust == LONG(CERT_E_REVOKED)) {
    c.verdict = DlssVerdict::kNotSigned;
    c.problem = "This file isn't signed by NVIDIA, or it was changed, so the game couldn't use it. Use the "
                "file from NVIDIA's own DLSS download.";
    return c;
  }
  c.verdict = trust == 0 ? DlssVerdict::kOk : DlssVerdict::kUnverified;
  return c;
#else
  c.verdict = DlssVerdict::kNotSigned;  // Windows' signature check is Windows' own
  c.problem = "This file can't be checked on this system.";
  c.detail = pe;
  return c;
#endif
}

namespace {

// A 64-bit x86-64 ELF shared object by its header: \x7F ELF, class 64, little-endian, ET_DYN, EM_X86_64.
bool IsElfSharedObject64(const fs::path& file, std::string* detail) {
  std::ifstream f(file, std::ios::binary);
  unsigned char head[64] = {};
  f.read(reinterpret_cast<char*>(head), sizeof(head));
  const size_t n = size_t(f.gcount());
  if (n < 20 || head[0] != 0x7F || head[1] != 'E' || head[2] != 'L' || head[3] != 'F') {
    *detail = "no ELF header";
    return false;
  }
  const uint32_t type = uint32_t(head[16] | head[17] << 8), machine = uint32_t(head[18] | head[19] << 8);
  char text[96];
  std::snprintf(text, sizeof(text), "ELF class %u, data %u, type %u, machine %u", head[4], head[5], type, machine);
  *detail = text;
  return head[4] == 2 && head[5] == 1 && type == 3 && machine == 62;  // ELFCLASS64, ELFDATA2LSB, ET_DYN, EM_X86_64
}

bool IsLinuxDlssName(const std::string& name) { return !DlssLinuxVersion(name).empty(); }

}  // namespace

DlssFileCheck CheckDlssLinuxFile(const fs::path& file) {
  DlssFileCheck c;
  std::error_code ec;
  if (!fs::is_regular_file(file, ec)) {
    c.verdict = DlssVerdict::kMissing;
    c.problem = "The file couldn't be read.";
    return c;
  }
  const uint64_t bytes = fs::file_size(file, ec);
  if (ec || bytes > kMaxBytes) {
    c.verdict = DlssVerdict::kTooBig;
    c.problem = "This file is too big to be NVIDIA's DLSS file.";
    c.detail = std::to_string(bytes) + " bytes";
    return c;
  }
  std::string elf;
  if (!IsElfSharedObject64(file, &elf)) {
    c.verdict = DlssVerdict::kNotDll;
    c.problem = "This isn't a 64-bit Linux library, so it can't be NVIDIA's DLSS file.";
    c.detail = elf;
    return c;
  }
  const std::string name = PathToUtf8(file.filename());
  c.detail = name + "; " + elf;
  const std::string lower = Lower(name);
  if (Has(lower, "libnvidia-ngx-dlssg")) {
    c.verdict = DlssVerdict::kOtherDlss;
    c.problem = "This is NVIDIA's frame generation file, not the DLSS upscaler. Choose libnvidia-ngx-dlss.so.";
    return c;
  }
  if (Has(lower, "libnvidia-ngx-dlssd")) {
    c.verdict = DlssVerdict::kOtherDlss;
    c.problem = "This is NVIDIA's ray reconstruction file, not the DLSS upscaler. Choose libnvidia-ngx-dlss.so.";
    return c;
  }
  c.version = DlssLinuxVersion(name);
  if (c.version.empty()) {
    c.verdict = DlssVerdict::kNotDlss;
    c.problem = "This isn't NVIDIA's DLSS file. Choose libnvidia-ngx-dlss.so.<version> from NVIDIA's DLSS "
                "download, with the name it has there.";
    return c;
  }
  c.label = DlssLabel(c.version);
  c.detail += "; no signature check here (NGX checks NVIDIA's when it loads it)";
  c.verdict = DlssVerdict::kOk;
  return c;
}

bool ImportDlssLinuxFile(const fs::path& file, const fs::path& folder, std::string* error) {
  std::error_code ec;
  const std::string name = PathToUtf8(file.filename());
  if (!IsLinuxDlssName(name)) {
    *error = "not a libnvidia-ngx-dlss.so.<version> file";
    return false;
  }
  const fs::path dest = folder / file.filename();
  if (!(fs::exists(dest, ec) && fs::equivalent(file, dest, ec))) {
    fs::create_directories(folder, ec);
    if (ec) {
      *error = "the folder couldn't be made: " + ec.message();
      return false;
    }
    const fs::path part = folder / (name + ".part");
    if (!fs::copy_file(file, part, fs::copy_options::overwrite_existing, ec) ||
        fs::file_size(part, ec) != fs::file_size(file, ec)) {
      *error = "the copy failed: " + (ec ? ec.message() : std::string("sizes differ"));
      fs::remove(part, ec);
      return false;
    }
#ifndef _WIN32
    // Executable, as NVIDIA's own steps say for this file (chmod +x).
    fs::permissions(part, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec,
                    fs::perm_options::add, ec);
#endif
    fs::rename(part, dest, ec);
    if (ec) {
      *error = "the file couldn't be put in place: " + ec.message();
      fs::remove(part, ec);
      return false;
    }
  }
  // One DLSS library in the folder: an earlier version goes (NGX would take whichever it likes).
  for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string other = PathToUtf8(it->path().filename());
    if (other != name && IsLinuxDlssName(other)) {
      std::error_code remove_ec;
      fs::remove(it->path(), remove_ec);
    }
  }
  return true;
}

bool RemoveDlssLinuxFiles(const fs::path& folder, std::string* error) {
  std::error_code ec;
  std::vector<fs::path> files;
  for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = PathToUtf8(it->path().filename());
    const bool part = name.size() > 5 && name.compare(name.size() - 5, 5, ".part") == 0;
    if (IsLinuxDlssName(part ? name.substr(0, name.size() - 5) : name)) files.push_back(it->path());
  }
  for (const fs::path& f : files) {
    if (!fs::remove(f, ec) && ec) {
      *error = "the system said: " + ec.message();
      return false;
    }
  }
  if (fs::is_directory(folder, ec) && fs::is_empty(folder, ec)) fs::remove(folder, ec);
  return true;
}

fs::path InstalledDlssFile(const fs::path& folder, DlssSystem system) {
  if (system != DlssSystem::kWindows) return DlssLinuxLibrary(folder);
  std::error_code ec;
  const fs::path file = folder / kDlssFileName;
  return fs::is_regular_file(file, ec) ? file : fs::path();
}

namespace {
// Windows refuses to replace or delete a DLL a program has loaded: a running FM4ever - possibly another
// copy whose data folder is the same (a normal install and a development build share
// %LOCALAPPDATA%\FM4ever; removing it while the
// development game ran). Said plainly instead of Windows' "Access is denied".
bool InUse(int code) {
#ifdef _WIN32
  return code == ERROR_ACCESS_DENIED || code == ERROR_SHARING_VIOLATION || code == ERROR_LOCK_VIOLATION ||
         code == ERROR_USER_MAPPED_FILE;
#else
  return code == EBUSY || code == ETXTBSY;
#endif
}
constexpr const char* kInUse = "FM4ever is using it right now. Close the game (every copy that's running), then try again";
}  // namespace

bool ImportDlssFile(const fs::path& file, const fs::path& folder, std::string* error, DlssSystem system) {
  if (system != DlssSystem::kWindows) return ImportDlssLinuxFile(file, folder, error);
  std::error_code ec;
  const fs::path dest = folder / kDlssFileName;
  if (fs::exists(dest, ec) && fs::equivalent(file, dest, ec)) return true;  // the one already in place
  fs::create_directories(folder, ec);
  if (ec) {
    *error = "the folder couldn't be made: " + ec.message();
    return false;
  }
  const fs::path part = folder / (std::string(kDlssFileName) + ".part");
  if (!fs::copy_file(file, part, fs::copy_options::overwrite_existing, ec) ||
      fs::file_size(part, ec) != fs::file_size(file, ec)) {
    *error = "the copy failed: " + (ec ? ec.message() : std::string("sizes differ"));
    fs::remove(part, ec);
    return false;
  }
#ifdef _WIN32
  if (!MoveFileExW(part.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    const DWORD code = GetLastError();
    *error = InUse(int(code)) ? std::string(kInUse)
                              : "the file couldn't be put in place (error " + std::to_string(code) + ")";
    fs::remove(part, ec);
    return false;
  }
#else
  fs::rename(part, dest, ec);
  if (ec) {
    *error = "the file couldn't be put in place: " + ec.message();
    fs::remove(part, ec);
    return false;
  }
#endif
  return true;
}

bool RemoveDlssFile(const fs::path& folder, std::string* error, DlssSystem system) {
  if (system != DlssSystem::kWindows) return RemoveDlssLinuxFiles(folder, error);
  std::error_code ec;
  const fs::path dest = folder / kDlssFileName;
  if (fs::exists(dest, ec) && !fs::remove(dest, ec)) {
    *error = InUse(ec.value()) ? std::string(kInUse) : "Windows said: " + ec.message();
    return false;
  }
  fs::remove(folder / (std::string(kDlssFileName) + ".part"), ec);  // a copy cut short
  if (fs::is_directory(folder, ec) && fs::is_empty(folder, ec)) fs::remove(folder, ec);
  return true;
}

namespace {

// `file` into folder\name through a temporary name and a rename (an earlier one replaced whole).
bool CopyInto(const fs::path& file, const fs::path& folder, const char* name, std::string* error) {
  std::error_code ec;
  const fs::path dest = folder / name;
  if (fs::exists(dest, ec) && fs::equivalent(file, dest, ec)) return true;  // the one already in place
  fs::create_directories(folder, ec);
  if (ec) {
    *error = "the folder couldn't be made: " + ec.message();
    return false;
  }
  const fs::path part = folder / (std::string(name) + ".part");
  if (!fs::copy_file(file, part, fs::copy_options::overwrite_existing, ec) ||
      fs::file_size(part, ec) != fs::file_size(file, ec)) {
    *error = "the copy failed: " + (ec ? ec.message() : std::string("sizes differ"));
    fs::remove(part, ec);
    return false;
  }
#ifdef _WIN32
  if (!MoveFileExW(part.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    const DWORD code = GetLastError();
    *error = InUse(int(code)) ? std::string(kInUse)
                              : "the file couldn't be put in place (error " + std::to_string(code) + ")";
    fs::remove(part, ec);
    return false;
  }
#else
  fs::rename(part, dest, ec);
  if (ec) {
    *error = "the file couldn't be put in place: " + ec.message();
    fs::remove(part, ec);
    return false;
  }
#endif
  return true;
}

#ifdef _WIN32
// NVIDIA's signature on a file: kOk, kUnverified (signed by NVIDIA, the chain not checked here) or
// kNotSigned; `detail` gets the signer and the trust result.
DlssVerdict NvidiaSignature(const fs::path& file, std::string* detail) {
  const std::string signer = SignerName(file);
  const LONG trust = VerifyTrust(file);
  char code[16];
  std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(trust));
  *detail += "; signer \"" + signer + "\"; WinVerifyTrust " + code;
  if (Lower(signer) != "nvidia corporation" || trust == LONG(TRUST_E_NOSIGNATURE) ||
      trust == LONG(TRUST_E_BAD_DIGEST) || trust == LONG(TRUST_E_SUBJECT_NOT_TRUSTED) ||
      trust == LONG(CERT_E_REVOKED)) {
    return DlssVerdict::kNotSigned;
  }
  return trust == 0 ? DlssVerdict::kOk : DlssVerdict::kUnverified;
}
#endif

}  // namespace

DlssgFilesCheck CheckDlssgFiles(const fs::path& picked) {
  DlssgFilesCheck c;
  std::error_code ec;
  const fs::path folder = picked.parent_path();
  const fs::path plugin = folder / kDlssgPluginName, model = folder / kDlssgModelName;
  const std::string where = " Choose sl.dlss_g.dll in the bin\\x64 folder of NVIDIA's Streamline " +
                            std::string(kDlssgPluginVersion) + " download (" + kDlssgDownload + ").";
  if (!fs::is_regular_file(plugin, ec)) {
    c.verdict = DlssVerdict::kMissing;
    c.problem = "There's no sl.dlss_g.dll in that folder." + where;
    return c;
  }
  if (!fs::is_regular_file(model, ec)) {
    c.verdict = DlssVerdict::kMissing;
    c.problem = "nvngx_dlssg.dll isn't in the same folder as sl.dlss_g.dll." + where;
    return c;
  }
  for (const fs::path& f : {plugin, model}) {
    std::string pe;
    if (fs::file_size(f, ec) > kMaxBytes || !IsPeDll64(f, &pe)) {
      c.verdict = DlssVerdict::kNotDll;
      c.problem = PathToUtf8(f.filename()) + " isn't a 64-bit Windows DLL." + where;
      c.detail = pe;
      return c;
    }
  }
#ifdef _WIN32
  DlssFileInfo plugin_info, model_info;
  ReadDlssFileInfo(plugin, &plugin_info);
  ReadDlssFileInfo(model, &model_info);
  c.plugin_version = plugin_info.version;
  c.model_version = model_info.version;
  c.detail = "sl.dlss_g.dll " + plugin_info.version + " \"" + plugin_info.file_description + "\"; nvngx_dlssg.dll " +
             model_info.version + " \"" + model_info.product_name + " | " + model_info.file_description + "\"";
  // The plugin: Streamline's DLSS-G plugin of the version FM4ever's Streamline is built from (the
  // plugins of one Streamline release work together).
  const std::string plugin_strings = Lower(plugin_info.product_name + " | " + plugin_info.file_description);
  if (!Has(plugin_strings, "streamline") || !Has(plugin_strings, "dlss_g")) {
    c.verdict = DlssVerdict::kNotDlss;
    c.problem = "That sl.dlss_g.dll isn't NVIDIA's frame generation plugin." + where;
    return c;
  }
  const std::string wanted = std::string(kDlssgPluginVersion) + ".";
  if (plugin_info.version.rfind(wanted, 0) != 0) {
    c.verdict = DlssVerdict::kNotDlss;
    c.problem = "That sl.dlss_g.dll is from Streamline " +
                (plugin_info.version.empty() ? std::string("of another version") : plugin_info.version) +
                "; FM4ever needs the one from Streamline " + kDlssgPluginVersion + "." + where;
    return c;
  }
  // The model: NVIDIA's DLSS-G (any version: NGX takes newer ones).
  const std::string model_strings = Lower(model_info.product_name + " | " + model_info.file_description);
  if (!Has(model_strings, "dlss-g") && !Has(model_strings, "dlssg") && !Has(model_strings, "frame gen")) {
    c.verdict = DlssVerdict::kNotDlss;
    c.problem = "That nvngx_dlssg.dll isn't NVIDIA's frame generation file." + where;
    return c;
  }
  // Both signed by NVIDIA (Streamline and NGX load only NVIDIA-signed files).
  const DlssVerdict plugin_signed = NvidiaSignature(plugin, &c.detail);
  const DlssVerdict model_signed = NvidiaSignature(model, &c.detail);
  if (plugin_signed == DlssVerdict::kNotSigned || model_signed == DlssVerdict::kNotSigned) {
    c.verdict = DlssVerdict::kNotSigned;
    c.problem = "These files aren't signed by NVIDIA, or they were changed, so the game couldn't use "
                "them. Use the files from NVIDIA's own Streamline download.";
    return c;
  }
  c.verdict = plugin_signed == DlssVerdict::kOk && model_signed == DlssVerdict::kOk ? DlssVerdict::kOk
                                                                                    : DlssVerdict::kUnverified;
  return c;
#else
  c.verdict = DlssVerdict::kNotDll;
  c.problem = "Frame generation works on Windows only.";
  return c;
#endif
}

bool ImportDlssgFiles(const fs::path& picked, const fs::path& folder, std::string* error) {
  const fs::path from = picked.parent_path();
  // The model first: the plugin without it would be found and fail.
  return CopyInto(from / kDlssgModelName, folder, kDlssgModelName, error) &&
         CopyInto(from / kDlssgPluginName, folder, kDlssgPluginName, error);
}

bool RemoveDlssgFiles(const fs::path& folder, std::string* error) {
  std::error_code ec;
  for (const char* name : {kDlssgPluginName, kDlssgModelName}) {
    const fs::path dest = folder / name;
    if (fs::exists(dest, ec) && !fs::remove(dest, ec)) {
      *error = InUse(ec.value()) ? std::string(kInUse) : "Windows said: " + ec.message();
      return false;
    }
    fs::remove(folder / (std::string(name) + ".part"), ec);
  }
  if (fs::is_directory(folder, ec) && fs::is_empty(folder, ec)) fs::remove(folder, ec);
  return true;
}

bool DlssPossibleHere(std::string* why) {
#ifdef _WIN32
  IDXGIFactory1* factory = nullptr;
  if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) || !factory) {
    *why = "DLSS needs an NVIDIA GeForce RTX graphics card.";
    return false;
  }
  bool nvidia = false;
  IDXGIAdapter1* adapter = nullptr;
  for (UINT i = 0; !nvidia && factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
    DXGI_ADAPTER_DESC1 desc = {};
    if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
        desc.VendorId == 0x10DE) {
      nvidia = true;
    }
    adapter->Release();
  }
  factory->Release();
  if (!nvidia) *why = "DLSS needs an NVIDIA GeForce RTX graphics card.";
  return nvidia;
#elif defined(__linux__)
  // The graphics cards the kernel's DRM knows (card0, card1, ...): their PCI vendor id.
  bool nvidia = false;
  std::error_code ec;
  for (fs::directory_iterator it("/sys/class/drm", ec), end; !nvidia && !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().string();
    if (name.rfind("card", 0) != 0 || name.find('-') != std::string::npos) continue;  // not card0-DP-1
    std::ifstream vendor(it->path() / "device" / "vendor");
    std::string id;
    vendor >> id;
    nvidia = Lower(id) == "0x10de";
  }
  if (!nvidia) *why = "DLSS needs an NVIDIA GeForce RTX graphics card.";
  return nvidia;
#else
  *why = "DLSS works on Windows and Linux with an NVIDIA GeForce RTX graphics card only.";
  return false;
#endif
}

// --- Downloaded from NVIDIA's GitHub (see dlss_import.h) ----------------------------------------------------

const NvidiaFilePin* NvidiaDlssPinHere(DlssSystem system) {
  switch (system) {
    case DlssSystem::kWindows: return &kNvidiaDlssWindows;
    case DlssSystem::kLinux: return &kNvidiaDlssLinux;
    case DlssSystem::kOther: break;
  }
  return nullptr;
}

const char* NvidiaDownloadOutcomeName(NvidiaDownloadOutcome outcome) {
  switch (outcome) {
    case NvidiaDownloadOutcome::kAdded: return "added";
    case NvidiaDownloadOutcome::kCancelled: return "cancelled";
    case NvidiaDownloadOutcome::kOffline: return "offline";
    case NvidiaDownloadOutcome::kFailed: return "failed";
    case NvidiaDownloadOutcome::kWrongFile: return "wrong-file";
    case NvidiaDownloadOutcome::kNotSigned: return "not-signed";
    case NvidiaDownloadOutcome::kDisk: return "disk";
    case NvidiaDownloadOutcome::kCopyFailed: return "copy-failed";
    case NvidiaDownloadOutcome::kNotAvailable: return "not-available";
  }
  return "?";
}

bool NvidiaDownloadOffered(std::string_view installed, std::string_view pinned) {
  const DlssVersion have = ParseDlssVersion(installed), pin = ParseDlssVersion(pinned);
  if (!have.ok() || !pin.ok()) return true;
  if (have.major != pin.major) return have.major < pin.major;
  if (have.minor != pin.minor) return have.minor < pin.minor;
  return have.build < pin.build;
}

namespace {

// The download's working folder inside the DLSS folder: emptied first (a run cut short by a crash or a power cut
// leaves one), removed at the end however the download ends, and the DLSS folder too when this made it and it is
// still empty. So the folder holds only what it held before, or the added files.
class DownloadWork {
 public:
  explicit DownloadWork(const fs::path& folder) : folder_(folder), work_(folder / kNvidiaDownloadFolder) {
    std::error_code ec;
    existed_ = fs::exists(folder_, ec);
    fs::remove_all(work_, ec);
  }
  ~DownloadWork() {
    std::error_code ec;
    fs::remove_all(work_, ec);
    if (!existed_ && fs::is_directory(folder_, ec) && fs::is_empty(folder_, ec)) fs::remove(folder_, ec);
  }
  bool Make() {
    std::error_code ec;
    fs::create_directories(work_, ec);
    return !ec && fs::is_directory(work_, ec);
  }
  const fs::path& path() const { return work_; }

 private:
  fs::path folder_, work_;
  bool existed_ = false;
};

NvidiaDownloadOutcome FromStatus(DownloadStatus s) {
  switch (s) {
    case DownloadStatus::kOk: return NvidiaDownloadOutcome::kAdded;
    case DownloadStatus::kCancelled: return NvidiaDownloadOutcome::kCancelled;
    case DownloadStatus::kOffline: return NvidiaDownloadOutcome::kOffline;
    case DownloadStatus::kDisk: return NvidiaDownloadOutcome::kDisk;
    case DownloadStatus::kNotAvailable: return NvidiaDownloadOutcome::kNotAvailable;
    case DownloadStatus::kTooLarge: return NvidiaDownloadOutcome::kWrongFile;  // bigger than the pinned file
    default: return NvidiaDownloadOutcome::kFailed;
  }
}


std::string NvidiaMessage(NvidiaDownloadOutcome o, bool files, const std::string& copy_error) {
  const char* what = files ? "The downloaded files aren't" : "The downloaded file isn't";
  switch (o) {
    case NvidiaDownloadOutcome::kAdded:
    case NvidiaDownloadOutcome::kCancelled: return {};
    case NvidiaDownloadOutcome::kOffline:
      return "Setup couldn't reach NVIDIA's GitHub. Check your internet connection, then try again.";
    case NvidiaDownloadOutcome::kFailed:
      return files ? "The download from NVIDIA's GitHub didn't finish. Try again, or import the files yourself."
                   : "The download from NVIDIA's GitHub didn't finish. Try again, or import the file yourself.";
    case NvidiaDownloadOutcome::kWrongFile:
      return std::string(what) + (files ? " the ones Setup expects, so they weren't added. Try again, or import the "
                                          "files yourself."
                                        : " the one Setup expects, so it wasn't added. Try again, or import the file "
                                          "yourself.");
    case NvidiaDownloadOutcome::kNotSigned:
      return std::string(what) + (files ? " signed by NVIDIA, so they weren't added. Try again, or import the files "
                                          "yourself."
                                        : " signed by NVIDIA, so it wasn't added. Try again, or import the file "
                                          "yourself.");
    case NvidiaDownloadOutcome::kDisk:
      return "Setup couldn't save the download. Check there's free space on the drive, then try again.";
    case NvidiaDownloadOutcome::kCopyFailed:
      return (files ? "The frame generation files couldn't be added: " : "The DLSS file couldn't be added: ") +
             copy_error + ".";
    case NvidiaDownloadOutcome::kNotAvailable:
      return files ? "Setup can't download on this PC. Import the files yourself."
                   : "Setup can't download on this PC. Import the file yourself.";
  }
  return {};
}

NvidiaDownloadResult Ended(NvidiaDownloadOutcome o, bool files, std::string detail, uint64_t bytes,
                           const std::string& copy_error = {}) {
  NvidiaDownloadResult r;
  r.outcome = o;
  r.message = NvidiaMessage(o, files, copy_error);
  r.detail = std::move(detail);
  r.bytes = bytes;
  return r;
}

std::string Hosts(const std::vector<std::string>& hosts) {
  std::string s;
  for (const std::string& h : hosts) s += (s.empty() ? "" : " > ") + h;
  return s;
}

// The file's SHA-256 against its pin; detail gets both when they differ.
bool PinnedHash(const fs::path& file, const NvidiaFilePin& pin, std::string* detail) {
  const std::string got = Sha256File(file);
  if (got == pin.sha256) return true;
  *detail += std::string("; ") + pin.name + " sha256 " + (got.empty() ? std::string("unreadable") : got) + ", pinned " +
             pin.sha256;
  return false;
}

bool Cancelled(const std::atomic<bool>* cancel) { return cancel && cancel->load(); }

}  // namespace

NvidiaDownloadResult DownloadNvidiaDlss(const fs::path& folder, const NvidiaDownloadOptions& o) {
  const NvidiaFilePin* pin = o.dlss_pin ? o.dlss_pin : NvidiaDlssPinHere(o.system);
  if (!pin) return Ended(NvidiaDownloadOutcome::kNotAvailable, false, "no DLSS on this system", 0);
  DownloadWork work(folder);
  if (!work.Make()) return Ended(NvidiaDownloadOutcome::kDisk, false, "cannot make " + PathToUtf8(work.path()), 0);
  const fs::path file = work.path() / PathFromUtf8(pin->name);
  DownloadRequest q;
  q.url = pin->url;
  q.dest = file;
  q.max_bytes = pin->size;
  q.exact_size = true;
  q.cancel = o.cancel;
  q.progress = o.progress;
  q.transport = o.transport;
  q.any_first_host = o.any_first_host;
  const DownloadResult d = HttpsDownload(q);
  std::string detail = std::string(pin->url) + ": " + DownloadStatusName(d.status) +
                       (d.error.empty() ? std::string() : " (" + d.error + ")") + ", " + std::to_string(d.bytes) +
                       " bytes, hosts " + Hosts(d.hosts);
  if (d.status != DownloadStatus::kOk) return Ended(FromStatus(d.status), false, detail, d.bytes);
  if (o.tamper) o.tamper(file);
  if (!PinnedHash(file, *pin, &detail)) return Ended(NvidiaDownloadOutcome::kWrongFile, false, detail, d.bytes);
  // The importer's own checks and copy: a downloaded file ends as an imported one does.
  const DlssFileCheck c = CheckDlssFile(file, o.system);
  detail += "; " + c.detail;
  if (!c.usable()) {
    return Ended(c.verdict == DlssVerdict::kNotSigned ? NvidiaDownloadOutcome::kNotSigned : NvidiaDownloadOutcome::kWrongFile,
                 false, detail, d.bytes);
  }
  if (Cancelled(o.cancel)) return Ended(NvidiaDownloadOutcome::kCancelled, false, detail, d.bytes);
  std::string error;
  if (!ImportDlssFile(file, folder, &error, o.system)) {
    return Ended(NvidiaDownloadOutcome::kCopyFailed, false, detail + "; " + error, d.bytes, error);
  }
  return Ended(NvidiaDownloadOutcome::kAdded, false, detail, d.bytes);
}

NvidiaDownloadResult DownloadNvidiaDlssg(const fs::path& folder, const NvidiaDownloadOptions& o) {
  const NvidiaZipPin& zip = o.zip_pin ? *o.zip_pin : kNvidiaStreamlineZip;
  const NvidiaFilePin* pins[2] = {o.plugin_pin ? o.plugin_pin : &kNvidiaDlssgPlugin,
                                  o.model_pin ? o.model_pin : &kNvidiaDlssgModel};
#ifndef _WIN32
  if (!o.zip_pin) return Ended(NvidiaDownloadOutcome::kNotAvailable, true, "frame generation is Windows only", 0);
#endif
  DownloadWork work(folder);
  if (!work.Make()) return Ended(NvidiaDownloadOutcome::kDisk, true, "cannot make " + PathToUtf8(work.path()), 0);
  std::string detail = std::string(zip.url);
  uint64_t bytes = 0;
  // The two entries, out of the zip's bytes as they lie in a file of their own (an entry's local header, its data):
  // UnzipEntryTo reads them there, checking the CRC-32 the directory gives.
  const auto unzip = [&](const fs::path& from, const ZipEntry& e, uint64_t at, const NvidiaFilePin& pin,
                         std::string* why) {
    ZipEntry placed = e;
    placed.local_offset = at;
    return UnzipEntryTo(from, placed, work.path() / PathFromUtf8(pin.name), nullptr, {}, why);
  };
  const auto find = [&](const std::vector<ZipEntry>& entries, const NvidiaFilePin& pin) -> const ZipEntry* {
    for (const ZipEntry& e : entries) {
      if (e.name == pin.entry) return &e;
    }
    return nullptr;
  };

  bool have = false;
  if (!o.whole_zip) {
    // By ranges: the zip's directory (about 110 KB), then each entry's span.
    RangeReaderOptions ro;
    ro.url = zip.url;
    ro.total = zip.size;
    ro.cancel = o.cancel;
    ro.transport = o.transport;
    ro.any_first_host = o.any_first_host;
    HttpsRangeReader reader(ro);
    std::vector<ZipEntry> entries;
    ZipDirectoryInfo info;
    std::map<std::string, ZipSpan> spans;
    DownloadStatus s = DownloadStatus::kOk;
    std::string why;
    const bool listed = ReadRemoteZipDirectory(reader, zip.size, entries, info, spans, s, why);
    const auto transfer_end = [&](DownloadStatus st, const std::string& w) {
      detail += std::string(": ranges ") + DownloadStatusName(st) + " (" + w + "), hosts " + Hosts(reader.hosts());
      return Ended(FromStatus(st), true, detail, reader.bytes());
    };
    // A server that won't send ranges (or a file that changed under them) gets the whole zip below; anything else on
    // the way ends here.
    const auto whole_instead = [](DownloadStatus st) {
      return st == DownloadStatus::kNoRange || st == DownloadStatus::kChanged;
    };
    if (!listed && s != DownloadStatus::kOk && !whole_instead(s)) return transfer_end(s, why);
    if (!listed) {
      detail += "; ranges: " + why + ", the whole zip instead";
    } else {
      uint64_t total = 0;
      const ZipEntry* found[2] = {find(entries, *pins[0]), find(entries, *pins[1])};
      for (int i = 0; i < 2; ++i) {
        if (!found[i] || found[i]->size != pins[i]->size) {
          detail += std::string("; the zip has no ") + pins[i]->entry + " of the pinned size";
          return Ended(NvidiaDownloadOutcome::kWrongFile, true, detail, reader.bytes());
        }
        total += spans[found[i]->name].size;
      }
      bool whole = false;
      uint64_t done = 0;
      for (int i = 0; i < 2 && !whole; ++i) {
        const ZipSpan span = spans[found[i]->name];
        const fs::path part = work.path() / PathFromUtf8(std::string(pins[i]->name) + ".zipentry");
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        bool written = bool(out);
        s = reader.Read(span.offset, span.size, [&](const void* p, size_t n) {
          out.write(static_cast<const char*>(p), std::streamsize(n));
          if (!out) {
            written = false;
            return false;
          }
          done += n;
          if (o.progress) o.progress(done, total);
          return true;
        }, &why);
        out.close();
        if (!written || !out) return Ended(NvidiaDownloadOutcome::kDisk, true, detail + "; cannot write " + PathToUtf8(part), reader.bytes());
        if (s != DownloadStatus::kOk) {
          if (!whole_instead(s)) return transfer_end(s, why);
          detail += std::string("; ranges ") + DownloadStatusName(s) + " (" + why + "), the whole zip instead";
          whole = true;
          break;
        }
        std::string unzip_why;
        if (!unzip(part, *found[i], 0, *pins[i], &unzip_why)) {
          detail += "; " + unzip_why;
          return Ended(NvidiaDownloadOutcome::kWrongFile, true, detail, reader.bytes());
        }
        std::error_code ec;
        fs::remove(part, ec);
      }
      bytes = reader.bytes();
      if (!whole) {
        detail += "; ranges, " + std::to_string(reader.requests()) + " requests, hosts " + Hosts(reader.hosts());
        have = true;
      }
    }
    bytes = reader.bytes();
  }
  if (!have) {
    // The whole zip, its own hash checked, then the two entries out of it; the zip goes with the working folder.
    const fs::path file = work.path() / "streamline.zip";
    DownloadRequest q;
    q.url = zip.url;
    q.dest = file;
    q.max_bytes = zip.size;
    q.exact_size = true;
    q.cancel = o.cancel;
    q.progress = o.progress;
    q.transport = o.transport;
    q.any_first_host = o.any_first_host;
    const DownloadResult d = HttpsDownload(q);
    bytes += d.bytes;
    detail += std::string("; whole zip ") + DownloadStatusName(d.status) + (d.error.empty() ? std::string() : " (" + d.error + ")") +
              ", " + std::to_string(d.bytes) + " bytes, hosts " + Hosts(d.hosts);
    if (d.status != DownloadStatus::kOk) return Ended(FromStatus(d.status), true, detail, bytes);
    const std::string got = Sha256File(file);
    if (got != zip.sha256) {
      detail += "; zip sha256 " + got + ", pinned " + zip.sha256;
      return Ended(NvidiaDownloadOutcome::kWrongFile, true, detail, bytes);
    }
    std::vector<ZipEntry> entries;
    std::string why;
    if (!ReadZipDirectory(file, entries, &why)) return Ended(NvidiaDownloadOutcome::kWrongFile, true, detail + "; " + why, bytes);
    for (const NvidiaFilePin* pin : pins) {
      const ZipEntry* e = find(entries, *pin);
      if (!e || e->size != pin->size || !unzip(file, *e, e->local_offset, *pin, &why)) {
        detail += std::string("; ") + pin->entry + ": " + (e ? why : std::string("not in the zip"));
        return Ended(NvidiaDownloadOutcome::kWrongFile, true, detail, bytes);
      }
    }
    std::error_code ec;
    fs::remove(file, ec);
  }
  for (const NvidiaFilePin* pin : pins) {
    if (o.tamper) o.tamper(work.path() / PathFromUtf8(pin->name));
  }
  bool hashes = true;
  for (const NvidiaFilePin* pin : pins) hashes = PinnedHash(work.path() / PathFromUtf8(pin->name), *pin, &detail) && hashes;
  if (!hashes) return Ended(NvidiaDownloadOutcome::kWrongFile, true, detail, bytes);
  // The importer's own checks and copy.
  const DlssgFilesCheck c = CheckDlssgFiles(work.path() / kDlssgPluginName);
  detail += "; " + c.detail;
  if (!c.usable()) {
    return Ended(c.verdict == DlssVerdict::kNotSigned ? NvidiaDownloadOutcome::kNotSigned : NvidiaDownloadOutcome::kWrongFile,
                 true, detail, bytes);
  }
  if (Cancelled(o.cancel)) return Ended(NvidiaDownloadOutcome::kCancelled, true, detail, bytes);
  std::string error;
  if (!ImportDlssgFiles(work.path() / kDlssgPluginName, folder, &error)) {
    return Ended(NvidiaDownloadOutcome::kCopyFailed, true, detail + "; " + error, bytes, error);
  }
  return Ended(NvidiaDownloadOutcome::kAdded, true, detail, bytes);
}

}  // namespace fm4setup
