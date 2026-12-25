#pragma once

#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "orderbook/fast_itch.hpp"

namespace orderbook {

using Bytes = std::vector<unsigned char>;

template <class T>
void append_number(Bytes& out, T value) {
  value = fast_itch::load<T>(reinterpret_cast<const unsigned char*>(&value));  // swaps
  const auto* bytes = reinterpret_cast<const unsigned char*>(&value);
  out.insert(out.end(), bytes, bytes + sizeof value);
}

// SoupBinTCP, the session that Nasdaq runs order entry over: each packet is a
// two-byte length, a type, and a payload. The server numbers its 'S' packets, so
// that a client can ask for the ones that it missed. What the client sends has no
// such guarantee.
namespace soup {

inline void packet(Bytes& out, char type, std::span<const unsigned char> payload = {}) {
  append_number(out, static_cast<std::uint16_t>(payload.size() + 1));
  out.push_back(static_cast<unsigned char>(type));
  out.insert(out.end(), payload.begin(), payload.end());
}

// Text fields have a fixed size. Text is filled up on the right, numbers on the left.
inline void text(Bytes& out, std::string_view value, std::size_t size) {
  for (std::size_t i = 0; i < size; ++i) out.push_back(i < value.size() ? static_cast<unsigned char>(value[i]) : ' ');
}
inline void number(Bytes& out, std::uint64_t value) {
  const std::string digits = std::to_string(value);
  out.insert(out.end(), 20 - digits.size(), ' ');
  out.insert(out.end(), digits.begin(), digits.end());
}
inline std::string trimmed(std::span<const unsigned char> field) {
  std::string s(field.begin(), field.end());
  s.erase(0, s.find_first_not_of(' '));
  s.erase(s.find_last_not_of(' ') + 1);
  return s;
}
// False if the field is not a number.
inline bool read_number(std::span<const unsigned char> field, std::uint64_t& value) {
  const std::string s = trimmed(field);
  value = 0;
  for (const char c : s) {
    if (c < '0' || c > '9') return false;
    value = value * 10 + static_cast<std::uint64_t>(c - '0');
  }
  return !s.empty() && s.size() < 20;
}

constexpr std::size_t kLoginSize = 46, kAcceptedSize = 30;

// Cuts a stream of bytes back into packets.
class Reader {
 public:
  void add(std::span<const unsigned char> bytes) {
    buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(at_));
    at_ = 0;
    buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
  }
  // The payload is valid until the next add().
  bool next(char& type, std::span<const unsigned char>& payload) {
    if (buffer_.size() - at_ < 2) return false;
    const std::size_t size = fast_itch::load<std::uint16_t>(&buffer_[at_]);
    if (size == 0) {
      broken_ = true;
      return false;
    }
    if (buffer_.size() - at_ < 2 + size) return false;
    type = static_cast<char>(buffer_[at_ + 2]);
    payload = {buffer_.data() + at_ + 3, size - 1};
    at_ += 2 + size;
    return true;
  }
  bool broken() const { return broken_; }
  void clear() { *this = Reader(); }

 private:
  Bytes buffer_;
  std::size_t at_ = 0;
  bool broken_ = false;
};

}  // namespace soup
}  // namespace orderbook
