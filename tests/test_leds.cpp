#include "Arduino.h"
#include "../ESP32_Acoustic_RX/ReceiveLeds.h"
#include <cassert>
#include <iostream>

uint64_t mockClock=0;
static uint16_t outputs=0;

void digitalWrite(int pin,int level) {
  unsigned i=0;
  while(i<ReceiveLeds::count && ReceiveLeds::pins[i]!=pin) ++i;
  assert(i<ReceiveLeds::count);
  if(level) outputs|=1U<<i;
  else outputs&=~(1U<<i);
  assert(__builtin_popcount(outputs)<=5);
}

int main() {
  using namespace ReceiveLeds;
  begin();
  assert(!outputs);
  update(true);
  assert(outputs==1);
  mockClock=stepMs*1000;
  update(true);
  assert(outputs==2);

  mockClock+=(gapMs-1)*1000;
  update(false);
  assert(outputs!=0);
  mockClock+=1000;
  update(false);
  assert(!outputs);
  update(true);
  assert(outputs==1);

  received();
  update(false);
  assert(outputs==flashMask);
  mockClock+=(flashMs-1)*1000;
  update(false);
  assert(outputs==flashMask);
  mockClock+=1000;
  update(false);
  assert(!outputs);

  mockClock=uint64_t(UINT32_MAX-10)*1000;
  received(1);
  update(false);
  assert(outputs==1);
  mockClock+=(flashMs-1)*1000;
  update(false);
  assert(outputs==1);
  mockClock+=1000;
  update(false);
  assert(!outputs);
  std::cout<<"PASS receive LED chase, idle timeout, completion flashes, current cap and clock rollover\n";
}
