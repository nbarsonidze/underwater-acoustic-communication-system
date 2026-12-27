#pragma once
#include <math.h>
#include "FastLink.h"
#include "LinkV2.h"
#include "ReedSolomon.h"

namespace FastLink {
struct Drop {
  const char *reason=nullptr;
  uint16_t symbolUs=0, symbols=0, weak=0, ambiguous=0;
  int clockPpm=0;
  unsigned tailPercent=0;
};

class Receiver {
  static constexpr unsigned ringSize=1024;
  float history[ringSize]{};
  float halves[2*ringSize]{};
  bool haveHalves=false;
  uint32_t sample=0;
  float window=0, unit=1, steps[5]{}, centers[5][4]{};
  unsigned now=ringSize;
  float symbolStart=0, candidateStart=0;
  float blockMinimum=INFINITY, quiet=0;
  float symbolStep=0, nominalStep=0;
  float calibratedClock=1.f;
  bool calibrated(Timing mode) const {return calibratedClock!=1.f && (mode==Normal||mode==Slow);}
  float echoRatio[4]{};
  float candidateScore=0, candidateClock=1.f;
  uint32_t candidateAt=0;
  int requested=-1;
  uint32_t hintBins=0;
  uint16_t position=0, expected=0;
  uint8_t data[maxWire]{}, valid[maxWire]{}, header[8]{};
  float confidence[maxWire]{};
  // Keep neighboring sampling phases until the frame CRC resolves close echoes.
  static constexpr unsigned phaseCount=12;
  uint8_t phaseBytes[phaseCount][maxWire]{}, phaseConfidence[phaseCount][maxWire]{};
  bool locked=false,pending=false;
  uint16_t weak=0, ambiguous=0;
  Drop lastDrop;
  Timing candidateTiming=Normal,timing=Normal;
  Frame output;

