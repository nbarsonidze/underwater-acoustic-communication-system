#pragma once
#include <Arduino.h>
#include "LinkV2.h"
#include <avr/interrupt.h>

// Pin labels match the two separate shutdown nets in the perfboard netlist.
namespace Bridge {
constexpr uint8_t sdA = 7, sdB = 8, pwmA = 9, pwmB = 10;
constexpr uint16_t deadTicks = 16;  // 1.000 us at 16 MHz, on both commutations.
constexpr uint8_t wave = _BV(COM1A1) | _BV(COM1B1) | _BV(COM1B0);
static volatile bool cutoffTripped = false;

inline void inhibit() {
  digitalWrite(sdA, HIGH);
  digitalWrite(sdB, HIGH);
}
inline void off() {
  inhibit();                       // Assert both SDs before disconnecting OC pins.
  TCCR2B = 0;
  TIMSK2 = 0;
  delayMicroseconds(3);
  TCCR1A = 0;
  digitalWrite(pwmA, LOW);
  digitalWrite(pwmB, LOW);
}
inline void begin() {
  // Set output latches before changing pin directions. External SD pull-ups
  // and HIN/LIN pull-downs must hold the same state during reset/bootloader.
  digitalWrite(sdA, HIGH);
  digitalWrite(sdB, HIGH);
  pinMode(sdA, OUTPUT);
  pinMode(sdB, OUTPUT);
  off();
  pinMode(pwmA, OUTPUT);
  pinMode(pwmB, OUTPUT);
  TCCR2A = _BV(WGM21);            // Timer2 is reserved for the burst cutoff.
}
inline void frequency(uint32_t requested) {
  off();
  const uint16_t top = LinkV2::carrierTop(requested);
  TCCR1B = 0;
  TCCR1A = 0;
  TCNT1 = 0;
  TCCR1B = _BV(WGM13);            // Mode 8, stopped while TOP is written.
  ICR1 = top;
  const uint16_t compareA = (top - deadTicks) / 2;
  OCR1A = compareA;  // OC1A non-inverting, OC1B inverting.
  OCR1B = compareA + deadTicks;
  TCCR1B = _BV(WGM13) | _BV(CS10);
}
inline void charge(uint8_t shutdown, uint8_t lowSideCommand) {
  // Other driver stays inhibited. Only this leg's LOW MOSFET gets a pulse.
  digitalWrite(shutdown, LOW);
  delayMicroseconds(3);
  digitalWrite(lowSideCommand, HIGH);
  delayMicroseconds(100);
  digitalWrite(lowSideCommand, LOW);
  digitalWrite(shutdown, HIGH);
  delayMicroseconds(3);
}
inline void start(uint16_t widthUs) {
  // Entry condition: both legs inhibited and both PWM GPIO latches low.
  charge(sdB, pwmA);               // U2 LIN, U1 disabled.
  charge(sdA, pwmB);               // U1 LIN, U2 disabled.
  TCCR1A = wave;                   // Reconnect behind shutdown and settle.
  delayMicroseconds(60);           // >4 carrier periods even at 68 kHz.
  TCNT2 = 0;
  OCR2A = uint8_t((widthUs + 1000U + 63U) / 64U - 1U);
  TIFR2 = _BV(OCF2A);             // Clear stale compare flag (write one).
  TIMSK2 = _BV(OCIE2A);
  TCCR2B = _BV(CS22) | _BV(CS21) | _BV(CS20);  // 64 us/tick.
  digitalWrite(sdA, LOW);
  digitalWrite(sdB, LOW);
}
}

// Independent of foreground scheduling while AVR interrupts are running.
ISR(TIMER2_COMPA_vect) {
  Bridge::inhibit();
  TCCR2B = 0;
  TIMSK2 = 0;
  TCCR1A = 0;
  Bridge::cutoffTripped = true;
}
