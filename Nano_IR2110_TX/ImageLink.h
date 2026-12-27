#pragma once
#include <stdint.h>
#include <string.h>
namespace ImageLink {
constexpr uint8_t chunkBytes=22,maxChunks=47,maxGroups=12;
inline uint16_t bytes(uint8_t w,uint8_t h){return uint16_t((w+7)/8)*h;}
inline uint32_t crcStep(uint32_t c,uint8_t b){c^=b;for(uint8_t i=0;i<8;++i)c=(c>>1)^((c&1)?0xedb88320UL:0);return c;}
template<class Read> uint32_t checksum(uint8_t w,uint8_t h,Read read){uint32_t c=crcStep(crcStep(0xffffffffUL,w),h);for(uint16_t i=0;i<bytes(w,h);++i)c=crcStep(c,read(i));return ~c;}
template<class Read> uint8_t packet(uint8_t *out,uint8_t w,uint8_t h,uint32_t id,uint8_t index,Read read){
 const uint16_t size=bytes(w,h); const uint8_t n=(size+chunkBytes-1)/chunkBytes;
 if(!w||w>128||!h||h>64||index>=n+(n+3)/4)return 0;
 out[0]=0x89;out[1]=0x49;out[2]=w;out[3]=h;
 for(uint8_t i=0;i<4;++i)out[4+i]=uint8_t(id>>(8*i));
 out[8]=index;out[9]=n;
 uint8_t count=chunkBytes;
 if(index<n && (uint16_t(index)+1)*chunkBytes>size) count=size-uint16_t(index)*chunkBytes;
 for(uint8_t j=0;j<count;++j){
  uint8_t b=0;
  if(index<n)b=read(uint16_t(index)*chunkBytes+j);
  else for(uint8_t k=0;k<4;++k){uint16_t at=uint16_t((index-n)*4+k)*chunkBytes+j;if(at<size)b^=read(at);}
  out[10+j]=b;
 }
 return 10+count;
}
enum class Result:uint8_t { NotImage,Invalid,Partial,Complete,Duplicate,BadCrc };
class Assembler {
 uint8_t data[1024]{},parity[maxGroups][chunkBytes]{};
 bool have[maxChunks]{},haveParity[maxGroups]{};
 uint32_t id=0; bool started=false,done=false;
public:
 uint8_t width=0,height=0,count=0; uint16_t recovered=0;
 void reset(){started=done=false;width=height=count=0;recovered=0;memset(have,0,sizeof(have));memset(haveParity,0,sizeof(haveParity));memset(data,0,sizeof(data));}
 const uint8_t *bitmap()const{return data;}
 bool complete()const{return done;}
 uint8_t received()const{uint8_t n=0;for(uint8_t i=0;i<count;++i)n+=have[i];return n;}
 Result accept(const uint8_t *p,uint8_t len){
  if(len<2||p[0]!=0x89||p[1]!=0x49)return Result::NotImage;
  if(len<10||!p[2]||p[2]>128||!p[3]||p[3]>64)return Result::Invalid;
  const uint16_t size=bytes(p[2],p[3]); const uint8_t n=(size+chunkBytes-1)/chunkBytes,index=p[8];
  if(p[9]!=n||index>=n+(n+3)/4)return Result::Invalid;
  uint8_t expected=chunkBytes;
  if(index<n&&(uint16_t(index)+1)*chunkBytes>size)expected=size-uint16_t(index)*chunkBytes;
  if(len!=10+expected)return Result::Invalid;
  uint32_t incoming=0;for(uint8_t i=0;i<4;++i)incoming|=uint32_t(p[4+i])<<(8*i);
  if(!started||incoming!=id||p[2]!=width||p[3]!=height){reset();started=true;id=incoming;width=p[2];height=p[3];count=n;}
  if(done)return Result::Duplicate;
  if(index<n){memcpy(data+uint16_t(index)*chunkBytes,p+10,expected);have[index]=true;}
  else{memcpy(parity[index-n],p+10,chunkBytes);haveParity[index-n]=true;}
  for(uint8_t g=0;g<(n+3)/4;++g){
   if(!haveParity[g])continue;
   uint8_t missing=0,which=0;
   for(uint8_t k=g*4;k<n&&k<g*4+4;++k)if(!have[k]){++missing;which=k;}
   if(missing!=1)continue;
   for(uint8_t j=0;j<chunkBytes&&uint16_t(which)*chunkBytes+j<size;++j){
    uint8_t b=parity[g][j];for(uint8_t k=g*4;k<n&&k<g*4+4;++k)if(k!=which&&uint16_t(k)*chunkBytes+j<size)b^=data[uint16_t(k)*chunkBytes+j];
    data[uint16_t(which)*chunkBytes+j]=b;
   }
   have[which]=true;++recovered;
  }
  if(received()!=count)return Result::Partial;
  if(checksum(width,height,[this](uint16_t i){return data[i];})!=id){reset();return Result::BadCrc;}
  done=true;return Result::Complete;
 }
};
}
