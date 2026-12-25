// A simulated board, down to the bits on the serial line. It prints the name of a
// serial port, and any program can use that as if the board were behind it:
//   board_sim
// It runs until it is killed.
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>

#include "Vboard.h"

int main() {
  const int port = posix_openpt(O_RDWR | O_NOCTTY);
  if (port < 0 || grantpt(port) != 0 || unlockpt(port) != 0) {
    std::puts("cannot make a serial port");
    return 1;
  }
  const char* name = ptsname(port);
  const int other = open(name, O_RDWR | O_NOCTTY);  // stays open, so that programs can come and go
  termios raw{};
  tcgetattr(other, &raw);
  cfmakeraw(&raw);
  tcsetattr(other, TCSANOW, &raw);
  std::puts(name);
  std::fflush(stdout);

  Vboard top;
  int in_wait = 0, in_bits = 0, out_wait = 0, out_bits = 0;
  unsigned in = 0, out = 0;
  const auto tick = [&] {
    top.clock = 0;
    top.eval();
    top.clock = 1;
    top.eval();
    // The bits that the board sends, taken in the middle of each.
    if (out_bits == 0) {
      if (!top.tx) {
        out_bits = 10;
        out_wait = BIT_CYCLES / 2;
      }
    } else if (--out_wait == 0) {
      out = (out >> 1) | (unsigned{top.tx} << 9);
      out_wait = BIT_CYCLES;
      if (--out_bits == 0) {
        const auto byte = static_cast<unsigned char>(out >> 1);
        if (!(out >> 9 & 1) || (out & 1)) std::fprintf(stderr, "a bad byte from the board\n");
        if (write(port, &byte, 1) != 1) std::exit(1);
      }
    }
    // The bits that it gets.
    if (in_bits != 0 && --in_wait == 0) {
      in >>= 1;
      in_wait = BIT_CYCLES;
      if (--in_bits == 0) in = 1;
      top.rx = in & 1;
    }
  };
  top.rx = 1;
  top.reset = 1;
  tick();
  tick();
  top.reset = 0;

  unsigned char buffer[4096];
  ssize_t size = 0, at = 0;
  for (int idle = 0;;) {
    if (in_bits == 0 && at < size) {
      in = 0x200u | unsigned{buffer[at++]} << 1;  // a 0, the byte, and a 1
      in_bits = 10;
      in_wait = BIT_CYCLES;
      top.rx = 0;
    }
    if (at == size) {
      // Simulated time stands still when nobody has anything to say.
      idle = out_bits || in_bits ? 0 : idle + 1;
      pollfd wait{port, POLLIN, 0};
      if ((idle > 100'000 && poll(&wait, 1, -1) > 0) || (idle % 64 == 0 && poll(&wait, 1, 0) > 0)) {
        size = read(port, buffer, sizeof buffer);
        if (size <= 0) return 1;
        at = 0;
        idle = 0;
      }
    }
    tick();
  }
}
