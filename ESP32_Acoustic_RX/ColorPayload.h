#pragma once
#include <algorithm>
#include <memory>
#include <new>
#include "Payload.h"
#include "ReedSolomon.h"

namespace ColorPayload {
constexpr uint16_t capacity=48*1024, maxChunks=(capacity+16)/17;
constexpr uint8_t kind=3, prefixSize=3;
constexpr unsigned codedBlock=FastLink::maxPayload-prefixSize, stripeSize=24, maxRepair=6;
constexpr unsigned repairCount(unsigned chunks) { return chunks<=8 ? 2 : (chunks+3)/4; }
static_assert(((capacity+Payload::manifestSize+codedBlock-1)/codedBlock+stripeSize-1)/stripeSize*maxRepair
              <=(maxChunks+3)/4,"Repair bitmap must cover the largest coded photo");
enum Codec : uint8_t { Jpeg, Palette, PaletteDeflate, CircleMasks, CircleJpeg };

struct Meta {
  uint8_t size=0, codec=0;
  uint16_t length=0;
  uint32_t crc=0;
  bool operator==(const Meta &other) const {
    return size==other.size && codec==other.codec && length==other.length && crc==other.crc;
  }
};

inline uint16_t u16(const uint8_t *p) { return uint16_t(p[0]) | (uint16_t(p[1])<<8); }

inline bool parse(const uint8_t *bytes, Meta &meta) {
  const uint16_t length=u16(bytes+5);
  if(bytes[0]!=kind || !bytes[1] || bytes[1]>240 || bytes[1]!=bytes[2] ||
     bytes[3] || bytes[4]>CircleJpeg || !length || length>capacity) return false;
  for(unsigned i=11;i<Payload::manifestSize;++i) if(bytes[i]) return false;
  meta={bytes[1],bytes[4],length,FastLink::get32(bytes+7)};
  return true;
}

inline bool check(const Meta &meta, const uint8_t *data) {
  uint32_t crc=0xffffffffUL;
  const uint8_t header[]={kind,meta.size,meta.size,meta.codec};
  for(const uint8_t byte: header) crc=ImageLink::crcStep(crc,byte);
  for(unsigned i=0;i<meta.length;++i) crc=ImageLink::crcStep(crc,data[i]);
  return ~crc==meta.crc;
}

struct Image {
  Meta meta;
  std::unique_ptr<uint8_t[]> data;
};

class Assembler {
  uint32_t id=0;
  uint16_t length=0, count=0, received=0;
  uint8_t block=0;
  bool described=false, coded=false;
  Image image;
  std::unique_ptr<uint8_t[]> parity;
  bool have[maxChunks]{}, repairs[(maxChunks+3)/4]{};

  unsigned bytes(unsigned index) const {
    const unsigned total=length+(coded?Payload::manifestSize:0);
    return std::min(unsigned(block),total-index*block);
  }

  void repair(unsigned group) {
    const unsigned end=std::min(unsigned(count),group*4+4);
    unsigned missing=end;
    for(unsigned i=group*4;i<end;++i) {
      if(have[i]) continue;
      if(missing!=end) return;
      missing=i;
    }
    if(missing==end) return;
    for(unsigned col=0;col<bytes(missing);++col) {
      uint8_t value=parity[group*block+col];
      for(unsigned i=group*4;i<end;++i)
        if(i!=missing && col<bytes(i)) value^=image.data[i*block+col];
      image.data[missing*block+col]=value;
    }
    have[missing]=true;
    ++received;
    ++recovered;
  }

