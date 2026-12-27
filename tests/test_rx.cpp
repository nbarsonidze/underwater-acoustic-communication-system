#include "Arduino.h"
#include "esp_adc/adc_continuous.h"
#include "../ESP32_Acoustic_RX/Receiver.h"
#include <cassert>
#include <iostream>
SerialMock Serial; uint64_t mockClock=0;
extern uint32_t adcErrors,adcRestarts,seenOverflows;
extern volatile uint32_t overflows;
extern LinkV2::Receiver receiver;
void loop();
void reportEvent(const LinkV2::Event &event);
int main() {
  // A timeout is ordinary; it must not restart a healthy ADC.
  loop(); assert(adcErrors==0&&adcRestarts==0);
  // Lost samples require discarding the driver queue as well as decoder state.
  overflows=3; loop();
  assert(adcRestarts==1&&seenOverflows==3&&adcErrors==0);
  assert(AdcMock::stops==1&&AdcMock::flushes==1&&AdcMock::deinits==0&&AdcMock::starts==1);
  loop(); assert(adcRestarts==1);
  AdcMock::readResult=9; loop();
  assert(adcErrors==1&&adcRestarts==2&&AdcMock::flushes==2&&AdcMock::deinits==0);
  AdcMock::readResult=ESP_ERR_TIMEOUT;
  for(const char c:std::string("list off\n")) Serial.in.push_back(c);
  loop(); assert(!receiver.listRepair);
  for(const char c:std::string("list on\n")) Serial.in.push_back(c);
  loop(); assert(receiver.listRepair);
  LinkV2::Event event{};
  event.valid=true;
  const uint8_t text[]={'H','i','\n','\r',0x1b,0xc3,0xa9};
  event.length=sizeof text;
  memcpy(event.payload,text,sizeof text);
  Serial.out.clear();
  reportEvent(event);
  const auto textStart=Serial.out.find("text=");
  assert(textStart!=std::string::npos);
  assert(Serial.out.substr(textStart)=="text=Hi\\x0a\\x0d\\x1b\xc3\xa9\n");
  std::cout<<"PASS RX ADC restart, list commands and serial text escaping\n";
}
