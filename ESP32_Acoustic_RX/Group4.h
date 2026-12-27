#pragma once
#include <stdint.h>
#include <string.h>

/*
 * Copyright (c) 1988-1997 Sam Leffler
 * Copyright (c) 1991-1997 Silicon Graphics, Inc.
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * Sam Leffler and Silicon Graphics may not be used in any advertising or
 * publicity relating to the software without the specific, prior written
 * permission of Sam Leffler and Silicon Graphics.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
 * ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
 * OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
 * LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */
// T.4 run tables restricted to runs that can occur in a 240-pixel row.
// The high nibble holds the code length. Indexes 64 through 66 are makeup codes.
namespace Group4 {
constexpr uint16_t white[]={
  0x8035, 0x6007, 0x4007, 0x4008, 0x400b, 0x400c,
  0x400e, 0x400f, 0x5013, 0x5014, 0x5007, 0x5008,
  0x6008, 0x6003, 0x6034, 0x6035, 0x602a, 0x602b,
  0x7027, 0x700c, 0x7008, 0x7017, 0x7003, 0x7004,
  0x7028, 0x702b, 0x7013, 0x7024, 0x7018, 0x8002,
  0x8003, 0x801a, 0x801b, 0x8012, 0x8013, 0x8014,
  0x8015, 0x8016, 0x8017, 0x8028, 0x8029, 0x802a,
  0x802b, 0x802c, 0x802d, 0x8004, 0x8005, 0x800a,
  0x800b, 0x8052, 0x8053, 0x8054, 0x8055, 0x8024,
  0x8025, 0x8058, 0x8059, 0x805a, 0x805b, 0x804a,
  0x804b, 0x8032, 0x8033, 0x8034, 0x501b, 0x5012, 0x6017
};
constexpr uint16_t black[]={
  0xa037, 0x3002, 0x2003, 0x2002, 0x3003, 0x4003,
  0x4002, 0x5003, 0x6005, 0x6004, 0x7004, 0x7005,
  0x7007, 0x8004, 0x8007, 0x9018, 0xa017, 0xa018,
  0xa008, 0xb067, 0xb068, 0xb06c, 0xb037, 0xb028,
  0xb017, 0xb018, 0xc0ca, 0xc0cb, 0xc0cc, 0xc0cd,
  0xc068, 0xc069, 0xc06a, 0xc06b, 0xc0d2, 0xc0d3,
  0xc0d4, 0xc0d5, 0xc0d6, 0xc0d7, 0xc06c, 0xc06d,
  0xc0da, 0xc0db, 0xc054, 0xc055, 0xc056, 0xc057,
  0xc064, 0xc065, 0xc052, 0xc053, 0xc024, 0xc037,
  0xc038, 0xc027, 0xc028, 0xc058, 0xc059, 0xc02b,
  0xc02c, 0xc05a, 0xc066, 0xc067, 0xa00f, 0xc0c8, 0xc0c9
};

struct Bits {
  const uint8_t *bytes;
  unsigned limit, position=0;
  int next() {
    if(position>=limit) return -1;
    unsigned bit=position++;
    return (bytes[bit/8]>>(7-bit%8))&1;
  }
  int run(bool dark) {
    const uint16_t *table=dark?black:white;
    unsigned total=0;
    for(unsigned part=0;part<3;++part) {
      uint16_t code=0;
      int match=-1;
      for(unsigned length=1;length<=13 && match<0;++length) {
        const int bit=next();
        if(bit<0) return -1;
        code=(code<<1)|bit;
        for(int i=0;i<67;++i)
          if(table[i]==((length<<12)|code)) {match=i; break;}
      }
      if(match<0) return -1;
      if(match<64) return total+match;
      total+=(match-63)*64;
      if(total>240) return -1;
    }
    return -1;
  }
  int mode() {
    unsigned code=0;
    for(unsigned length=1;length<=7;++length) {
      const int bit=next();
      if(bit<0) return 99;
      code=(code<<1)|bit;
      if(length==1&&code==1) return 0;
      if(length==3) {
        if(code==1) return 10; // horizontal
        if(code==2||code==3) return code==2?-1:1;
      }
      if(length==4&&code==1) return 11; // pass
      if(length==6&&(code==2||code==3)) return code==2?-2:2;
      if(length==7&&(code==2||code==3)) return code==2?-3:3;
    }
    return 99;
  }
};

inline bool pixel(const uint8_t *row,int x) { return row[x/8]&(128>>(x%8)); }

inline bool decode(const uint8_t *input,unsigned size,uint8_t *out,int w,int h) {
  if(w<1||w>240||h<1||h>240) return false;
  const int stride=(w+7)/8;
  memset(out,0,stride*h);
  uint8_t blank[30]{};
  Bits reader{input,size*8,0};
  for(int y=0;y<h;++y) {
    uint8_t *row=out+y*stride;
    const uint8_t *ref=y?row-stride:blank;
    int x=0;
    bool dark=false, first=true;
    for(int steps=0;x<w;++steps) {
      if(steps>2*w+1) return false;
      int b1=first?0:x+1;
      for(;b1<w;++b1)
        if(pixel(ref,b1)!=dark && (b1==0?!dark:pixel(ref,b1-1)==dark)) break;
      int b2=b1;
      while(b2<w&&pixel(ref,b2)!=dark) ++b2;
      const int mode=reader.mode();
      int a1=x, a2=x;
      if(mode==10) {
        const int one=reader.run(dark),two=reader.run(!dark);
        if(one<0||two<0||one+two==0) return false;
        a1=x+one; a2=a1+two;
      } else if(mode==11) {
        a1=a2=b2;
        if(a1<=x) return false;
      } else if(mode>=-3&&mode<=3) {
        a1=a2=b1+mode;
        if(a1==x&&!first) return false;
      } else return false;
      if(a1<x||a2>w) return false;
      if(dark) for(int i=x;i<a1;++i) row[i/8]|=128>>(i%8);
      if(mode==10&&!dark) for(int i=a1;i<a2;++i) row[i/8]|=128>>(i%8);
      if(mode<10) dark=!dark;
      x=a2; first=false;
    }
  }
  return true;
}
}

