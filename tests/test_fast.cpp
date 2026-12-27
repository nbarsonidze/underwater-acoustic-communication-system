#define LINK_HOST_TEST
#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>
#include "zlib.h"
#include "../ESP32_Acoustic_RX/FastReceiver.h"
#include "../ESP32_Acoustic_RX/ColorPayload.h"
#include "../ESP32_Acoustic_RX/Hangman.h"
#include "../ESP32_Acoustic_RX/Payload.h"
#include "../ESP32_Acoustic_RX/ToneDetector.h"

bool Payload::inflate(const uint8_t *in,unsigned length,uint8_t *out,unsigned size) {
  z_stream stream{};
  stream.next_in=const_cast<Bytef *>(in); stream.avail_in=length;
  stream.next_out=out; stream.avail_out=size;
  if(inflateInit2(&stream,-15)!=Z_OK) return false;
  const bool ok=::inflate(&stream,Z_FINISH)==Z_STREAM_END&&stream.total_out==size&&stream.total_in==length;
  inflateEnd(&stream);
  return ok;
}

std::vector<uint8_t> unhex(const std::string &s) {
  std::vector<uint8_t> result;
  for(size_t i=0;i<s.size();i+=2) result.push_back(std::stoi(s.substr(i,2),nullptr,16));
  return result;
}

void testRs(const std::string &base) {
  std::ifstream input(base+"/rs.txt");
  std::string want,raw,mask;
  unsigned n=0;
  while(input>>want>>raw>>mask) {
    auto body=unhex(raw),erasures=unhex(mask);
    bool erased[106]{};
    for(unsigned i=0;i<body.size();++i) erased[i]=erasures[i]!=0;
    uint8_t repaired=0;
    assert(ReedSolomon::correct(body.data(),body.size(),erased,repaired));
    assert(body==unhex(want));
    ++n;
  }
  assert(n==500);
  printf("%u Reed-Solomon correction vectors passed\n",n);
}

void testCodecs(const std::string &base) {
  std::ifstream input(base+"/images.txt");
  std::string meta,compressed,original,oled;
  unsigned n=0;
  while(input>>meta>>compressed>>original>>oled) {
    const auto md=unhex(meta), data=unhex(compressed), raw=unhex(original), want=unhex(oled);
    Payload::Result decoded;
    uint8_t scratch[2048],screen[1024];
    const bool ok=Payload::verify(decoded,123,md.data(),data.data(),data.size(),scratch);
    if(!ok) fprintf(stderr,"Codec vector %u failed (format %u, %u x %u, %zu bytes)\n",n,md[4],md[1],md[2],data.size());
    assert(ok&&decoded.length==raw.size());
    assert(!memcmp(decoded.pixels,raw.data(),raw.size()));
    Payload::screen(decoded,screen);
    assert(!memcmp(screen,want.data(),sizeof screen));
    ++n;
  }
  assert(n>40);
  printf("%u cross-language codec and OLED framebuffer vectors passed\n",n);
}

struct Wire {
  unsigned kind,index;
  std::vector<uint8_t> bytes;
};

