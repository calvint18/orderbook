#pragma once

#include <bit>
#include <cmath>
#include <cstdint>

namespace orderbook::same_math {

// exp, log and cos from the standard library differ in the last digit between
// systems, which is enough to turn a simulated day into another one. These use
// only operations that IEEE 754 defines exactly. They are accurate to about
// 1e-14, for the ordinary values that a simulation needs.

inline double exp(double x) {
  if (x < -700) return 0;
  if (x > 700) x = 700;
  const double n = std::floor(x * 1.4426950408889634 + 0.5);
  // ln 2 in two parts, so that the subtraction keeps its precision.
  const double r = (x - n * 0.693147180369123816490) - n * 1.90821492927058770002e-10;
  double sum = 1;
  for (int i = 14; i > 0; --i) sum = 1 + sum * r / i;
  return sum * std::bit_cast<double>(static_cast<std::uint64_t>(static_cast<std::int64_t>(n) + 1023) << 52);
}

// For positive, normal numbers.
inline double log(double x) {
  auto bits = std::bit_cast<std::uint64_t>(x);
  auto power = static_cast<std::int64_t>(bits >> 52) - 1023;
  double m = std::bit_cast<double>((bits & 0xFFFFFFFFFFFFF) | (std::uint64_t{1023} << 52));
  if (m > 1.4142135623730951) m /= 2, ++power;
  const double t = (m - 1) / (m + 1), square = t * t;
  double sum = 0;
  for (int i = 23; i > 0; i -= 2) sum = sum * square + 1.0 / i;
  return 2 * t * sum + static_cast<double>(power) * 0.6931471805599453;
}

// The cosine of a full turn times x, for x from 0 to 1.
inline double cos_turn(double x) {
  if (x > 0.5) x = 1 - x;
  const bool negative = x > 0.25;
  if (negative) x = 0.5 - x;
  const double angle = 6.283185307179586 * x, square = angle * angle;
  double sum = 1;
  for (int i = 20; i > 0; i -= 2) sum = 1 - sum * square / (i * (i - 1));
  return negative ? -sum : sum;
}

}  // namespace orderbook::same_math
