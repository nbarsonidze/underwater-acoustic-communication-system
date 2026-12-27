#include "../ESP32_Acoustic_RX/Receiver.h"
#include "../ESP32_Acoustic_RX/ToneDetector.h"
#include <cassert>
#include <cmath>
#include <iostream>
#include <vector>
struct Pulse{double start,end;};
int main(){
 const uint8_t text[]="HELLO";LinkV2::PacketBits bits;LinkV2::encode(bits,text,5,31,true);
 unsigned oldGood=0,newGood=0;
 for(int test=0;test<12;++test){
  const double scale=.994+(test%3)*.006;
  const auto p=LinkV2::profile(0);std::vector<Pulse> pulses;
  for(int i=0;i<4;++i)if(test%3==0||i!=1+(test%2))pulses.push_back({600000.+i*40000*scale,600000.+(4000+i*40000)*scale});
  for(int i=0;i<bits.count;++i){const double s=600000+(160000+i*p.symbolUs+(bits.get(i)?24000:8000))*scale;pulses.push_back({s,s+4000*scale});}
  LinkV2::Receiver old,now;old.adaptiveSync=false;
  ToneDetector detector;detector.configure(400000,LinkV2::actualCarrier(75000));
  uint32_t rng=1234+test;size_t at=0;bool correct=false;
  const double amplitude=test<6?5.:9.;const int noise=test<6?12:28;
  for(unsigned i=0;i<2800000;++i){
   double us=i*2.5,t=us/1e6;while(at<pulses.size()&&pulses[at].end<=us)++at;
   double a=at<pulses.size()&&pulses[at].start<=us?amplitude:0;
   rng=rng*1664525u+1013904223u;
   const uint16_t raw=uint16_t(lround(1400+int((rng>>16)%(2*noise+1))-noise+a*sin(6.283185307*(LinkV2::actualCarrier(75000)+120)*t)+12*sin(6.283185307*60500*t)));
   float amp;double mid,width;
   if(detector.feed(raw,amp,mid,width)){
    old.feed(amp,mid,width);now.feed(amp,mid,width);LinkV2::Event e;
    if(now.take(e)&&e.valid){assert(e.length==5&&!memcmp(e.payload,text,5));correct=true;}
   }
  }
  oldGood+=old.good;newGood+=now.good;
  std::cout<<"weak case="<<test<<" old="<<old.good<<" adaptive="<<now.good<<" esync="<<now.energySyncs<<" floor="<<now.noise()<<" bad="<<now.bad<<std::endl;
  assert(correct&&now.good==1);
 }
 assert(oldGood<newGood);
 // Noise only through actual ADC DSP: broadband noise plus a continuous
 // in-band interferer switched on after quiet calibration, no data packets.
 LinkV2::Receiver noiseRx;ToneDetector nd;nd.configure(400000,LinkV2::actualCarrier(75000));uint32_t rng=999;
 for(unsigned i=0;i<12000000;++i){
  const double t=i/400000.;rng=rng*1664525u+1013904223u;
  const double tone=t>1?20*sin(6.283185307*(LinkV2::actualCarrier(75000)+120)*t):0;
  uint16_t raw=uint16_t(lround(1400+int((rng>>16)%57)-28+tone));float a;double mid,width;
  if(nd.feed(raw,a,mid,width))noiseRx.feed(a,mid,width);
 }
 assert(noiseRx.good==0&&noiseRx.energySyncs==0);
 // Isolated high spikes cannot masquerade as full-width robust bursts.
 LinkV2::Receiver spikes;
 for(int i=0;i<20000;++i)spikes.feed(i>1200&&i%80==0?100.f:1.f,i*500.+250,500);
 assert(spikes.energySyncs==0&&spikes.good==0);
 std::cout<<"PASS 30 s raw noise + continuous in-band interference; narrow periodic spikes rejected\n";
 std::cout<<"PASS raw weak/noisy packets and one missing middle preamble pulse: edges="<<oldGood<<"/12 adaptive="<<newGood<<"/12\n";
}
