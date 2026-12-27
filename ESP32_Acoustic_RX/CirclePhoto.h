#pragma once
#include <algorithm>
#include <memory>
#include <new>
#include "Group4.h"

namespace CirclePhoto {
constexpr unsigned tile=16, maxSide=240, maxTiles=225;

struct TileMap {
  uint8_t x[maxTiles], y[maxTiles];
  unsigned count=0, columns;

  explicit TileMap(unsigned side): columns((side+tile-1)/tile) {
    // The pixel closest to the center decides whether a tile touches the circle.
    for(unsigned top=0;top<side;top+=tile) {
      for(unsigned left=0;left<side;left+=tile) {
        const int center=int(side/2);
        const int dx=2*std::clamp(center,int(left),int(std::min(left+tile,side)-1))+1-int(side);
        const int dy=2*std::clamp(center,int(top),int(std::min(top+tile,side)-1))+1-int(side);
        if(dx*dx+dy*dy<=int(side*side)) {
          x[count]=left;
          y[count++]=top;
        }
      }
    }
  }

  unsigned width() const { return columns*tile; }
  unsigned height() const { return (count+columns-1)/columns*tile; }
};

inline uint16_t word(const uint8_t *data) { return uint16_t(data[0])|(uint16_t(data[1])<<8); }

// One background color followed by up to three cropped Group 4 foreground masks.
inline bool masks(unsigned side,const uint8_t *data,unsigned length,
                  uint8_t *indices,uint16_t (&palette)[4],const char **error=nullptr) {
  if(!side||side>maxSide||!length||data[0]<1||data[0]>4) return false;
  const unsigned colors=*data++;
  if(length<1+2*colors) return false;
  const uint8_t *end=data+length-1;
  for(unsigned i=0;i<colors;++i,data+=2) palette[i]=word(data);
  memset(indices,0,(side*side+3)/4);
  for(unsigned color=1;color<colors;++color) {
    if(end-data<6) return false;
    const unsigned x=data[0],y=data[1],w=data[2],h=data[3],size=word(data+4);
    data+=6;
    if(!w||!h||x+w>side||y+h>side||!size||size>unsigned(end-data)) return false;
    const unsigned stride=(w+7)/8;
    std::unique_ptr<uint8_t[]> plane(new(std::nothrow) uint8_t[stride*h]);
    if(!plane) {
      if(error) *error="Low image memory";
      return false;
    }
    if(!Group4::decode(data,size,plane.get(),w,h)) return false;
    for(unsigned row=0;row<h;++row) {
      for(unsigned col=0;col<w;++col) {
        if(!Group4::pixel(plane.get()+row*stride,col)) continue;
        const unsigned index=(y+row)*side+x+col;
        const unsigned shift=2*(index%4);
        indices[index/4]=(indices[index/4]&~(3U<<shift))|(color<<shift);
      }
    }
    data+=size;
  }
  return data==end;
}
}
