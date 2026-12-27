#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>
#define F(s) s
#define PROGMEM
inline uint8_t pgm_read_byte(const uint8_t *p){return *p;}
#define IRAM_ATTR
#define _BV(bit) (1U << (bit))
constexpr int OUTPUT = 1, INPUT = 0, LOW = 0, HIGH = 1;
constexpr int WGM11 = 1, WGM12 = 3, WGM13 = 4, CS10 = 0;
constexpr int COM1A1 = 7, COM1B1 = 5, COM1B0 = 4;
extern uint64_t mockClock;
struct SerialMock {
  std::string out;
  std::deque<char> in;
  bool slow=false;
  void cost(size_t n) { if(slow) mockClock+=n*87; }
  void begin(unsigned long) {}
  int available() { return in.size(); }
  int read() { const char c = in.front(); in.pop_front(); return c; }
  void print(const char *s) { const std::string value=s; out+=value; cost(value.size()); }
  void print(char *s) { print(static_cast<const char *>(s)); }
  template <typename T> void print(T v) { const std::string value=std::to_string(v); out+=value; cost(value.size()); }
  void println() { out += '\n'; cost(1); }
  template <typename T> void println(T v) { print(v); println(); }
  template <typename... Args> void printf(const char *fmt, Args... args) {
    char buf[768]; std::snprintf(buf, sizeof buf, fmt, args...); out += buf; cost(std::string(buf).size());
  }
  void write(const uint8_t *p, size_t n) { out.append(reinterpret_cast<const char *>(p), n); cost(n); }
};
struct Burst { uint64_t start, end; };
extern SerialMock Serial;
extern uint64_t mockClock;
extern std::vector<Burst> gates;
struct GateRegister { GateRegister &operator=(int v); };
extern GateRegister TCCR1A;
extern uint16_t TCCR1B, TCNT1, ICR1, OCR1A, OCR1B;
inline uint32_t micros() { mockClock += 4; return mockClock; }
inline uint32_t millis() { return mockClock / 1000; }
inline void delayMicroseconds(unsigned n) { mockClock += n; }
inline void pinMode(int, int) {}
void digitalWrite(int pin, int level);
inline void delay(unsigned long ms) { mockClock += ms * 1000; }

constexpr unsigned WGM21=1, CS22=2, CS21=1, CS20=0, OCF2A=1, OCIE2A=1;
extern uint8_t TCCR2A,TCCR2B,TIMSK2,TIFR2,TCNT2,OCR2A;