FastLink::Frame modemFrame(const Wire &wire,FastLink::Timing timing,bool adc,double start=17173.,
                          double clockScale=1.00011,float legacyFloor=.55f) {
  FastLink::Receiver modem;
  ToneDetector detector;
  const double fs=399800., carrier=16000000./214.;
  const double phase=start;
  detector.configure(fs,carrier);
  const unsigned symbols=FastLink::preambleSize+wire.bytes.size()*4;
  const double period=FastLink::period(timing)*clockScale;
  const double duration=FastLink::burst(timing)*clockScale;
  const double end=phase+(symbols+2)*period;
  std::vector<double> starts;
  for(unsigned i=0;i<symbols;++i) {
    const unsigned j=i-FastLink::preambleSize;
    uint8_t position=i<FastLink::preambleSize?FastLink::training(i):(wire.bytes[j/4]>>(6-2*(j%4)))&3;
    if(i==FastLink::preambleSize+90) position^=1;
    starts.push_back(phase+i*period+FastLink::offset(position,timing)*clockScale);
  }
  if(adc) {
    unsigned symbol=0;
    double step=1e6/fs;
    for(unsigned i=0;i*step<end;++i) {
      const double t=i*step;
      while(symbol+1<starts.size()&&t>=starts[symbol+1]) ++symbol;
      const double age=t-starts[symbol];
      const double level=age>=0&&age<duration?10.:0.;
      const double raw=1700+level*sin(6.2831853*carrier*t/1e6)+0.6*sin(0.13*i);
      float tone; double mid,width;
      if(detector.feed(uint16_t(raw),tone,mid,width)) {
        modem.feed(tone,width,0.5f,detector.ppmAmplitude(0),detector.ppmAmplitude(1));
      }
    }
  } else {
    unsigned direct=0,echo=0;
    auto energy=[&](double t,unsigned &i) {
      while(i<starts.size()&&starts[i]+duration<=t-250) ++i;
      if(i==starts.size()) return 0.;
      return std::max(0.,std::min(t+250,starts[i]+duration)-std::max(t-250,starts[i]))/500;
    };
    for(double t=250;t<end;t+=500) {
      float power=.55f+float(.23*sin(t*.23));
      power+=10*energy(t,direct)+1.2*energy(t-2750,echo);
      modem.feed(power,500,legacyFloor);
    }
  }
  FastLink::Frame frame;
  const bool ok=modem.take(frame);
  if(!ok) {
    FastLink::Drop drop;
    modem.takeDrop(drop);
    fprintf(stderr,"Decode failed kind=%u index=%u timing=%d ADC=%d clock=%.6f locks=%lu drops=%lu reason=%s ppm=%d\n",
      wire.kind,wire.index,timing,adc,clockScale,(unsigned long)modem.locks,(unsigned long)modem.bad,
      drop.reason?drop.reason:"no lock",drop.clockPpm);
  }
  assert(ok&&modem.corrected>0);
  assert(frame.kind==wire.kind&&frame.index==wire.index&&frame.id==0x1234abcd);
  return frame;
}

void testModem(const std::string &base) {
  std::ifstream file(base+"/wire.txt"), bitmap(base+"/raw.txt");
  std::vector<Wire> frames; std::string wire,raw;
  Wire item;
  while(file>>item.kind>>item.index>>wire) {
    item.bytes=unhex(wire); frames.push_back(item);
  }
  bitmap>>raw;
  const auto pixels=unhex(raw);
  assert(pixels.size()==1024&&frames.size()==16);
  // The long-range decoder's noise estimate rose to 5.4 during the 800 bit/s
  // bench send. A valid PPM preamble and payload can be well below 5x that.
  modemFrame(frames[1],FastLink::Rate800,false,17173.,1.00011,5.4f);
  modemFrame(frames[1],FastLink::Normal,true);
  modemFrame(frames[1],FastLink::Slow,true);
  for(auto timing:{FastLink::Fast,FastLink::Rate625,FastLink::Rate800})
    for(unsigned phase=17000;phase<17500;phase+=50)
      modemFrame(frames[1],timing,true,phase);
  // A transmitter clock mismatch accumulates over the header and full data block.
  for(auto timing:{FastLink::Slow,FastLink::Normal,FastLink::Fast,FastLink::Rate625,FastLink::Rate800}) {
    for(double scale:{0.995,1.005}) modemFrame(frames[1],timing,true,17173.,scale);
  }
  Payload::Assembler partial;
  Payload::Result final;
  for(unsigned i=1;i<frames.size();++i) {
    if(i==1||i==5) continue; // Lost first descriptor and one data frame in two groups.
    const auto f=modemFrame(frames[i],FastLink::Normal,false);
    partial.accept(f,final);
  }
  assert(final.id==0x1234abcd&&partial.recovered==2);
  assert(final.length==1024&&!memcmp(final.pixels,pixels.data(),1024));
  printf("4-PPM direct ADC decoding and lost-descriptor/XOR recovery passed\n");
}

