#include "../ESP32_Acoustic_RX/ImageLink.h"
#include <cassert>
#include <iostream>
#include <vector>
using namespace ImageLink;
int main(){
 for(auto dims: {std::pair<int,int>{1,1},{13,17},{32,32},{128,32},{128,64}}){
  const uint8_t w=dims.first,h=dims.second;std::vector<uint8_t> original(bytes(w,h));
  for(size_t i=0;i<original.size();++i)original[i]=uint8_t(i*73+17);
  auto read=[&](uint16_t i){return original[i];};const uint32_t id=checksum(w,h,read);
  const uint8_t n=(original.size()+21)/22;Assembler a;uint8_t p[32];
  // Parity first; all groups lose their first data packet. Out-of-order supported.
  for(uint8_t i=n;i<n+(n+3)/4;++i){auto len=packet(p,w,h,id,i,read);a.accept(p,len);}
  for(int i=n-1;i>=0;--i)if(i%4){auto len=packet(p,w,h,id,i,read);a.accept(p,len);a.accept(p,len);}
  assert(a.complete()&&memcmp(a.bitmap(),original.data(),original.size())==0);
  a.reset();for(uint8_t i=0;i<n;++i){auto len=packet(p,w,h,id,i,read);a.accept(p,len);}
  assert(a.complete());
  // A byte changed despite packet acceptance must fail the whole-image CRC32.
  a.reset();Result last=Result::Partial;
  for(uint8_t i=0;i<n;++i){auto len=packet(p,w,h,id,i,read);if(i==0)p[10]^=1;last=a.accept(p,len);}
  assert(last==Result::BadCrc&&!a.complete());
  if(n>2){a.reset();for(uint8_t i=2;i<n+(n+3)/4;++i){auto len=packet(p,w,h,id,i,read);a.accept(p,len);}assert(!a.complete());auto len=packet(p,w,h,id,0,read);a.accept(p,len);assert(a.complete());}
  auto len=packet(p,w,h,id,0,read);p[9]++;assert(a.accept(p,len)==Result::Invalid);
 }
 std::cout<<"PASS image transport: dimensions, partial rows, duplicates, reordering, XOR packet recovery, retry, malformed metadata and full-image CRC32\n";
}
