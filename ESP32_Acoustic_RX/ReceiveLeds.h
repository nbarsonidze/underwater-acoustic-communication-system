#pragma once
#include <Arduino.h>

namespace ReceiveLeds {
// Physical order around the ring. LED 6 uses GPIO23 because GPIO35 is input-only.
constexpr uint8_t pins[]={2,13,12,14,27,23,32,33,25,26};
constexpr unsigned count=sizeof pins/sizeof pins[0];
constexpr uint32_t stepMs=80, gapMs=120, flashMs=180;
constexpr uint16_t all=(1U<<count)-1;
// The LEDs share the 3V3 rail with the display backlight. The standard
// completion flash lights alternate LEDs to limit the load.
constexpr uint16_t flashMask=all&0x5555;
static uint16_t lit=0;
static uint16_t completionMask=flashMask;
static uint32_t chaseStarted=0, lastActive=0, flashStarted=0;
static bool chasing=false, flashing=false;

inline void write(uint16_t next) {
  const uint16_t changed=lit^next;
  for(unsigned i=0;i<count;++i)
    if((changed&~next)&(1U<<i)) digitalWrite(pins[i],LOW);
  for(unsigned i=0;i<count;++i)
    if((changed&next)&(1U<<i)) digitalWrite(pins[i],HIGH);
  lit=next;
}

inline void begin() {
  for(const auto pin:pins) {
    pinMode(pin,OUTPUT);
    digitalWrite(pin,LOW);
  }
}

inline void received(uint16_t mask=flashMask) {
  completionMask=mask;
  flashStarted=millis();
  flashing=true;
  chasing=false;
}

inline void update(bool active) {
  const uint32_t now=millis();
  if(active) {
    if(!chasing) chaseStarted=now;
    lastActive=now;
    chasing=true;
  } else if(chasing && now-lastActive>=gapMs) chasing=false;

  if(flashing && now-flashStarted>=flashMs) flashing=false;
  uint16_t next=0;
  if(flashing) next=completionMask;
  else if(chasing) next=1U<<((now-chaseStarted)/stepMs%count);

  write(next);
}
}
