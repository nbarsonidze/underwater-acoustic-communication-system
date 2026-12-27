#pragma once
// Four-pin I2C SSD1306, 128 x 64. The ESP32 board package includes Wire.
#ifndef LINK_OLED_ENABLED
#define LINK_OLED_ENABLED 1
#endif
#if LINK_OLED_ENABLED
#include <Wire.h>
namespace OledOutput {
constexpr uint8_t width=128, height=64;
static uint8_t address=0;

inline bool send(uint8_t mode,const uint8_t *bytes,size_t count) {
  Wire.beginTransmission(address);
  Wire.write(mode);
  Wire.write(bytes,count);
  return Wire.endTransmission()==0;
}
inline void draw(const ImageLink::Assembler *image) {
  if(!address) return;
  const uint8_t window[]={0x21,0,width-1,0x22,0,height/8-1};
  if(!send(0x00,window,sizeof(window))) return;
  const int w=image?image->width:0, h=image?image->height:0;
  const int left=(width-w)/2, top=(height-h)/2, stride=(w+7)/8;
  // SSD1306 horizontal addressing: bytes are columns of eight vertical pixels.
  // image2cpp uses horizontal MSB-first rows. Convert in 16-byte I2C writes.
  for(int page=0;page<height/8;++page) {
    for(int x=0;x<width;x+=16) {
      uint8_t block[16]{};
      for(int col=0;col<16;++col) {
        const int sourceX=x+col-left;
        if(sourceX<0||sourceX>=w) continue;
        for(int bit=0;bit<8;++bit) {
          const int sourceY=page*8+bit-top;
          if(sourceY<0||sourceY>=h) continue;
          if(image->bitmap()[sourceY*stride+sourceX/8] & (0x80U>>(sourceX%8)))
            block[col] |= uint8_t(1U<<bit);
        }
      }
      if(!send(0x40,block,sizeof(block))) return;
    }
  }
}
}
inline void initOled() {
  using namespace OledOutput;
  Wire.begin(21,22);
  Wire.setClock(400000);
  Wire.setTimeOut(15);
  for(uint8_t probe=0x3c;probe<=0x3d;++probe) {
    Wire.beginTransmission(probe);
    if(Wire.endTransmission()==0) { address=probe; break; }
  }
  if(!address) { Serial.println("OLED absent. Serial RX active."); return; }
  const uint8_t config[]={0xae,0xd5,0x80,0xa8,0x3f,0xd3,0,0x40,0x8d,0x14,
      0x20,0,0xa1,0xc8,0xda,0x12,0x81,0x7f,0xd9,0xf1,0xdb,0x40,0xa4,0xa6,0x2e};
  if(!send(0x00,config,sizeof(config))) { address=0; return; }
  draw(nullptr);
  const uint8_t on=0xaf;
  if(!send(0x00,&on,1)) { address=0; return; }
  Serial.printf("SSD1306 ready at 0x%02X. Waiting for image.\n",unsigned(address));
}
inline void showImage(const ImageLink::Assembler &image) { OledOutput::draw(&image); }
inline bool paintPages(const uint8_t *framebuffer) {
  using namespace OledOutput;
  if(!address) return false;
  const uint8_t window[]={0x21,0,width-1,0x22,0,height/8-1};
  if(!send(0x00,window,sizeof(window))) return false;
  for(unsigned i=0;i<1024;i+=16)
    if(!send(0x40,framebuffer+i,16)) return false;
  return true;
}
#else
inline void initOled(){}
inline void showImage(const ImageLink::Assembler &){}
inline bool paintPages(const uint8_t *){return false;}
#endif
