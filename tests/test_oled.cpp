#include "Arduino.h"
#include "../ESP32_Acoustic_RX/ImageLink.h"
#include "../ESP32_Acoustic_RX/OledOutput.h"
#include <cassert>
#include <iostream>
SerialMock Serial; uint64_t mockClock=0;
int main() {
  Wire.present=0x3d;
  initOled();
  assert(OledOutput::address==0x3d&&Wire.pixels.size()==1024);
  for(auto x:Wire.pixels) assert(!x);
  Wire.pixels.clear();
  const uint8_t pixels[]={0x81,0x80,0x40,0,0x20,0};
  auto read=[&](uint16_t i){return pixels[i];};
  uint8_t p[32];auto n=ImageLink::packet(p,9,3,ImageLink::checksum(9,3,read),0,read);
  ImageLink::Assembler a;assert(a.accept(p,n)==ImageLink::Result::Complete);
  showImage(a);assert(Wire.pixels.size()==1024);
  for(int y=0;y<64;++y)for(int x=0;x<128;++x){
    const int u=x-(128-9)/2,v=y-(64-3)/2;
    const bool expected=u>=0&&u<9&&v>=0&&v<3&&(pixels[v*2+u/8]&(0x80>>(u%8)));
    assert(bool(Wire.pixels[(y/8)*128+x]&(1U<<(y%8)))==expected);
  }
  std::cout<<"PASS built-in SSD1306 I2C output: address probing, startup clear, padded MSB-first image centered and page-packed\n";
}
