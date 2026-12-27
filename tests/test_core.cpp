#include "../ESP32_Acoustic_RX/Receiver.h"
#include "../ESP32_Acoustic_RX/ToneDetector.h"
#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>
#include <algorithm>
using namespace LinkV2;

void checkCodes() {
  unsigned tests=0;
  for(int n=0;n<16;++n) {
    const uint8_t c=hamming(n);
    assert(decode(c).ok&&decode(c).nibble==n);
    assert(decode(c,255,false).ok);
    for(int i=0;i<8;++i) {
      auto a=decode(c^(1<<i)); assert(a.ok&&a.nibble==n&&a.flips==1); ++tests;
      assert(!decode(c^(1<<i),255,false).ok);
      for(int j=i+1;j<8;++j) { assert(!decode(c^(1<<i)^(1<<j)).ok); ++tests; }
    }
    for(int mask=0;mask<256;++mask) {
      const int s=popcount(mask);
      if(s>3) continue;
      const uint8_t known=uint8_t(~mask);
      auto a=decode(c,known); assert(a.ok&&a.nibble==n); ++tests;
      if(s<=1) for(int i=0;i<8;++i) if(!(mask&(1<<i))) {
        a=decode(c^(1<<i),known); assert(a.ok&&a.nibble==n); ++tests;
      }
    }
  }
  const uint8_t standard[]="123456789";
  assert(crc16(standard,9)==0x29b1);
  std::cout<<"PASS Hamming/CRC: "<<tests<<" error/erasure cases\n";
}
struct Burst { double start,end,amplitude; };
std::vector<Burst> waveform(const PacketBits &bits,const Profile &p,double t=600000,double scale=1) {
  std::vector<Burst> b;
  for(int i=0;i<4;++i) b.push_back({t+i*syncUs*scale,t+(i*syncUs+p.burstUs)*scale,26});
  for(int i=0;i<bits.count;++i) {
    const double start=t+(4*syncUs+i*p.symbolUs+p.symbolUs*(bits.get(i)?0.75:0.25))*scale;
    b.push_back({start,start+p.burstUs*scale,26});
  }
  return b;
}
Event runEnvelope(std::vector<Burst> b,uint8_t profileId,bool repair=true,double echo=0,double echoDelay=4500,bool expectEvent=true,bool list=false) {
  Receiver r; r.profileIndex=profileId; r.repair=repair; r.listRepair=list;
  const double end=b.back().end+60000;
  Event event; bool have=false;
  for(double t=250;t<end;t+=500) {
    float amp=0.8f;
    for(const auto &g:b) {
      if(g.start<=t&&t<g.end) amp+=g.amplitude;
      if(g.start+echoDelay<=t&&t<g.end+echoDelay) amp+=g.amplitude*echo;
    }
    r.feed(amp,t,500);
    Event e; if(r.take(e)) { if(e.valid||!have) event=e; have=true; }
  }
  if(expectEvent&&!have) { std::cerr<<"No event: profile="<<int(profileId)<<" bursts="<<r.bursts<<" sync="<<r.syncs<<"\n"; std::abort(); }
  return event;
}
void checkPackets() {
  const uint8_t text[]="0123456789ABCDEFGHIJKLMNOPQRSTUV";
  static_assert(sizeof(text)-1==maxPayload,"test must exercise maximum length");
  for(uint8_t p=0;p<=rangeProfile;++p) for(int fec=0;fec<2;++fec) for(int len:{1,5,16,32}) {
    PacketBits bits; assert(encode(bits,text,len,17,fec));
    assert(bits.count==64+bodyBits(len,fec));
    const auto e=runEnvelope(waveform(bits,profile(p)),p);
    if(!e.valid) { std::cerr<<"FAIL clean p="<<int(p)<<" fec="<<fec<<" len="<<len<<" reason="<<int(e.failure)<<"\n"; std::abort(); }
    assert(e.sequence==17&&e.length==len&&!memcmp(e.payload,text,len));
  }
  for(uint8_t p=0;p<=rangeProfile;++p) {
    PacketBits bits; encode(bits,text,32,18,true);
    auto b=waveform(bits,profile(p),600137,1.006);
    // Eight adjacent payload bursts missing: one erasure per interleaved codeword.
    for(int i=4+64+16;i<4+64+24;++i) b[i].amplitude=0;
    auto e=runEnvelope(b,p,true,0.22);
    if(!e.valid) { std::cerr<<"FAIL erased/clock p="<<int(p)<<" reason="<<int(e.failure)<<" erased="<<e.erasures<<"\n"; std::abort(); }
    assert(e.correctedWords>=8&&e.erasures>=8&&!memcmp(e.payload,text,32));
    e=runEnvelope(b,p,false,0.22); assert(!e.valid);
  }
  PacketBits bits; encode(bits,text,5,7,true);
  auto b=waveform(bits,profile(0));
  // Flip two encoded bits in the same codeword: must reject (SECDED).
  for(int i:{4+64,4+64+8}) {
    const double shift=bits.get(i-4)?-16000:16000; b[i].start+=shift; b[i].end+=shift;
  }
  assert(!runEnvelope(b,0).valid);
  encode(bits,text,5,7,false); b=waveform(bits,profile(0));
  const int i=4+64+10; const double shift=bits.get(i-4)?-16000:16000;
  b[i].start+=shift; b[i].end+=shift;
  const auto e=runEnvelope(b,0); assert(!e.valid&&e.failure==Failure::Crc);
  std::cout<<"PASS packet pipeline: 40 profile/FEC/length combinations; dropped bursts, clock error, echoes, repair off, CRC and double-error rejection\n";
}
void checkAdc() {
  const uint8_t text[]="HELLO";
  for(int test=0;test<5;++test) {
    const bool strongEcho=test==4;
    const uint8_t p=strongEcho?0:test;
    const double echoDelay=strongEcho?8000:3500;
    const float echoGain=strongEcho?0.55f:0.20f;
    PacketBits bits; encode(bits,text,5,23,true);
    auto b=waveform(bits,profile(p),600171,1.002);
    // Drop four adjacent data bursts in first interleaved payload group.
    for(int i=4+64+16;i<4+64+20;++i) b[i].amplitude=0;
    const double fs=397300,center=LinkV2::actualCarrier(75000)+170,tau=6.283185307179586;
    ToneDetector d; d.configure(397600,LinkV2::actualCarrier(75000));
    Receiver r; r.profileIndex=p;
    size_t at=0; uint32_t noise=19;
    Event final; bool got=false;
    const uint32_t samples=(b.back().end+60000)*fs/1e6;
    for(uint32_t i=0;i<samples;++i) {
      const double t=i/fs,us=t*1e6;
      while(at<b.size()&&b[at].end+echoDelay+1000<us) ++at;
      float amp=0;
      for(size_t j=at;j<b.size()&&b[j].start<=us;++j) {
        if(us<b[j].end) amp+=b[j].amplitude;
        if(b[j].start+echoDelay<=us&&us<b[j].end+echoDelay) amp+=b[j].amplitude*echoGain;
      }
      noise=noise*1664525u+1013904223u;
      const auto raw=1350+int((noise>>24)%19)-9+33*sin(tau*60500*t)+amp*sin(tau*center*t);
      float a; double mid,width;
      if(d.feed(uint16_t(lround(raw)),a,mid,width)) {
        r.feed(a,mid,width); Event e;
        if(r.take(e)) { final=e; got=true; }
      }
    }
    if(!got||!final.valid) { std::cerr<<"ADC failed p="<<int(p)<<" sync="<<r.syncs<<" reason="<<int(final.failure)<<" erased="<<final.erasures<<" q="<<r.lastQuality<<" floor="<<r.noise()<<"\n"; std::abort(); }
    assert(!memcmp(final.payload,text,5)&&final.sequence==23);
  }
  Receiver silent;
  for(int i=0;i<200000;++i) silent.feed(1+(i%17)*0.08f,i*500.0+250,500);
  assert(silent.good==0&&silent.syncs==0);
  std::cout<<"PASS raw ADC simulations: all profiles, noise, out-of-band interference, carrier/sample-clock offset, weak/strong multipath and four missing bursts; 100 s quiet input\n";
}
int main() { checkCodes(); checkPackets(); checkAdc(); }
