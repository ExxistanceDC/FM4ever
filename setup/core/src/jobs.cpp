// FM4ever Setup: the shared budget of worker slots and memory, and the pool that runs jobs within it.
#include "fm4setup/jobs.h"

#include <algorithm>
#include <chrono>
#include <numeric>
#include <thread>

#include "fm4jobs.h"
#include "fm4setup/gamebuild.h"

namespace fm4setup {

JobBudget::JobBudget(int slots, uint64_t memory) : slots_(std::max(1, slots)), memory_(memory) {}

bool JobBudget::FitsLocked(uint64_t memory) const {
  if (used_ >= slots_) return false;
  return used_ == 0 || mem_used_ + memory <= memory_;
}

bool JobBudget::TryAcquire(uint64_t memory) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!waiting_.empty() || !FitsLocked(memory)) return false;
  ++used_;
  mem_used_ += memory;
  return true;
}

bool JobBudget::Acquire(uint64_t memory, const std::atomic<bool>* stop) {
  std::unique_lock<std::mutex> lock(mu_);
  const uint64_t ticket = next_ticket_++;
  waiting_.push_back(ticket);
  for (;;) {
    if (waiting_.front() == ticket && FitsLocked(memory)) {
      waiting_.pop_front();
      ++used_;
      mem_used_ += memory;
      cv_.notify_all();
      return true;
    }
    if (stop && *stop) {
      waiting_.erase(std::find(waiting_.begin(), waiting_.end(), ticket));
      cv_.notify_all();
      return false;
    }
    cv_.wait_for(lock, std::chrono::milliseconds(100));
  }
}

void JobBudget::Release(uint64_t memory) {
  std::lock_guard<std::mutex> lock(mu_);
  used_ = std::max(0, used_ - 1);
  mem_used_ -= std::min(memory, mem_used_);
  cv_.notify_all();
}

int JobBudget::InUse() const {
  std::lock_guard<std::mutex> lock(mu_);
  return used_;
}

int InstallJobs(int requested) {
  if (requested > 0) return requested;
  // the shared rule (native/fm4jobs.c) without a memory cap: the budget counts each job's memory instead
  return fm4jobs_count(int(std::thread::hardware_concurrency()), 0, 0, 0, 0);
}

uint64_t InstallJobMemory() { return fm4jobs_budget_memory(AvailableMemory()); }

std::vector<PoolResult> RunPool(std::vector<PoolJob>& jobs, JobBudget& budget, int max_at_once,
                                const std::atomic<bool>* stop,
                                const std::function<void(size_t, const PoolResult&)>& release,
                                const std::function<void(size_t, const PoolResult&)>& ended,
                                const std::function<void(size_t, const std::string&)>& live) {
  const size_t n = jobs.size();
  std::vector<PoolResult> res(n);
  if (n == 0) return res;
  if (max_at_once <= 0) max_at_once = budget.slots();
  std::vector<size_t> order(n);
  std::iota(order.begin(), order.end(), size_t(0));
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return jobs[a].seconds > jobs[b].seconds; });
  std::mutex mu;
  std::condition_variable cv;
  std::vector<size_t> just_ended;
  std::vector<std::thread> threads(n);
  std::vector<char> over(n, 0);
  size_t next = 0, released = 0;
  int alive = 0;
  auto stopped = [&] { return stop && stop->load(); };
  while (released < n) {
    while (next < n && alive < max_at_once) {
      const size_t i = order[next++];
      if (stopped()) {
        over[i] = 1;  // never started
        continue;
      }
      ++alive;
      threads[i] = std::thread([&, i] {
        bool ran = false;
        int code = -1;
        double secs = 0;
        if (budget.Acquire(jobs[i].memory, stop)) {
          ran = true;
          const auto t0 = std::chrono::steady_clock::now();
          code = jobs[i].run([&, i](const std::string& l) {
            {
              std::lock_guard<std::mutex> lock(mu);
              res[i].lines.push_back(l);
            }
            if (live) live(i, l);
          });
          secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
          budget.Release(jobs[i].memory);
        }
        std::lock_guard<std::mutex> lock(mu);
        res[i].ran = ran;
        res[i].code = code;
        res[i].seconds = secs;
        just_ended.push_back(i);
        cv.notify_all();
      });
    }
    std::vector<size_t> now;
    {
      std::unique_lock<std::mutex> lock(mu);
      cv.wait_for(lock, std::chrono::milliseconds(100), [&] { return !just_ended.empty(); });
      now.swap(just_ended);
    }
    for (size_t i : now) {
      threads[i].join();
      --alive;
      over[i] = 1;
      if (ended) ended(i, res[i]);
    }
    while (released < n && over[released]) {
      if (release) release(released, res[released]);
      ++released;
    }
  }
  return res;
}

}  // namespace fm4setup
