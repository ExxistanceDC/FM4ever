// Unit test of the offline achievements' counting rules (game\offline_achievements_logic.h):
// built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_offline_achievements_test
//   out\fm4\fm4_offline_achievements_test.exe        (exit code 0 = every case passed)
#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "game/offline_achievements_logic.h"

using namespace fm4::offline_achievements;

namespace {

int g_failed = 0;

void Expect(const char* what, long long got, long long want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %lld, want %lld\n", what, got, want);
}

void ExpectText(const char* what, const std::string& got, const std::string& want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got \"%s\", want \"%s\"\n", what, got.c_str(), want.c_str());
}

RaceFacts Race(int ribbon) {
  RaceFacts r;
  r.ribbon = ribbon;
  return r;
}

}  // namespace

int main() {
  // The progress file: days and environments, read back as written, unknown lines kept.
  {
    Progress p = ParseProgress("day \r\nenv 13\nday \nnote kept\n\nenv x\nday\n");
    Expect("days, a repeat counted once", (long long)p.days.size(), 2);
    Expect("environments", (long long)p.environments.size(), 1);
    Expect("environment 13", p.environments.count(13), 1);
    Expect("other lines", (long long)p.other.size(), 2);
    const Progress q = ParseProgress(FormatProgress(p));
    Expect("round trip days", (long long)q.days.size(), 2);
    Expect("round trip environments", (long long)q.environments.size(), 1);
    Expect("round trip other", (long long)q.other.size(), 2);
    ExpectText("format", FormatProgress(ParseProgress("env 3\nday\n")), "day \nenv 3\n");
  }
  // Five different days, the fifth on the fifth start on a new day.
  {
    Progress p;
    for (int day = 1; day <= 4; ++day) {
      p.days.insert(DateText(2026, 11, day));
      p.days.insert(DateText(2026, 11, day));  // a second start the same day
    }
    Expect("four days", p.days.size() >= kDaysNeeded, 0);
    p.days.insert(DateText(2026, 12, 1));
    Expect("five days", p.days.size() >= kDaysNeeded, 1);
  }
  // The date override.
  ExpectText("date", ValidDate("2026-11-27"), "2026-11-27");
  ExpectText("month 13", ValidDate("2026-13-01"), "");
  ExpectText("short", ValidDate("2026-1-01"), "");
  ExpectText("letters", ValidDate("2026-AB-01"), "");
  ExpectText("text", DateText(2026, 1, 2), "2026-01-02");

  // Disc environments: 26, a ported one (e.g. 4105) and a homespace (37) never counting.
  Expect("disc environments", (long long)(sizeof(kDiscEnvironments) / sizeof(kDiscEnvironments[0])), 26);
  Expect("Nordschleife", IsDiscEnvironment(13), 1);
  Expect("homespace", IsDiscEnvironment(37), 0);
  Expect("ported", IsDiscEnvironment(4105), 0);
  {
    std::set<uint32_t> done(std::begin(kDiscEnvironments), std::end(kDiscEnvironments));
    Expect("all", AllDiscEnvironments(done), 1);
    done.insert(4105);
    Expect("all with a ported one", AllDiscEnvironments(done), 1);
    done.erase(49);
    Expect("one missing", AllDiscEnvironments(done), 0);
  }

  // Races: what each kind feeds.
  {
    const std::vector<uint32_t> circuit = CompletedValues(Race(0));
    Expect("circuit", (long long)circuit.size(), 1);
    Expect("circuit value", circuit[0], kCompleteCircuit);
    Expect("circuit (ribbon 1)", CompletedValues(Race(1)).at(0), kCompleteCircuit);
    Expect("point-to-point", CompletedValues(Race(2)).at(0), kCompletePointToPoint);
    Expect("drag", CompletedValues(Race(3)).at(0), kCompleteDrag);
    Expect("soccer", (long long)CompletedValues(Race(4)).size(), 0);
    Expect("unknown track", (long long)CompletedValues(Race(-1)).size(), 0);

    RaceFacts multi = Race(0);
    multi.player_buckets = 2;
    multi.group_by_bucket = true;
    const std::vector<uint32_t> m = CompletedValues(multi);
    Expect("multi-class: two values", (long long)m.size(), 2);
    Expect("multi-class: circuit first", m.at(0), kCompleteCircuit);
    Expect("multi-class: multi-class", m.at(1), kCompleteMultiClass);

    RaceFacts one_on_one = Race(0);  // two buckets, no grouping
    one_on_one.player_buckets = 2;
    Expect("1-on-1 is a circuit race", (long long)CompletedValues(one_on_one).size(), 1);

    RaceFacts solo = Race(0);  // time attack / autocross: TimeBased with the place hidden
    solo.force_off_place = true;
    Expect("solo event: not a position race", PositionRace(solo), 0);
    Expect("solo event feeds nothing", (long long)CompletedValues(solo).size(), 0);
    for (uint8_t scoring : {2, 3, 5, 6}) {  // drift, distance, passing (track day), cones
      RaceFacts r = Race(0);
      r.scoring_type = scoring;
      Expect("scored event feeds nothing", (long long)CompletedValues(r).size(), 0);
    }
    Expect("quick race is a position race", PositionRace(Race(0)), 1);
  }

  // Beating the best-lap ghost.
  {
    BestLap none;
    Expect("no best yet", BeatsBestLap(true, 60.0, none), 0);
    BestLap clean{true, true, 60.0};
    Expect("faster clean lap", BeatsBestLap(true, 59.9, clean), 1);
    Expect("slower clean lap", BeatsBestLap(true, 60.1, clean), 0);
    Expect("same time", BeatsBestLap(true, 60.0, clean), 0);
    Expect("dirty lap never beats a clean best", BeatsBestLap(false, 50.0, clean), 0);
    BestLap dirty{true, false, 60.0};
    Expect("clean lap beats a dirty best", BeatsBestLap(true, 70.0, dirty), 1);
    Expect("faster dirty lap beats a dirty best", BeatsBestLap(false, 59.0, dirty), 1);
    Expect("no lap time", BeatsBestLap(true, 0.0, clean), 0);
  }

  // The ghost on the track: the saved best-ever one or this session's best.
  {
    const BestLap none;
    const BestLap saved{true, true, 60.0, true};
    const BestLap session_clean{true, true, 62.0, true};
    const BestLap session_dirty{true, false, 58.0, true};
    auto beaten = [](bool clean, double t, const BestLap& s, const BestLap& c) {
      return (long long)GhostBeaten(clean, t, s, c);
    };
    // No saved ghost; lap 2 set the session best, lap 3 beat it.
    Expect("first lap, no ghost at all", beaten(true, 61.0, none, none), (long long)Ghost::kNone);
    Expect("first lap, dirty, no ghost", beaten(false, 61.0, none, none), (long long)Ghost::kNone);
    Expect("session ghost beaten, no saved one", beaten(true, 61.0, none, session_clean),
           (long long)Ghost::kSession);
    Expect("session ghost not beaten", beaten(true, 62.5, none, session_clean), (long long)Ghost::kNone);
    Expect("session ghost, same time", beaten(true, 62.0, none, session_clean), (long long)Ghost::kNone);
    Expect("dirty lap never beats a clean session ghost", beaten(false, 50.0, none, session_clean),
           (long long)Ghost::kNone);
    Expect("clean lap beats a dirty session ghost", beaten(true, 70.0, none, session_dirty),
           (long long)Ghost::kSession);
    Expect("faster dirty lap beats a dirty session ghost", beaten(false, 57.0, none, session_dirty),
           (long long)Ghost::kSession);
    Expect("slower dirty lap, dirty session ghost", beaten(false, 59.0, none, session_dirty),
           (long long)Ghost::kNone);
    // A saved ghost: beating it is named first; beating only the session's slower ghost still counts.
    Expect("saved ghost beaten, no session one", beaten(true, 59.0, saved, none), (long long)Ghost::kSaved);
    Expect("both beaten: the saved one", beaten(true, 59.0, saved, session_clean), (long long)Ghost::kSaved);
    Expect("only the session ghost beaten", beaten(true, 61.0, saved, session_clean),
           (long long)Ghost::kSession);
    Expect("neither beaten", beaten(true, 63.0, saved, session_clean), (long long)Ghost::kNone);
    Expect("no lap time", beaten(true, 0.0, saved, session_clean), (long long)Ghost::kNone);
    // Only a ghost that was on the track counts (the player's second report: lap 1 was the session best
    // but its ghost was left off during lap 2, which beat it; the award came before the ghost appeared).
    const BestLap session_off{true, true, 43.359, false};
    const BestLap saved_off{true, true, 60.0, false};
    Expect("session best kept off the track", beaten(true, 39.452, none, session_off), (long long)Ghost::kNone);
    Expect("saved best kept off the track", beaten(true, 59.0, saved_off, none), (long long)Ghost::kNone);
    Expect("saved off, session on: the session one", beaten(true, 59.0, saved_off, session_clean),
           (long long)Ghost::kSession);
    Expect("saved on, session off: the saved one", beaten(true, 59.0, saved, session_off),
           (long long)Ghost::kSaved);
    Expect("saved on and not beaten, session off and beaten", beaten(true, 41.0, BestLap{true, true, 40.0, true},
           session_off), (long long)Ghost::kNone);
    // The log's texts.
    ExpectText("lap time", LapTimeText(83.4561), "1:23.456");
    ExpectText("lap time under a minute", LapTimeText(9.0), "0:09.000");
    ExpectText("lap time rounding", LapTimeText(59.9996), "1:00.000");
    ExpectText("no lap time text", LapTimeText(0.0), "-");
    ExpectText("ghost none", GhostText(none), "none");
    ExpectText("ghost clean", GhostText(session_clean), "1:02.000 clean, shown");
    ExpectText("ghost dirty", GhostText(session_dirty), "0:58.000 dirty, shown");
    ExpectText("ghost kept off", GhostText(session_off), "0:43.359 clean, not shown");
  }

  // Show Off: only a save of the replays' popup that went through.
  Expect("replay saved", ReplaySaved(kReplayPopupVtable, 1), 1);
  Expect("photo saved", ReplaySaved(0x8202AC34, 1), 0);
  Expect("tuning saved", ReplaySaved(0x8202BF04, 1), 0);
  Expect("movie saved", ReplaySaved(0x8202BD9C, 1), 0);
  Expect("replay save not carried on (2)", ReplaySaved(kReplayPopupVtable, 2), 0);
  Expect("replay save not carried on (3)", ReplaySaved(kReplayPopupVtable, 3), 0);
  Expect("no popup", ReplaySaved(0, 1), 0);

  // Time Attacker and Drifting Star: Hot Lap laps.
  Expect("clean lap time", TimeAttackLap(true, 83.4), 1);
  Expect("dirty lap time", TimeAttackLap(false, 83.4), 0);
  Expect("no lap time", TimeAttackLap(true, 0.0), 0);
  Expect("no lap time (negative)", TimeAttackLap(true, -1.0), 0);
  Expect("drift 5,000", DriftLap(5000.0), 1);
  Expect("drift 12,345", DriftLap(12345.0), 1);
  Expect("drift 4,999", DriftLap(4999.0), 0);
  Expect("no drift", DriftLap(0.0), 0);
  {
    // The counts in the progress file, read back as written; a broken line kept as it is.
    Progress p = ParseProgress("day \ntimed 3 7\ndrift 10 10\ntimed x\n");
    Expect("timed laps", p.timed.laps, 3);
    Expect("timed progress", p.timed.progress, 7);
    Expect("drift laps", p.drift.laps, 10);
    Expect("drift progress", p.drift.progress, 10);
    Expect("broken count kept", (long long)p.other.size(), 1);
    ExpectText("format with counts", FormatProgress(ParseProgress("drift 1 1\ntimed 2 5\nday\n")),
               "day \ntimed 2 5\ndrift 1 1\n");
    ExpectText("no counts, no lines", FormatProgress(ParseProgress("env 3\n")), "env 3\n");
    Expect("three numbers: not a count", ParseProgress("timed 1 2 3\n").other.size(), 1);
    Expect("negative: not a count", ParseProgress("drift -1 2\n").other.size(), 1);
    // At profile load: what a profile that was not saved lost comes back, never more.
    const LapCount c{4, 6};  // 4 laps counted, the game held 6 (2 from online races) after the last
    Expect("saved profile", Restore(c, 6), 0);
    Expect("two laps lost", Restore(c, 4), 2);
    Expect("no row yet", Restore(c, 0), 6);
    Expect("unread progress taken as none", Restore(c, -1), 6);
    Expect("profile ahead (online races)", Restore(c, 9), 0);
    Expect("nothing counted", Restore(LapCount{}, 0), 0);
  }

  // The lap line's work, left for later: the same steps in the same order as the line did them.
  {
    using S = LapStep;
    auto steps = [](bool keyboard, bool clean, double t, bool beat) {
      std::string out;
      for (S s : LapSteps(keyboard, clean, t, beat)) out += std::to_string(int(s));
      return out;
    };
    ExpectText("clean lap: Time Attacker only", steps(false, true, 46.638, false), "1");
    ExpectText("dirty lap: nothing", steps(false, false, 46.638, false), "");
    ExpectText("dirty lap on the keyboard: the award only", steps(true, false, 46.638, false), "0");
    ExpectText("clean lap on a wheel", steps(true, true, 46.638, false), "01");
    ExpectText("clean lap beating the ghost", steps(false, true, 46.638, true), "123");
    ExpectText("everything, in the line's order", steps(true, true, 46.638, true), "0123");
    ExpectText("dirty lap beating a dirty ghost", steps(false, false, 46.638, true), "23");
    ExpectText("no lap time", steps(false, true, 0.0, false), "");
    Expect("drift lap", (long long)DriftSteps(5000.0).size(), 1);
    Expect("drift lap step", (long long)DriftSteps(5000.0).at(0), (long long)S::kCountDrift);
    Expect("no drift", (long long)DriftSteps(4999.0).size(), 0);
    // Counting a lap: the same numbers as before.
    LapCount c{4, 4};
    CountLap(c, 5);
    Expect("lap counted", c.laps, 5);
    Expect("the game's progress taken", c.progress, 5);
    CountLap(c, -1);
    Expect("unread progress: laps", c.laps, 6);
    Expect("unread progress: one more", c.progress, 6);
    CountLap(c, 12);
    Expect("progress past the trigger kept", c.progress, 12);
  }

  // The writer: the newest text of each file on disk after a flush, in order, nothing lost at
  // the end.
  {
    std::mutex m;
    std::map<std::string, std::string> disk;
    std::vector<std::string> order;
    std::atomic<bool> slow{false};
    auto write = [&](const std::filesystem::path& file, const std::string& text) {
      if (slow) std::this_thread::sleep_for(std::chrono::milliseconds(30));
      std::lock_guard lock(m);
      disk[file.string()] = text;
      order.push_back(file.string() + "=" + text);
      return true;
    };
    {
      TextFileWriter w(write);
      Expect("flush with nothing posted", w.Flush(std::chrono::milliseconds(0)), 1);
      slow = true;
      w.Post("a.txt", "1");
      for (int i = 2; i <= 50; ++i) w.Post("a.txt", std::to_string(i));
      w.Post("b.txt", "x");
      Expect("flushed in time", w.Flush(std::chrono::seconds(5)), 1);
      {
        std::lock_guard lock(m);
        ExpectText("a: the newest text", disk["a.txt"], "50");
        ExpectText("b written", disk["b.txt"], "x");
        // The texts of a reach the disk in the order posted (some skipped, never an older after a newer).
        int last = 0;
        bool ordered = true;
        for (const std::string& o : order) {
          if (o.rfind("a.txt=", 0) != 0) continue;
          const int n = std::stoi(o.substr(6));
          ordered = ordered && n > last;
          last = n;
        }
        Expect("a in order", ordered, 1);
      }
      Expect("coalesced: fewer writes than posts", w.Writes() < 51, 1);
      slow = false;
      w.Post("a.txt", "51");
      Expect("flush after more", w.Flush(std::chrono::seconds(5)), 1);
      {
        std::lock_guard lock(m);
        ExpectText("a after the second flush", disk["a.txt"], "51");
      }
      slow = true;
      w.Post("a.txt", "52");  // left to the destructor
    }
    std::lock_guard lock(m);
    ExpectText("written at the end", disk["a.txt"], "52");
    // The progress file's text through the writer is the text the line wrote before.
    Progress p = ParseProgress("day \ntimed 4 4\n");
    CountLap(p.timed, 5);
    ExpectText("progress text", FormatProgress(p), "day \ntimed 5 5\n");
  }

  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
