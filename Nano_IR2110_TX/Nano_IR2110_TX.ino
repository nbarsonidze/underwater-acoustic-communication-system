#include <Arduino.h>
#include <stdlib.h>
#include <string.h>
#include "LinkV2.h"
#include "ImageLink.h"
#include "ImageAsset.h"
#include "Bridge.h"
#include "FastLink.h"

#if !defined(__AVR_ATmega328P__) || F_CPU != 16000000UL
#error "Select a classic 16 MHz ATmega328P Nano (or Uno)."
#endif
LinkV2::PacketBits packet;
LinkV2::Profile settings=LinkV2::profile(LinkV2::rangeProfile);
uint8_t profileIndex=LinkV2::rangeProfile,sequence=0,currentSequence=0,repeats=3,copyNumber=0;
bool fec=true,busy=false,gated=false,pinging=false;
bool rejectedCommand=false, armed=false;
uint16_t eventIndex=0,testRemaining=0;
uint32_t frameStart=0,nextBurst=0,burstStart=0,frameEnd=0,nextRun=0,gapMs=500,carrierHz=0;
enum class Mode:uint8_t { Idle,Pulse,Ping,Demo,Test,Image,HostRange,HostFast };
Mode mode=Mode::Idle;
char payload[LinkV2::maxPayload+1]="HELLO";
uint8_t binaryPayload[32],binaryLength=0,imageIndex=0;
uint32_t imageId=0; bool imageParity=true;
uint8_t payloadLength(){return mode==Mode::Image||mode==Mode::HostRange?binaryLength:uint8_t(strlen(payload));}
char line[72]; uint8_t lineLength=0; bool tooLong=false;
uint8_t hostWire[FastLink::maxWire], hostLength=0, hostMode=0;
uint16_t hostFrames=0;
uint32_t hostIdle=0;

FastLink::Timing hostTiming() {
  switch(hostMode) {
    case 2: return FastLink::Slow;
    case 4: return FastLink::Fast;
    case 5: return FastLink::Rate625;
    case 6: return FastLink::Rate800;
    default: return FastLink::Normal;
  }
}

