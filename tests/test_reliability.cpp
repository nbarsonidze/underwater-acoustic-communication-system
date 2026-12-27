#include "../ESP32_Acoustic_RX/Receiver.h"
#include "../ESP32_Acoustic_RX/Deduplicator.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>
using namespace LinkV2;
struct Pulse { double start,end; float amplitude; };
struct Run { Event event; uint32_t sync=0,good=0,bad=0; };
std::vector<Pulse> waveform(const PacketBits &bits,const Profile &p,double scale=1) {
  std::vector<Pulse> pulses;
  for(int i=0;i<4;++i) pulses.push_back({600000+i*syncUs*scale,600000+(i*syncUs+p.burstUs)*scale,30});
  for(int i=0;i<bits.count;++i) {
    const double start=600000+(4*syncUs+i*p.symbolUs+p.symbolUs*(bits.get(i)?.75:.25))*scale;
    pulses.push_back({start,start+p.burstUs*scale,30});
  }
  return pulses;
}
Run run(const std::vector<Pulse> &pulses,uint8_t p,bool list=true,bool repair=true) {
  double end=0; for(const auto &b:pulses) end=std::max(end,b.end);
  std::vector<float> envelope(size_t((end+100000)/500)+1,0.8f);
  for(const auto &b:pulses) {
    const int lo=std::max(0,int(std::ceil((b.start-250)/500)));
    const int hi=std::min(int(envelope.size()),int(std::ceil((b.end-250)/500)));
    for(int i=lo;i<hi;++i) envelope[i]+=b.amplitude;
  }
  Receiver rx; rx.profileIndex=p; rx.listRepair=list; rx.repair=repair;
  Run out;
  for(size_t i=0;i<envelope.size();++i) {
    rx.feed(envelope[i],i*500.0+250,500);
    Event e; if(rx.take(e)) out.event=e;
  }
  out.sync=rx.syncs; out.good=rx.good; out.bad=rx.bad;
  return out;
}
void exact(const Run &r,const uint8_t *text,uint8_t length) {
  assert(r.sync==1&&r.good==1&&r.bad==0&&r.event.valid);
  assert(r.event.length==length&&!memcmp(r.event.payload,text,length));
}
void flip(std::vector<Pulse> &pulses,const PacketBits &bits,int at,const Profile &p) {
  const double shift=bits.get(at)?-p.symbolUs*.5:p.symbolUs*.5;
  pulses[4+at].start+=shift; pulses[4+at].end+=shift;
}
void timing() {
  const uint8_t text[]="0123456789ABCDEFGHIJKLMNOPQRSTUV";
  PacketBits bits; encode(bits,text,32,21,true);
  unsigned cases=0;
  for(uint8_t p=0;p<=rangeProfile;++p) for(int edge=0;edge<4;++edge) for(int delay=-2000;delay<=2000;delay+=500) {
    auto pulses=waveform(bits,profile(p));
    pulses[edge].start+=delay; pulses[edge].end+=delay;
    exact(run(pulses,p,false),text,32); ++cases;
  }
  // Alternating preamble edge delays and actual clock mismatch on long frames.
  for(uint8_t p=0;p<=rangeProfile;++p) for(double scale:{.994,1.,1.006}) {
    auto pulses=waveform(bits,profile(p),scale);
    for(int i=0;i<4;++i) { const double d=(i&1)?500:-500; pulses[i].start+=d; pulses[i].end+=d; }
    exact(run(pulses,p,false),text,32); ++cases;
  }
  std::cout<<"PASS timing regression: "<<cases<<" long-frame/preamble jitter/clock cases\n";
}
void recovery() {
  const uint8_t text[]="0123456789ABCDEFGHIJKLMNOPQRSTUV";
  PacketBits bits; encode(bits,text,32,21,true);
  for(uint8_t p=0;p<=rangeProfile;++p) {
    const Profile pr=profile(p);
    for(int words=1;words<=3;++words) {
      auto pulses=waveform(bits,pr);
      for(int word=0;word<words;++word) { flip(pulses,bits,64+word,pr); flip(pulses,bits,72+word,pr); }
      const Run r=run(pulses,p); exact(r,text,32);
      assert(r.event.listWords==words&&r.event.listTrials>1&&r.event.listTrials<=64);
      assert(!run(pulses,p,false).event.valid);
      assert(!run(pulses,p,true,false).event.valid);
    }
    auto pulses=waveform(bits,pr);
    for(int row=0;row<4;++row) pulses[4+64+row*8].amplitude=0;
    exact(run(pulses,p),text,32); assert(!run(pulses,p,false).event.valid);
    // Interleaving restores 24 adjacent missing symbols (three erasures/word).
    pulses=waveform(bits,pr);
    for(int i=64;i<88;++i) pulses[4+i].amplitude=0;
    exact(run(pulses,p,false),text,32);
    // Erasing a weight-four codeword support leaves two candidates per word.
    // Eight ambiguous words exceed the list bound: fail closed.
    pulses=waveform(bits,pr);
    for(int row:{0,1,3,6}) for(int word=0;word<8;++word) pulses[4+64+row*8+word].amplitude=0;
    assert(!run(pulses,p).event.valid);
    pulses=waveform(bits,pr); flip(pulses,bits,0,pr); flip(pulses,bits,8,pr);
    assert(!run(pulses,p).event.valid); // Header never uses CRC-aided list decoding.

    // Construct two CRC-valid payloads in the same bounded candidate list.
    // Neither candidate may be selected just because it is encountered first.
    uint8_t alternate[32]; memcpy(alternate,text,32); alternate[3]^=0x30;
    PacketBits other; encode(other,alternate,32,21,true);
    pulses=waveform(bits,pr);
    unsigned changedWords=0;
    for(unsigned group=0;group<bodyBits(32,true)/64;++group) for(unsigned word=0;word<8;++word) {
      std::vector<unsigned> difference;
      for(unsigned row=0;row<8;++row) {
        const unsigned at=64+group*64+row*8+word;
        if(bits.get(at)!=other.get(at)) difference.push_back(at);
      }
      if(difference.empty()) continue;
      assert(difference.size()==4); ++changedWords;
      flip(pulses,bits,difference[0],pr); flip(pulses,bits,difference[1],pr);
    }
    assert(changedWords==3);
    const Run ambiguous=run(pulses,p);
    assert(!ambiguous.event.valid&&ambiguous.event.failure==Failure::Ambiguous);
  }
  std::cout<<"PASS bounded list recovery: 1..3 double-error words, four erasures, switches, header rejection and capacity limits; 24 adjacent erasures via interleaving\n";
}
void dedup() {
  Deduplicator d; const uint8_t a[]="A",b[]="B";
  for(unsigned i=0;i<300;++i) assert(!d.seen(uint8_t(i),a,1,i*1000));
  assert(d.seen(uint8_t(299),a,1,300000));
  assert(!d.seen(uint8_t(299),b,1,300001));
  assert(!d.seen(uint8_t(299),b,1,420002));
  d.clear(); assert(!d.seen(0,a,1,0xfffffff0)); assert(d.seen(0,a,1,20));
  std::cout<<"PASS recent duplicate cache: sequence wrap, repeats, changed payload, expiry, clear and millis wrap\n";
}
int main() { timing(); recovery(); dedup(); }
