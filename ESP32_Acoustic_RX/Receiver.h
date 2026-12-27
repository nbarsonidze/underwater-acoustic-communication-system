#pragma once
#include "LinkV2.h"
#include <math.h>

namespace LinkV2 {
enum class Failure:uint8_t { None, Header, Fec, Crc, Uncertain, Stream, Ambiguous };
struct Event {
  bool valid=false; Failure failure=Failure::None;
  uint8_t sequence=0,length=0,payload[maxPayload]{};
  uint16_t correctedWords=0,flips=0,erasures=0;
  uint8_t listWords=0, copiesUsed=1;
  uint16_t listTrials=0;
};
class Receiver {
  struct Bin { double time; float power; } history[128]{};
  uint8_t writeAt=0,historyCount=0;
  uint16_t calibration=0;
  float floor=1, binWidth=500;
  uint8_t high=0,quiet=4,train=0;
  struct PreambleTrack { double times[4]{}; double last=0; uint8_t count=0; } tracks[12];
  double candidate=0,symbolBase=0,clockScale=1;
  bool latched=false,locked=false,header=true,eventPending=false;
  uint8_t words[8]{},known[8]{},headerBytes[4]{},body[maxPayload+2]{};
  uint16_t bodyReceived=0,expectedBody=0;
  uint8_t groupAt=0,bodyAt=0,rawByte=0,rawBits=0;
  // At most three ambiguous body nibbles, four candidates each: <=64 CRC trials.
  struct Choice { uint8_t at=0,shift=0,count=0,values[4]{}; } choices[3];
  uint8_t choiceCount=0;
  static constexpr uint16_t maxBodyBits = maxBits - 64;
  // Signed, bounded slot evidence plus the independent single-copy erasure mask.
  int8_t evidence[maxBodyBits]{};
  uint8_t reliable[maxBodyBits/8]{};
  int16_t accumulated[maxBodyBits]{};
  uint8_t poolHeader[4]{}, poolProfile=0, poolCount=0;
  double poolEnd=0;
  double prefix[129]{};
  double historyStart=0;
  Event result;
  // Separate 160 ms envelope history for whole-preamble energy acquisition.
  float syncPower[320]{};
  uint16_t syncAt=0,syncCount=0;
  bool energyPending=false;
  double energySince=0,energyOrigin=0;
  float energyBest=0;

  float syncWindow(double ageUs,double durationUs) const {
    // ageUs is measured backwards from the end of the newest bin.
    const int first=int(ageUs/binWidth+0.5),count=int(durationUs/binWidth+0.5);
    if(first<0||count<1||first+count>syncCount)return -1;
    float sum=0;
    for(int j=first;j<first+count;++j)sum+=syncPower[(syncAt+319-j)%320];
    return sum/count;
  }
  bool syncSupport(double ageUs,double durationUs,float limit) const {
    const int first=int(ageUs/binWidth+0.5),count=int(durationUs/binWidth+0.5);
    int support=0;
    for(int j=first;j<first+count;++j)if(syncPower[(syncAt+319-j)%320]>limit)++support;
    return support>=(count+1)/2;
  }
  void lockAt(double origin) {
    clockScale=1; locked=true;header=true;++syncs;++energySyncs;
    symbolBase=origin+4*syncUs;
    bodyReceived=bodyAt=groupAt=rawByte=rawBits=0;choiceCount=0;
    memset(words,0,sizeof(words));memset(known,0,sizeof(known));
    result=Event{};lastQuality=lastSignal=0;clearTracks();energyPending=false;
  }
  void acquireEnergy(double t) {
    if(!adaptiveSync||locked||syncCount<300)return;
    const Profile p=profile(profileIndex);
    float on[4],off[4];uint8_t hits=0;
    float score=0, guardTotal=0;
    bool first=false,last=false;
    for(uint8_t i=0;i<4;++i){
      const double age=(3-i)*double(syncUs);
      on[i]=syncWindow(age,p.burstUs);
      off[i]=syncWindow(age+syncUs/2,p.burstUs);
      if(on[i]<0||off[i]<0)return;
      const float excess=fmaxf(0,on[i]-off[i]);
      const float background=fmaxf(off[i],0.55f*floor*floor);
      guardTotal+=background;
      const bool hit=excess>=fmaxf(6.25f,3.0f*background)&&
                     syncSupport(age,p.burstUs,fmaxf(3.0f,2.0f*background));
      if(hit)++hits;
      if(i==0)first=hit;
      if(i==3)last=hit;
      score+=excess;
    }
    // First and last are compulsory: allowing missing endpoint pulses makes
    // this periodic preamble ambiguous by +/-40 ms. One middle pulse may fade.
    if(first&&last&&hits>=3&&score>=fmaxf(27.0f,3.5f*guardTotal)){
      if(!energyPending){energyPending=true;energySince=t;energyBest=0;}
      if(score>energyBest){energyBest=score;energyOrigin=t+binWidth/2-p.burstUs-3*syncUs;}
    }
    // Wait for the maximum of the integrated burst rather than locking on a
    // partly filled rising window. There is still >25 ms before data begins.
    if(energyPending&&t-energySince>=p.burstUs+1500)lockAt(energyOrigin);
  }


