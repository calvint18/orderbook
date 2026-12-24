#include "orderbook/journal.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/wait.h>
#ifdef __linux__
#include <signal.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <optional>
#include <sstream>
#include <stdexcept>

namespace orderbook {
namespace {

[[noreturn]] void fail(const std::string& what) {
  throw std::runtime_error("journal: " + what + ": " + std::strerror(errno));
}

std::uint32_t crc32(std::string_view data) {
  static const auto table = [] {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
      std::uint32_t c = i;
      for (int bit = 0; bit < 8; ++bit) c = (c >> 1) ^ (c & 1 ? 0xEDB88320u : 0u);
      t[i] = c;
    }
    return t;
  }();
  std::uint32_t crc = ~0u;
  for (char c : data) crc = table[(crc ^ static_cast<unsigned char>(c)) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

struct Entry {
  std::uint64_t sequence;
  std::string_view record;
};

std::optional<Entry> decode(std::string_view line) {
  if (line.size() < 10 || line[8] != ' ') return std::nullopt;
  std::uint32_t crc{};
  const auto crc_end = std::from_chars(line.data(), line.data() + 8, crc, 16);
  const std::string_view body = line.substr(9);
  if (crc_end.ptr != line.data() + 8 || crc != crc32(body)) return std::nullopt;
  Entry entry{};
  const char* end = body.data() + body.size();
  const auto [ptr, error] = std::from_chars(body.data(), end, entry.sequence);
  if (error != std::errc{} || ptr == end || *ptr != ' ') return std::nullopt;
  entry.record = body.substr(static_cast<std::size_t>(ptr - body.data()) + 1);
  return entry;
}

// Damage to a newline joins two records into one bad line. Finding a valid
// record at the end of such a line shows that it is not just a cut-off write.
bool hides_record(std::string_view line) {
  for (std::size_t at = 1; at < line.size(); ++at) {
    if (decode(line.substr(at))) return true;
  }
  return false;
}

std::string read_all(int fd) {
  std::string content;
  std::array<char, 1 << 16> buffer;
  while (true) {
    const ssize_t n = ::read(fd, buffer.data(), buffer.size());
    if (n == 0) return content;
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) fail("read");
    content.append(buffer.data(), static_cast<std::size_t>(n));
  }
}

// Makes a newly created file's directory entry durable.
void sync_directory(const std::string& path) {
  auto directory = std::filesystem::path(path).parent_path();
  if (directory.empty()) directory = ".";
  const int fd = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) fail("open directory");
  const int result = ::fsync(fd);
  ::close(fd);
  if (result != 0) fail("sync directory");
}

void write_all(int fd, std::string_view data) {
  while (!data.empty()) {
    const ssize_t n = ::write(fd, data.data(), data.size());
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) fail("write");
    data.remove_prefix(static_cast<std::size_t>(n));
  }
}

struct File {  // closes itself
  int fd;
  ~File() {
    if (fd >= 0) ::close(fd);
  }
};

constexpr char kSnapshotHeader[] = "orderbook-snapshot-3";

