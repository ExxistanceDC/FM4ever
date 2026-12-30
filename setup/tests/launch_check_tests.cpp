// Checks of the game's version check (fm4setup/launch_check.h), what it keeps for the notice (update_record.h) and the
// connection check before it (online.h). No network: the servers are made up (fake_https.h).
//
//   fm4ever_launch_check_tests <scratch folder> [quit <case>]
//
//   fm4ever_launch_check_tests <install folder> answer <on|off|ask>
//
// "answer" gives Setup's update question that answer in the install at that folder, by Setup's own steps (the layout,
// its notes read, changed and written): for a run of the game after it. "quit <case>" starts the check with that case and ends the process at once, as the game's close does; the run
// without it starts itself that way for each case and times it. The last tests ask 127.0.0.1 through the system's
// real HTTPS: servers of this program's own, on this PC only.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "fake_https.h"
#include "fm4setup/launch_check.h"
#include "fm4setup/layout.h"
#include "fm4setup/setup_notes.h"
#include "fm4setup/update_check.h"
#include "fm4setup/update_record.h"

namespace fs = std::filesystem;
using namespace fm4setup;
using Clock = std::chrono::steady_clock;

static int g_failed = 0;

static void Check(bool ok, const std::string& what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  std::fflush(stdout);
  if (!ok) ++g_failed;
}

static int Ms(Clock::time_point since) {
  return int(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count());
}