  static double median3(double a,double b,double c) {
    if(a>b) { const double v=a; a=b; b=v; }
    if(b>c) { const double v=b; b=c; c=v; }
    return a>b?a:b;
  }

  void clearTracks() {
    for(auto &track:tracks) track.count=0;
    train=0;
  }
  void expireTracks(double t) {
    train=0;
    for(auto &track:tracks) {
      // Allow the 2-bin burst qualifier to finish before expiring a track.
      if(track.count&&t-track.last>syncUs+4500) track.count=0;
      if(track.count>train) train=track.count;
    }
  }
  void end(Failure why) {
    result.valid=why==Failure::None; result.failure=why;
    eventPending=true; locked=false; clearTracks();
    if(result.valid) ++good; else ++bad;
  }
  void pulse(double t) {
    ++bursts;
    if(locked) return;
    expireTracks(t);
    // A reflection between two preamble pulses must not reset the direct-path
    // hypothesis. Track several candidate paths independently, matching only
    // their expected next 40 ms window and ignoring intervening detections.
    for(auto &track:tracks) {
      if(!track.count||fabs(t-track.last-syncUs)>=2500) continue;
      track.times[track.count]=t; track.last=t; ++track.count;
      if(track.count>preamblePeak) preamblePeak=track.count;
      if(track.count<4) continue;
      // A single delayed edge must not become a persistent sample-clock error.
      const double scale=median3(track.times[1]-track.times[0],track.times[2]-track.times[1],
                                 track.times[3]-track.times[2])/syncUs;
      const double spanScale=(track.times[3]-track.times[0])/(3*syncUs);
      if(spanScale<0.97||spanScale>1.03) { track.count=0; continue; }
      // Measured ADC rate and crystal clocks give a much better prior than a
      // few noisy burst edges. Let the data timing loop refine the estimate.
      clockScale=fmax(0.997,fmin(1.003,scale));
      double origins[4];
      for(uint8_t i=0;i<4;++i) origins[i]=track.times[i]-i*syncUs*clockScale;
      for(uint8_t i=1;i<4;++i) for(uint8_t j=i;j&&origins[j]<origins[j-1];--j) {
        const double v=origins[j]; origins[j]=origins[j-1]; origins[j-1]=v;
      }
      locked=true; header=true;  ++syncs;
      symbolBase=(origins[1]+origins[2])/2+4*syncUs*clockScale;
      bodyReceived=bodyAt=groupAt=rawByte=rawBits=0;
      choiceCount=0;
      memset(words,0,sizeof(words)); memset(known,0,sizeof(known));
      result=Event{}; lastQuality=lastSignal=0;
      clearTracks(); return;
    }
    // Seed the newly seen path without evicting a more advanced hypothesis.
    PreambleTrack *slot=&tracks[0];
    for(auto &track:tracks) {
      if(track.count&&fabs(t-track.last)<1000) { expireTracks(t); return; }
      if(track.count<slot->count||(track.count==slot->count&&track.last<slot->last)) slot=&track;
    }
    *slot=PreambleTrack{}; slot->times[0]=t; slot->last=t; slot->count=1;
    if(preamblePeak<1) preamblePeak=1;
    expireTracks(t);
  }
  void prepareEnergy() {
    const uint8_t oldest=historyCount==128?writeAt:0;
    historyStart=history[oldest].time-binWidth/2;
    prefix[0]=0;
    for(uint16_t i=0;i<historyCount;++i) prefix[i+1]=prefix[i]+history[(oldest+i)%128].power;
  }
  double integral(double t) const {
    const double x=(t-historyStart)/binWidth;
    if(x<=0) return 0;
    if(x>=historyCount) return prefix[historyCount];
    const uint16_t i=uint16_t(x);
    return prefix[i]+(x-i)*(prefix[i+1]-prefix[i]);
  }
  float slot(double expected,double &bestStart) const {
    const Profile p=profile(profileIndex);
    const double duration=(p.burstUs-500)*clockScale;
    float best=-1;
    // Sliding rectangular matched energy window; do not require edge detection.
    for(int offset=-int(p.searchUs);offset<=int(p.searchUs);offset+=250) {
      const double start=expected+offset,end=start+duration;
      const float value=start>=historyStart-0.01&&end<=historyStart+historyCount*binWidth+0.01
        ?(integral(end)-integral(start))*float(binWidth/duration):0;
      if(value>best) { best=value; bestStart=start; }
    }
    return fmaxf(best-floor*floor,0);
  }
  bool decodeGroup(uint8_t *out) {
    memset(out,0,4);
    for(uint8_t i=0;i<8;++i) {
      const Decoded d=decode(words[i],known[i],repair);
      uint8_t nibble=d.nibble;
      if(!d.ok) {
        if(header||!repair||!listRepair) return false;
        const uint8_t at=bodyAt+i/2,shift=(i&1)?0:4;
        Choice c; c.at=at; c.shift=shift;
        for(uint8_t n=0;n<16;++n) {
          const uint8_t errors=popcount((words[i]^hamming(n))&known[i]);
          if(2*errors+d.erasures!=4) continue;
          if(at>=result.length+2&&n) continue; // Encoded padding is always zero.
          if(c.count==4) return false;
          c.values[c.count++]=n;
        }
        if(!c.count) return false;
        nibble=c.values[0];
        if(c.count>1) {
          if(choiceCount==3) return false;
          choices[choiceCount++]=c;
        }
        ++result.listWords;
      } else {
        if(d.flips||d.erasures) ++result.correctedWords;
        result.flips+=d.flips;
      }
      if(i&1) out[i/2] |= nibble; else out[i/2]=nibble<<4;
    }
    return true;
  }
  Failure checkBody() {
    uint8_t check[maxPayload+2]={headerBytes[0],headerBytes[1]};
    uint16_t trials=1;
    for(uint8_t i=0;i<choiceCount;++i) trials*=choices[i].count;
    bool matched=false;
    for(uint16_t trial=0;trial<trials;++trial) {
      uint16_t index=trial;
      for(uint8_t i=0;i<choiceCount;++i) {
        const Choice &c=choices[i];
        const uint8_t n=c.values[index%c.count]; index/=c.count;
        body[c.at]=(body[c.at]&uint8_t(~(15<<c.shift)))|(n<<c.shift);
      }
      memcpy(check+2,body,result.length);
      const uint16_t wanted=(uint16_t(body[result.length])<<8)|body[result.length+1];
      ++result.listTrials;
      if(crc16(check,result.length+2)!=wanted) continue;
      if(matched) return Failure::Ambiguous;
      matched=true; memcpy(result.payload,body,result.length);
    }
    if(!matched||crc8(result.payload,result.length)!=headerBytes[2]) return Failure::Crc;
    return Failure::None;
  }
  void addCodeBit(bool bit,bool erased) {
    const uint8_t word=groupAt%8,mask=uint8_t(128>>(groupAt/8));
    if(bit) words[word] |= mask;
    if(!erased) known[word] |= mask;
    ++groupAt;
  }
  void nextGroup() {
    groupAt=0; memset(words,0,sizeof(words)); memset(known,0,sizeof(known));
  }
  Failure decodeBody(bool pooled) {
    const bool fec=headerBytes[0]&0x20;
    const int minimumVote=30+5*int(poolCount);
    choiceCount=bodyAt=rawByte=rawBits=0;
    nextGroup();
    for(uint16_t i=0;i<expectedBody;++i) {
      const int vote=pooled?accumulated[i]:evidence[i];
      const bool bit=vote>0;
      const bool erased=pooled?(vote<minimumVote&&vote>-minimumVote):
                               !(reliable[i/8] & (1U<<(i%8)));
      if(erased) ++result.erasures;
      if(fec) {
        addCodeBit(bit,erased);
        if(groupAt<64) continue;
        uint8_t decoded[4];
        if(!decodeGroup(decoded)) return Failure::Fec;
        nextGroup();
        for(uint8_t j=0;j<4;++j) {
          if(bodyAt<result.length+2) body[bodyAt++]=decoded[j];
          else if(decoded[j]) return Failure::Fec;
        }
      } else {
        if(erased) return Failure::Uncertain;
        rawByte=uint8_t((rawByte<<1)|bit);
        if(++rawBits==8) { body[bodyAt++]=rawByte; rawByte=rawBits=0; }
      }
    }
    return checkBody();
  }
  void finishBody(double time) {
    const Event headerResult=result;
    const Failure single=decodeBody(false);
    if(single==Failure::None) { poolCount=0; end(single); return; }
    if(!combine||!repair||!(headerBytes[0]&0x20)) { end(single); return; }
    const double frameTime=packetUs(result.length,true,profile(profileIndex));
    // End-to-end interval allows one missed copy, plus configured inter-copy gaps.
    if(poolCount>=5||time-poolEnd > 2*frameTime+12000000.0||
       poolProfile!=profileIndex||memcmp(poolHeader,headerBytes,4)) poolCount=0;
    if(!poolCount) {
      memcpy(poolHeader,headerBytes,4); poolProfile=profileIndex;
      memset(accumulated,0,expectedBody*sizeof(accumulated[0]));
    }
    for(uint16_t i=0;i<expectedBody;++i) accumulated[i]+=evidence[i];
    poolEnd=time; ++poolCount;
    if(poolCount==1) { end(single); return; }
    result=headerResult;
    result.copiesUsed=poolCount;
    const Failure pooled=decodeBody(true);
    if(pooled==Failure::None) { ++combined; poolCount=0; }
    end(pooled);
  }
  void accept(bool bit,bool erased,float confidence,double time) {
    if(erased) ++erasures;  // Count incoming symbols once, including retries.
    if(header) {
      if(erased) ++result.erasures;
      addCodeBit(bit,erased);
      if(groupAt<64) return;
      uint8_t decoded[4];
      if(!decodeGroup(decoded)||(decoded[0]&0xc0)!=0x40||decoded[3]!=crc8(decoded,3)) {
        end(Failure::Header); return;
      }
      memcpy(headerBytes,decoded,4);
      if(poolCount&&memcmp(poolHeader,decoded,4)) poolCount=0;
      result.length=(decoded[0]&31)+1; result.sequence=decoded[1];
      expectedBody=bodyBits(result.length,decoded[0]&0x20);
      header=false; nextGroup();
      memset(reliable,0,(expectedBody+7)/8);
      return;
    }
    int value=int(confidence*100.0f+0.5f);
    if(!erased&&value==0) value=1;
    evidence[bodyReceived]=int8_t(bit?value:-value);
    if(!erased) reliable[bodyReceived/8] |= uint8_t(1U<<(bodyReceived%8));
    if(++bodyReceived==expectedBody) finishBody(time);
  }
public:
  uint8_t profileIndex=0;
  bool repair=true;
  bool adaptiveSync=true;
  uint32_t energySyncs=0;
  bool listRepair=true,combine=true;
  uint32_t combined=0;
  void forgetCopies() { poolCount=0; }
  float minimum=8,contrast=0.30f;
  uint32_t bursts=0,syncs=0,good=0,bad=0,erasures=0;
  uint8_t preamblePeak=0;
  float peak=0,lastQuality=0,lastSignal=0;
  bool ready() const { return calibration>=800; }
  bool active() const { return locked; }
  const char *stage() const { return !ready()?"cal":(!locked?"idle":(header?"header":"data")); }
  float noise() const { return floor; }
  double clockRatio() const { return clockScale; }
  float threshold() const { return fmaxf(minimum,4.5f*floor); }
  void reset(bool recalibrate=false) {
    if(locked) end(Failure::Stream);
    forgetCopies();
    locked=false; high=0; quiet=4; latched=false; clearTracks();
    lastQuality=lastSignal=0; preamblePeak=0;
    historyCount=writeAt=0;syncAt=syncCount=0;energyPending=false;
    if(recalibrate) { calibration=0; floor=1; }
  }
  bool take(Event &out) { if(!eventPending) return false; out=result; eventPending=false; return true; }
  void feed(float amplitude,double t,double width) {
    binWidth=width;
    syncPower[syncAt]=amplitude*amplitude;syncAt=(syncAt+1)%320;if(syncCount<320)++syncCount;
    peak=fmaxf(peak,amplitude);
    history[writeAt]={t,amplitude*amplitude}; writeAt=(writeAt+1)%128;
    if(historyCount<128) ++historyCount;
    if(!ready()) { ++calibration; floor+=(amplitude-floor)/calibration; return; }
    if(!locked) expireTracks(t);
    const bool on=amplitude>=threshold();
    if(on) {
      if(!latched&&quiet>=3) { candidate=t-width/2; high=1; }
      else if(!latched&&high) {
        if(++high==2) { latched=true; pulse(candidate); }
      }
      quiet=0;
    } else {
      high=0; // Qualification requires consecutive high bins.
      if(quiet<4) ++quiet;
      if(quiet>=3) { latched=false; high=0; }
      if(!locked&&!train&&!energyPending) floor+=(fminf(amplitude,floor*2)-floor)*0.003f;
    }
    if(!locked) acquireEnergy(t);
    else energyPending=false;
    if(!locked) return;
    const Profile p=profile(profileIndex);
    if(t < symbolBase+(p.symbolUs*0.75+p.burstUs)*clockScale+p.searchUs+width) return;
    double s0=0,s1=0;
    prepareEnergy();
    const double expected0=symbolBase+p.symbolUs*0.25*clockScale;
    const double expected1=symbolBase+p.symbolUs*0.75*clockScale;
    const float e0=slot(expected0,s0),e1=slot(expected1,s1);
    const bool bit=e1>e0;
    const float sum=e0+e1;
    lastSignal=sqrtf(fmaxf(e0,e1));
    lastQuality=sum>0?fabsf(e1-e0)/sum:0;
    const bool erased=lastQuality<contrast||lastSignal<fmaxf(2,2.5f*floor);
    double phase=0;
    if(!erased&&lastQuality>0.65f) {
      const double error=(bit?s1:s0)-(bit?expected1:expected0);
      phase=fmax(-double(p.searchUs)*0.5,fmin(double(p.searchUs)*0.5,error*0.30));
      // Second-order timing loop: correct both phase and residual clock rate.
      clockScale=fmax(0.97,fmin(1.03,clockScale+error*0.008/p.symbolUs));
    }
    // Strong equal early/late energy is ambiguous. Cap each copy's influence;
    // a quiet or deeply faded slot receives very little weight.
    const float noiseConfidence=fminf(1.0f,lastSignal/fmaxf(2.0f,4.0f*floor));
    accept(bit,erased,lastQuality*noiseConfidence,t);
    symbolBase += p.symbolUs*clockScale+phase;
  }
};
}
