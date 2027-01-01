#include <cassert>
#include <cstdint>
#include <vector>
#include "device/OutputExpander.h"

struct Fake {
  bool enabled = false;
  bool writeOk = true;
  bool enableOk = true;
  int failuresRemaining = 0;
  int waits = 0;
  std::vector<uint8_t> writes;
  static bool write(void* ctx, uint8_t mask) {
    Fake& f = *static_cast<Fake*>(ctx);
    f.writes.push_back(mask);
    if (f.failuresRemaining > 0) {
      --f.failuresRemaining;
      return false;
    }
    return f.writeOk;
  }
  static bool retryWrite(void* ctx, uint8_t mask) {
    Fake& f = *static_cast<Fake*>(ctx);
    return retryOutputWrite([&]() { return write(ctx, mask); }, [&]() { ++f.waits; });
  }
  static void disable(void* ctx) { static_cast<Fake*>(ctx)->enabled = false; }
  static bool enable(void* ctx) {
    Fake& f = *static_cast<Fake*>(ctx);
    f.enabled = f.enableOk;
    return f.enableOk;
  }
};

int main() {
  int attempts = 0;
  int waits = 0;
  assert(retryOutputWrite([&]() { return ++attempts == 2; }, [&]() { ++waits; }));
  assert(attempts == 2 && waits == 1);
  attempts = waits = 0;
  assert(retryOutputWrite([&]() { return ++attempts == 3; }, [&]() { ++waits; }));
  assert(attempts == 3 && waits == 2);
  attempts = waits = 0;
  assert(!retryOutputWrite([&]() { ++attempts; return false; }, [&]() { ++waits; }));
  assert(attempts == 3 && waits == 2);

  Fake retryFake;
  OutputExpander retried(&retryFake, Fake::retryWrite, Fake::disable, Fake::enable);
  assert(retried.initialize() && retried.arm());
  retryFake.failuresRemaining = 2;
  assert(retried.set(3, true));
  assert(retryFake.enabled && retried.mask() == 0xf7 && retryFake.waits == 2);
  retryFake.failuresRemaining = 3;
  assert(!retried.set(3, false));
  assert(!retryFake.enabled && !retried.armed() && !retried.ready());

  Fake f;
  OutputExpander outputs(&f, Fake::write, Fake::disable, Fake::enable);
  assert(!outputs.set(0, true));
  assert(outputs.initialize() && !f.enabled && f.writes.back() == 0xff);
  assert(outputs.arm() && f.enabled && f.writes.back() == 0xff);
  assert(outputs.set(0, true) && outputs.mask() == 0xfe);
  assert(outputs.set(7, true) && outputs.mask() == 0x7e);
  assert(outputs.set(0, false) && outputs.mask() == 0x7f);
  assert(!outputs.set(8, true));

  f.writeOk = false;
  assert(!outputs.set(2, true));
  assert(!f.enabled && !outputs.armed() && !outputs.ready());
  assert(!outputs.set(7, false));
  assert(!outputs.initialize() && !f.enabled);
  f.writeOk = true;
  assert(outputs.initialize() && outputs.mask() == 0xff && !f.enabled);
  assert(outputs.arm() && outputs.mask() == 0xff);
  assert(outputs.set(4, true) && outputs.mask() == 0xef);
  outputs.disarm();
  assert(!f.enabled && !outputs.armed() && !outputs.ready());
  assert(!outputs.arm());
  assert(outputs.initialize());
  f.enableOk = false;
  assert(!outputs.arm() && !outputs.armed() && !f.enabled);
}