static void Put(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

constexpr int64_t kNow = 1798000000;

// A user folder of its own for each test.
static fs::path g_scratch;
static fs::path User(const std::string& name, const std::string& notes = "text_size=normal\nupdate_check=on\n") {
  const fs::path user = g_scratch / name;
  std::error_code ec;
  fs::remove_all(user, ec);
  fs::create_directories(user);
  if (!notes.empty()) Put(user / kSetupNotesFile, notes);
  return user;
}

static LaunchCheckOptions Options(const fs::path& user, const std::string& server, OnlineState online = OnlineState::kOnline,
                                  std::atomic<int>* made = nullptr) {
  LaunchCheckOptions o;
  o.user = user;
  o.current_version = "0.8.0";
  o.total_ms = 700;
  o.online_ms = 200;
  o.now = [] { return kNow; };
  o.online = [online](std::string* how) {
    *how = "made up";
    return online;
  };
  o.transport = [server, made](std::string*) {
    if (made) ++*made;
    return std::make_unique<fake_https::Server>(server);
  };
  return o;
}

// The finished result, or null after `most_ms`.
static const LaunchCheckResult* Await(const std::shared_ptr<const LaunchCheckRun>& run, int most_ms) {
  const auto from = Clock::now();
  while (run && !run->Result() && Ms(from) < most_ms) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  return run ? run->Result() : nullptr;
}

static void RecordTests() {
  UpdateRecord r;
  const std::string good = FormatUpdateRecord({"1.0.6", kNow});
  Check(ParseUpdateRecord(good, kNow, &r) && r.version == "1.0.6" && r.checked == kNow, "record: written and read back");
  Check(ParseUpdateRecord("form=1\r\nversion=0.7.9.1\r\nchecked=5\r\nlater=thing\r\n", kNow, &r) && r.version == "0.7.9.1",
        "record: four parts, CRLF and an unknown line");
  Check(ParseUpdateRecord(FormatUpdateRecord({"1.0", kNow + 3600}), kNow, &r), "record: an hour ahead (a clock set back a little) is read");
  const std::map<std::string, std::string> bad = {
      {"empty", ""},
      {"no form", "version=1.0.6\nchecked=5\n"},
      {"a later form", "form=2\nversion=1.0.6\nchecked=5\n"},
      {"no version", "form=1\nchecked=5\n"},
      {"a word for a version", "form=1\nversion=latest\nchecked=5\n"},
      {"a v before it", "form=1\nversion=v1.0.6\nchecked=5\n"},
      {"a version with a suffix", "form=1\nversion=1.0.6-beta\nchecked=5\n"},
      {"no time", "form=1\nversion=1.0.6\n"},
      {"a negative time", "form=1\nversion=1.0.6\nchecked=-5\n"},
      {"a time far ahead", FormatUpdateRecord({"1.0.6", kNow + 3 * 24 * 3600})},
      {"a time too long to read", "form=1\nversion=1.0.6\nchecked=99999999999999999999\n"},
      {"zeros", std::string(200, '\0')},
      {"half a line", good.substr(0, 14)},
  };
  for (const auto& [what, text] : bad) Check(!ParseUpdateRecord(text, kNow, &r), "record: not read: " + what);

  const fs::path user = User("record");
  Check(!LoadUpdateRecord(user, kNow, &r), "record: no file");
  Check(SaveUpdateRecord(user, {"1.0.6", kNow}) && LoadUpdateRecord(user, kNow, &r) && r.version == "1.0.6", "record: saved and loaded");
  Check(!SaveUpdateRecord(user, {"nonsense", kNow}) && LoadUpdateRecord(user, kNow, &r) && r.version == "1.0.6",
        "record: something that isn't a version is never saved");
  Put(user / kUpdateRecordFile, std::string(1 << 20, 'x'));
  Check(!LoadUpdateRecord(user, kNow, &r), "record: a huge file is not read");
  Check(!SaveUpdateRecord(g_scratch / "no such folder", {"1.0.6", kNow}), "record: a folder that isn't there: false, nothing thrown");
  Check(LoadShownVersion(user).empty() && SaveShownVersion(user, "1.0.6") && LoadShownVersion(user) == "1.0.6", "shown: saved and loaded");
  Put(user / kUpdateShownFile, "version=garbage\n");
  Check(LoadShownVersion(user).empty(), "shown: garbage counts as none");
}

static void RuleTests() {
  const auto choice = [](const std::string& text) {
    const fs::path user = User("rule", text);
    return LoadUpdateChoice(user);
  };
  Check(choice("text_size=large\nupdate_check=on\nhomespace_off=x\n").yes, "answer: yes");
  Check(!choice("update_check=off\n").yes && !choice("text_size=large\n").yes && !choice("").yes && !choice("update_check=\n").yes &&
            !choice("update_check=ON\n").yes,
        "answer: no, never asked, empty and anything else are no");
  Check(!choice("text_size=normal\nupdate_check=o").yes && !choice("text_size=normal\nupdate_che").yes &&
            !choice(std::string(300, '\0')).yes && !choice(std::string(1 << 20, 'x') + "\nupdate_check=on\n").yes,
        "answer: half written, zeros and a file that can't be its own are no");
  Check(!choice("update_check=on\nupdate_check=off\n").yes, "answer: two answers: the last counts");
  {
    SetupNotes n;
    n.large_text = n.profile_later = true;
    n.update_check = SetupNotes::UpdateCheck::kOn;
    n.update_dismissed = "0.7.9";
    n.homespace_off = {"long-hall", "studio"};
    const std::string text = FormatSetupNotes(n);
    const SetupNotes back = ParseSetupNotes(text);
    Check(text == "text_size=large\nprofile=later\nupdate_check=on\nupdate_dismissed=0.7.9\nhomespace_off=long-hall\nhomespace_off=studio\n" &&
              FormatSetupNotes(back) == text && FormatSetupNotes({}) == "text_size=normal\n",
          "notes: written as Setup always wrote them, and read back whole");
  }
  const UpdateChoice yes{true, {}};
  const auto tell = [&](const std::string& latest, const std::string& current, const std::string& shown = {}, UpdateChoice c = {true, {}}) {
    return VersionToTell(c, {latest, kNow}, current, shown);
  };
  Check(tell("0.8.1", "0.8.0") == "0.8.1", "rule: a newer version is told");
  Check(tell("0.8.0", "0.8.0").empty() && tell("0.7.9", "0.8.0").empty(), "rule: the same and an older one are not");
  Check(tell("0.8.0.1", "0.8.0") == "0.8.0.1" && tell("0.8.1", "0.8.0.1") == "0.8.1" && tell("0.8.0", "0.8.0.1").empty(), "rule: four parts");
  Check(tell("0.10.0", "0.9.0") == "0.10.0" && tell("1.0", "1.0.0").empty(), "rule: numbers, not text");
  Check(tell("0.8.1", "0.8.0", "0.8.1").empty(), "rule: once for each version");
  Check(tell("0.8.2", "0.8.0", "0.8.1") == "0.8.2", "rule: the next version is told again");
  Check(tell("0.8.1", "0.8.0", "0.8.2").empty(), "rule: not one below what was already told (a release taken back)");
  Check(tell("0.8.1", "0.8.0", {}, {false, {}}).empty(), "rule: nothing without a yes");
  Check(tell("0.8.1", "0.8.0", {}, {true, "0.8.1"}).empty() && tell("0.8.2", "0.8.0", {}, {true, "0.8.1"}) == "0.8.2",
        "rule: a card closed in Setup counts as told, for that version only");
  Check(tell("0.8.1", "not a version").empty() && tell("", "0.8.0").empty(), "rule: what can't be compared is not told");
}

static void OnlineTests() {
  using S = OnlineState;
  Check(JudgeLinuxOnline(70, 1) == S::kOnline && JudgeLinuxOnline(70, -1) == S::kOnline, "linux: NetworkManager says connected");
  Check(JudgeLinuxOnline(60, 1) == S::kOffline && JudgeLinuxOnline(50, 1) == S::kOffline, "linux: connected without internet (a sign-in page)");
  Check(JudgeLinuxOnline(20, 0) == S::kOffline && JudgeLinuxOnline(40, 0) == S::kOffline && JudgeLinuxOnline(-1, 0) == S::kOffline,
        "linux: no route: offline, with or without NetworkManager");
  Check(JudgeLinuxOnline(-1, 1) == S::kUnknown && JudgeLinuxOnline(20, 1) == S::kUnknown && JudgeLinuxOnline(-1, -1) == S::kUnknown &&
            JudgeLinuxOnline(0, 1) == S::kUnknown,
        "linux: a route NetworkManager doesn't know of, or nothing known: not certain");
  const std::string head = "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n";
  Check(HasDefaultRoute4(head + "wlan0\t00000000\t0102A8C0\t0003\t0\t0\t600\t00000000\t0\t0\t0\n"), "linux: an IPv4 default route");
  Check(!HasDefaultRoute4(head + "wlan0\t0002A8C0\t00000000\t0001\t0\t0\t600\t00FFFFFF\t0\t0\t0\n") && !HasDefaultRoute4(head) &&
            !HasDefaultRoute4("") && !HasDefaultRoute4("wlan0 00000000 zz") &&
            !HasDefaultRoute4(head + "wlan0\t00000000\t0102A8C0\t0002\t0\t0\t600\t00000000\t0\t0\t0\n"),
        "linux: a local network only, nothing, garbage, and a route that is down");
  const std::string zero(32, '0');
  Check(HasDefaultRoute6(zero + " 00 " + zero + " 00 fe800000000000000000000000000001 00000400 00000001 00000000 00000003 wlan0\n") &&
            !HasDefaultRoute6(zero + " 00 " + zero + " 00 " + zero + " ffffffff 00000001 00000000 00200200 lo\n") && !HasDefaultRoute6("x"),
        "linux: an IPv6 default route, not the loopback's reject entry");
  std::string how;
  const auto from = Clock::now();
  const OnlineState here = SystemOnline(&how);
  Check(Ms(from) < 1000 && !how.empty(), "online: this PC, asked in " + std::to_string(Ms(from)) + " ms: " + how + (here == S::kOffline ? " (offline)" : ""));
}

// Setup's own steps for the answer, in the install at `exe_dir`: where its layout says, the other notes kept.
static fs::path Answer(const fs::path& exe_dir, const std::string& answer) {
  const Layout layout = ResolveLayout(exe_dir);
  SetupNotes notes = LoadSetupNotes(layout.paths.user);
  notes.update_check = answer == "on" ? SetupNotes::UpdateCheck::kOn : answer == "off" ? SetupNotes::UpdateCheck::kOff : SetupNotes::UpdateCheck::kUnasked;
  return SaveSetupNotes(layout.paths.user, notes) ? layout.paths.user : fs::path();
}

// Unchecked in Setup, then the next launches, in a portable and a normal install.
static void AnswerTests() {
#ifdef _WIN32
  _putenv_s("LOCALAPPDATA", (g_scratch / "local").string().c_str());
#else
  setenv("XDG_DATA_HOME", (g_scratch / "local").string().c_str(), 1);
#endif
  for (const bool portable : {true, false}) {
    const std::string what = portable ? "portable install: " : "normal install: ";
    const fs::path exe_dir = g_scratch / (portable ? "portable" : "normal");
    std::error_code ec;
    fs::remove_all(exe_dir, ec);
    fs::remove_all(g_scratch / "local", ec);
    fs::create_directories(exe_dir);
    if (portable) Put(exe_dir / kPortableMarker, "");
    // Where the game looks (install_layout.h, as fm4's install_paths.h UserDataRoot takes it).
    const fs::path game = DefaultInstallPaths(exe_dir).user;
    Check(Answer(exe_dir, "on") == game && (portable ? game == exe_dir / "user" : game == g_scratch / "local" / "FM4ever" / "user"),
          what + "Setup writes the answer where the game reads it: " + PathToUtf8(game.lexically_relative(g_scratch)));
    std::atomic<int> made{0}, asked{0};
    const auto launch = [&] {
      LaunchCheckOptions o = Options(game, "answer:v0.8.1", OnlineState::kOnline, &made);
      o.online = [&](std::string*) {
        ++asked;
        return OnlineState::kOnline;
      };
      const auto run = StartLaunchCheck(o);
      const LaunchCheckResult* r = Await(run, 1000);
      return r ? *r : LaunchCheckResult{};
    };
    LaunchCheckResult r = launch();
    Check(r.end == LaunchCheckEnd::kAnswered && r.tell == "0.8.1" && made == 1 && asked == 1, what + "checked: the game asks and tells");
    Answer(exe_dir, "off");
    r = launch();
    Check(r.end == LaunchCheckEnd::kNotWanted && r.tell.empty() && r.requests == 0 && made == 1 && asked == 1 && fs::exists(game / kUpdateRecordFile),
          what + "unchecked: no request, no connection check, and nothing told from the older record");
    Answer(exe_dir, "ask");
    r = launch();
    Check(r.end == LaunchCheckEnd::kNotWanted && made == 1 && asked == 1, what + "never answered: the same");
    Answer(exe_dir, "on");
    r = launch();
    Check(r.end == LaunchCheckEnd::kAnswered && r.tell == "0.8.1" && made == 2, what + "checked again: it works again");
    // Unchecked while a check is running: that launch's check was started under the yes and tells nothing once the
    // answer is no.
    LaunchCheckOptions o = Options(game, "silent");
    const auto run = StartLaunchCheck(o);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    Answer(exe_dir, "off");
    const LaunchCheckResult* late = Await(run, 2000);
    Check(late && late->tell.empty(), what + "unchecked while the game is checking: nothing is told");
  }
}

static void CheckTests() {
  using E = LaunchCheckEnd;
  struct Case {
    const char* server;
    E end;
    const char* tell;
    int least_ms, most_ms;
  };
  // The limit is 700 ms here; 10 s in the game.
  const Case cases[] = {
      {"answer:v0.8.1", E::kAnswered, "0.8.1", 0, 300},
      {"answer:v0.8.0.1", E::kAnswered, "0.8.0.1", 0, 300},
      {"answer:v0.8.0", E::kAnswered, "", 0, 300},
      {"answer:v0.7.9", E::kAnswered, "", 0, 300},
      {"answer:v0.9.0-rc1", E::kNoAnswer, "", 0, 300},
      {"status:403", E::kNoAnswer, "", 0, 300},
      {"status:429", E::kNoAnswer, "", 0, 300},
      {"status:404", E::kNoAnswer, "", 0, 300},
      {"status:500", E::kNoAnswer, "", 0, 300},
      {"portal", E::kNoAnswer, "", 0, 300},
      {"redirect", E::kNoAnswer, "", 0, 300},
      {"garbage", E::kNoAnswer, "", 0, 300},
      {"huge", E::kNoAnswer, "", 0, 600},
      {"cut", E::kNoAnswer, "", 0, 300},
      {"tls", E::kNoAnswer, "", 0, 300},
      {"offline", E::kNoAnswer, "", 0, 300},
      {"broken", E::kNoAnswer, "", 0, 300},
      {"silent", E::kTimedOut, "", 600, 1000},
      {"drip", E::kTimedOut, "", 600, 1000},
      {"lost", E::kTimedOut, "", 600, 1000},
      {"stuck", E::kTimedOut, "", 600, 1000},
  };
  for (const Case& c : cases) {
    const fs::path user = User("case");
    const auto from = Clock::now();
    const auto run = StartLaunchCheck(Options(user, c.server));
    const double start_ms = std::chrono::duration<double, std::milli>(Clock::now() - from).count();
    const LaunchCheckResult* r = Await(run, 3000);
    // Whether the limit's thread or the request's own end comes first at the limit is chance: both are "no answer".
    const bool end_ok = r && (r->end == c.end || (c.end == E::kTimedOut && r->end == E::kNoAnswer));
    const bool recorded = fs::exists(user / kUpdateRecordFile);
    Check(end_ok && r->tell == c.tell && r->ms >= c.least_ms && r->ms <= c.most_ms && r->requests == 1 && start_ms < 20 &&
              recorded == (c.end == E::kAnswered),
          std::string("check: ") + c.server + ": " + (r ? std::string(LaunchCheckEndName(r->end)) + ", tells \"" + r->tell + "\", " + std::to_string(r->ms) + " ms" : "nothing") +
              ", started in " + std::to_string(start_ms).substr(0, 5) + " ms" + (r && !r->note.empty() ? " (" + r->note + ")" : ""));
  }

  // Who is asked at all.
  for (const auto& [what, notes] : std::map<std::string, std::string>{
           {"no", "update_check=off\n"}, {"never asked", "text_size=normal\n"}, {"no notes at all", ""}}) {
    const fs::path user = User("choice", notes);
    SaveUpdateRecord(user, {"0.9.0", kNow});
    std::atomic<int> made{0}, asked{0};
    LaunchCheckOptions o = Options(user, "answer:v0.8.1", OnlineState::kOnline, &made);
    o.online = [&](std::string*) {
      ++asked;
      return OnlineState::kOnline;
    };
    const LaunchCheckResult* r = Await(StartLaunchCheck(o), 1000);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    Check(made == 0 && asked == 0, "choice: " + what + ": nothing asked, not even the connection");
    (void)r;
  }
  {
    const fs::path user = User("choice2", "update_check=off\n");
    SaveUpdateRecord(user, {"0.9.0", kNow});
    const auto run = StartLaunchCheck(Options(user, "answer:v0.8.1"));
    const LaunchCheckResult* r = Await(run, 1000);
    Check(r && r->end == E::kNotWanted && r->tell.empty(), "choice: no: a version found before is not told either");
  }

  // The connection first.
  {
    std::atomic<int> made{0};
    const fs::path user = User("offline");
    const auto run = StartLaunchCheck(Options(user, "answer:v0.8.1", OnlineState::kOffline, &made));
    const LaunchCheckResult* r = Await(run, 1000);
    Check(r && r->end == E::kOffline && r->requests == 0 && made == 0 && r->tell.empty(), "offline: no request, no transport made");
    std::this_thread::sleep_for(std::chrono::milliseconds(900));
    Check(made == 0 && r->requests == 0, "offline: and none later in the run");
    SaveUpdateRecord(user, {"0.8.1", kNow - 99});
    const auto again = StartLaunchCheck(Options(user, "answer:v0.8.2", OnlineState::kOffline, &made));
    r = Await(again, 1000);
    Check(r && r->tell == "0.8.1" && made == 0, "offline: what an earlier check or Setup found is still told, without a request");
  }
  {
    std::atomic<int> made{0};
    const auto run = StartLaunchCheck(Options(User("unknown"), "answer:v0.8.1", OnlineState::kUnknown, &made));
    const LaunchCheckResult* r = Await(run, 1000);
    Check(r && r->end == E::kAnswered && r->requests == 1 && made == 1 && r->tell == "0.8.1", "unknown: asked once");
  }
  {
    LaunchCheckOptions o = Options(User("slow-online"), "answer:v0.8.1");
    o.online = [](std::string*) {
      std::this_thread::sleep_for(std::chrono::seconds(30));
      return OnlineState::kOffline;
    };
    const auto run = StartLaunchCheck(o);
    const LaunchCheckResult* r = Await(run, 1000);
    Check(r && r->end == E::kAnswered && r->ms >= 150 && r->ms < 600, "online: a system that doesn't answer in time counts as unknown");
  }
  {
    LaunchCheckOptions o = Options(User("throwing-online"), "answer:v0.8.1");
    o.online = [](std::string*) -> OnlineState { throw std::runtime_error("no"); };
    const auto run = StartLaunchCheck(o);
    const LaunchCheckResult* r = Await(run, 1000);
    Check(r && r->end == E::kAnswered, "online: an error in it counts as unknown");
  }
  {
    LaunchCheckOptions o = Options(User("no-library"), "");
    o.transport = [](std::string* why) {
      *why = "no library";
      return std::unique_ptr<DownloadTransport>();
    };
    const auto run = StartLaunchCheck(o);
    const LaunchCheckResult* r = Await(run, 1000);
    Check(r && r->end == E::kNotAvailable && r->requests == 0, "library: none here: no check");
  }

  // Once per launch, once per version.
  {
    const fs::path user = User("launches");
    std::atomic<int> made{0};
    auto run = StartLaunchCheck(Options(user, "answer:v0.8.1", OnlineState::kOnline, &made));
    const LaunchCheckResult* r = Await(run, 1000);
    const bool first = r && r->tell == "0.8.1";
    std::this_thread::sleep_for(std::chrono::milliseconds(900));
    Check(first && made == 1 && r->requests == 1, "launch: one request, and none after it");
    SaveShownVersion(user, "0.8.1");
    run = StartLaunchCheck(Options(user, "answer:v0.8.1", OnlineState::kOnline, &made));
    r = Await(run, 1000);
    Check(r && r->end == E::kAnswered && r->tell.empty() && made == 2, "launch: the next one asks again, and tells nothing twice");
    LaunchCheckOptions back = Options(user, "answer:v0.8.2", OnlineState::kOnline, &made);
    back.now = [] { return kNow - 400ll * 24 * 3600; };
    run = StartLaunchCheck(back);
    r = Await(run, 1000);
    Check(r && r->tell == "0.8.2" && made == 3, "launch: with the clock moved back a year it asks and tells all the same");
  }
  // A late answer is dropped: nothing written after the limit.
  {
    const fs::path user = User("late");
    LaunchCheckOptions o = Options(user, "");
    o.total_ms = 200;
    struct Late final : DownloadTransport {
      DownloadStatus Open(const HttpsAddress&, const ByteRange*, int, const std::atomic<bool>*, TransportReply& reply, std::string&) override {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        reply.status = 200;
        return DownloadStatus::kOk;
      }
      DownloadStatus Read(void*, size_t, size_t& got, int, const std::atomic<bool>*, std::string&) override {
        got = 0;
        return DownloadStatus::kOk;
      }
      void Close() override {}
    };
    o.transport = [](std::string*) { return std::make_unique<Late>(); };
    const auto run = StartLaunchCheck(o);
    const LaunchCheckResult* r = Await(run, 1000);
    const bool timed_out = r && r->end == E::kTimedOut;
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    Check(timed_out && run->Result() == r && !fs::exists(user / kUpdateRecordFile), "late: an answer after the limit changes nothing");
  }
  Check(LatestReleaseApi() == "https://api.github.com/repos/" + std::string(BuiltInReleasesRepo().substr(11)) + "/releases/latest",
        "address: " + LatestReleaseApi());
}

// ---- The system's own HTTPS against servers of this program on 127.0.0.1 -------------------------------------------

#ifdef _WIN32
using Socket = SOCKET;
static void CloseSocket(Socket s) { closesocket(s); }
#else
using Socket = int;
static void CloseSocket(Socket s) { close(s); }
#endif

// Accepts one connection at a time and hands it to `serve`; the port, or 0. The thread is left running.
static int Listen(std::function<void(Socket)> serve) {
  const Socket s = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || listen(s, 4) != 0) return 0;
  socklen_t n = sizeof(a);
  getsockname(s, reinterpret_cast<sockaddr*>(&a), &n);
  std::thread([s, serve] {
    for (;;) {
      const Socket c = accept(s, nullptr, nullptr);
      if (c == Socket(-1)) return;
      std::thread([c, serve] {
        serve(c);
        CloseSocket(c);
      }).detach();
    }
  }).detach();
  return ntohs(a.sin_port);
}

