#include "../ESP32_Acoustic_RX/Receiver.h"
#include "../ESP32_Acoustic_RX/ToneDetector.h"
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
using namespace LinkV2;
int main() {
  const uint8_t text[]="HELLO";
  PacketBits bits; assert(encode(bits,text,5,81,true));
  const auto p=profile(rangeProfile);
  const double frame=packetUs(5,true,p), gap=500000, start=620000;
  const double carrier=actualCarrier(75000), fs=398000, tau=6.283185307;
  auto signal=[&](double us) {
    const double u=us-start;
    if(u<0||u>=2*frame+gap) return 0.f;
    const unsigned copy=u>=frame+gap;
    const double local=u-copy*(frame+gap);
    if(local>=frame) return 0.f;
    bool on;
    if(local<4*syncUs) on=std::fmod(local,syncUs)<p.burstUs;
    else {
      const double data=local-4*syncUs;
      const unsigned i=unsigned(data/p.symbolUs);
      if(i>=bits.count) return 0.f;
      if((copy==0&&i>=64&&i<128)||(copy==1&&i>=128)) return 0.f;
      const double slot=p.symbolUs*(bits.get(i)?.75:.25);
      const double phase=data-i*p.symbolUs;
      on=phase>=slot&&phase<slot+p.burstUs;
    }
    return on?float(13*std::sin(tau*(carrier+180)*us*1e-6)):0.f;
  };
  ToneDetector detector; detector.configure(fs+80,carrier);
  Receiver rx; rx.profileIndex=rangeProfile;
  uint32_t rng=42; unsigned deliveries=0;
  const unsigned samples=unsigned((start+2*frame+gap+100000)*fs*1e-6);
  for(unsigned i=0;i<samples;++i) {
    const double us=i*1e6/fs;
    rng=rng*1664525U+1013904223U;
    const int noise=int((rng>>16)%45)-22;
    const int raw=int(std::lround(1450+signal(us)+.3*signal(us-9200)+noise+
                                 18*std::sin(tau*60800*us*1e-6)));
    double t,width;float amplitude;
    if(!detector.feed(raw,amplitude,t,width))continue;
    rx.feed(amplitude,t,width);
    Event e;
    if(rx.take(e)&&e.valid) {
      ++deliveries;assert(e.length==5&&e.sequence==81&&e.copiesUsed==2&&!memcmp(e.payload,text,5));
    }
  }
  assert(deliveries==1&&rx.good==1&&rx.bad==1&&rx.combined==1);
  std::cout<<"PASS default long profile: raw ADC to HELLO, two individually incomplete bodies, broadband noise, 9.2 ms echo, interfering tone and carrier/sample-rate offsets\n";
}
