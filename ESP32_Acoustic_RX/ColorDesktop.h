#pragma once
#include "ReceiveLeds.h"
#include "RoundOutput.h"

namespace ColorDesktop {
using ColorPayload::Meta;
static ColorPayload::Assembler assembler;
static uint32_t pending=0, verified=0;
static bool displayed=false, rendered=false;
static QueueHandle_t painting=nullptr, results=nullptr;
static uint8_t activeEffect=0;
static uint32_t lastEffect=0, effectTime=0;
static unsigned effectPhase=0;
static uint32_t expected=0, issueId=0, lastPart=0, idleLimit=0;
static const char *issue=nullptr, *bootIssue=nullptr;
static const char *lastFrameError=nullptr;
static bool expectingRange=false;
static bool noticePending=false, waitingForParts=false;

inline void cancelEffect() { activeEffect=0; RoundOutput::stopEffect(); }

inline void clearNotice() {
  issueId=idleLimit=0;
  issue=nullptr;
  noticePending=waitingForParts=false;
}

inline void fail(uint32_t id,const char *reason,bool incomplete=false) {
  if(issueId==id && issue && !strcmp(issue,reason)) return;
  issueId=id;
  issue=reason;
  waitingForParts=incomplete;
  noticePending=true;
  Serial.printf("PHOTO ERROR %08lx %s\n",(unsigned long)id,reason);
}

inline const char *incompleteReason() {
  return assembler.canReportMissing()?"Missing chunks":"Missing header";
}

inline void animate(bool caughtUp) {
  if(idleLimit && uint32_t(millis()-lastPart)>=idleLimit) {
    idleLimit=0;
    if(!issue) fail(assembler.current(),incompleteReason(),true);
    if(assembler.current()!=expected) assembler.reset();
  }
  if(noticePending && !pending) {
    cancelEffect();
    if(RoundOutput::photoError(issue)) {
      noticePending=false;
      displayed=true;
    }
    return;
  }
  if(!caughtUp || (activeEffect!=RoundOutput::Wave && activeEffect!=RoundOutput::Beacon)) return;
  constexpr uint32_t period=EffectAssets::frameMs;
  // Once a second: frames drawn, frames held back (receiver busy), draw time.
  static uint32_t statsAt=0, drawn=0, late=0, drawUs=0, worstUs=0;
  const uint32_t now=millis();
  if(uint32_t(now-statsAt)>=1000) {
    if(drawn) Serial.printf("FX frames=%lu late=%lu draw_ms=%.1f max_ms=%.1f\n",
                            (unsigned long)drawn,(unsigned long)late,drawUs/1000.0f/drawn,worstUs/1000.0f);
    statsAt=now; drawn=late=drawUs=worstUs=0;
  }
  if(uint32_t(now-effectTime)<period) return;
  const uint32_t started=micros();
  if(RoundOutput::effect(activeEffect,effectPhase+1)) {
    const uint32_t spent=micros()-started;
    ++drawn; drawUs+=spent; worstUs=std::max(worstUs,spent);
    ++effectPhase;
    // Keep a steady cadence; resync only after a long stall.
    if(uint32_t(now-effectTime)<2*period) effectTime+=period;
    else { ++late; effectTime=now; }
  }
}

struct PaintJob {
  uint32_t id;
  Meta meta;
  uint8_t *data;
};

struct RenderResult {
  uint32_t id;
  Meta meta;
  const char *error;
};

inline void painter(void *) {
  PaintJob job;
  while(xQueueReceive(painting,&job,portMAX_DELAY)==pdTRUE) {
    std::unique_ptr<uint8_t[]> data(job.data);
    const RenderResult result{job.id,job.meta,RoundOutput::image(job.meta,data.get())};
    xQueueSend(results,&result,portMAX_DELAY);
  }
}

inline void begin() {
  painting=xQueueCreate(1,sizeof(PaintJob));
  results=xQueueCreate(1,sizeof(RenderResult));
  if(!painting || !results || xTaskCreatePinnedToCore(painter,"wave-lcd",8192,nullptr,1,nullptr,0)!=pdPASS) {
    if(painting) vQueueDelete(painting);
    if(results) vQueueDelete(results);
    painting=results=nullptr;
  }
}

inline bool submit(uint32_t id, const Meta &meta, std::unique_ptr<uint8_t[]> data) {
  if(!painting || pending) return false;
  PaintJob job{id,meta,data.get()};
  if(xQueueSend(painting,&job,0)!=pdTRUE) return false;
  data.release();
  pending=id;
  cancelEffect();
  return true;
}

inline void service() {
  RenderResult result;
  if(!results || xQueueReceive(results,&result,0)!=pdTRUE) return;
  pending=0;
  verified=result.id;
  rendered=!result.error;
  displayed=rendered;
  if(rendered) ReceiveLeds::received(1);
  if(result.error) fail(result.id,result.error);
  Serial.printf("VERIFIED %08lx %08lx %u %u %u %u %u\n",
                (unsigned long)result.id,(unsigned long)result.meta.crc,ColorPayload::kind,
                result.meta.size,result.meta.size,result.meta.length,rendered);
}

inline void accept(const FastLink::Frame &frame) {
  if(!frame.id || frame.id==pending || (frame.id==verified && rendered)) return;
  if(frame.kind==FastLink::ColorIcon) {
    if(!frame.index && frame.length==1 && RoundOutput::validEffect(frame.payload[0])) {
      if(pending || frame.id==lastEffect) return;
      clearNotice();
      const uint8_t id=frame.payload[0];
      const bool drawn=RoundOutput::effect(id,0);
      lastEffect=frame.id;
      activeEffect=drawn?id:0;
      effectTime=millis();
      effectPhase=0;
      displayed=drawn;
      if(drawn) { verified=0; rendered=false; }
      ReceiveLeds::received();
      Serial.printf("EFFECT %08lx %u %u\n",(unsigned long)frame.id,id,drawn);
      return;
    }
    Serial.printf("ICON MISS %08lx\n",(unsigned long)frame.id);
    return;
  }
  cancelEffect();  // Release the animation buffer before allocating the incoming photo.
  if(issueId!=frame.id) clearNotice();
  const auto status=assembler.accept(frame);
  if(status==Payload::Status::Verified) {
    auto image=assembler.take();
    clearNotice();
    Serial.printf("PHOTO CRC OK %08lx %08lx\n",(unsigned long)frame.id,(unsigned long)image.meta.crc);
    if(submit(frame.id,image.meta,std::move(image.data))) return;
    fail(frame.id,painting?"LCD busy":"No display task");
  } else if(status==Payload::Status::Partial) {
    if(waitingForParts) clearNotice();
    lastPart=millis();
    // A single v2.6 Range frame includes three long acoustic copies.
    idleLimit=frame.block==20?130000:30000;
    return;
  } else {
    fail(frame.id,status==Payload::Status::NoMemory?"Low image memory":
                  status==Payload::Status::BadCrc?"Checksum failed":"Bad photo frame");
  }
  Serial.printf("OBJECT ERROR %08lx %u\n",(unsigned long)frame.id,unsigned(status));
}

inline bool command(const char *line) {
  unsigned long id;
  unsigned first;
  char extra;
  unsigned rangeMode=0;
  if((sscanf(line,"photo expect %lx %c",&id,&extra)==1 ||
      sscanf(line,"photo expect %lx %u %c",&id,&rangeMode,&extra)==2) && id && rangeMode<=1) {
    if(assembler.current()!=id) assembler.reset();
    expected=id;
    expectingRange=rangeMode;
    lastFrameError=nullptr;
    clearNotice();
    Serial.printf("PHOTO READY %08lx\n",id);
    return true;
  }
  if(sscanf(line,"photo status %lx %c",&id,&extra)==1 && id) {
    const char *reason;
    if(verified==id && rendered) reason="verified";
    else if(pending==id) reason="drawing";
    else if(!expected) {
      // The desktop arms this ID before transmission. A reboot loses that RAM state.
      reason=bootIssue?bootIssue:"Receiver restarted";
      fail(id,reason);
    }
    else if(expected!=id) reason="Different transfer";
    else if(issueId==id) reason=issue;
    else {
      reason=assembler.current()==id?incompleteReason():
             lastFrameError?lastFrameError:"No photo decoded";
      fail(id,reason,true);
    }
    Serial.printf("PHOTO STATUS %08lx %s\n",id,reason);
    return true;
  }
  if(sscanf(line,"cmissing %lx %u %c",&id,&first,&extra)==2) {
    Serial.printf("CMISSING %08lx %u ",id,first);
    if(id && id==verified && rendered) Serial.println("verified");
    else if(id!=assembler.current() || !assembler.canReportMissing()) Serial.println("all");
    else {
      char mask[33];
      constexpr char digits[]="0123456789abcdef";
      for(unsigned byte=0;byte<16;++byte) {
        uint8_t value=0;
        for(unsigned bit=0;bit<8;++bit)
          if(first<ColorPayload::maxChunks && assembler.missing(first+byte*8+bit)) value|=1U<<bit;
        mask[byte*2]=digits[value>>4];
        mask[byte*2+1]=digits[value&15];
      }
      mask[32]=0;
      Serial.println(mask);
    }
    return true;
  }
  unsigned mode;
  if(sscanf(line,"lcd inversion %u %c",&mode,&extra)==1) {
    if(RoundOutput::inversion(mode)) Serial.printf("LCD INVERSION %u\n",mode);
    else Serial.println("LCD INVERSION use 0..4: 0 column, 1 one-dot, 2 two-dot, 3 four-dot, 4 eight-dot");
    return true;
  }
  if(!strncmp(line,"lcd reg ",8)) {
    // lcd reg <command> [data...], all hex bytes, e.g. "lcd reg e8 11 40".
    uint8_t bytes[8];
    unsigned count=0;
    const char *cursor=line+8;
    bool ok=true;
    while(*cursor) {
      while(*cursor==' ') ++cursor;
      if(!*cursor) break;
      char *end;
      const unsigned long value=strtoul(cursor,&end,16);
      if(end==cursor || value>255 || count==sizeof bytes || (*end && *end!=' ')) { ok=false; break; }
      bytes[count++]=value;
      cursor=end;
    }
    if(ok && count && RoundOutput::registerWrite(bytes[0],bytes+1,count-1)) {
      Serial.print("LCD REG");
      for(unsigned i=0;i<count;++i) Serial.printf(" %02x",bytes[i]);
      Serial.println();
    } else Serial.println("LCD REG use: lcd reg <command> [data...] in hex, e.g. lcd reg e8 11 40");
    return true;
  }
  if(!strcmp(line,"lcd test")) {
    clearNotice();
    cancelEffect();
    Serial.println(RoundOutput::test()?"LCD TEST OK":"LCD TEST UNAVAILABLE");
    return true;
  }
  return false;
}
}