static void RealTransportTests() {
#ifdef _WIN32
  WSADATA data;
  WSAStartup(MAKEWORD(2, 2), &data);
#endif
  if (!MakeHttpsTransport("FM4ever")) {
    std::printf("      no HTTPS on this system: its tests skipped\n");
    return;
  }
  const auto drain = [](Socket c) {
    char buffer[4096];
    recv(c, buffer, sizeof(buffer), 0);
  };
  const std::map<std::string, std::function<void(Socket)>> servers = {
      {"never answers", [](Socket) { std::this_thread::sleep_for(std::chrono::minutes(5)); }},
      {"one byte a second", [drain](Socket c) {
         drain(c);
         // The start of a TLS record that never gets anywhere.
         const char bytes[] = {0x16, 0x03, 0x03, 0x40, 0x00, 0x02, 0x00, 0x3f};
         for (int i = 0; i < 300; ++i) {
           if (send(c, i < 8 ? bytes + i : "\0", 1, 0) != 1) return;
           std::this_thread::sleep_for(std::chrono::seconds(1));
         }
       }},
      {"garbage for a handshake", [drain](Socket c) {
         drain(c);
         const std::string junk(3000, '#');
         send(c, junk.data(), int(junk.size()), 0);
       }},
      {"closes in the handshake", [drain](Socket c) { drain(c); }},
      {"closes at once", [](Socket) {}},
  };
  for (const auto& [what, serve] : servers) {
    const int port = Listen(serve);
    LaunchCheckOptions o = Options(User("real"), "");
    o.total_ms = 2500;
    o.api_url = "https://127.0.0.1:" + std::to_string(port) + "/latest";
    o.transport = nullptr;
    const auto run = StartLaunchCheck(o);
    const LaunchCheckResult* r = Await(run, 4000);
    Check(port && r && r->tell.empty() && r->end != LaunchCheckEnd::kAnswered && r->ms <= 3000,
          "real HTTPS: a server that " + what + ": " + (r ? std::string(LaunchCheckEndName(r->end)) + " after " + std::to_string(r->ms) + " ms (" + r->note + ")" : "nothing"));
  }
  {
    LaunchCheckOptions o = Options(User("real"), "");
    o.total_ms = 4000;
    o.api_url = "https://127.0.0.1:1/latest";
    o.transport = nullptr;
    const auto run = StartLaunchCheck(o);
    const LaunchCheckResult* r = Await(run, 5000);
    Check(r && r->end != LaunchCheckEnd::kAnswered, "real HTTPS: nobody listening: " + (r ? std::string(LaunchCheckEndName(r->end)) + " after " + std::to_string(r->ms) + " ms" : "nothing"));
  }
}

