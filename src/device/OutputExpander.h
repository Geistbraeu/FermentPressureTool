#ifndef OUTPUT_EXPANDER_H
#define OUTPUT_EXPANDER_H

#include <stdint.h>

constexpr uint8_t outputMask(uint8_t mask, uint8_t channel, bool active) {
  return active ? static_cast<uint8_t>(mask & ~(1u << channel))
                : static_cast<uint8_t>(mask | (1u << channel));
}

template <typename Write, typename Wait>
bool retryOutputWrite(Write write, Wait wait) {
  for (uint8_t attempt = 0; attempt < 3; ++attempt) {
    if (write()) return true;
    if (attempt < 2) wait();
  }
  return false;
}

// The caller must serialize every operation, including access to the I2C bus.
class OutputExpander {
public:
  using Write = bool (*)(void*, uint8_t);
  using Disable = void (*)(void*);
  using Enable = bool (*)(void*);

  OutputExpander(void* context, Write write, Disable disable, Enable enable)
      : context_(context), write_(write), disable_(disable), enable_(enable) {}

  bool initialize() {
    disable_(context_);
    armed_ = false;
    mask_ = 0xff;
    ready_ = write_(context_, mask_);
    return ready_;
  }

  bool arm() {
    if (!ready_ || armed_) return false;
    if (!write_(context_, 0xff)) {
      fail();
      return false;
    }
    mask_ = 0xff;
    if (!enable_(context_)) {
      fail();
      return false;
    }
    armed_ = true;
    return true;
  }

  bool set(uint8_t channel, bool active) {
    if (!ready_ || !armed_ || channel >= 8) return false;
    const uint8_t next = outputMask(mask_, channel, active);
    if (next == mask_) return true;
    if (!write_(context_, next)) {
      fail();
      return false;
    }
    mask_ = next;
    return true;
  }

  void disarm() {
    disable_(context_);
    armed_ = false;
    ready_ = false;
    mask_ = 0xff;
  }

  bool armed() const { return armed_; }
  bool ready() const { return ready_; }
  uint8_t mask() const { return mask_; }

private:
  void fail() {
    disable_(context_);
    armed_ = false;
    ready_ = false;
    mask_ = 0xff;
  }

  void* context_;
  Write write_;
  Disable disable_;
  Enable enable_;
  uint8_t mask_ = 0xff;
  bool ready_ = false;
  bool armed_ = false;
};

#endif