  // Positions are relative to the current lap of the history ring. Keeping
  // them small preserves sub-bin phase on the ESP32's single-precision FPU.
  float value(float index,Timing mode) const {
    if(index>now || index<now-(ringSize-1)) return 0;
    if(haveHalves && (mode!=Slow||calibrated(mode))) {
      const float bin=2*index+.5f;
      const unsigned left=unsigned(bin);
      const float a=halves[left%(2*ringSize)], b=halves[(left+1)%(2*ringSize)];
      return a+(b-a)*(bin-left);
    }
    const unsigned left=unsigned(index);
    const float fraction=index-left;
    const float a=history[left%ringSize],b=history[(left+1)%ringSize];
    return a+(b-a)*fraction;
  }
  float score(float middle,Timing mode) const {
    if(mode!=Normal && mode!=Slow) return value(middle,mode);
    const float side=(mode==Slow?1.f:0.55f)*unit;
    return value(middle,mode)+0.65f*(value(middle-side,mode)+value(middle+side,mode));
  }
  void configureWindow(float width) {
    window=width;
    unit=500.f/width;
    for(unsigned i=Normal;i<=Rate800;++i) {
      const Timing mode=Timing(i);
      steps[i]=period(mode)/width;
      for(unsigned s=0;s<4;++s) centers[i][s]=(offset(s,mode)+burst(mode)*.5f)/width;
    }
  }
  void learnEcho(float start,Timing mode,float step,float floor) {
    float total[4]{}, direct[4]{};
    for(unsigned i=0;i<preambleSize;++i) {
      const unsigned sent=training(i);
      const float symbol=start+i*step;
      const float main=score(symbol+centers[mode][sent],mode);
      if(main<fmaxf(3.f,5.f*floor)) continue;
      for(unsigned later=sent+1;later<4;++later) {
        const unsigned gap=later-sent;
        total[gap]+=fminf(main,score(symbol+centers[mode][later],mode));
        direct[gap]+=main;
      }
    }
    for(unsigned gap=1;gap<4;++gap) {
      const float ratio=direct[gap]>0?total[gap]/direct[gap]:0;
      const bool trained=mode==Normal;
      echoRatio[gap]=ratio>(trained?.74f:.25f)?ratio:0;
    }
  }
  uint8_t slots(float start,Timing mode,float &best,float &second,
                const float *echo=nullptr,float clock=1.f,bool peakOnly=false) const {
    uint8_t winner=0;
    best=second=0;
    float raw[4];
    for(uint8_t i=0;i<4;++i) {
      const float middle=start+centers[mode][i]*clock;
      raw[i]=peakOnly?value(middle,mode):score(middle,mode);
      // Only one pulse was sent. Earlier slots can explain a later peak.
      float reflected=0;
      if(echo) for(uint8_t j=0;j<i;++j) reflected=fmaxf(reflected,raw[j]*echo[i-j]);
      const float energy=raw[i]-reflected;
      if(energy>best) { second=best; best=energy; winner=i; }
      else if(energy>second) second=energy;
    }
    return winner;
  }
  void acquire(Timing mode,float floor,float fraction=0,float estimate=1.f) {
    const bool fixed=calibrated(mode);
    const float clock=fixed?calibratedClock:estimate;
    const float step=steps[mode]*clock;
    if(sample<step*preambleSize+2) return;
    const float start=now-step*preambleSize-fraction;
    // The USB sender marks each frame before emitting it. For that one
    // acquisition the known preamble supplies the discrimination even when
    // tails from the previous frame inflated the range modem's noise floor.
    const float threshold=fixed && requested==int(mode)?2.f:fmaxf(3.f,floor*5.f);
    // Most offsets are idle or payload. Test two separated training slots
    // before comparing all four alternatives for each preamble symbol.
    if(value(start+centers[mode][0]*clock,mode)<threshold &&
       value(start+8*step+centers[mode][training(8)]*clock,mode)<threshold) return;
    unsigned hits=0;
    float quality=0;
    for(uint8_t i=0;i<preambleSize;++i) {
      float best,second;
      const float symbol=start+i*step;
      const uint8_t sent=training(i);
      const uint8_t winner=slots(symbol,mode,best,second,nullptr,clock,fixed);
      if(best>=threshold && winner==sent) {
        ++hits; quality+=(best-second)/fmaxf(1.f,best);
      }
      if(i+1-hits>(fixed?5:mode==Normal?4:2)) return;
    }
    if(quality<2.4f||quality<=candidateScore) return;
    if(!candidateScore) candidateAt=sample;
    candidateScore=quality; candidateStart=start; candidateTiming=mode; candidateClock=clock;
  }
  void acquireNormal(float floor) {
    acquire(Normal,floor);
    if(window>350) acquire(Normal,floor,.5f);
    if(calibrated(Normal)) return;
    // Search the edges of the clock tolerance before drifting outside the training slots.
    constexpr float clockCandidates[]={.9925f,1.0075f};
    for(float clock:clockCandidates) {
      acquire(Normal,floor,0,clock);
      if(window>350) acquire(Normal,floor,.5f,clock);
    }
  }
  // Estimate delay and transmitter clock jointly from known symbols. A narrow
  // reflected peak can sit inside the same slot as the direct arrival.
  void alignTraining() {
    const float end=candidateStart+preambleSize*nominalStep*candidateClock;
    float best=-INFINITY;
    const bool fixed=calibrated(timing);
    const int span=fixed?0:4;
    for(int c=-span;c<=span;++c) {
      const float clock=fixed?calibratedClock:1.f+c*.0025f, step=nominalStep*clock;
      for(int phase=-8;phase<=8;++phase) {
        const float start=(fixed?candidateStart:end-preambleSize*step)+phase*.25f*unit;
        float quality=0;
        for(unsigned i=0;i<preambleSize;++i) {
          const unsigned sent=training(i);
          const float t=start+i*step;
          float other=0;
          for(unsigned j=0;j<4;++j)
            if(j!=sent) other=fmaxf(other,value(t+centers[timing][j]*clock,timing));
          quality+=value(t+centers[timing][sent]*clock,timing)-other;
        }
        if(quality>best) { best=quality; symbolStart=start+preambleSize*step; symbolStep=step; }
      }
    }
  }
  const char *decodeHeader() {
    for(uint8_t group=0;group<2;++group) {
      for(uint8_t word=0;word<8;++word) {
        uint8_t encoded=0,known=0;
        for(uint8_t bit=0;bit<8;++bit) {
          const unsigned index=group*8+bit;
          encoded=(encoded<<1)|((data[index]>>(7-word))&1);
          known=(known<<1)|((valid[index]>>(7-word))&1);
        }
        auto dec=LinkV2::decode(encoded,known);
        if(!dec.ok && known!=255) dec=LinkV2::decode(encoded);
        if(!dec.ok) return "header_fec";
        const unsigned ix=group*4+word/2;
        if(word&1) header[ix]|=dec.nibble;
        else header[ix]=dec.nibble<<4;
      }
    }
    if(LinkV2::crc8(header,7)!=header[7]) return "header_crc";
    if(header[0]<0x31||header[0]>0x30+ColorCodedRepair||!get32(header+1)||
       !header[6]||header[6]>maxPayload) return "header_fields";
    return nullptr;
  }
  const char *decodeBody() {
    const uint8_t length=header[6];
    const unsigned size=length+bodyOverhead;
    uint8_t body[maxPayload+bodyOverhead];
    bool erased[maxPayload+bodyOverhead]{};
    uint8_t patched=0;
    uint8_t check[maxPayload+7];
    memcpy(check,header,7);
    bool decoded=false;
    for(unsigned count=0;;count+=2) {
      memcpy(body,data+headerBytes,size);
      if(ReedSolomon::correct(body,size,erased,patched)) {
        decoded=true;
        memcpy(check+7,body,length);
        if(LinkV2::crc16(check,length+7)==((uint16_t(body[length])<<8)|body[length+1])) break;
      }
      if(count==ReedSolomon::parityBytes) return decoded?"body_crc":"body_fec";
      // Spend the eight parity bytes on the least certain symbols first.
      for(unsigned j=0;j<2;++j) {
        unsigned worst=0;
        while(erased[worst]) ++worst;
        for(unsigned k=worst+1;k<size;++k)
          if(!erased[k] && confidence[headerBytes+k]<confidence[headerBytes+worst]) worst=k;
        erased[worst]=true;
      }
    }
    output.id=get32(header+1);
    output.kind=header[0]&15;
    output.index=header[5]; output.length=length; output.block=maxPayload;
    memcpy(output.payload,body,length);
    corrected+=patched;
    pending=true;
    return nullptr;
  }

