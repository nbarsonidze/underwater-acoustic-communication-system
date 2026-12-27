#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

// IR2110 v2.6 wire format: fixed-clock binary pulse-position modulation (one burst/bit).
namespace LinkV2 {
constexpr uint8_t maxPayload = 32;
constexpr uint16_t maxBits = 640;
constexpr uint32_t syncUs = 40000;
constexpr uint8_t rangeProfile = 4;
inline uint16_t carrierTop(uint32_t requestedHz) {
  return uint16_t((16000000UL + requestedHz) / (2UL * requestedHz));
}
inline float actualCarrier(uint32_t requestedHz) {
  return 16000000.0f / (2 * carrierTop(requestedHz));
}
struct Profile { const char *name; uint16_t symbolUs, burstUs, searchUs; };
inline Profile profile(uint8_t n) {
  switch (n) {
    case rangeProfile: return {"long", 64000, 8000, 3000};
    case 1: return {"normal", 24000, 3000, 2000};
    case 2: return {"fast",   12000, 2000, 1000};
    case 3: return {"turbo",   8000, 1000,  750};
    default:return {"robust", 32000, 4000, 2000};
  }
}
inline int profileId(const char *name) {
  for (int i=0; i<=rangeProfile; ++i) if (!strcmp(name, profile(i).name)) return i;
  return -1;
}
inline uint8_t popcount(uint8_t x) {
  uint8_t n=0; while (x) { n += x & 1; x >>= 1; } return n;
}
inline uint8_t crc8(const uint8_t *p, uint8_t n) {
  uint8_t c=0;
  while(n--) { c ^= *p++; for(uint8_t i=0;i<8;++i) c=(c&128)?uint8_t((c<<1)^7):uint8_t(c<<1); }
  return c;
}
inline uint16_t crc16(const uint8_t *p, uint8_t n) {
  uint16_t c=0xffff;
  while(n--) { c ^= uint16_t(*p++)<<8; for(uint8_t i=0;i<8;++i) c=(c&0x8000)?uint16_t((c<<1)^0x1021):uint16_t(c<<1); }
  return c;
}
// Extended Hamming(8,4), even parity; positions 1..8 are bits 7..0.
inline uint8_t hamming(uint8_t n) {
  const uint8_t a=(n>>3)&1, b=(n>>2)&1, c=(n>>1)&1, d=n&1;
  uint8_t w=((a^b^d)<<7)|((a^c^d)<<6)|(a<<5)|((b^c^d)<<4)|(b<<3)|(c<<2)|(d<<1);
  return w | (popcount(w)&1);
}
struct Decoded { bool ok; uint8_t nibble, flips, erasures; };
inline Decoded decode(uint8_t word, uint8_t known=255, bool repair=true) {
  const uint8_t erased=8-popcount(known);
  Decoded out{false,0,0,erased};
  for(uint8_t n=0;n<16;++n) {
    const uint8_t errors=popcount((word^hamming(n))&known);
    const bool allowed=repair ? (2*errors+erased<4) : (!errors&&!erased);
    if(allowed) {
      if(out.ok) return {false,0,0,erased};
      out={true,n,errors,erased};
    }
  }
  return out;
}
struct PacketBits {
  uint8_t bytes[maxBits/8]{};
  uint16_t count=0;
  void push(bool b) { if(count<maxBits) { if(b) bytes[count/8] |= uint8_t(128>>(count%8)); ++count; } }
  bool get(uint16_t n) const { return bytes[n/8] & uint8_t(128>>(n%8)); }
};
inline void encodeGroup(PacketBits &out, const uint8_t *p, uint8_t n) {
  uint8_t words[8]{};
  for(uint8_t i=0;i<4;++i) {
    const uint8_t b=i<n?p[i]:0;
    words[2*i]=hamming(b>>4); words[2*i+1]=hamming(b&15);
  }
  // Interleave eight codewords: eight adjacent lost symbols affect one bit/word.
  for(uint8_t mask=128;mask;mask>>=1) for(uint8_t i=0;i<8;++i) out.push(words[i]&mask);
}
inline bool encode(PacketBits &out, const uint8_t *payload, uint8_t len, uint8_t seq, bool fec) {
  if(!len||len>maxPayload) return false;
  out=PacketBits{};
  uint8_t header[4]={uint8_t(0x40|(fec?0x20:0)|(len-1)),seq,0,0};
  header[2]=crc8(payload,len);  // Discriminator for repeated copies, including after Nano resets.
  header[3]=crc8(header,3);
  encodeGroup(out,header,4);
  uint8_t check[maxPayload+2]={header[0],seq};
  memcpy(check+2,payload,len);
  const uint16_t crc=crc16(check,len+2);
  uint8_t body[maxPayload+2]; memcpy(body,payload,len);
  body[len]=crc>>8; body[len+1]=crc;
  if(fec) {
    for(uint8_t i=0;i<len+2;i+=4) {
      uint8_t remaining=len+2-i; encodeGroup(out,body+i,remaining<4?remaining:4);
    }
  } else {
    for(uint8_t i=0;i<len+2;++i) for(uint8_t mask=128;mask;mask>>=1) out.push(body[i]&mask);
  }
  return true;
}
inline uint16_t bodyBits(uint8_t len,bool fec) { return fec?uint16_t((len+5)/4)*64:uint16_t(len+2)*8; }
inline uint32_t packetUs(uint8_t len,bool fec,const Profile &p) {
  return 4*syncUs+uint32_t(64+bodyBits(len,fec))*p.symbolUs;
}
}
