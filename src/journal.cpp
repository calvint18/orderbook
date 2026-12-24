#include "orderbook/journal.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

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

constexpr char kSnapshotHeader[] = "orderbook-snapshot-1";

}  // namespace

Journal::Journal(const std::string& path) : path_(path) {
  fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
  if (fd_ < 0) fail("open " + path);
  if (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
    const int error = errno;
    ::close(fd_);
    errno = error;
    fail("lock " + path);
  }
}

Journal::~Journal() { ::close(fd_); }

void Journal::load(const std::function<void(std::string_view)>& replay, std::uint64_t start) {
  const std::string content = read_all(fd_);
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
    const bool expected = entry && (good == 0 ? entry->sequence <= start
                                              : entry->sequence == sequence_);
    if (damaged || !expected) {
      throw std::runtime_error("journal: " + path_ + " is corrupt at byte " +
                               std::to_string(good));
    }
    sequence_ = entry->sequence + 1;
    good = at;
    if (entry->sequence >= start) replay(entry->record);
  }
  if (sequence_ < start) {  // the snapshot has everything that is here
    sequence_ = start;
    good = 0;
  }
  if (good < all.size() && ::ftruncate(fd_, static_cast<off_t>(good)) != 0) fail("truncate");
  if (::fsync(fd_) != 0) fail("sync");
  sync_directory(path_);
}

void Journal::clear() {
  if (!pending_.empty()) throw std::runtime_error("journal: clear before sync");
  if (::ftruncate(fd_, 0) != 0) fail("truncate");
  if (::fsync(fd_) != 0) fail("sync");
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
}

void Store::sync() {
  journal_.sync();
  if (journal_.next_sequence() - snapshot_sequence_ >= snapshot_every_) snapshot();
}

// The new snapshot replaces the old one in a single step, and the journal is
// cleared only after that. A crash in between leaves records that the snapshot
// already has, which load() skips by number.
void Store::snapshot() {
  journal_.sync();
  std::ostringstream body;
  body << journal_.next_sequence() << '\n';
  exchange_.save(body);
  const std::string text = body.str();
  std::ostringstream header;
  header << kSnapshotHeader << ' ' << std::hex << crc32(text) << '\n';

  const std::string temporary = snapshot_path_ + ".new";
  {
    const File file{::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600)};
    if (file.fd < 0) fail("open " + temporary);
    write_all(file.fd, header.str());
    write_all(file.fd, text);
    if (::fsync(file.fd) != 0) fail("sync " + temporary);
  }
  if (std::rename(temporary.c_str(), snapshot_path_.c_str()) != 0) fail("rename " + temporary);
  sync_directory(snapshot_path_);
  snapshot_sequence_ = journal_.next_sequence();
  journal_.clear();
}

}  // namespace orderbook
