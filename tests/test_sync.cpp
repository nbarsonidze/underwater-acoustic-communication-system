#include "../ESP32_Acoustic_RX/Receiver.h"
#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>
using namespace LinkV2;
struct Pulse { double start,end; float a; };
struct Outcome { uint32_t sync,good,bad,bursts; Event event; };
Outcome run(uint8_t profileId,float reflected,double delay,bool earlyInterference=false,bool preambleOnly=false) {
  const uint8_t text[]="jio";
  const Profile p=profile(profileId);
  PacketBits bits; assert(encode(bits,text,3,21,true));
  std::vector<Pulse> pulses;
  const double start=600000;
  if(earlyInterference) pulses.push_back({start-17000,start-15000,23});
  for(int i=0;i<4;++i) pulses.push_back({start+i*40000,start+i*40000+p.burstUs,48});
  for(int i=0;i<bits.count;++i) {
    const double t=start+160000+i*p.symbolUs+p.symbolUs*(bits.get(i)?.75:.25);
    pulses.push_back({t,t+p.burstUs,48});
  }
  Receiver r; r.profileIndex=profileId;
  Event result;
  const double end=start+packetUs(3,true,p)+80000;
  for(double t=250;t<end;t+=500) {
    float a=.8f;
    for(const auto &pulse:pulses) {
      if(t>=pulse.start&&t<pulse.end) a+=pulse.a;
      if((!preambleOnly||pulse.start<start+160000)&&t>=pulse.start+delay&&t<pulse.end+delay) a+=pulse.a*reflected;
    }
    r.feed(a,t,500);
    Event e; if(r.take(e)) result=e;
  }
  return {r.syncs,r.good,r.bad,r.bursts,result};
}
int main() {
  auto oldFailure=run(0,.55f,8000);
  std::cout<<"Strong 8 ms reflection: sync="<<oldFailure.sync<<" good="<<oldFailure.good<<" bad="<<oldFailure.bad<<" bursts="<<oldFailure.bursts<<std::endl;
  assert(oldFailure.sync==1&&oldFailure.good==1&&oldFailure.bad==0);
  assert(oldFailure.event.length==3&&!memcmp(oldFailure.event.payload,"jio",3));
  for(int p=0;p<=rangeProfile;++p) {
    // Reflections only in the preamble are separately exercised below; the
    // acoustic data channel itself may be unresolvable in a fast profile.
    auto clean=run(p,0,8000,true);
    assert(clean.sync==1&&clean.good==1&&clean.bad==0);
    const auto reflectedPreamble=run(p,.55f,8000,true,true);
    assert(reflectedPreamble.sync==1&&reflectedPreamble.good==1&&reflectedPreamble.bad==0);
  }
  std::cout<<"PASS strong-reflection sync and an extra interference pulse before the preamble\n";
}