// All but standard input, output and error.
void close_files() {
#ifdef __linux__
  if (::syscall(SYS_close_range, 3u, ~0u, 0u) == 0) return;
#endif
  const int limit = static_cast<int>(std::min(::sysconf(_SC_OPEN_MAX), 65'536L));
  for (int fd = 3; fd < limit; ++fd) ::close(fd);
}

}  // namespace

Journal::Journal(const std::string& path) : path_(path) {
  const std::string lock_path = path + ".lock";
  lock_ = ::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (lock_ < 0) fail("open " + lock_path);
  try {
    if (::flock(lock_, LOCK_EX | LOCK_NB) != 0) fail("lock " + lock_path);
    open_file();
  } catch (...) {
    ::close(lock_);
    throw;
  }
}

Journal::~Journal() {
  ::close(fd_);
  ::close(lock_);
}

void Journal::open_file() {
  fd_ = ::open(path_.c_str(), O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
  if (fd_ < 0) fail("open " + path_);
}

void Journal::load(const std::function<void(std::string_view)>& replay, std::uint64_t start) {
  const File old{::open((path_ + ".old").c_str(), O_RDONLY | O_CLOEXEC)};
  if (old.fd >= 0) {
    has_old_ = true;
    load_file(read_all(old.fd), replay, start, false);
  } else if (errno != ENOENT) {
    fail("open " + path_ + ".old");
  }
  load_file(read_all(fd_), replay, start, true);
  if (sequence_ < start) {  // the snapshot has everything that is here
    sequence_ = start;
    if (::ftruncate(fd_, 0) != 0) fail("truncate");
  }
  if (::fsync(fd_) != 0) fail("sync");
  if (sequence_ > 0 && ::lseek(fd_, 0, SEEK_END) == 0) mark_start();
  sync_directory(path_);
}

// Only the last file can end in an unfinished write: the one before it was
// synced before it was put aside.
void Journal::load_file(const std::string& content,
                        const std::function<void(std::string_view)>& replay, std::uint64_t start,
                        bool last_file) {
  const std::string_view all = content;
  std::size_t good = 0;  // end of the last valid record
  bool damaged = false;
  for (std::size_t at = 0; at < all.size();) {
    const auto newline = all.find('\n', at);
    if (newline == std::string_view::npos) {
      damaged = true;
      break;
    }
    const std::string_view line = all.substr(at, newline - at);
    const auto entry = decode(line);
    at = newline + 1;
    if (!entry && !hides_record(line)) {
      damaged = true;
      continue;  // keep looking: is there anything valid after this?
    }
    // The first record may be any that the snapshot does not leave a gap to.
    const bool expected = entry && (any_ ? entry->sequence == sequence_ : entry->sequence <= start);
    if (damaged || !expected) {
      throw std::runtime_error("journal: " + path_ + " is corrupt after byte " +
                               std::to_string(good));
    }
    any_ = true;
    sequence_ = entry->sequence + 1;
    good = at;
    if (entry->sequence >= start && !entry->record.empty()) replay(entry->record);
  }
  if (!damaged) return;
  if (!last_file) throw std::runtime_error("journal: " + path_ + ".old is corrupt");
  if (::ftruncate(fd_, static_cast<off_t>(good)) != 0) fail("truncate");
}

void Journal::rotate() {
  if (!pending_.empty()) throw std::runtime_error("journal: rotate before sync");
  if (has_old_) throw std::runtime_error("journal: rotate before drop_old");
  if (std::rename(path_.c_str(), (path_ + ".old").c_str()) != 0) fail("rename " + path_);
  has_old_ = true;
  ::close(fd_);
  open_file();
  mark_start();
  sync_directory(path_);
}

// An empty record. Its number shows that earlier ones existed, so a lost
// snapshot is noticed even if nothing has been logged since.
void Journal::mark_start() {
  append({});
  sync();
}

void Journal::drop_old() {
  if (std::remove((path_ + ".old").c_str()) != 0) fail("remove " + path_ + ".old");
  sync_directory(path_);
  has_old_ = false;
}

void Journal::append(std::string_view record) {
  if (record.find('\n') != std::string_view::npos) {
    throw std::runtime_error("journal: record contains a newline");
  }
  std::string body = std::to_string(sequence_++) + ' ';
  body += record;
  char crc[10];
  std::snprintf(crc, sizeof crc, "%08x ", static_cast<unsigned>(crc32(body)));
  pending_ += crc;
  pending_ += body;
  pending_ += '\n';
}

void Journal::sync() {
  if (pending_.empty()) return;
  write_all(fd_, pending_);
  if (::fsync(fd_) != 0) fail("sync");
  pending_.clear();
}

// The journal is opened first, because its lock also protects the snapshot.
Store::Store(const std::string& path, std::uint64_t snapshot_every)
    : snapshot_path_(path + ".snapshot"), snapshot_every_(snapshot_every), journal_(path) {
  const File file{::open(snapshot_path_.c_str(), O_RDONLY | O_CLOEXEC)};
  if (file.fd >= 0) {
    // First line: name, and the crc32 of everything after it. Then the number
    // of the first journal record that is not included, and the books.
    const std::string content = read_all(file.fd);
    const auto newline = content.find('\n');
    std::istringstream header(content.substr(0, newline));
    std::string name;
    std::uint32_t crc = 0;
    header >> name >> std::hex >> crc;
    if (newline == std::string::npos || !header || name != kSnapshotHeader ||
        crc != crc32(std::string_view(content).substr(newline + 1))) {
      throw std::runtime_error("journal: " + snapshot_path_ + " is corrupt");
    }
    std::istringstream body(content.substr(newline + 1));
    body >> snapshot_sequence_;
    if (!body) throw std::runtime_error("journal: " + snapshot_path_ + " is corrupt");
    exchange_ = Exchange::load(body);
  } else if (errno != ENOENT) {
    fail("open " + snapshot_path_);
  }
  journal_.load(
      [&](std::string_view command) {
        exchange_.replay(command);
        ++replayed_;
      },
      snapshot_sequence_);

  // Tidy up after a snapshot that did not finish.
  const std::filesystem::path snapshot(snapshot_path_);
  const auto directory = snapshot.has_parent_path() ? snapshot.parent_path() : ".";
  const std::string leftover = snapshot.filename().string() + ".new.";
  for (const auto& entry : std::filesystem::directory_iterator(directory)) {
    if (entry.path().filename().string().starts_with(leftover)) {
      std::filesystem::remove(entry.path());
    }
  }
  if (journal_.has_old()) {
    // Everything is in memory now. The snapshot covers both files, so the
    // current one does not need to be rotated.
    write_snapshot();
    install_snapshot();
  }
}

Store::~Store() {
  try {
    finish_snapshot(true);
  } catch (const std::exception&) {
    // The journal still has everything; the next start tidies up.
  }
}

void Store::sync() {
  journal_.sync();
  finish_snapshot(false);
  if (!snapshot_running() && journal_.next_sequence() - snapshot_sequence_ >= snapshot_every_) {
    start_snapshot();
  }
}

void Store::write_snapshot() {
  temporary_ = snapshot_path_ + ".new." + std::to_string(::getpid());
  std::ostringstream body;
  body << journal_.next_sequence() << '\n';
  exchange_.save(body);
  const std::string text = body.str();
  std::ostringstream header;
  header << kSnapshotHeader << ' ' << std::hex << crc32(text) << '\n';

  const File file{::open(temporary_.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600)};
  if (file.fd < 0) fail("open " + temporary_);
  write_all(file.fd, header.str());
  write_all(file.fd, text);
  if (::fsync(file.fd) != 0) fail("sync " + temporary_);
}

// The new snapshot replaces the old one in a single step, and old records are
// deleted only after that. A crash in between leaves records that the snapshot
// already has, which load() skips by number.
void Store::install_snapshot() {
  if (std::rename(temporary_.c_str(), snapshot_path_.c_str()) != 0) fail("rename " + temporary_);
  sync_directory(snapshot_path_);
  journal_.drop_old();
}

void Store::start_snapshot() {
  finish_snapshot(true);
  journal_.sync();
  journal_.rotate();
  snapshot_sequence_ = journal_.next_sequence();

  const pid_t child = ::fork();
  if (child < 0) fail("fork");
  if (child == 0) {
#ifdef __linux__
    ::prctl(PR_SET_PDEATHSIG, SIGKILL);  // if the parent dies, so does this
#endif
    // Let go of the parent's files, or its connections and lock would stay
    // open for as long as this takes. Only the parent installs the result: a
    // child that outlives it must not replace a newer snapshot.
    close_files();
    try {
      write_snapshot();
      ::_exit(0);
    } catch (...) {
      ::_exit(1);
    }
  }
  child_ = child;
  temporary_ = snapshot_path_ + ".new." + std::to_string(child);
}

void Store::finish_snapshot(bool wait) {
  if (!snapshot_running()) return;
  int status = 0;
  pid_t done;
  do {
    done = ::waitpid(child_, &status, wait ? 0 : WNOHANG);
  } while (done < 0 && errno == EINTR);
  if (done == 0) return;
  child_ = 0;
  if (done < 0) fail("wait for snapshot");
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    throw std::runtime_error("journal: writing the snapshot failed");
  }
  install_snapshot();
}

}  // namespace orderbook