  void repairStripe(unsigned stripe, unsigned first, unsigned sources) {
    unsigned missing[maxRepair], lost=0;
    for(unsigned i=0;i<sources;++i) if(!have[first+i]) {
      if(lost==maxRepair) return;
      missing[lost++]=i;
    }
    if(!lost) return;

    unsigned rows[maxRepair], available=0;
    for(unsigned i=0;i<repairCount(sources) && available<lost;++i)
      if(repairs[stripe*maxRepair+i]) rows[available++]=i;
    if(available<lost) return;

    const auto &gf=ReedSolomon::field();
    const unsigned width=bytes(first);
    uint8_t matrix[maxRepair][maxRepair+codedBlock];
    for(unsigned row=0;row<lost;++row) {
      auto *rhs=matrix[row]+lost;
      memcpy(rhs,parity.get()+(stripe*maxRepair+rows[row])*codedBlock,width);
      for(unsigned col=0;col<lost;++col)
        matrix[row][col]=gf.divide(1,missing[col]^(stripeSize+rows[row]));
      for(unsigned col=0;col<sources;++col) if(have[first+col]) {
        const uint8_t coefficient=gf.divide(1,col^(stripeSize+rows[row]));
        const auto *source=image.data.get()+(first+col)*codedBlock;
        for(unsigned i=0;i<bytes(first+col);++i) rhs[i]^=gf.multiply(coefficient,source[i]);
      }
    }
    // Solve only for the missing chunks, sharing the elimination across all bytes.
    for(unsigned col=0;col<lost;++col) {
      unsigned pivot=col;
      while(pivot<lost && !matrix[pivot][col]) ++pivot;
      if(pivot==lost) return;
      for(unsigned j=col;j<lost+width;++j) std::swap(matrix[pivot][j],matrix[col][j]);
      const auto divisor=matrix[col][col];
      for(unsigned j=col;j<lost+width;++j) matrix[col][j]=gf.divide(matrix[col][j],divisor);
      for(unsigned row=0;row<lost;++row) if(row!=col) {
        const auto coefficient=matrix[row][col];
        for(unsigned j=col;j<lost+width;++j)
          matrix[row][j]^=gf.multiply(coefficient,matrix[col][j]);
      }
    }
    for(unsigned i=0;i<lost;++i) {
      const unsigned index=first+missing[i];
      memcpy(image.data.get()+index*codedBlock,matrix[i]+lost,bytes(index));
      have[index]=true;
    }
    received+=lost;
    recovered+=lost;
  }

  Payload::Status acceptCoded(const FastLink::Frame &frame) {
    using Payload::Status;
    if(frame.block!=FastLink::maxPayload || frame.length<=prefixSize || frame.length>frame.block)
      return Status::Invalid;
    const unsigned size=u16(frame.payload+1);
    if(!size || size>capacity) return Status::Invalid;
    const unsigned total=size+Payload::manifestSize;
    const unsigned chunks=(total+codedBlock-1)/codedBlock;
    const unsigned index=frame.index|(unsigned(frame.payload[0])<<8);
    const bool isRepair=frame.kind==FastLink::ColorCodedRepair;
    const unsigned stripe=index/(isRepair?maxRepair:stripeSize);
    const unsigned first=stripe*stripeSize;
    if(first>=chunks) return Status::Invalid;
    const unsigned sources=std::min(stripeSize,chunks-first);
    if(isRepair) {
      if(index%maxRepair>=repairCount(sources) ||
         frame.length!=prefixSize+std::min(codedBlock,total-first*codedBlock)) return Status::Invalid;
    } else if(index>=chunks || frame.length!=prefixSize+std::min(codedBlock,total-index*codedBlock)) {
      return Status::Invalid;
    }

    if(id!=frame.id) {
      reset();
      image.data.reset(new(std::nothrow) uint8_t[total]);
      if(!image.data) return Status::NoMemory;
      id=frame.id;
      length=size;
      count=chunks;
      block=codedBlock;
      coded=true;
    } else if(!coded || length!=size) return Status::Invalid;

    if(isRepair) {
      if(!parity) {
        const unsigned finalStripe=(chunks-1)/stripeSize;
        const unsigned symbols=finalStripe*maxRepair+repairCount(chunks-finalStripe*stripeSize);
        parity.reset(new(std::nothrow) uint8_t[symbols*codedBlock]);
        if(!parity) return Status::NoMemory;
      }
      memcpy(parity.get()+index*codedBlock,frame.payload+prefixSize,frame.length-prefixSize);
      repairs[index]=true;
    } else if(!have[index]) {
      memcpy(image.data.get()+index*codedBlock,frame.payload+prefixSize,bytes(index));
      have[index]=true;
      ++received;
    }
    if(parity && received!=count) repairStripe(stripe,first,sources);
    if(received!=count) return Status::Partial;
    if(parse(image.data.get(),image.meta) && image.meta.length==length &&
       check(image.meta,image.data.get()+Payload::manifestSize)) {
      described=true;
      return Status::Verified;
    }
    reset();
    return Status::BadCrc;
  }

public:
  uint32_t recovered=0;
  uint32_t current() const { return id; }
  bool hasManifest() const { return described; }
  bool canReportMissing() const { return described || coded; }
  bool missing(unsigned index) const { return index<count && !have[index]; }

