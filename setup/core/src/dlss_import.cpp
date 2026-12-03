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
#include "fm4setup/install_layout.h"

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

DlssFileCheck CheckDlssFile(const fs::path& file) {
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
#elif defined(__linux__)
  return CheckDlssLinuxFile(file);
#else
  c.verdict = DlssVerdict::kNotDll;
  c.problem = "DLSS works on Windows and Linux only.";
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

fs::path InstalledDlssFile(const fs::path& folder) {
#ifdef _WIN32
  std::error_code ec;
  const fs::path file = folder / kDlssFileName;
  return fs::is_regular_file(file, ec) ? file : fs::path();
#else
  return DlssLinuxLibrary(folder);
#endif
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

bool ImportDlssFile(const fs::path& file, const fs::path& folder, std::string* error) {
#ifndef _WIN32
  return ImportDlssLinuxFile(file, folder, error);
#endif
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

bool RemoveDlssFile(const fs::path& folder, std::string* error) {
#ifndef _WIN32
  return RemoveDlssLinuxFiles(folder, error);
#endif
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

}  // namespace fm4setup