// ---- The process ends in the middle of a check ------------------------------------------------------------------------

static const char* const kQuitCases[] = {"none", "stuck", "silent", "drip", "lost", "huge", "tls", "garbage", "answer:v0.9.0", "real"};

static int QuitDuring(const std::string& name) {
  LaunchCheckOptions o = Options(User("quit-" + std::string(name == "answer:v0.9.0" ? "answer" : name)), name);
  o.total_ms = 10000;
  if (name == "real") {
#ifdef _WIN32
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
#endif
    const int port = Listen([](Socket) { std::this_thread::sleep_for(std::chrono::minutes(5)); });
    o.api_url = "https://127.0.0.1:" + std::to_string(port) + "/latest";
    o.transport = nullptr;
  }
  std::shared_ptr<const LaunchCheckRun> run;
  if (name != "none") run = StartLaunchCheck(o);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  std::printf("QUIT\n");
  std::fflush(stdout);
  std::_Exit(0);
}

static void QuitTests(const std::string& self) {
  for (const char* name : kQuitCases) {
    std::vector<int> times;
    bool clean = true;
    for (int i = 0; i < 3; ++i) {
      const std::string line = "\"\"" + self + "\" \"" + g_scratch.string() + "\" quit " + name + "\"";
      const auto from = Clock::now();
#ifdef _WIN32
      const int code = std::system((line + " > nul").c_str());
#else
      const int code = std::system((line.substr(1, line.size() - 2) + " > /dev/null").c_str());
#endif
      times.push_back(Ms(from) - 300);
      clean = clean && code == 0;
    }
    std::sort(times.begin(), times.end());
    Check(clean && times[1] < 400, std::string("quit during ") + name + ": the process is gone " + std::to_string(times[1]) + " ms after its start and wait (middle of 3)");
  }
}

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: fm4ever_launch_check_tests <scratch folder>\n");
    return 2;
  }
  g_scratch = fs::absolute(fs::path(argv[1]));
  if (argc == 4 && std::string(argv[2]) == "answer") {
    const fs::path user = Answer(g_scratch, argv[3]);
    std::printf("%s: %s", PathToUtf8(user).c_str(), FormatSetupNotes(LoadSetupNotes(user)).c_str());
    return user.empty() ? 1 : 0;
  }
  if (argc == 4 && std::string(argv[2]) == "quit") return QuitDuring(argv[3]);
  RecordTests();
  RuleTests();
  OnlineTests();
  CheckTests();
  AnswerTests();
  RealTransportTests();
  QuitTests(argv[0]);
  std::printf(g_failed ? "%d FAILED\n" : "all checks passed\n", g_failed);
  std::fflush(stdout);
  std::_Exit(g_failed ? 1 : 0);  // threads of the stuck cases are still there, as in the game
}