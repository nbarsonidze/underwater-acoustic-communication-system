#pragma once
#include <Preferences.h>
#include "FastReceiver.h"
#include "Payload.h"
#include "ReceiveLeds.h"
#include "TextScreen.h"
#include "ColorDesktop.h"

namespace DesktopLink {
static FastLink::Receiver modem;
static Payload::Assembler assembler;
static Payload::Result current, staged, icon;
static uint8_t framebuffer[1024], iconBlob[Payload::capacity+2];
static bool painted=false, dumpActive=false, storeActive=false, subscribed=false;
static uint16_t dumpOffset=0, storeOffset=0, nextText=0;
static uint32_t textAt=0;
static uint32_t lastHangman=0;
static Preferences storage;

inline void begin() {
  storage.begin("wave-icons");
  modem.clockCalibration(storage.getInt("ppm-clock",0));
  ColorDesktop::begin();
}
inline void hex(const uint8_t *data,unsigned count) {
  static constexpr char digits[]="0123456789abcdef";
  char out[49];
  for(unsigned i=0;i<count;++i) {
    out[i*2]=digits[data[i]>>4]; out[i*2+1]=digits[data[i]&15];
  }
  out[count*2]=0;
  Serial.println(out);
}
inline void key(uint32_t crc,char *out) {snprintf(out,9,"%08lx",(unsigned long)crc);}
inline bool loadIcon(uint32_t crc,Payload::Result &result) {
  char name[9]; key(crc,name);
  const size_t size=storage.getBytesLength(name);
  if(size<3||size>sizeof iconBlob||storage.getBytes(name,iconBlob,size)!=size) return false;
  result.w=iconBlob[0]; result.h=iconBlob[1]; result.kind=Payload::Image;
  if(!Payload::dimensions(result.w,result.h)||size!=2U+result.w/8*result.h) return false;
  result.length=size-2;
  result.crc=crc;
  memcpy(result.pixels,iconBlob+2,result.length);
  return Payload::checksum(result)==crc;
}
inline void verified() {
  ColorDesktop::cancelEffect();
  ColorDesktop::clearNotice();
  ColorDesktop::displayed=false;
  ColorDesktop::verified=0;
  dumpActive=false;
  nextText=0;
  if(current.kind==Payload::Image) Payload::screen(current,framebuffer);
  else {
    nextText=TextScreen::page(current.pixels,current.length,0,framebuffer);
    textAt=millis();
  }
  painted=RoundOutput::pages(framebuffer,current.kind==Payload::Text);
  ReceiveLeds::received();
  Serial.printf("VERIFIED %08lx %08lx %u %u %u %u %u\n",
                (unsigned long)current.id,(unsigned long)current.crc,current.kind,current.w,current.h,
                current.length,painted);
}
inline void accept(const FastLink::Frame &f) {
  if(f.kind==FastLink::ColorIcon && f.length && f.payload[0]==Hangman::command) {
    Hangman::Board board;
    if(f.id==lastHangman || ColorDesktop::pending || !Hangman::decode(f,board)) return;
    const bool drawn=RoundOutput::hangman(board);
    if(drawn) {
      lastHangman=f.id;
      ColorDesktop::cancelEffect();
      ColorDesktop::clearNotice();
      ColorDesktop::displayed=false;
      ColorDesktop::verified=0;
      current.id=0;
      dumpActive=false;
      nextText=current.length;
      ReceiveLeds::received();
    }
    Serial.printf("HANGMAN %08lx %u\n",(unsigned long)f.id,drawn);
    return;
  }
  if(f.kind>=FastLink::ColorStart) {
    ColorDesktop::accept(f);
    return;
  }
  if(f.kind==FastLink::Icon) {
    if(f.id==current.id) return;
    if(f.length==6&&f.payload[0]==1&&f.payload[1]<=1&&loadIcon(FastLink::get32(f.payload+2),icon)) {
      icon.id=f.id; icon.view=f.payload[1]; current=icon; verified();
    } else Serial.printf("ICON MISS %08lx\n",(unsigned long)f.id);
    return;
  }
  const auto result=assembler.accept(f,current);
  if(result==Payload::Status::Verified) verified();
  else if(result==Payload::Status::BadCrc||result==Payload::Status::Invalid)
    Serial.printf("OBJECT ERROR %08lx %u\n",(unsigned long)f.id,unsigned(result));
}
inline bool legacy(const uint8_t *data,uint8_t length) {
  if(length<7||data[0]<0xf5||data[0]>0xfe) return false;
  FastLink::Frame f;
  f.kind=data[0]-0xf5+1; f.id=FastLink::get32(data+1);
  f.index=data[5]; f.length=length-6; f.block=20;
  memcpy(f.payload,data+6,f.length);
  accept(f);
  return true;
}
inline void service(bool legacyActive,bool caughtUp) {
  FastLink::Drop drop;
  if(modem.takeDrop(drop)) {
    if(ColorDesktop::expected && !ColorDesktop::expectingRange) {
      if(!strcmp(drop.reason,"adc_gap")) ColorDesktop::lastFrameError="Audio sample gap";
      else if(!strncmp(drop.reason,"header",6)) ColorDesktop::lastFrameError="Bad frame header";
      else if(!strcmp(drop.reason,"body_crc")) ColorDesktop::lastFrameError="Frame CRC failed";
      else ColorDesktop::lastFrameError="Frame decode error";
    }
    if(subscribed)
      Serial.printf("FAST DROP reason=%s symbol_us=%u symbols=%u weak=%u ambiguous=%u clock_ppm=%d tail_pct=%u\n",
                    drop.reason,drop.symbolUs,drop.symbols,drop.weak,drop.ambiguous,drop.clockPpm,drop.tailPercent);
  }
  ColorDesktop::service();
  if(ColorDesktop::displayed) {
    current.id=0;
    dumpActive=false;
    nextText=current.length;
  }
  FastLink::Frame frame;
  if(modem.take(frame)) accept(frame);
  if(modem.active()||legacyActive) return;
  ColorDesktop::animate(caughtUp);
  if(dumpActive&&Serial.availableForWrite()>=100) {
    const bool oled=dumpOffset>=current.length;
    const unsigned off=oled?dumpOffset-current.length:dumpOffset;
    const unsigned limit=oled?1024:current.length;
    const unsigned count=limit-off<24?limit-off:24;
    Serial.printf("%s %08lx %u ",oled?"SCREEN":"PIXELS",(unsigned long)current.id,off);
    hex((oled?framebuffer:current.pixels)+off,count);
    dumpOffset+=count;
    if(dumpOffset==current.length+1024) {
      Serial.printf("DUMP END %08lx\n",(unsigned long)current.id);
      dumpActive=false;
    }
    return;
  }
  if(!ColorDesktop::pending&&current.kind==Payload::Text&&nextText<current.length&&
     uint32_t(millis()-textAt)>=3500) {
    nextText=TextScreen::page(current.pixels,current.length,nextText,framebuffer);
    textAt=millis(); RoundOutput::pages(framebuffer,true);
  }
}
inline bool command(const char *line) {
  if(ColorDesktop::command(line)) return true;
  if(!strcmp(line,"identify")) {
    uint64_t mac=ESP.getEfuseMac();
    Serial.println("CAP RX PPM_LISTEN");
    Serial.println("CAP RX HANGMAN");
    Serial.println("CAP RX CODED_PHOTO");
    Serial.printf("LINK RX 9 %04lx%08lx\n",(unsigned long)(mac>>32),(unsigned long)(mac&0xffffffff));
    subscribed=true;
    return true;
  }
  unsigned long id=0;
  char extra;
  unsigned rate;
  int ppm;
  if(sscanf(line,"ppm clock %d %c",&ppm,&extra)==1 && abs(ppm)<=10000) {
    if(storage.putInt("ppm-clock",ppm)==sizeof(int)) {
      modem.clockCalibration(ppm);
      Serial.printf("PPM CLOCK %d\n",ppm);
    }
    return true;
  }
  if(sscanf(line,"ppm listen %u %c",&rate,&extra)==1) {
    const unsigned rates[]={250,125,500,625,800};
    int mode=-1;
    for(unsigned i=0;i<5;++i) if(rate==rates[i]) mode=i;
    modem.listen(mode);
    return true;
  }
  if(sscanf(line,"dump %lx %c",&id,&extra)==1) {
    if(current.id==id&&id) {dumpOffset=0; dumpActive=true;}
    else Serial.printf("DUMP MISS %08lx\n",id);
    return true;
  }
  if(sscanf(line,"missing %lx %c",&id,&extra)==1) {
    if(id==current.id) Serial.printf("MISSING %08lx verified\n",id);
    else if(id!=assembler.current()||!assembler.hasManifest()) Serial.printf("MISSING %08lx all\n",id);
    else {
      Serial.printf("MISSING %08lx",id);
      for(unsigned i=0;i<assembler.count();++i) if(assembler.missing(i)) Serial.printf(" %u",i);
      Serial.println();
    }
    return true;
  }
  if(!strcmp(line,"fast reset")) {
    modem.reset(); assembler.reset();
    ColorDesktop::assembler.reset();
    ColorDesktop::clearNotice();
    ColorDesktop::assembler.recovered=0;
    modem.good=modem.bad=modem.corrected=modem.locks=assembler.recovered=0;
    return true;
  }
  unsigned w,h;
  if(sscanf(line,"store %u %u %lx %c",&w,&h,&id,&extra)==3) {
    storeActive=Payload::dimensions(w,h); storeOffset=0;
    if(storeActive) {
      staged.w=w; staged.h=h; staged.kind=Payload::Image; staged.crc=id;
      staged.length=w/8*h;
    }
    Serial.println(storeActive?"STORE READY":"STORE ERROR");
    return true;
  }
  if(!strncmp(line,"put ",4)) {
    const unsigned space=staged.length-storeOffset;
    uint8_t received=0;
    if(storeActive&&FastLink::unhex(line+4,staged.pixels+storeOffset,space<24?space:24,received)) {
      storeOffset+=received;
      Serial.printf("STORED PART %u\n",storeOffset);
    } else {storeActive=false; Serial.println("STORE ERROR");}
    return true;
  }
  if(!strcmp(line,"save")) {
    if(!storeActive||storeOffset!=staged.length||Payload::checksum(staged)!=staged.crc) {
      storeActive=false; Serial.println("STORE ERROR"); return true;
    }
    char name[9]; key(staged.crc,name);
    const unsigned size=staged.length+2;
    const size_t old=storage.getBytesLength(name);
    bool ok=true;
    if(old) {
      ok=old==size&&storage.getBytes(name,iconBlob,size)==size&&iconBlob[0]==staged.w&&
         iconBlob[1]==staged.h&&!memcmp(iconBlob+2,staged.pixels,staged.length);
    } else {
      iconBlob[0]=staged.w; iconBlob[1]=staged.h;
      memcpy(iconBlob+2,staged.pixels,staged.length);
      ok=storage.putBytes(name,iconBlob,size)==size;
    }
    if(ok) Serial.printf("ICON STORED %08lx\n",(unsigned long)staged.crc);
    else Serial.println("STORE ERROR");
    storeActive=false;
    return true;
  }
  return false;
}
inline void status() {
  if(subscribed) Serial.printf("FAST locks=%lu ok=%lu bad=%lu corrected=%lu repaired_chunks=%lu\n",
    (unsigned long)modem.locks,(unsigned long)modem.good,(unsigned long)modem.bad,
    (unsigned long)modem.corrected,(unsigned long)(assembler.recovered+ColorDesktop::assembler.recovered));
}
}

