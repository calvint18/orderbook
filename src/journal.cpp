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

}  // namespace

Journal::Journal(const std::string& path, const std::function<void(std::string_view)>& replay) {
  fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
  if (fd_ < 0) fail("open " + path);
  try {
    load(path, replay);
  } catch (...) {
    ::close(fd_);
    throw;
  }
}

Journal::~Journal() { ::close(fd_); }

void Journal::load(const std::string& path,
                   const std::function<void(std::string_view)>& replay) {
  if (::flock(fd_, LOCK_EX | LOCK_NB) != 0) fail("lock " + path);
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
    if (damaged || !entry || entry->sequence != sequence_) {
      throw std::runtime_error("journal: " + path + " is corrupt after record " +
                               std::to_string(sequence_));
    }
    ++sequence_;
    good = at;
    replay(entry->record);
  }
  if (damaged && ::ftruncate(fd_, static_cast<off_t>(good)) != 0) fail("truncate");
  if (::fsync(fd_) != 0) fail("sync");
  sync_directory(path);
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
  std::string_view left = pending_;
  while (!left.empty()) {
    const ssize_t n = ::write(fd_, left.data(), left.size());
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) fail("write");
    left.remove_prefix(static_cast<std::size_t>(n));
  }
  if (::fsync(fd_) != 0) fail("sync");
  pending_.clear();
}

}  // namespace orderbook
