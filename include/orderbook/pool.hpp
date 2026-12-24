#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace orderbook {

// Array that grows in fixed-size chunks, so growing never copies elements or
// moves them in memory.
template <class T>
class Pool {
  static_assert(std::is_trivially_copyable_v<T>);

 public:
  Pool() = default;
  Pool(const Pool& other) {
    reserve(other.size_);
    for (std::size_t c = 0; c * kChunk < other.size_; ++c) {
      std::copy_n(other.chunks_[c].get(), std::min(kChunk, other.size_ - c * kChunk),
                  chunks_[c].get());
    }
    size_ = other.size_;
  }
  Pool(Pool&& other) noexcept
      : chunks_(std::exchange(other.chunks_, {})), size_(std::exchange(other.size_, 0)) {}
  Pool& operator=(Pool other) noexcept {
    std::swap(chunks_, other.chunks_);
    std::swap(size_, other.size_);
    return *this;
  }

  std::size_t size() const { return size_; }
  T& operator[](std::size_t i) { return chunks_[i / kChunk][i % kChunk]; }
  const T& operator[](std::size_t i) const { return chunks_[i / kChunk][i % kChunk]; }

  void push_back(const T& value) {
    reserve(size_ + 1);
    (*this)[size_++] = value;
  }

  void reserve(std::size_t count) {
    while (chunks_.size() * kChunk < count) {
      chunks_.push_back(std::make_unique_for_overwrite<T[]>(kChunk));
    }
  }

 private:
  static constexpr std::size_t kChunk = 1024;
  std::vector<std::unique_ptr<T[]>> chunks_;
  std::size_t size_ = 0;
};

}  // namespace orderbook
