#pragma once
#include <stdint.h>
#include <string.h>
#ifndef LINK_HOST_TEST
#include <miniz.h>
#endif
#include "FastLink.h"
#include "Group4.h"
#include "ImageLink.h"

namespace Payload {
constexpr unsigned capacity=2048, manifestSize=16, smallestBlock=20, maxBlocks=103;
enum Codec : uint8_t { Raw, Deflate, Predict, PackBits, Fax };
enum Type : uint8_t { Image=1, Text=2 };
inline bool dimensions(int w,int h) { return w>=8&&w<=128&&w%8==0&&h>=1&&h<=128; }
inline bool pixel(const uint8_t *p,int stride,int x,int y) {return p[y*stride+x/8]&(128>>(x%8));}
inline void set(uint8_t *p,int stride,int x,int y) {p[y*stride+x/8]|=128>>(x%8);}

struct Result {
  uint32_t id=0,crc=0;
  uint16_t length=0;
  uint8_t kind=0,w=0,h=0,view=0;
  uint8_t pixels[capacity]{};
};
inline uint32_t checksum(const Result &r) {
  if(r.kind==Image) return ImageLink::checksum(r.w,r.h,[&r](uint16_t i){return r.pixels[i];});
  uint32_t crc=0xffffffffUL;
  for(unsigned i=0;i<r.length;++i) crc=ImageLink::crcStep(crc,r.pixels[i]);
  return ~crc;
}

#ifdef LINK_HOST_TEST
bool inflate(const uint8_t *,unsigned,uint8_t *,unsigned);
#else
inline bool inflate(const uint8_t *in,unsigned length,uint8_t *out,unsigned size) {
  static tinfl_decompressor state;
  tinfl_init(&state);
  size_t consumed=length,produced=size;
  const auto status=tinfl_decompress(&state,in,&consumed,out,out,&produced,TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
  return status==TINFL_STATUS_DONE&&produced==size&&consumed==length;
}
#endif

inline bool unpack(uint8_t codec,const uint8_t *in,unsigned length,uint8_t *out,
                   int width,int height,int stride) {
  const unsigned size=stride*height;
  if(codec==Raw) {
    if(length!=size) return false;
    memcpy(out,in,size); return true;
  }
  if(codec==Deflate||codec==Predict) {
    if(!inflate(in,length,out,size)) return false;
    if(codec==Predict) for(unsigned i=stride;i<size;++i) out[i]^=out[i-stride];
    return true;
  }
  if(codec==PackBits) {
    unsigned at=0,put=0;
    while(at<length) {
      unsigned code=in[at++];
      if(code==128) continue;
      unsigned count=code<128?code+1:257-code;
      unsigned take=code<128?count:1;
      if(at+take>length||put+count>size) return false;
      if(code<128) memcpy(out+put,in+at,count);
      else memset(out+put,in[at],count);
      at+=take; put+=count;
    }
    return put==size;
  }
  return codec==Fax&&Group4::decode(in,length,out,width,height);
}

inline uint8_t bayer(unsigned x,unsigned y) {
  static constexpr uint8_t grid[8][8]={
    {0,48,12,60,3,51,15,63},{32,16,44,28,35,19,47,31},
    {8,56,4,52,11,59,7,55},{40,24,36,20,43,27,39,23},
    {2,50,14,62,1,49,13,61},{34,18,46,30,33,17,45,29},
    {10,58,6,54,9,57,5,53},{42,26,38,22,41,25,37,21}
  };
  return grid[y%8][x%8];
}

inline bool image(Result &r,uint8_t codec,const uint8_t *in,unsigned length,uint8_t *scratch) {
  const int w=r.w,h=r.h,stride=w/8;
  r.length=stride*h;
  if(codec&0x20) {
    if(codec&0xd0||length<=3||(codec&15)>Predict) return false;
    const int sw=in[0],sh=in[1];
    if(!sw||sw%4||sw>48||!sh||sh>48||in[2]>1) return false;
    if(!unpack(codec&15,in+3,length-3,scratch,sw,sh,sw/4)) return false;
    memset(r.pixels,0,r.length);
    for(int y=0;y<h;++y) for(int x=0;x<w;++x) {
      const int sx=(x*sw+sw/2)/w, sy=(y*sh+sh/2)/h;
      const int level=(scratch[(sy*sw+sx)/4]>>(6-2*(sx%4)))&3;
      if((level*128>3*(2*bayer(x,y)+1))!=(in[2]!=0)) set(r.pixels,stride,x,y);
    }
    return true;
  }
  if(codec&0xc0) return false;
  if(!(codec&0x10)) return unpack(codec,in,length,r.pixels,w,h,stride);
  if(length<=6) return false;
  const int left=in[0],top=in[1],cw=in[2],ch=in[3],scale=in[4],flags=in[5];
  if(!cw||!ch||left+cw>w||top+ch>h||(scale!=1&&scale!=2&&scale!=4)||
     cw%scale||ch%scale||flags>3) return false;
  const int sw=cw/scale,sh=ch/scale;
  const int originalW=(flags&1)?(sw+1)/2:sw,originalH=(flags&2)?(sh+1)/2:sh;
  const int originalStride=(originalW+7)/8;
  if(!unpack(codec&15,in+6,length-6,scratch,originalW,originalH,originalStride)) return false;
  memset(r.pixels,0,r.length);
  for(int y=0;y<ch;++y) for(int x=0;x<cw;++x) {
    int sx=x/scale,sy=y/scale;
    if((flags&1)&&sx>=originalW) sx=sw-1-sx;
    if((flags&2)&&sy>=originalH) sy=sh-1-sy;
    if(pixel(scratch,originalStride,sx,sy)) set(r.pixels,stride,left+x,top+y);
  }
  return true;
}

inline bool manifest(const uint8_t *meta) {
  const unsigned size=meta[5]|(meta[6]<<8);
  if(!size||size>capacity||meta[3]>1) return false;
  for(unsigned i=11;i<manifestSize;++i) if(meta[i]) return false;
  if(meta[0]==Image) return dimensions(meta[1],meta[2]);
  return meta[0]==Text&&!meta[1]&&!meta[2]&&!meta[3]&&!meta[4];
}
inline bool verify(Result &r,uint32_t id,const uint8_t *meta,const uint8_t *data,
                   unsigned length,uint8_t *scratch) {
  if(!manifest(meta)||length!=unsigned(meta[5]|(meta[6]<<8))) return false;
  r.id=id; r.kind=meta[0]; r.w=meta[1]; r.h=meta[2]; r.view=meta[3];
  r.crc=FastLink::get32(meta+7);
  if(r.kind==Text) {
    r.length=length;
    memcpy(r.pixels,data,length);
  } else if(!image(r,meta[4],data,length,scratch)) return false;
  return checksum(r)==r.crc;
}

enum class Status { Partial, Verified, Duplicate, Invalid, BadCrc, NoMemory };
class Assembler {
  uint8_t data[capacity]{}, parity[26][FastLink::maxPayload]{};
  uint8_t have[maxBlocks]{}, repairs[26]{}, meta[manifestSize]{};
  uint8_t block=0;
  uint16_t length=0;
  uint32_t id=0;
  bool done=false;
  Result candidate;
  uint8_t scratch[capacity];
public:
  uint32_t recovered=0;
  uint32_t current() const {return id;}
  bool hasManifest() const {return length!=0;}
  unsigned count() const {return length?(length+block-1)/block:0;}
  bool missing(unsigned i) const {
    if(i>=count()) return false;
    const unsigned remaining=length-i*block;
    return have[i]!=(remaining<block?remaining:block);
  }
  void reset() {
    memset(have,0,sizeof have); memset(repairs,0,sizeof repairs);
    length=0; id=0; done=false;
  }
  Status accept(const FastLink::Frame &f,Result &result) {
    if(!f.id||(f.block!=20&&f.block!=96)) return Status::Invalid;
    if(f.id==result.id|| (id==f.id&&done)) return Status::Duplicate;
    if(f.kind==FastLink::Inline) {
      if(f.length<=manifestSize||!verify(candidate,f.id,f.payload,f.payload+manifestSize,
          f.length-manifestSize,scratch)) return Status::BadCrc;
      result=candidate; return Status::Verified;
    }
    if(f.kind==FastLink::Start) {
      if(f.length!=manifestSize||!manifest(f.payload)) return Status::Invalid;
    } else if(f.kind==FastLink::Data) {
      if(!f.length||f.length>f.block||f.index>=maxBlocks||
         unsigned(f.index)*f.block+f.length>capacity) return Status::Invalid;
    } else if(f.kind==FastLink::Parity) {
      if(f.index>=26||!f.length||f.length>f.block) return Status::Invalid;
    } else return Status::Invalid;

    if(id!=f.id||block!=f.block) {reset(); id=f.id; block=f.block;}
    if(f.kind==FastLink::Start) {
      if(length&&memcmp(meta,f.payload,manifestSize)) return Status::Invalid;
      memcpy(meta,f.payload,manifestSize);
      length=meta[5]|(meta[6]<<8);
    } else if(f.kind==FastLink::Data) {
      memcpy(data+f.index*block,f.payload,f.length);
      have[f.index]=f.length;
    } else {
      memcpy(parity[f.index],f.payload,f.length);
      repairs[f.index]=f.length;
    }
    if(!length) return Status::Partial;
    const unsigned n=count();
    for(unsigned i=0;i<n;i+=4) {
      unsigned misses=0,which=0;
      const unsigned group=i/4;
      if(!repairs[group]) continue;
      for(unsigned j=i;j<n&&j<i+4;++j) if(missing(j)) {++misses; which=j;}
      if(misses!=1) continue;
      const unsigned remaining=length-which*block,nbytes=remaining<block?remaining:block;
      if(repairs[group]<nbytes) continue;
      for(unsigned k=0;k<nbytes;++k) {
        uint8_t byte=parity[group][k];
        for(unsigned j=i;j<n&&j<i+4;++j) if(j!=which&&k<have[j]) byte^=data[j*block+k];
        data[which*block+k]=byte;
      }
      have[which]=nbytes; ++recovered;
    }
    for(unsigned i=0;i<n;++i) if(missing(i)) return Status::Partial;
    if(!verify(candidate,id,meta,data,length,scratch)) {
      memset(have,0,sizeof have); memset(repairs,0,sizeof repairs);
      return Status::BadCrc;
    }
    done=true; result=candidate; return Status::Verified;
  }
};

inline void screen(const Result &img,uint8_t *pages) {
  memset(pages,0,1024);
  const unsigned factor=img.h>64&&img.view==0?2:1;
  const int w=img.w/factor,h=img.h>64&&img.view==1?64:img.h/factor;
  const int crop=img.h>64&&img.view==1?(img.h-64)/2:0;
  const int left=(128-w)/2,top=(64-h)/2;
  for(int y=0;y<h;++y) for(int x=0;x<w;++x) {
    if(pixel(img.pixels,img.w/8,x*factor+factor/2,y*factor+factor/2+crop))
      pages[(top+y)/8*128+left+x]|=1<<((top+y)%8);
  }
}
}