void testBenchRecording() {
  // Carrier magnitudes recorded while the Nano sent "123" at 250 bit/s.
  // Each byte is one 250 us bin in eighths of an ADC count.
  std::ifstream input("tests/fixtures/ppm250-envelope.bin",std::ios::binary);
  assert(input);
  FastLink::Receiver modem;
  char a,b;
  while(input.get(a) && input.get(b)) {
    const float first=static_cast<unsigned char>(a)/8.f, second=static_cast<unsigned char>(b)/8.f;
    modem.feed((first+second)*.5f,500,5.4f,first,second);
  }
  FastLink::Frame frame;
  assert(modem.good==1 && modem.take(frame));
  assert(frame.id==0x55553f1d && frame.kind==FastLink::Inline && frame.index==0);
  const auto payload=unhex("02000000000300d26348880000000000313233");
  assert(frame.length==payload.size() && !memcmp(frame.payload,payload.data(),frame.length));

  // A full photo data frame captured on the same bench, with both possible
  // half-bin alignments and with either automatic or manually measured timing.
  for(int ppm:{0,6500}) for(unsigned offset=0;offset<2;++offset) {
    std::ifstream photo("tests/fixtures/ppm250-photo.bin",std::ios::binary);
    assert(photo);
    modem.reset();
    modem.clockCalibration(ppm);
    photo.ignore(offset);
    while(photo.get(a) && photo.get(b)) {
      const float first=static_cast<unsigned char>(a)/8.f, second=static_cast<unsigned char>(b)/8.f;
      modem.feed((first+second)*.5f,500,5.4f,first,second);
    }
    assert(modem.take(frame) && frame.kind==FastLink::ColorData && frame.index==0);
    assert(frame.id==0x26659ec2 && frame.length==96);
  }
  puts("PASS captured 250 bit/s photo packet with automatic timing and no USB hint");
}

void testHangman(const std::string &base) {
  std::ifstream input(base+"/hangman.txt");
  std::string wire,visible;
  unsigned misses,won,turns=0;
  while(input>>wire>>visible>>misses>>won) {
    auto frame=modemFrame({FastLink::ColorIcon,0,unhex(wire)},FastLink::Normal,false);
    Hangman::Board board;
    assert(Hangman::decode(frame,board));
    assert(board.visible==visible && board.misses==misses && board.won==bool(won));
    frame.payload[4]|=0x80;
    assert(!Hangman::decode(frame,board));
    frame.payload[4]&=0x7f;
    frame.payload[5]='?';
    assert(!Hangman::decode(frame,board));
    ++turns;
  }
  assert(turns==9);
  printf("Hangman snapshots decoded through the modem\n");
}

void testCodedPhoto(const std::string &base) {
  std::ifstream input(base+"/coded-color-wire.txt");
  std::string raw;
  assert(input>>raw);
  const auto expected=unhex(raw);
  std::vector<Wire> frames;
  Wire item;
  while(input>>item.kind>>item.index>>raw) {
    item.bytes=unhex(raw);
    frames.push_back(item);
  }
  for(auto timing:{FastLink::Normal,FastLink::Slow}) {
    ColorPayload::Assembler assembler;
    bool complete=false;
    for(unsigned i=2;i<frames.size();++i) {  // Lose the manifest and its neighboring chunk.
      const auto frame=modemFrame(frames[i],timing,false,17173.,timing==FastLink::Normal?1.0065:1.00011);
      const auto status=assembler.accept(frame);
      if(status==Payload::Status::Verified) {
        const auto image=assembler.take();
        assert(assembler.recovered==2 && image.meta.length==expected.size());
        assert(!memcmp(image.data.get(),expected.data(),expected.size()));
        complete=true;
        break;
      }
      assert(status==Payload::Status::Partial);
    }
    assert(complete);
  }
  puts("PASS complete coded photo at 250 bit/s and separately at 125 bit/s with two lost packets");
}

int main(int argc,char **argv) {
  assert(argc==2);
  testRs(argv[1]);
  testCodecs(argv[1]);
  testModem(argv[1]);
  testBenchRecording();
  testHangman(argv[1]);
  testCodedPhoto(argv[1]);
}

