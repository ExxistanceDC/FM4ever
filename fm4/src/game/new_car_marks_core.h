// The make tiles' "new car" answers kept between steps; the host-only part, unit-tested by
// new_car_marks_test.cpp. See new_car_marks.h for the guest side and why the answers stay exact.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace fm4::new_car_marks {

// Whether a statement's text is one plain SELECT: its first word (after white space) is SELECT in any case, and
// nothing but white space and semicolons follows its first semicolon. Anything else (INSERT, UPDATE, DELETE,
// CREATE, DROP, ATTACH, PRAGMA, BEGIN, a second statement, an empty text) may change the database. At most
// max_len characters are read; a text that does not end within them is not called a plain SELECT.
inline bool IsPlainSelect(const char* text, size_t max_len) {
  if (!text) return false;
  auto space = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; };
  size_t i = 0;
  while (i < max_len && text[i] && space(text[i])) ++i;
  static constexpr char kSelect[] = "SELECT";
  for (size_t k = 0; k < 6; ++k, ++i) {
    if (i >= max_len || !text[i]) return false;
    char c = text[i];
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    if (c != kSelect[k]) return false;
  }
  // The word must end there ("SELECTED" is no SELECT).
  if (i < max_len && text[i]) {
    const char c = text[i];
    const bool word = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    if (word) return false;
  }
  bool after_semicolon = false;
  for (; i < max_len; ++i) {
    const char c = text[i];
    if (!c) return true;
    if (c == ';') {
      after_semicolon = true;
    } else if (after_semicolon && !space(c)) {
      return false;
    }
  }
  return false;  // no end within max_len
}

// The answers by make, each tagged with the database generation it was read in. The generation moves on every
// possible change of what the answer reads (Bump); an answer is used only while the generation is still the one it
// was read in. A read that a change overlapped (the generation moved while it ran) is not kept.
class Cache {
 public:
  uint64_t Generation() const { return generation_.load(std::memory_order_acquire); }
  void Bump() { generation_.fetch_add(1, std::memory_order_acq_rel); }

  // The kept answer for this key, if it was read in the current generation.
  bool Lookup(uint32_t key, uint64_t* value) {
    const uint64_t now = Generation();
    std::lock_guard lock(mutex_);
    const auto it = entries_.find(key);
    if (it == entries_.end() || it->second.generation != now) return false;
    *value = it->second.value;
    return true;
  }

  // An answer read by the original, which started in generation `started`. Kept only when no change came while it
  // ran. Returns whether it was kept.
  bool Store(uint32_t key, uint64_t value, uint64_t started) {
    std::lock_guard lock(mutex_);
    if (Generation() != started) return false;
    if (entries_.size() >= kMaxEntries && !entries_.count(key)) entries_.clear();
    entries_[key] = Entry{value, started};
    return true;
  }

  size_t Size() {
    std::lock_guard lock(mutex_);
    return entries_.size();
  }

 private:
  struct Entry {
    uint64_t value;
    uint64_t generation;
  };
  static constexpr size_t kMaxEntries = 4096;  // makes are a few hundred; a bound against odd keys
  std::atomic<uint64_t> generation_{1};
  std::mutex mutex_;
  std::unordered_map<uint32_t, Entry> entries_;
};

}  // namespace fm4::new_car_marks
