#pragma once
#include <stdint.h>

namespace FastLink {
constexpr uint8_t maxPayload = 96, headerBytes = 16, bodyOverhead = 10;
constexpr uint8_t maxWire = headerBytes + maxPayload + bodyOverhead;
constexpr uint8_t preambleSize = 16;
enum Kind : uint8_t {
  Start = 1, Data, Parity, Inline, Icon,
  ColorStart, ColorData, ColorParity, ColorIcon, ColorInline, ColorCodedData, ColorCodedRepair
};
struct Frame {
  uint32_t id=0;
  uint8_t kind=0,index=0,length=0,block=maxPayload;
  uint8_t payload[maxPayload]{};
};
inline uint8_t training(uint8_t index) {
  // Four pairs per byte, MSB first. One carrier burst per training symbol.
  const uint8_t pattern[] = {0x36, 0x1e, 0xc9, 0x72};
  return (pattern[index / 4] >> (6 - 2 * (index & 3))) & 3;
}
enum Timing : uint8_t { Normal, Slow, Fast, Rate625, Rate800 };
inline uint16_t offset(uint8_t slot, Timing timing) {
  // Keep enough silence across the last-to-first slot transition for bridge precharge.
  if(timing==Rate625) return 275+750*slot;
  if(timing==Rate800) return 231+575*slot;
  const uint16_t us = 2000 + (uint16_t(slot) * 4000UL + 1) / 3;
  return timing==Slow ? us*2 : timing==Fast ? us/2 : us;
}
inline uint16_t period(Timing timing) {
  switch(timing) {
    case Slow: return 16000;
    case Fast: return 4000;
    case Rate625: return 3200;
    case Rate800: return 2500;
    default: return 8000;
  }
}
inline uint16_t burst(Timing timing) { return period(timing)/8; }
inline uint32_t get32(const uint8_t *p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline bool unhex(const char *text, uint8_t *out, uint8_t limit, uint8_t &count) {
  count = 0;
  auto digit = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  while (*text) {
    if (count == limit || !text[1]) return false;
    const int high = digit(*text++), low = digit(*text++);
    if (high < 0 || low < 0) return false;
    out[count++] = (high << 4) | low;
  }
  return count;
}
}

