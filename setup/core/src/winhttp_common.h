// FM4ever Setup: what every WinHTTP request of setup shares (inside the core only; Windows only).
#pragma once

#ifdef _WIN32

#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>

namespace fm4setup {

inline std::wstring WinHttpWide(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(n > 0 ? n : 0), L'\0');
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
  return w;
}

// The WinHTTP errors a request meets most, in words (for the log; the player never sees them).
inline std::string WinHttpError(const char* step, DWORD code) {
  const char* what = "";
  switch (code) {
    case ERROR_WINHTTP_NAME_NOT_RESOLVED: what = " (the name could not be resolved: offline, or no such host)"; break;
    case ERROR_WINHTTP_TIMEOUT: what = " (timed out)"; break;
    case ERROR_WINHTTP_CANNOT_CONNECT: what = " (could not connect)"; break;
    case ERROR_WINHTTP_CONNECTION_ERROR: what = " (the connection was reset)"; break;
    case ERROR_WINHTTP_SECURE_FAILURE: what = " (the secure connection failed: certificate)"; break;
    case ERROR_WINHTTP_UNRECOGNIZED_SCHEME: what = " (not an https address)"; break;
    case ERROR_WINHTTP_INVALID_URL: what = " (not a valid address)"; break;
    default: break;
  }
  return std::string(step) + " failed: WinHTTP error " + std::to_string(code) + what;
}

// A session on the system's proxy settings (Windows 8.1+), else WinHTTP's own default. flags: 0 or WINHTTP_FLAG_ASYNC.
inline HINTERNET OpenWinHttpSession(const std::string& user_agent, DWORD flags) {
  const std::wstring agent = WinHttpWide(user_agent);
  HINTERNET session = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                  WINHTTP_NO_PROXY_BYPASS, flags);
  if (!session) {
    session = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                          WINHTTP_NO_PROXY_BYPASS, flags);
  }
  return session;
}

// Nothing beyond the request: no cookies kept or sent, never the Windows sign-in.
inline void KeepRequestAnonymous(HINTERNET request) {
  DWORD features = WINHTTP_DISABLE_COOKIES;
  WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &features, sizeof(features));
  DWORD logon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
  WinHttpSetOption(request, WINHTTP_OPTION_AUTOLOGON_POLICY, &logon, sizeof(logon));
}

}  // namespace fm4setup

#endif  // _WIN32
