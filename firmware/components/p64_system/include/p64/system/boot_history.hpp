// p64 -- the record of the last boots (finding F-41), as pure code (host-tested in
// tests/host/unit/system.cpp). reliability.cpp keeps it in NVS as one string, newest
// first, entries separated by ';', and shows it in the status document: a reset counter
// that moved can then be matched to the boot that moved it, without a serial capture.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace p64::system::boot_history {

constexpr size_t kKeep = 8;
constexpr size_t kMaxEntry = 48;  // an entry longer than this is cut

// The history with `entry` put first and at most `keep` entries kept. An entry never
// carries the separator (';' becomes ',').
inline std::string push(const std::string &history, std::string entry, size_t keep = kKeep) {
  for (char &c : entry) {
    if (c == ';') c = ',';
  }
  if (entry.size() > kMaxEntry) entry.resize(kMaxEntry);
  std::string out = entry;
  size_t kept = 1, start = 0;
  while (kept < keep && start < history.size()) {
    size_t end = history.find(';', start);
    if (end == std::string::npos) end = history.size();
    if (end > start) {
      out += ';';
      out.append(history, start, end - start);
      ++kept;
    }
    start = end + 1;
  }
  return out;
}

inline std::vector<std::string> entries(const std::string &history) {
  std::vector<std::string> out;
  size_t start = 0;
  while (start < history.size()) {
    size_t end = history.find(';', start);
    if (end == std::string::npos) end = history.size();
    if (end > start) out.push_back(history.substr(start, end - start));
    start = end + 1;
  }
  return out;
}

}  // namespace p64::system::boot_history