void gateOff() { Bridge::off(); gated=false; }
void setFrequency(uint32_t hz) {
  Bridge::frequency(hz);
  carrierHz=uint32_t(LinkV2::actualCarrier(hz)+0.5f);
}
uint16_t burstWidth() {
  if(mode==Mode::HostFast) return FastLink::burst(hostTiming());
  return mode==Mode::Pulse ? 4000 : settings.burstUs;
}
void status() {
  Serial.print(F("TX profile=")); Serial.print(settings.name);
  Serial.print(F(" fec=")); Serial.print(fec?F("on"):F("off"));
  Serial.print(F(" repeat=")); Serial.print(repeats);
  Serial.print(F(" carrier=")); Serial.print(carrierHz);
  Serial.print(F(" packet_ms=")); Serial.print(LinkV2::packetUs(payloadLength(),fec,settings)/1000);
  Serial.print(F(" gap_ms=")); Serial.print(gapMs);
  Serial.print(F(" armed=")); Serial.print(armed?1:0);
  Serial.print(F(" busy=")); Serial.println(busy?1:0);
}
void stopTx() { gateOff(); armed=false; busy=false; mode=Mode::Idle; copyNumber=0; hostMode=hostLength=0; }
uint16_t eventCount() {
  return mode==Mode::HostFast ? FastLink::preambleSize+uint16_t(hostLength)*4 : packet.count+4;
}
void scheduleEvent() {
  if(mode==Mode::HostFast) {
    uint8_t slot;
    if(eventIndex<FastLink::preambleSize) slot=FastLink::training(eventIndex);
    else {
      uint16_t symbol=eventIndex-FastLink::preambleSize;
      slot=(hostWire[symbol/4]>>(6-2*(symbol&3)))&3;
    }
    nextBurst=frameStart+uint32_t(eventIndex)*FastLink::period(hostTiming())+FastLink::offset(slot,hostTiming());
    return;
  }
  if(eventIndex<4) nextBurst=frameStart+uint32_t(eventIndex)*LinkV2::syncUs;
  else {
    const uint16_t bit=eventIndex-4;
    nextBurst=frameStart+4*LinkV2::syncUs+uint32_t(bit)*settings.symbolUs
        +uint32_t(settings.symbolUs)*(packet.get(bit)?3:1)/4;
  }
}
void startCopy() {
  busy=true; gated=false; pinging=false; eventIndex=0;
  frameStart=micros()+2000; frameEnd=frameStart+LinkV2::packetUs(payloadLength(),fec,settings);
  scheduleEvent();
}
void startMessage() {
  currentSequence=sequence++;
  if(mode==Mode::Image) binaryLength=ImageLink::packet(binaryPayload,imageWidth,imageHeight,imageId,imageIndex,[](uint16_t i){return pgm_read_byte(imageBitmap+i);});
  LinkV2::encode(packet,mode==Mode::Image?binaryPayload:reinterpret_cast<const uint8_t *>(payload),payloadLength(),currentSequence,fec);
  copyNumber=1; startCopy();
}
void aired() {
  mode=Mode::Idle; hostLength=0; copyNumber=0; busy=false;
  hostIdle=millis();
  Serial.print(F("AIRED ")); Serial.println(++hostFrames);
}
void serviceTx() {
  if(Bridge::cutoffTripped) {
    stopTx(); Bridge::cutoffTripped=false;
    Serial.println(F("BURST CUTOFF. Disarmed. Check timing and rails before arming again."));
  }
  const uint32_t now=micros();
  if(!armed) return;
  if(hostMode&&mode==Mode::Idle&&uint32_t(millis()-hostIdle)>10000) {
    stopTx(); Serial.println(F("HOST ERROR idle timeout")); return;
  }
  if(busy) {
    if(gated) {
      if(uint32_t(now-burstStart)>=burstWidth()) { gateOff(); ++eventIndex; if(!pinging&&eventIndex<eventCount()) scheduleEvent(); }
      return;
    }
    if(pinging&&eventIndex) {
      busy=false; nextRun=millis()+250;
      if(mode==Mode::Pulse) { stopTx(); Serial.println(F("PULSE DONE. Disarmed.")); }
      return;
    }
    if(!pinging&&eventIndex>=eventCount()) {
      if(int32_t(now-frameEnd)<0) return;
      busy=false;
      if(mode==Mode::HostFast) { aired(); return; }
      if(mode==Mode::HostRange) {
        nextRun=millis()+500;
        if(copyNumber<3) ++copyNumber;
        else copyNumber=0;
        return;
      }
      Serial.print(F("TX seq=")); Serial.print(currentSequence);
      Serial.print(F(" copy=")); Serial.print(copyNumber);
      if(mode==Mode::Image){Serial.print(F(" image_chunk="));Serial.println(imageIndex);}
      else {Serial.print(F(" text=")); Serial.println(payload);}
      if(copyNumber<repeats) { ++copyNumber; nextRun=millis()+gapMs; }
      else {
        copyNumber=0;
        if(mode==Mode::Image){const uint8_t n=(sizeof(imageBitmap)+21)/22; if(++imageIndex>=n+(imageParity?(n+3)/4:0)){mode=Mode::Idle;Serial.println(F("IMAGE PASS DONE (no receiver ACK)"));}}
        if(mode==Mode::Test&&--testRemaining==0) { mode=Mode::Idle; Serial.println(F("TEST DONE")); }
        nextRun=millis()+gapMs;
      }
      return;
    }
    if(int32_t(now-nextBurst)>=0) {
      Bridge::start(burstWidth());
      burstStart=micros(); gated=true;
    }
    return;
  }
  if(int32_t(millis()-nextRun)<0) return;
  if(copyNumber) { startCopy(); return; }
  if(mode==Mode::HostRange) { aired(); return; }
  if(mode==Mode::Demo||mode==Mode::Test||mode==Mode::Image) startMessage();
  else if(mode==Mode::Ping||mode==Mode::Pulse) {
    busy=true; pinging=true; eventIndex=0; nextBurst=micros();
  }
}
bool number(const char *s,uint32_t &value) {
  char *end; value=strtoul(s,&end,10); return *s&&!*end;
}
void help() {
  Serial.println(F("image | parity on/off | algorithm raw/hamming/list"));
  Serial.println(F("arm | stop | pulse (4 ms once) | ping | send TEXT | demo [TEXT] | test 20 | clear | status"));
  Serial.println(F("profile long/robust/normal/fast/turbo | fec on/off | repeat 1..5 | freq 68000..82000 | gap 250..5000"));
}
void command() {
  uint32_t n=0;
  if(!strcmp(line,"stop")) { stopTx(); Serial.println(F("STOPPED. Disarmed.")); return; }
  if(!strcmp(line,"status")) {
    if(busy) rejectedCommand=true;
    else status();
    return;
  }
  if(busy||mode!=Mode::Idle||copyNumber) { rejectedCommand=true; return; }
  if(!strcmp(line,"identify")) { Serial.println(F("LINK TX 5")); return; }
  if(!strncmp(line,"job ",4)&&number(line+4,n)&&n>=1&&n<=6) {
    stopTx(); setFrequency(75000);
    hostMode=uint8_t(n); hostFrames=0; hostIdle=millis(); armed=true;
    Serial.println(F("HOST READY"));
    return;
  }
  if(hostMode) {
    hostIdle=millis();
    if(!strncmp(line,"part ",5)) {
      uint8_t count=0;
      uint8_t remaining=sizeof(hostWire)-hostLength;
      if(FastLink::unhex(line+5,hostWire+hostLength,remaining<24?remaining:24,count)) {
        hostLength+=count;
        Serial.print(F("MORE ")); Serial.println(hostLength);
        return;
      }
    }
    if(!strncmp(line,"emit ",5)&&number(line+5,n)&&n==LinkV2::crc16(hostWire,hostLength)) {
      if(hostMode==3&&hostLength>=7&&hostLength<=32) {
        binaryLength=hostLength;
        currentSequence=sequence++;
        LinkV2::encode(packet,hostWire,binaryLength,currentSequence,true);
        settings=LinkV2::profile(LinkV2::rangeProfile);
        mode=Mode::HostRange; copyNumber=1; startCopy(); return;
      }
      if(hostMode!=3&&hostLength>FastLink::headerBytes+FastLink::bodyOverhead) {
        mode=Mode::HostFast; busy=true; gated=pinging=false; eventIndex=0;
        frameStart=micros()+2000;
        frameEnd=frameStart+uint32_t(eventCount())*FastLink::period(hostTiming())+30000;
        scheduleEvent(); return;
      }
    }
    stopTx(); Serial.println(F("HOST ERROR invalid frame")); return;
  }
  if(!strcmp(line,"arm")) { armed=true; Serial.println(F("ARMED. Outputs idle until a transmit command.")); return; }
  const bool transmit=!strcmp(line,"pulse")||!strcmp(line,"ping")||!strcmp(line,"image")||
      !strcmp(line,"demo")||!strncmp(line,"demo ",5)||!strncmp(line,"send ",5)||!strncmp(line,"test ",5);
  if(transmit&&!armed) { Serial.println(F("DISARMED. Enter arm first.")); return; }
  if(!strcmp(line,"pulse")) { mode=Mode::Pulse; nextRun=millis(); }
  else if(!strcmp(line,"image")){imageIndex=0;imageId=ImageLink::checksum(imageWidth,imageHeight,[](uint16_t i){return pgm_read_byte(imageBitmap+i);});mode=Mode::Image;nextRun=millis();Serial.println(F("IMAGE START"));}
  else if(!strcmp(line,"parity on")||!strcmp(line,"parity off")){imageParity=!strcmp(line,"parity on");Serial.println(imageParity?F("IMAGE PARITY ON"):F("IMAGE PARITY OFF"));}
  else if(!strcmp(line,"algorithm raw")||!strcmp(line,"algorithm hamming")||!strcmp(line,"algorithm list")){fec=strcmp(line,"algorithm raw");status();}
  else if(!strcmp(line,"ping")) { mode=Mode::Ping; nextRun=millis(); Serial.println(F("PING: isolated bursts, no packets. Use stop to end.")); }
  else if(!strncmp(line,"send ",5)||!strncmp(line,"demo ",5)) {
    const size_t nbytes=strlen(line+5);
    if(!nbytes||nbytes>LinkV2::maxPayload) { Serial.println(F("Use 1-32 payload bytes.")); return; }
    strcpy(payload,line+5);
    if(line[0]=='d') { mode=Mode::Demo; nextRun=millis(); Serial.println(F("DEMO START")); }
    else { Serial.println(F("SEND START")); startMessage(); }
  } else if(!strcmp(line,"demo")) { mode=Mode::Demo; nextRun=millis(); Serial.println(F("DEMO START")); }
  else if(!strncmp(line,"test ",5)&&number(line+5,n)&&n>=1&&n<=200) {
    sequence=0; mode=Mode::Test; testRemaining=n; nextRun=millis(); Serial.println(F("TEST START: sequence reset to 0; RX clear first."));
  } else if(!strncmp(line,"profile ",8)&&LinkV2::profileId(line+8)>=0) {
    profileIndex=LinkV2::profileId(line+8); settings=LinkV2::profile(profileIndex); status();
  } else if(!strcmp(line,"fec on")||!strcmp(line,"fec off")) { fec=!strcmp(line,"fec on"); status(); }
  else if(!strncmp(line,"repeat ",7)&&number(line+7,n)&&n>=1&&n<=5) { repeats=n; status(); }
  else if(!strncmp(line,"gap ",4)&&number(line+4,n)&&n>=250&&n<=5000) { gapMs=n; status(); }
  else if(!strncmp(line,"freq ",5)&&number(line+5,n)&&n>=68000&&n<=82000) { setFrequency(n); status(); }
  else if(!strcmp(line,"clear")) { sequence=0; Serial.println(F("SEQUENCE RESET")); }
  else help();
}
void setup() {
  Bridge::begin();
  setFrequency(75000);
  Serial.begin(115200);
  Serial.println(F("Underwater IR2110 TX v2.6. DISARMED. 115200 baud, Newline."));
  status(); help();
}
void loop() {
  serviceTx();
  // Avoid Serial work during a burst. A short command is handled between bursts.
  if(gated) return;
  if(rejectedCommand&&!busy&&mode==Mode::Idle&&!copyNumber) {
    rejectedCommand=false; Serial.println(F("Command ignored during transmission; use stop before settings."));
  }
  uint8_t budget=8;
  while(budget--&&Serial.available()) {
    const char c=Serial.read();
    if(c=='\r'||c=='\n') {
      if(tooLong) {
        if(busy||mode!=Mode::Idle||copyNumber) rejectedCommand=true;
        else Serial.println(F("Line too long."));
      }
      else if(lineLength) { line[lineLength]=0; command(); }
      lineLength=0; tooLong=false;
    } else if(lineLength<sizeof(line)-1) line[lineLength++]=c;
    else tooLong=true;
  }
}