  void reset() {
    id=0;
    length=count=received=0;
    block=0;
    described=coded=false;
    image={};
    parity.reset();
    memset(have,0,sizeof have);
    memset(repairs,0,sizeof repairs);
  }

  Image take() {
    if(coded) memmove(image.data.get(),image.data.get()+Payload::manifestSize,length);
    Image complete=std::move(image);
    reset();
    return complete;
  }

  Payload::Status accept(const FastLink::Frame &frame) {
    using Payload::Status;
    using namespace FastLink;
    if(!frame.id || (frame.block!=maxPayload && frame.block!=20)) return Status::Invalid;
    if(frame.kind==ColorCodedData || frame.kind==ColorCodedRepair) return acceptCoded(frame);
    if(coded && id==frame.id) return Status::Invalid;

    Meta meta;
    unsigned size;
    unsigned index=0;
    if(frame.kind==ColorStart || frame.kind==ColorInline) {
      if(frame.index || frame.length<Payload::manifestSize || !parse(frame.payload,meta))
        return Status::Invalid;
      if(frame.kind==ColorInline) {
        if(frame.length!=Payload::manifestSize+meta.length ||
           !check(meta,frame.payload+Payload::manifestSize)) return Status::BadCrc;
        reset();
        image.data.reset(new(std::nothrow) uint8_t[meta.length]);
        if(!image.data) return Status::NoMemory;
        image.meta=meta;
        memcpy(image.data.get(),frame.payload+Payload::manifestSize,meta.length);
        return Status::Verified;
      }
      if(frame.length!=Payload::manifestSize) return Status::Invalid;
      size=meta.length;
    } else if(frame.kind==ColorData || frame.kind==ColorParity) {
      if(frame.length<=prefixSize || frame.length>frame.block) return Status::Invalid;
      index=frame.index|(unsigned(frame.payload[0])<<8);
      size=u16(frame.payload+1);
      const unsigned offset=index*(frame.block-prefixSize)*(frame.kind==ColorParity?4U:1U);
      if(!size || size>capacity || offset>=size ||
         frame.length!=prefixSize+std::min(unsigned(frame.block-prefixSize),size-offset))
        return Status::Invalid;
    } else return Status::Invalid;

    if(id!=frame.id) {
      reset();
      image.data.reset(new(std::nothrow) uint8_t[size]);
      if(!image.data) return Status::NoMemory;
      id=frame.id;
      length=size;
      block=frame.block-prefixSize;
      count=(size+block-1)/block;
    } else if(size!=length || frame.block!=block+prefixSize) return Status::Invalid;

    if(frame.kind==ColorStart) {
      if(described && !(image.meta==meta)) return Status::Invalid;
      image.meta=meta;
      described=true;
    } else if(frame.kind==ColorData) {
      memcpy(image.data.get()+index*block,frame.payload+prefixSize,bytes(index));
      if(!have[index]) ++received;
      have[index]=true;
      if(repairs[index/4]) repair(index/4);
    } else {
      if(!parity) parity.reset(new(std::nothrow) uint8_t[((count+3)/4)*block]);
      if(!parity) return Status::NoMemory;
      memcpy(parity.get()+index*block,frame.payload+prefixSize,bytes(index*4));
      repairs[index]=true;
      repair(index);
    }
    if(!described || received!=count) return Status::Partial;
    if(check(image.meta,image.data.get())) return Status::Verified;
    received=0;
    memset(have,0,sizeof have);
    memset(repairs,0,sizeof repairs);
    return Status::BadCrc;
  }
};
}
