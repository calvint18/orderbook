#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace orderbook {

// Append-only log of text records (POSIX only). Each is stored on one line
// with a checksum and a sequence number: "<crc32> <sequence> <record>".
//
// Append, act on the record, then call sync() before telling anyone about it.
// After a crash, every record that was synced is replayed.
//
// All functions throw std::runtime_error on failure. After a failed sync the
// file's contents are unknown, so stop and reopen instead of carrying on.
class Journal {
 public:
  // Opens or creates the file, locks it against other processes, and passes
  // each stored record to `replay`. Damage at the very end is an unfinished
  // write and is cut off. Damage with valid records after it is an error.
  Journal(const std::string& path, const std::function<void(std::string_view)>& replay);
  ~Journal();
  Journal(const Journal&) = delete;
  Journal& operator=(const Journal&) = delete;

  void append(std::string_view record);  // must not contain a newline
  void sync();                           // writes appended records to disk

  std::uint64_t records() const { return sequence_; }

 private:
  void load(const std::string& path, const std::function<void(std::string_view)>& replay);

  int fd_ = -1;
  std::uint64_t sequence_ = 0;
  std::string pending_;
};

}  // namespace orderbook
