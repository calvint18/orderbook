#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include "orderbook/exchange.hpp"

namespace orderbook {

// Append-only log of text records (POSIX only). Each is stored on one line
// with a checksum and a sequence number: "<crc32> <sequence> <record>". Empty
// records are not passed on by load().
//
// Append, act on the record, then call sync() before telling anyone about it.
// After a crash, every record that was synced is replayed.
//
// All functions throw std::runtime_error on failure. After a failed sync the
// file's contents are unknown, so stop and reopen instead of carrying on.
class Journal {
 public:
  // Opens or creates the file, and locks "<path>.lock" against other processes.
  // Call load() before anything else.
  explicit Journal(const std::string& path);
  ~Journal();
  Journal(const Journal&) = delete;
  Journal& operator=(const Journal&) = delete;

  // Passes each stored record from number `start` on to `replay`; earlier ones
  // are already part of a snapshot. Damage at the very end is an unfinished
  // write and is cut off. Damage with valid records after it is an error.
  void load(const std::function<void(std::string_view)>& replay, std::uint64_t start = 0);

  void append(std::string_view record);  // must not contain a newline
  void sync();                           // writes appended records to disk

  // Clearing out records once a snapshot has them takes two steps, so that new
  // ones can be logged while it is being written. rotate() moves the current
  // records to "<path>.old"; drop_old() deletes that file.
  void rotate();
  void drop_old();
  bool has_old() const { return has_old_; }

  std::uint64_t next_sequence() const { return sequence_; }

 private:
  void load_file(const std::string& content, const std::function<void(std::string_view)>& replay,
                 std::uint64_t start, bool last_file);
  void open_file();
  void mark_start();

  std::string path_;
  int lock_ = -1;
  int fd_ = -1;
  bool has_old_ = false;
  bool any_ = false;  // a record has been read or skipped
  std::uint64_t sequence_ = 0;
  std::string pending_;
};

// An Exchange whose state survives restarts: a journal, plus a snapshot in
// "<journal>.snapshot" that is renewed every `snapshot_every` commands so that
// neither the journal nor the time to restart keeps growing. A child process
// writes the snapshot from its own frozen copy of memory, so this one carries on.
// Use it from a program with a single thread.
class Store {
 public:
  Store(const std::string& path, std::uint64_t snapshot_every);
  ~Store();
  Store(const Store&) = delete;
  Store& operator=(const Store&) = delete;

  Exchange& exchange() { return exchange_; }
  std::uint64_t replayed() const { return replayed_; }

  // Log each command that changes state before executing it, and sync before
  // sending any reply.
  void log(std::string_view command) { journal_.append(command); }
  void sync();

  // Requires that everything logged has been executed. sync() calls this when
  // it is due, and also finishes a snapshot whose child process is done.
  void start_snapshot();
  void finish_snapshot(bool wait);
  bool snapshot_running() const { return child_ > 0; }

 private:
  void write_snapshot();    // to a temporary file
  void install_snapshot();  // makes it the current one and drops old records

  std::string snapshot_path_;
  std::uint64_t snapshot_every_;
  std::uint64_t snapshot_sequence_ = 0;
  std::uint64_t replayed_ = 0;
  int child_ = 0;  // process id, or 0
  std::string temporary_;
  Journal journal_;
  Exchange exchange_;
};

}  // namespace orderbook
