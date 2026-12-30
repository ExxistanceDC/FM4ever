// The game's own check for a new version (launch_check.h).
#include "fm4setup/launch_check.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "fm4setup/update_check.h"
#include "fm4setup/update_record.h"

namespace fm4setup {

namespace {

using Clock = std::chrono::steady_clock;

constexpr int kMostRedirects = 2;

class Run final : public LaunchCheckRun {
 public:
  explicit Run(LaunchCheckOptions options) : o(std::move(options)), started(Clock::now()) {}
  ~Run() override { delete result.load(); }

  const LaunchCheckResult* Result() const override { return result.load(std::memory_order_acquire); }

  // The first answer counts; a later one (a stuck request that came back after the limit) is dropped.
  void Publish(LaunchCheckResult r) {
    r.requests = requests.load();
    r.ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count());
    auto answer = std::make_unique<const LaunchCheckResult>(std::move(r));
    const LaunchCheckResult* none = nullptr;
    if (result.compare_exchange_strong(none, answer.get(), std::memory_order_acq_rel)) answer.release();
  }

  int64_t Now() const { return o.now ? o.now() : SecondsNow(); }

  // The version to tell, from the files as they are.
  std::string Tell() const {
    UpdateRecord record;
    if (!LoadUpdateRecord(o.user, Now(), &record)) return {};
    return VersionToTell(LoadUpdateChoice(o.user), record, o.current_version, LoadShownVersion(o.user));
  }

  int Left() const {
    const auto left = o.total_ms - std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
    return int(std::max<long long>(1, left));
  }

  const LaunchCheckOptions o;
  const Clock::time_point started;
  std::atomic<bool> cancel{false};  // the limit has passed: the request ends as soon as it can
  std::atomic<int> requests{0};
  // Between the check's own two threads only.
  std::mutex m;
  std::condition_variable cv;
  bool over = false;

