// Whether this PC is connected to the internet, from the system's own state (online.h).
#include "fm4setup/online.h"

#include <cstdint>
#include <exception>
#include <fstream>
#include <iterator>
#include <sstream>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#elif defined(__linux__)
#include <dlfcn.h>
#endif

namespace fm4setup {

OnlineState JudgeLinuxOnline(int nm, int route) {
  if (nm == 70) return OnlineState::kOnline;
  if (nm == 50 || nm == 60) return OnlineState::kOffline;  // a local network only, or no way out of it
  if (route == 0) return OnlineState::kOffline;            // nothing leads anywhere, whoever runs the network
  // A route NetworkManager doesn't know of (it may run beside whatever set the network up): not certain either way.
  return OnlineState::kUnknown;
}

bool HasDefaultRoute4(std::string_view text) {
  // Iface Destination Gateway Flags RefCnt Use Metric Mask MTU Window IRTT; the numbers in hex.
  std::istringstream lines{std::string(text)};
  std::string line;
  while (std::getline(lines, line)) {
    std::istringstream row(line);
    std::string iface, destination, gateway, flags, refcnt, use, metric, mask;
    if (!(row >> iface >> destination >> gateway >> flags >> refcnt >> use >> metric >> mask)) continue;
    if (destination != "00000000" || mask != "00000000") continue;
    unsigned bits = 0;
    std::istringstream hex(flags);
    if (!(hex >> std::hex >> bits)) continue;
    if ((bits & 0x1) && !(bits & 0x200)) return true;  // up, and not a "reject" entry
  }
  return false;
}

bool HasDefaultRoute6(std::string_view text) {
  // Destination, its prefix length, source, its prefix length, next hop, metric, refcnt, use, flags, device.
  std::istringstream lines{std::string(text)};
  std::string line;
  while (std::getline(lines, line)) {
    std::istringstream row(line);
    std::string destination, length, source, source_length, hop, metric, refcnt, use, flags, device;
    if (!(row >> destination >> length >> source >> source_length >> hop >> metric >> refcnt >> use >> flags >> device)) continue;
    if (destination != std::string(32, '0') || length != "00" || device == "lo") continue;
    unsigned bits = 0;
    std::istringstream hex(flags);
    if (!(hex >> std::hex >> bits)) continue;
    if ((bits & 0x1) && !(bits & 0x200)) return true;
  }
  return false;
}

#ifdef _WIN32

OnlineState SystemOnline(std::string* how) {
  const auto say = [&](std::string text, OnlineState state) {
    if (how) *how = std::move(text);
    return state;
  };
  // Looked up at run time: Windows 10 before version 2004 doesn't have it.
  const HMODULE module = LoadLibraryExW(L"iphlpapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  using HintFunction = NETIO_STATUS(NETIOAPI_API_*)(NL_NETWORK_CONNECTIVITY_HINT*);
  const auto hint = module ? reinterpret_cast<HintFunction>(reinterpret_cast<void*>(GetProcAddress(module, "GetNetworkConnectivityHint"))) : nullptr;
  if (!hint) return say("Windows can't say (before version 2004)", OnlineState::kUnknown);
  NL_NETWORK_CONNECTIVITY_HINT state = {};
  if (hint(&state) != NO_ERROR) return say("Windows didn't say", OnlineState::kUnknown);
  switch (state.ConnectivityLevel) {
    case NetworkConnectivityLevelHintNone: return say("Windows: no connection", OnlineState::kOffline);
    case NetworkConnectivityLevelHintLocalAccess: return say("Windows: a local network without internet", OnlineState::kOffline);
    case NetworkConnectivityLevelHintConstrainedInternetAccess: return say("Windows: limited internet (a sign-in page?)", OnlineState::kOffline);
    case NetworkConnectivityLevelHintInternetAccess: return say("Windows: connected", OnlineState::kOnline);
    default: return say("Windows isn't sure", OnlineState::kUnknown);
  }
}

#elif defined(__linux__)

namespace {

// libdbus-1's few functions used (dbus/dbus.h, stable since 1.0), loaded at run time.
struct DBusErrorAbi {
  const char* name = nullptr;
  const char* message = nullptr;
  unsigned int bits = 0;
  void* padding = nullptr;
};

// NetworkManager's state(), or -1. At most half a second for its answer. A connection of its own (never the shared one
// another library may use), told not to end the process if the bus goes away.
int NetworkManagerState() {
  void* lib = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);  // never unloaded
  if (!lib) return -1;
  int (*threads_init)() = nullptr;
  void (*error_init)(DBusErrorAbi*) = nullptr;
  void (*error_free)(DBusErrorAbi*) = nullptr;
  void* (*bus_get_private)(int, DBusErrorAbi*) = nullptr;
  void (*set_exit)(void*, unsigned) = nullptr;
  void* (*new_call)(const char*, const char*, const char*, const char*) = nullptr;
  void (*set_auto_start)(void*, unsigned) = nullptr;
  void* (*send_and_block)(void*, void*, int, DBusErrorAbi*) = nullptr;
  unsigned (*iter_init)(void*, void*) = nullptr;
  int (*iter_type)(void*) = nullptr;
  void (*iter_basic)(void*, void*) = nullptr;
  void (*message_unref)(void*) = nullptr;
  void (*connection_close)(void*) = nullptr;
  void (*connection_unref)(void*) = nullptr;
  const auto get = [&](auto& fn, const char* name) {
    fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(lib, name));
    return fn != nullptr;
  };
  if (!get(threads_init, "dbus_threads_init_default") || !get(error_init, "dbus_error_init") || !get(error_free, "dbus_error_free") ||
      !get(bus_get_private, "dbus_bus_get_private") || !get(set_exit, "dbus_connection_set_exit_on_disconnect") ||
      !get(new_call, "dbus_message_new_method_call") || !get(set_auto_start, "dbus_message_set_auto_start") ||
      !get(send_and_block, "dbus_connection_send_with_reply_and_block") || !get(iter_init, "dbus_message_iter_init") ||
      !get(iter_type, "dbus_message_iter_get_arg_type") || !get(iter_basic, "dbus_message_iter_get_basic") ||
      !get(message_unref, "dbus_message_unref") || !get(connection_close, "dbus_connection_close") ||
      !get(connection_unref, "dbus_connection_unref")) {
    return -1;
  }
  if (!threads_init()) return -1;
  DBusErrorAbi error;
  error_init(&error);
  void* bus = bus_get_private(1 /* DBUS_BUS_SYSTEM */, &error);
  error_free(&error);
  if (!bus) return -1;
  set_exit(bus, 0);
  int state = -1;
  if (void* call = new_call("org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager", "org.freedesktop.NetworkManager", "state")) {
    set_auto_start(call, 0);
    if (void* reply = send_and_block(bus, call, 500, &error)) {
      // DBusMessageIter: 14 pointers' worth on every ABI so far; twice that is given.
      alignas(16) unsigned char iter[256] = {};
      if (iter_init(reply, iter) && iter_type(iter) == 'u') {
        uint32_t value = 0;
        iter_basic(iter, &value);
        state = int(value);
      }
      message_unref(reply);
    }
    error_free(&error);
    message_unref(call);
  }
  connection_close(bus);
  connection_unref(bus);
  return state;
}

// The file's text; false when it can't be read.
bool ReadProc(const char* path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  out.assign(std::istreambuf_iterator<char>(in), {});
  return true;
}

int DefaultRoute() {
  std::string v4, v6;
  const bool have4 = ReadProc("/proc/net/route", v4), have6 = ReadProc("/proc/net/ipv6_route", v6);
  if ((have4 && HasDefaultRoute4(v4)) || (have6 && HasDefaultRoute6(v6))) return 1;
  return have4 ? 0 : -1;
}

}  // namespace

OnlineState SystemOnline(std::string* how) {
  try {
    const int route = DefaultRoute();
    const int nm = NetworkManagerState();
    if (how) {
      *how = "NetworkManager " + (nm < 0 ? std::string("not there") : "state " + std::to_string(nm)) +
             (route < 0 ? ", routes not readable" : route ? ", a default route" : ", no default route");
    }
    return JudgeLinuxOnline(nm, route);
  } catch (const std::exception&) {
    return OnlineState::kUnknown;
  }
}

#else

OnlineState SystemOnline(std::string* how) {
  if (how) *how = "not asked on this system";
  return OnlineState::kUnknown;
}

#endif

}  // namespace fm4setup