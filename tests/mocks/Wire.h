#pragma once
#include <stdint.h>
#include <cstddef>
#include <vector>
struct TwoWire {
  unsigned present=0x3c,addr=0; std::vector<uint8_t> packet,pixels;
  void begin(int,int){} void setClock(unsigned long){} void setTimeOut(uint16_t){}
  void beginTransmission(uint8_t a){addr=a;packet.clear();}
  size_t write(uint8_t v){packet.push_back(v);return 1;}
  size_t write(const uint8_t *v,size_t n){packet.insert(packet.end(),v,v+n);return n;}
  uint8_t endTransmission(){
    if(addr!=present)return 2;
    if(!packet.empty()&&packet[0]==0x40) pixels.insert(pixels.end(),packet.begin()+1,packet.end());
    return 0;
  }
};
inline TwoWire Wire;
