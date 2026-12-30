// Whether this PC is connected to the internet, as the system itself already knows it: nothing is sent, looked up or
// probed. Asked before the game's version check, so a PC that is offline makes no request at all.
#pragma once

#include <string>
#include <string_view>

namespace fm4setup {

enum class OnlineState {
  kUnknown,  // the system can't say
  kOffline,  // no connection, or one that doesn't reach the internet (a sign-in page still to be passed)
  kOnline,
};

// Windows: the network state the system keeps (GetNetworkConnectivityHint, Windows 10 2004 and later; unknown before
// it). Linux: NetworkManager's state when it runs, over the system's libdbus loaded at run time, and whether there is
// a default route. how: what was seen, for the log. Never throws; it can take as long as the system takes to answer.
OnlineState SystemOnline(std::string* how);

// The parts of the Linux answer, apart for the tests.
// NetworkManager's state() (0 unknown, 10 asleep ... 40 connecting, 50 / 60 connected without internet, 70 connected),
// or -1 without one; route: 1 there is a default route, 0 there is none, -1 not known.
OnlineState JudgeLinuxOnline(int network_manager_state, int route);
// Whether a default route is up in the text of /proc/net/route (IPv4) or /proc/net/ipv6_route.
bool HasDefaultRoute4(std::string_view proc_net_route);
bool HasDefaultRoute6(std::string_view proc_net_ipv6_route);

}  // namespace fm4setup