  void drop(const char *reason) {
    lastDrop={reason,period(timing),position,weak,ambiguous,
              int(lroundf((symbolStep/nominalStep-1.f)*1000000.f)),
              unsigned(lroundf(100*fmaxf(echoRatio[1],fmaxf(echoRatio[2],echoRatio[3]))))};
    ++bad;
    locked=false;
  }

public:
  void clockCalibration(int ppm) { calibratedClock=1.f+ppm*.000001f; }
  uint32_t good=0,bad=0,corrected=0,locks=0;
  bool active() const {return locked;}
  void listen(int mode) {
    // A new emit follows this command. A false lock on the last packet's
    // payload must never mask the incoming training sequence.
    reset();
    requested=mode;
    hintBins=window>0?uint32_t(12000000.f/window):48000;
    candidateScore=0;
  }
  void reset() {
    locked=pending=false; sample=0; candidateScore=0;
    quiet=0; blockMinimum=INFINITY;
  }
  void sampleGap() { if(locked) drop("adc_gap"); reset(); }
  bool takeDrop(Drop &out) {
    if(!lastDrop.reason) return false;
    out=lastDrop; lastDrop.reason=nullptr;
    return true;
  }
  void feed(float amplitude,float width,float floor,float first=-1,float secondHalf=-1) {
    if(width!=window) configureWindow(width);
    if(hintBins && --hintBins==0) requested=-1;
    ++sample;
    if(sample==0) { reset(); return; }
    now=ringSize+sample%ringSize;
    if(now==ringSize) {
      if(locked) symbolStart-=ringSize;
      if(candidateScore) candidateStart-=ringSize;
    }
    history[sample%ringSize]=amplitude;
    haveHalves=first>=0;
    if(haveHalves) {
      const unsigned slot=2*(sample%ringSize);
      halves[slot]=first; halves[slot+1]=secondHalf;
    }
    // The range modem can count short PPM bursts and their tails as noise.
    // Bound its estimate using the quietest bin in each eight-bin interval.
    blockMinimum=fminf(blockMinimum,amplitude);
    if((sample&7)==0) {
      quiet=quiet>0 ? quiet+.125f*(blockMinimum-quiet) : blockMinimum;
      blockMinimum=INFINITY;
    }
    if(quiet>0) floor=fminf(floor,quiet);
    if(!locked) {
      if(requested>=0) {
        const Timing mode=Timing(requested);
        if(mode==Normal) acquireNormal(floor);
        else {
          acquire(mode,floor);
          if(width>350 && (mode>=Fast||calibrated(mode))) acquire(mode,floor,.5f);
        }
      } else {
        if(width>350 || (sample&1)==0) {acquireNormal(floor); acquire(Slow,floor);}
        acquire(Fast,floor); acquire(Rate625,floor); acquire(Rate800,floor);
        if(width>350) {
          acquire(Fast,floor,.5f); acquire(Rate625,floor,.5f); acquire(Rate800,floor,.5f);
        }
      }
      if(!candidateScore||sample-candidateAt<(calibrated(candidateTiming)?12U:3U)) return;
      timing=candidateTiming;
      nominalStep=symbolStep=steps[timing];
      learnEcho(candidateStart,timing,symbolStep,floor);
      symbolStart=candidateStart+preambleSize*symbolStep;
      if(calibrated(timing)||timing==Normal) alignTraining();
      candidateScore=0;
      weak=ambiguous=0;
      position=0; expected=headerBytes*4; locked=true; ++locks;
      return;
    }
    if(now<symbolStart+symbolStep+(calibrated(timing)?2.f:0.f)) return;
    float best,second;
    const float clock=symbolStep/nominalStep;
    const bool fixed=calibrated(timing), trained=timing==Normal || fixed;
    const uint8_t slot=slots(symbolStart,timing,best,second,fixed?nullptr:echoRatio,clock,trained);
    const unsigned byte=position/4;
    const unsigned shift=6-2*(position&3);
    if(shift==6) { data[byte]=valid[byte]=0; confidence[byte]=1.f; }
    const float margin=(best-second)/fmaxf(1.f,best);
    confidence[byte]=fminf(confidence[byte],margin);
    data[byte]|=slot<<shift;
    if(trained) {
      for(unsigned k=0;k<phaseCount;++k) {
        const float delta=(1+k/2)*.25f*(k%2?1.f:-1.f);
        float peak,next;
        const uint8_t v=slots(symbolStart+delta,timing,peak,next,nullptr,clock,true);
        const uint8_t certainty=uint8_t(255*(peak-next)/fmaxf(1.f,peak));
        if(shift==6) { phaseBytes[k][byte]=0; phaseConfidence[k][byte]=255; }
        phaseBytes[k][byte]|=v<<shift;
        if(certainty<phaseConfidence[k][byte]) phaseConfidence[k][byte]=certainty;
      }
    }
    float phaseCorrection=0;
    if(best<fmaxf(2.f,floor*3.f)) ++weak;
    else if(best-second<best*0.10f) ++ambiguous;
    else if(!fixed) {
      valid[byte]|=3<<shift;
      const float middle=symbolStart+centers[timing][slot]*clock;
      const float side=trained?350.f/window:.55f;
      const float left=trained?value(middle-side,timing):score(middle-side,timing);
      const float right=trained?value(middle+side,timing):score(middle+side,timing);
      const float error=(right-left)/best;
      phaseCorrection=unit*fmaxf(-.12f,fminf(.12f,error*.30f));
      // Follow sustained early/late error as a change in symbol rate.
      symbolStep=fmaxf(nominalStep*.99f,fminf(nominalStep*1.01f,symbolStep+error*(trained?.002f:.025f)*unit));
    } else valid[byte]|=3<<shift;
    symbolStart+=symbolStep+phaseCorrection;
    if(++position<expected) return;
    if(expected==headerBytes*4) {
      const char *reason=decodeHeader();
      if(reason && trained) {
        memset(valid,255,headerBytes);
        for(unsigned k=0;reason && k<phaseCount;++k) {
          memcpy(data,phaseBytes[k],headerBytes);
          reason=decodeHeader();
        }
      }
      if(reason) drop(reason);
      else expected=4*(headerBytes+header[6]+bodyOverhead);
    } else {
      const char *reason=decodeBody();
      if(trained) for(unsigned k=0;reason && k<phaseCount;++k) {
        memcpy(data+headerBytes,phaseBytes[k]+headerBytes,header[6]+bodyOverhead);
        for(unsigned i=headerBytes;i<expected/4;++i) confidence[i]=phaseConfidence[k][i];
        reason=decodeBody();
      }
      if(reason) drop(reason);
      else { ++good; locked=false; }
    }
  }
  bool take(Frame &frame) {
    if(!pending) return false;
    frame=output; pending=false; return true;
  }
};
}