 private:
  std::atomic<const LaunchCheckResult*> result{nullptr};
};

// The system's answer, or "unknown" when it takes longer than the limit (its thread is then left to itself).
OnlineState AskOnline(const std::shared_ptr<Run>& run, std::string* how) {
  struct Answer {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    OnlineState state = OnlineState::kUnknown;
    std::string how;
  };
  auto answer = std::make_shared<Answer>();
  std::thread([run, answer]() noexcept {
    try {
      std::string text;
      const OnlineState state = run->o.online ? run->o.online(&text) : SystemOnline(&text);
      std::lock_guard<std::mutex> lock(answer->m);
      answer->state = state;
      answer->how = std::move(text);
      answer->done = true;
      answer->cv.notify_all();
    } catch (...) {
    }
  }).detach();
  std::unique_lock<std::mutex> lock(answer->m);
  if (!answer->cv.wait_for(lock, std::chrono::milliseconds(run->o.online_ms), [&] { return answer->done; })) {
    *how = "the system didn't say in time";
    return OnlineState::kUnknown;
  }
  *how = answer->how;
  return answer->state;
}

bool IsRedirect(int status) { return status == 301 || status == 302 || status == 307 || status == 308; }

// The reply's body into `body`, or why not.
std::string Fetch(Run& run, DownloadTransport& t, std::string* body) {
  const std::string url = run.o.api_url.empty() ? LatestReleaseApi() : run.o.api_url;
  HttpsAddress first;
  if (const std::string problem = ParseHttpsAddress(url, first); !problem.empty()) return problem;
  HttpsAddress to = first;
  std::string why;
  TransportReply reply;
  for (int hop = 0;; ++hop) {
    if (run.cancel) return "timed out";
    reply = {};
    ++run.requests;
    const DownloadStatus s = t.Open(to, nullptr, run.Left(), &run.cancel, reply, why);
    if (s != DownloadStatus::kOk) return std::string(DownloadStatusName(s)) + ": " + why;
    if (!IsRedirect(reply.status)) break;
    t.Close();
    if (hop == kMostRedirects) return "too many redirects";
    const std::string problem = ParseHttpsAddress(reply.location, to);
    if (!problem.empty()) return "a redirect was refused: " + problem;
    if (to.host != first.host || to.port != first.port) return "a redirect to another host was refused";
  }
  if (reply.status != 200) return "HTTP " + std::to_string(reply.status);
  std::vector<char> buffer(32 * 1024);
  for (;;) {
    if (run.cancel) return "timed out";
    size_t got = 0;
    const DownloadStatus s = t.Read(buffer.data(), buffer.size(), got, run.Left(), &run.cancel, why);
    if (s != DownloadStatus::kOk) return std::string(DownloadStatusName(s)) + ": " + why;
    if (got == 0) return {};
    if (body->size() + got > run.o.max_body) return "the reply is too large";
    body->append(buffer.data(), got);
  }
}

// The limit on the whole check: waits for the end or the time, then answers for it.
void Watch(const std::shared_ptr<Run>& run) {
  std::unique_lock<std::mutex> lock(run->m);
  if (run->cv.wait_until(lock, run->started + std::chrono::milliseconds(run->o.total_ms), [&] { return run->over; })) return;
  lock.unlock();
  run->cancel = true;
  LaunchCheckResult r;
  r.end = LaunchCheckEnd::kTimedOut;
  r.note = "not finished in " + std::to_string(run->o.total_ms) + " ms";
  r.tell = run->Tell();
  run->Publish(std::move(r));
}

LaunchCheckResult Check(const std::shared_ptr<Run>& run) {
  LaunchCheckResult r;
  std::string how;
  if (AskOnline(run, &how) == OnlineState::kOffline) {
    r.end = LaunchCheckEnd::kOffline;
    r.note = how;
    return r;
  }
  std::string why = "no HTTPS on this system";
  const std::unique_ptr<DownloadTransport> t = run->o.transport ? run->o.transport(&why) : MakeHttpsTransport("FM4ever");
  if (!t) {
    r.end = LaunchCheckEnd::kNotAvailable;
    r.note = why;
    return r;
  }
  std::string body;
  const std::string problem = Fetch(*run, *t, &body);
  t->Close();
  r.end = LaunchCheckEnd::kNoAnswer;
  r.note = how + "; " + problem;
  if (!problem.empty()) return r;
  const UpdateCheckResult found = EvaluateLatestRelease(body, run->o.current_version, {});
  if (found.kind == UpdateCheckResult::Kind::kNoAnswer) {
    r.note = how + "; " + found.why;
    return r;
  }
  r.end = LaunchCheckEnd::kAnswered;
  r.latest = found.latest;
  r.note = how;
  if (!run->cancel && !SaveUpdateRecord(run->o.user, {found.latest, run->Now()})) r.note += "; the record couldn't be written";
  return r;
}

void Work(const std::shared_ptr<Run>& run) {
  if (!LoadUpdateChoice(run->o.user).yes) {
    run->Publish({});
    return;
  }
  std::thread([run]() noexcept {
    try {
      Watch(run);
    } catch (...) {
      run->cancel = true;
    }
  }).detach();
  LaunchCheckResult r;
  try {
    r = Check(run);
  } catch (...) {
    r = {};
    r.end = LaunchCheckEnd::kNoAnswer;
    r.note = "an error in the check";
  }
  r.tell = run->Tell();
  run->Publish(std::move(r));
  std::lock_guard<std::mutex> lock(run->m);
  run->over = true;
  run->cv.notify_all();
}

}  // namespace

const char* LaunchCheckEndName(LaunchCheckEnd end) {
  switch (end) {
    case LaunchCheckEnd::kNotWanted: return "not wanted";
    case LaunchCheckEnd::kOffline: return "offline";
    case LaunchCheckEnd::kNotAvailable: return "not available";
    case LaunchCheckEnd::kNoAnswer: return "no answer";
    case LaunchCheckEnd::kTimedOut: return "timed out";
    case LaunchCheckEnd::kAnswered: return "answered";
  }
  return "?";
}

std::string LatestReleaseApi() {
  const std::string_view repo = BuiltInReleasesRepo();
  const size_t slash = repo.find('/');
  if (slash == std::string_view::npos) return {};
  return "https://api." + std::string(repo.substr(0, slash)) + "/repos" + std::string(repo.substr(slash)) + "/releases/latest";
}

std::shared_ptr<const LaunchCheckRun> StartLaunchCheck(LaunchCheckOptions options) noexcept {
  try {
    auto run = std::make_shared<Run>(std::move(options));
    std::thread([run]() noexcept {
      try {
        Work(run);
      } catch (...) {
      }
    }).detach();
    return run;
  } catch (...) {
    return nullptr;
  }
}

}  // namespace fm4setup