#pragma once
#include <cstdlib>
#include <iostream>

// Unlike assert(), stays active in release builds.
#define CHECK(condition)                                                          \
  do {                                                                            \
    if (!(condition)) {                                                           \
      std::cerr << __FILE__ << ':' << __LINE__ << ": failed: " #condition << '\n'; \
      std::exit(1);                                                               \
    }                                                                             \
  } while (false)
