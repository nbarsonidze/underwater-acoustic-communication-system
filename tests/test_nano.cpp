#include "Arduino.h"
#include "../ESP32_Acoustic_RX/Receiver.h"
#include "../ESP32_Acoustic_RX/ToneDetector.h"
#include "../ESP32_Acoustic_RX/ImageLink.h"
#include "../ESP32_Acoustic_RX/FastReceiver.h"
#include "../Nano_IR2110_TX/ImageAsset.h"
#include <cassert>
#include <iostream>
#include <cmath>

void txSetup(); void txLoop();
extern bool busy,armed;
extern uint8_t repeats;
void TIMER2_COMPA_vect();
extern uint8_t currentSequence;
SerialMock Serial; uint64_t mockClock=0;
std::vector<Burst> gates;
GateRegister TCCR1A;
uint16_t TCCR1B,TCNT1,ICR1,OCR1A,OCR1B;
uint8_t TCCR2A,TCCR2B,TIMSK2,TIFR2,TCNT2,OCR2A;
int levels[11]={0,0,0,0,0,0,0,HIGH,HIGH,LOW,LOW};
unsigned chargeMask=0;
bool timerWave=false, transmitting=false;
uint64_t manualStart[2]{}, settleStart=0;

void record() {
  const bool active=timerWave&&!levels[7]&&!levels[8];
  if(active&&!transmitting) {
    assert(chargeMask==3&&mockClock-settleStart>=60&&TIMSK2&&TCCR2B);
    gates.push_back({mockClock,0}); chargeMask=0;
  }
  if(!active&&transmitting) gates.back().end=mockClock;
  transmitting=active;
}
void digitalWrite(int pin,int level) {
  levels[pin]=level;
  if(pin==9||pin==10) {
    assert(!timerWave);
    const unsigned i=pin-9;
    if(level) {
      assert(levels[pin==9?7:8]==HIGH&&levels[pin==9?8:7]==LOW);
      assert(levels[pin==9?10:9]==LOW);
      manualStart[i]=mockClock;
    } else if(manualStart[i]) {
      assert(mockClock-manualStart[i]>=100);
      chargeMask|=1U<<i; manualStart[i]=0;
    }
  }
  record();
}
GateRegister &GateRegister::operator=(int v) {
  const bool next=v&_BV(COM1A1);
  if(next) {
    assert(levels[7]&&levels[8]&&!levels[9]&&!levels[10]);
    assert(v==(_BV(COM1A1)|_BV(COM1B1)|_BV(COM1B0)));
    settleStart=mockClock;
  } else assert(levels[7]&&levels[8]);
  timerWave=next; record();
  return *this;
}
void command(const char *s) {
  for(;*s;++s) Serial.in.push_back(*s);
  Serial.in.push_back('\n'); while(!Serial.in.empty()) txLoop();
}
void run(uint64_t us) { const auto end=mockClock+us; while(mockClock<end) txLoop(); }
int main() {
  txSetup(); assert(gates.empty()&&!busy&&!armed&&repeats==3);
  assert(ICR1==107&&OCR1A==45&&OCR1B==61&&TCCR1B==(_BV(WGM13)|_BV(CS10)));
  assert(Serial.out.find("TX profile=long")!=std::string::npos);
  for(const char *s:{"send G","pulse","ping","demo","test 2","image"}) command(s);
  run(100000); assert(gates.empty()&&!busy&&!armed&&levels[7]&&levels[8]);
  command("arm");command("pulse");run(10000);
  assert(!armed&&!busy&&gates.size()==1&&gates[0].end-gates[0].start>=4000);
  assert(!TIMSK2&&!TCCR2B&&levels[7]&&levels[8]);
  command("arm");command("pulse");while(!transmitting) txLoop();
  assert(OCR2A==78); TIMER2_COMPA_vect(); txLoop();
  assert(!armed&&!busy&&levels[7]&&levels[8]&&!timerWave);
  assert(Serial.out.find("BURST CUTOFF")!=std::string::npos);
  // Sweep all timer TOP values and both slopes using binary OC transitions.
  for(unsigned f=68000;f<=82000;f+=50) {
    command(("freq "+std::to_string(f)).c_str());
    assert(OCR1B-OCR1A==16&&ICR1==LinkV2::carrierTop(f));
    int gap=0,gaps=0;
    for(int t=0;t<2*ICR1;++t) {
      const bool a=t<OCR1A||t>=2*ICR1-OCR1A;
      const bool b=t>=OCR1B&&t<2*ICR1-OCR1B;
      assert(!(a&&b));
      if(!a&&!b) ++gap;
      else if(gap){assert(gap==16);++gaps;gap=0;}
    }
    assert(gaps==2);
  }
  command("freq 75000"); command("arm"); command("send G"); run(27000000);
  assert(gates.size()==2+3*132 && !busy);
  for(size_t i=2;i<gates.size();++i) assert(gates[i].end-gates[i].start>=8000&&gates[i].end-gates[i].start<=8012);
  command("clear"); command("profile robust"); command("repeat 1"); gates.clear();
  mockClock=600000;
  command("send HELLO"); run(6600000);
  LinkV2::PacketBits bits; const uint8_t text[]="HELLO";
  LinkV2::encode(bits,text,5,0,true);
  assert(!busy&&gates.size()==size_t(bits.count+4));
  for(size_t i=0;i<gates.size();++i) {
    assert(gates[i].end-gates[i].start>=4000&&gates[i].end-gates[i].start<=4012);
    const uint32_t expected=i<4?i*40000:160000+(i-4)*32000+(bits.get(i-4)?24000:8000);
    assert(std::llabs(int64_t(gates[i].start-gates[0].start)-expected)<=8);
  }
  // Feed bursts recorded from the actual Nano sketch through the actual ADC DSP.
  ToneDetector detector; detector.configure(400000,LinkV2::actualCarrier(75000));
  LinkV2::Receiver rx; size_t at=0; bool received=false;
  const uint32_t samples=(gates.back().end+60000)*0.4;
  uint32_t noise=5;
  for(uint32_t i=0;i<samples;++i) {
    const double us=i*2.5;
    while(at<gates.size()&&gates[at].end<us) ++at;
    const float amplitude=at<gates.size()&&gates[at].start<=us?28:0;
    noise=noise*1664525u+1013904223u;
    const uint16_t raw=1350+int((noise>>24)%15)-7+int(amplitude*sin(6.283185307179586*(LinkV2::actualCarrier(75000))*us/1e6));
    float a; double mid,width;
    if(detector.feed(raw,a,mid,width)) {
      rx.feed(a,mid,width); LinkV2::Event e;
      if(rx.take(e)) { assert(e.valid&&e.sequence==0&&e.length==5&&!memcmp(e.payload,text,5)); received=true; }
    }
  }
  assert(received);
  command("repeat 2"); gates.clear(); command("send G"); run(9600000);
  assert(!busy); LinkV2::encode(bits,reinterpret_cast<const uint8_t *>("G"),1,1,true);
  const size_t per=bits.count+4; assert(gates.size()==2*per);
  for(size_t i=0;i<per;++i) assert(std::llabs(int64_t(gates[i].start-gates[0].start)-int64_t(gates[per+i].start-gates[per].start))<=8);
  command("demo HELLO"); run(100000); command("stop"); const auto count=gates.size(); run(200000); assert(!busy&&gates.size()==count);
  command("arm"); command("profile turbo"); command("fec off"); command("repeat 1"); command("send G"); run(1000000); assert(!busy);
  command("profile robust"); command("fec on"); gates.clear(); command("send HELLO");
  Serial.slow=true;
  const auto end=mockClock+6600000; auto nextCommand=mockClock+27000;
  while(mockClock<end) {
    if(busy&&mockClock>=nextCommand) {
      for(const char c:std::string("status\n")) Serial.in.push_back(c);
      nextCommand+=27000;
    }
    txLoop();
  }
  Serial.slow=false;
  assert(!busy); LinkV2::encode(bits,text,5,currentSequence,true);
  assert(gates.size()==size_t(bits.count+4));
  for(size_t i=0;i<gates.size();++i) {
    const uint32_t expected=i<4?i*40000:160000+(i-4)*32000+(bits.get(i-4)?24000:8000);
    assert(std::llabs(int64_t(gates[i].start-gates[0].start)-expected)<=8);
  }
  gates.clear();command("image");
  const uint64_t imageEnd=mockClock+180000000;
  while(mockClock<imageEnd){txLoop();mockClock+=100;}
  assert(!busy&&!gates.empty());
  LinkV2::Receiver imageRx;ImageLink::Assembler assembler;size_t gate=0;
  // Omit the entire first full-size data packet; parity must restore its chunk.
  for(double us=250;us<gates.back().end+100000;us+=500){
    while(gate<gates.size()&&gates[gate].end<=us)++gate;
    float amp=(gate>=644&&gate<gates.size()&&gates[gate].start<=us)?30.8f:.8f;
    imageRx.feed(amp,us,500);LinkV2::Event e;
    if(imageRx.take(e)){assert(e.valid);assembler.accept(e.payload,e.length);}
  }
  assert(assembler.complete()&&assembler.recovered>0&&assembler.width==imageWidth&&assembler.height==imageHeight);
  assert(!memcmp(assembler.bitmap(),imageBitmap,sizeof(imageBitmap)));
  command("stop"); command("identify");
  assert(Serial.out.find("LINK TX 5")!=std::string::npos);
  gates.clear(); command("job 1"); command("part 9b643c29718ed6c384c701c006458342");
  command("emit 1"); run(5000);
  assert(gates.empty()&&!armed);
  command("job 1"); command("part 9b643c29718ed6c384c701c006458342");
  command("part 010000f04a22bc958c0cd155404d972e");
  command("emit 45631"); run(1300000);
  assert(!busy&&gates.size()==16+32*4&&Serial.out.find("AIRED 1")!=std::string::npos);
  FastLink::Receiver fast;
  gate=0;
  for(double us=gates[0].start-20000;us<gates.back().end+12000;us+=500){
    while(gate<gates.size()&&gates[gate].end<=us) ++gate;
    const bool active=gate<gates.size()&&gates[gate].start<=us;
    if(active) assert(gates[gate].end-gates[gate].start>=1000&&gates[gate].end-gates[gate].start<=1012);
    fast.feed(active?10.f:.6f,500,.6f);
  }
  FastLink::Frame frame;
  assert(fast.take(frame)&&frame.id==0x1234abcd&&frame.kind==FastLink::Icon&&frame.length==6);
  // Replay the exact 4-PPM 125 Wave command from the failed run (USB CRC 53606).
  gates.clear(); command("job 2");
  command("part ba116a5d268df6c18647c28702c34603015a9540bb3de7c9");
  command("part cf37de"); command("emit 53606"); run(2100000);
  assert(!busy&&gates.size()==16+27*4);
  for(double scale:{0.995,1.0,1.005}) for(double echo:{0.,.9}) {
    FastLink::Receiver modem;
    size_t directGate=0, echoGate=0;
    const double half=250/scale;
    auto envelope=[&](double t,size_t &index) {
      while(index<gates.size()&&gates[index].end<=t-half) ++index;
      if(index==gates.size()) return 0.;
      return fmax(0.,fmin(t+half,double(gates[index].end))-fmax(t-half,double(gates[index].start)))/(2*half);
    };
    for(double us=-20000;us<(gates.back().end-gates.front().start)*scale+20000;us+=500) {
      const double t=gates.front().start+us/scale;
      const double signal=envelope(t,directGate)+echo*envelope(t-2750/scale,echoGate);
      modem.feed(.6f+float(10*signal),500,.6f);
    }
    assert(modem.take(frame)&&frame.id==0xabd2a7d1&&frame.kind==FastLink::ColorIcon&&
           frame.length==1&&frame.payload[0]==1);
  }
  const char *wireHex="9b643c29718ed6c384c701c006458342010000f04a22bc958c0cd155404d972e";
  uint8_t wire[32],length;
  assert(FastLink::unhex(wireHex,wire,sizeof wire,length)&&length==32);
  uint8_t job=4;
  for(auto timing:{FastLink::Fast,FastLink::Rate625,FastLink::Rate800}) {
    gates.clear(); command(("job "+std::to_string(job++)).c_str());
    command("part 9b643c29718ed6c384c701c006458342");
    command("part 010000f04a22bc958c0cd155404d972e");
    command("emit 45631"); run(620000);
    assert(!busy&&gates.size()==16+32*4);
    for(unsigned i=0;i<gates.size();++i) {
      const unsigned width=FastLink::burst(timing);
      assert(gates[i].end-gates[i].start>=width&&gates[i].end-gates[i].start<=width+12);
      const unsigned j=i-16;
      const unsigned slot=i<16?FastLink::training(i):(wire[j/4]>>(6-2*(j%4)))&3;
      const unsigned offset=FastLink::offset(slot,timing);
      const unsigned first=FastLink::offset(FastLink::training(0),timing);
      const int error=int(gates[i].start-gates[0].start)-int(i*FastLink::period(timing)+offset-first);
      assert(error>=-12&&error<=12);
    }
  }
  run(10001000);
  assert(!armed&&levels[7]&&levels[8]);
  std::cout<<"PASS Nano USB validation, compiled 4-PPM schedule, and idle disarm\n";
  std::cout<<"PASS actual Nano image schedule -> receiver -> XOR reassembly after loss of one entire packet\n";
  std::cout<<"PASS Nano pin/register mocks: disarmed startup, two isolated low-side precharges, Timer2 cutoff, dead time on both slopes, default three long copies, PPM timestamps/burst widths, ADC end-to-end HELLO, repetitions, stop/profile/FEC commands and blocking-serial interference\n";
}
