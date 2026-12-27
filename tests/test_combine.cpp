#include "../ESP32_Acoustic_RX/Receiver.h"
#include "../ESP32_Acoustic_RX/ToneDetector.h"
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
using namespace LinkV2;

enum class Damage { None, EraseFirstGroup, EraseRest, FlipFirst, FlipSecond, FlipThird, Header, Whole };
struct Channel {
  Receiver rx;
  double time=250;
  Event event{};
  explicit Channel(uint8_t profileId=rangeProfile) {
    rx.profileIndex=profileId;
    quiet(600000);
  }
  void bin(float a) {
    rx.feed(a,time,500); Event next;
    if(rx.take(next)) event=next;
    time+=500;
  }
  void quiet(double duration) {
    const double end=time+duration;
    while(time<end) bin(0.9f);
  }
  void copy(const char *text,uint8_t sequence,Damage damage) {
    const auto p=profile(rx.profileIndex);
    const uint8_t len=strlen(text);
    PacketBits bits; assert(encode(bits,reinterpret_cast<const uint8_t*>(text),len,sequence,true));
    const double origin=time-250;
    const uint32_t length=packetUs(len,true,p);
    event=Event{};
    while(time-origin<length+50000) {
      const uint32_t offset=uint32_t(time-origin);
      bool on=false;
      if(offset<4*syncUs) on=offset%syncUs<p.burstUs;
      else {
        const unsigned i=(offset-4*syncUs)/p.symbolUs;
        if(i<bits.count) {
          const int j=int(i)-64;
          bool value=bits.get(i);
          bool erased=(damage==Damage::Header&&j<0)||(damage==Damage::Whole&&j>=0);
          if(j>=0) {
            erased|=(damage==Damage::EraseFirstGroup&&j<64)||(damage==Damage::EraseRest&&j>=64);
            // Wrong slots in adjacent thirds. Two copies can tie, three give a majority.
            if(damage>=Damage::FlipFirst&&damage<=Damage::FlipThird&&
               (j*3)/(bits.count-64)==int(damage)-int(Damage::FlipFirst)) value=!value;
          }
          const unsigned position=(offset-4*syncUs)%p.symbolUs;
          const unsigned start=uint32_t(p.symbolUs)*(value?3:1)/4;
          on=!erased&&position>=start&&position<start+p.burstUs;
        }
      }
      bin(on?31.0f:0.9f);
    }
    quiet(450000);
  }
};
void mixedCopies() {
  const char *message="HELLO";
  for(unsigned id=0;id<=rangeProfile;++id) {
    Channel c(id);
    c.copy(message,31,Damage::EraseFirstGroup); assert(!c.event.valid);
    c.copy(message,31,Damage::EraseRest);
    assert(c.event.valid&&c.event.copiesUsed==2&&c.rx.combined==1&&!memcmp(c.event.payload,message,5));
    c.copy(message,31,Damage::None); assert(c.event.valid&&c.event.copiesUsed==1);
  }
  Channel three;
  three.copy(message,32,Damage::FlipFirst); assert(!three.event.valid);
  three.copy(message,32,Damage::FlipSecond); assert(!three.event.valid);
  three.copy(message,32,Damage::FlipThird);
  assert(three.event.valid&&three.event.copiesUsed==3&&!memcmp(three.event.payload,message,5));

  Channel longest;
  const char *maxText="0123456789ABCDEFGHIJKLMNOPQRSTUV";
  longest.copy(maxText,255,Damage::EraseRest); longest.copy(maxText,255,Damage::EraseFirstGroup);
  assert(longest.event.valid&&longest.event.length==32&&!memcmp(longest.event.payload,maxText,32));
}
void exclusions() {
  const char *a="HELLO", *b="MUSIC";
  assert(crc8(reinterpret_cast<const uint8_t*>(a),5)!=crc8(reinterpret_cast<const uint8_t*>(b),5));
  Channel changed;
  changed.copy(a,9,Damage::EraseFirstGroup);changed.copy(b,9,Damage::EraseRest);
  assert(!changed.event.valid&&changed.rx.combined==0);
  Channel seq;
  seq.copy(a,1,Damage::EraseFirstGroup);seq.copy(a,2,Damage::EraseRest);assert(!seq.event.valid);
  Channel off; off.rx.combine=false;
  off.copy(a,9,Damage::EraseFirstGroup);off.copy(a,9,Damage::EraseRest);assert(off.rx.good==0);
  Channel reset;reset.copy(a,9,Damage::EraseFirstGroup);reset.rx.reset(false);
  reset.copy(a,9,Damage::EraseRest);assert(reset.rx.good==0);
  Channel expired;expired.copy(a,9,Damage::EraseFirstGroup);expired.quiet(45000000);
  expired.copy(a,9,Damage::EraseRest);assert(expired.rx.good==0);
  Channel header;header.copy(a,9,Damage::Header);assert(header.rx.good==0);
  header.copy(a,9,Damage::EraseRest);assert(header.rx.good==0);
  Channel missing;
  for(int i=0;i<6;++i) missing.copy(a,3,Damage::Whole);
  assert(missing.rx.good==0);
}
int main() {
  mixedCopies(); exclusions();
  std::cout<<"PASS cross-copy recovery: all five profiles, complementary lost FEC groups, three-copy wrong-slot majority, full-length packet, independent clean delivery\n";
  std::cout<<"PASS exclusion: different content tag, sequence, disabled combining, stream reset, expiry, invalid header, six fully erased bodies\n";
}
