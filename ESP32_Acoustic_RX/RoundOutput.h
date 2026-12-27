#pragma once
#include <Adafruit_GC9A01A.h>
#include <esp_rom_crc.h>
#include <freertos/semphr.h>
#include <esp32/rom/tjpgd.h>
#include "ColorPayload.h"
#include "CirclePhoto.h"
#include "DisplayPins.h"
#include "EffectAssets.h"
#include "Hangman.h"
#include "TextScreen.h"

namespace RoundOutput {
constexpr unsigned size=240;
static SPIClass spi(VSPI);
static Adafruit_GC9A01A lcd(&spi,DisplayPins::dc,DisplayPins::cs,DisplayPins::rst);
static SemaphoreHandle_t lock=nullptr;
static uint16_t row[size];
static std::unique_ptr<uint8_t[]> effectPixels;

enum Effect : uint8_t { Wave=1, Beacon, Check, Blank };
inline bool validEffect(uint8_t id) { return id>=Wave && id<=Blank; }

inline void stopEffect() { effectPixels.reset(); }

inline unsigned edge(unsigned source,unsigned width) { return (source*size+width-1)/width; }

// Scaled output lines are batched so each SPI transfer is large. Many tiny
// transfers stretch an update over several panel refreshes, which shows as
// tearing and flicker while an animation plays.
static uint16_t burst[size*16];

template<class Pixel>
void block(unsigned x,unsigned y,unsigned width,unsigned height,unsigned source,Pixel pixel) {
  const unsigned left=edge(x,source), top=edge(y,source);
  const unsigned right=edge(x+width,source), bottom=edge(y+height,source);
  const unsigned span=right-left;
  lcd.setAddrWindow(left,top,span,bottom-top);
  unsigned queued=0;
  for(unsigned sy=y;sy<y+height;++sy) {
    unsigned offset=0;
    for(unsigned sx=x;sx<x+width;++sx) {
      const uint16_t color=pixel(sx-x,sy-y);
      for(unsigned col=edge(sx,source);col<edge(sx+1,source);++col) row[offset++]=color;
    }
    for(unsigned line=edge(sy,source);line<edge(sy+1,source);++line) {
      if(queued+span>sizeof burst/sizeof *burst) {
        lcd.writePixels(burst,queued);
        queued=0;
      }
      memcpy(burst+queued,row,span*sizeof *row);
      queued+=span;
    }
  }
  if(queued) lcd.writePixels(burst,queued);
}

inline bool effect(uint8_t id,unsigned phase) {
  if(!validEffect(id) || !lock || xSemaphoreTake(lock,0)!=pdTRUE) return false;
  if(id==Blank) {
    lcd.fillScreen(0);
    stopEffect();
    xSemaphoreGive(lock);
    return true;
  }

  using namespace EffectAssets;
  constexpr unsigned paletteBytes=colors*2, frameBytes=paletteBytes+side*side;
  unsigned index=phase%counts[id-1];
  for(unsigned earlier=0;earlier<id-1U;++earlier) index+=counts[earlier];
  if(!effectPixels) effectPixels.reset(new(std::nothrow) uint8_t[frameBytes]);
  const bool ready=effectPixels && Payload::inflate(frames+offsets[index],offsets[index+1]-offsets[index],
                                                     effectPixels.get(),frameBytes);
  if(ready) {
    const uint8_t *palette=effectPixels.get();
    const uint8_t *pixels=palette+paletteBytes;
    constexpr unsigned tw=16, th=8, columns=side/tw;
    static_assert(side%tw==0 && side%th==0,"Effect tiles must cover the source frame");
    static_assert(size*((th*size+side-1)/side)<=sizeof burst/sizeof *burst,
                  "One scaled effect band must fit in a single SPI burst");
    static uint32_t previous[columns*(side/th)];
    uint16_t tile[tw*th], colors565[colors];
    for(unsigned i=0;i<colors;++i) colors565[i]=ColorPayload::u16(palette+2*i);
    lcd.startWrite();
    for(unsigned y=0;y<side;y+=th) {
      bool dirty[columns];
      for(unsigned c=0;c<columns;++c) {
        for(unsigned dy=0;dy<th;++dy)
          for(unsigned dx=0;dx<tw;++dx)
            tile[dy*tw+dx]=colors565[pixels[(y+dy)*side+c*tw+dx]];
        // Compare displayed RGB565 colors, so palette order never matters.
        const uint32_t crc=esp_rom_crc32_le(0,reinterpret_cast<const uint8_t*>(tile),sizeof tile);
        const unsigned i=(y/th)*columns+c;
        dirty[c]=phase==0 || previous[i]!=crc;
        previous[i]=crc;
      }
      // Join neighbouring changed tiles: one address window and one burst each.
      for(unsigned c=0;c<columns;) {
        if(!dirty[c]) { ++c; continue; }
        unsigned end=c+1;
        while(end<columns && dirty[end]) ++end;
        const unsigned x=c*tw;
        block(x,y,(end-c)*tw,th,side,[&](unsigned dx,unsigned dy) {
          return colors565[pixels[(y+dy)*side+x+dx]];
        });
        c=end;
      }
    }
    lcd.endWrite();
  }
  if(id==Check || !ready) stopEffect();
  xSemaphoreGive(lock);
  return ready;
}

inline void centerLine(const char *text,int centerY) {
  int16_t x,y;
  uint16_t w,h;
  lcd.setTextSize(2);
  lcd.getTextBounds(text,0,0,&x,&y,&w,&h);
  lcd.setCursor((lcd.width()-int(w))/2-x,centerY-int(h)/2-y);
  lcd.print(text);
}

inline bool hangman(const Hangman::Board &board) {
  if(!lock || xSemaphoreTake(lock,0)!=pdTRUE) return false;
  constexpr uint16_t ink=0xffff;
  lcd.fillScreen(0);
  lcd.drawFastHLine(59,151,122,ink);
  lcd.drawFastHLine(59,152,122,ink);
  lcd.drawFastVLine(76,49,103,ink);
  lcd.drawFastVLine(77,49,103,ink);
  lcd.drawFastHLine(76,49,67,ink);
  lcd.drawFastHLine(76,50,67,ink);
  lcd.drawFastVLine(142,49,19,ink);
  lcd.drawFastVLine(143,49,19,ink);
  if(board.misses) {
    lcd.drawCircle(142,79,12,ink);
    lcd.drawCircle(142,79,11,ink);
  }
  lcd.startWrite();
  constexpr int limbs[][4]={
    {142,91,142,119}, {142,97,124,109}, {142,97,160,109}, {142,119,128,138}, {142,119,156,138}
  };
  for(unsigned i=0;i+2<=board.misses;++i) {
    const auto &part=limbs[i];
    lcd.writeLine(part[0],part[1],part[2],part[3],ink);
    lcd.writeLine(part[0]+1,part[1],part[2]+1,part[3],ink);
  }
  const auto lettering=[&](const char *value,int top) {
    const int left=(size-16*strlen(value))/2;
    for(int i=0;value[i];++i) {
      const auto &glyph=TextScreen::glyphs[value[i]-32];
      for(int y=0;y<8;++y) for(int x=0;x<8;++x)
        if(glyph[y]&(1U<<x)) lcd.writeFillRect(left+16*i+2*x,top+2*y,2,2,ink);
    }
  };
  lettering("HANGMAN",23);
  lettering(board.visible,168);
  if(board.won) lettering("YOU WON!",196);
  else if(board.misses==Hangman::maxMisses) lettering("YOU LOST",196);
  lcd.endWrite();
  xSemaphoreGive(lock);
  return true;
}

inline bool photoError(const char *reason) {
  if(!lock || xSemaphoreTake(lock,0)!=pdTRUE) return false;
  lcd.fillScreen(0);
  lcd.setTextColor(0xfd20);
  centerLine("Photo failed",101);
  lcd.setTextColor(0xffff);
  centerLine(reason,132);
  xSemaphoreGive(lock);
  return true;
}

// GC9A01 Frame Rate register (E8h, datasheet 6.4.1). Bits 7..4 pick the pixel
// inversion pattern: 0 column, 1 one-dot, 2 two-dot, 3 four-dot, 4 eight-dot.
// The Adafruit init writes 0x34 (four-dot), which flickers visibly on large
// dark mid-tone areas such as the effect backgrounds. 0x14 is the datasheet
// default: one-dot inversion with the same low nibble.
constexpr uint8_t defaultInversion=1;

inline void writeInversion(unsigned mode) {
  const uint8_t value=uint8_t((mode&15)<<4|0x04);
  lcd.sendCommand(0xE8,&value,1);
}

inline bool inversion(unsigned mode) {
  if(mode>4 || !lock || xSemaphoreTake(lock,portMAX_DELAY)!=pdTRUE) return false;
  writeInversion(mode);
  xSemaphoreGive(lock);
  return true;
}

// Send one panel command with parameter bytes, for tuning from the serial port.
inline bool registerWrite(uint8_t command,const uint8_t *data,uint8_t count) {
  if(!lock || xSemaphoreTake(lock,portMAX_DELAY)!=pdTRUE) return false;
  lcd.sendCommand(command,data,count);
  xSemaphoreGive(lock);
  return true;
}

inline void begin(const char *resetReason) {
  if(!DisplayPins::configured) {
    Serial.println("LCD pins unconfigured. Serial RX active.");
    return;
  }
  lock=xSemaphoreCreateMutex();
  if(!lock) return;
  spi.begin(DisplayPins::sck,-1,DisplayPins::mosi,DisplayPins::cs);
  lcd.begin(DisplayPins::spiHz);
  writeInversion(defaultInversion);
  lcd.setRotation(DisplayPins::rotation);
  lcd.fillScreen(0);
  lcd.setTextColor(0xffff);
  // The full title is wider than the 240 px screen, so draw one word per line.
  centerLine("Underwater",78);
  centerLine("Acoustic",100);
  centerLine("Communication",122);
  centerLine("System",144);
  if(resetReason) {
    lcd.setTextColor(0xfd20);
    centerLine(resetReason,176);
  }
  if(DisplayPins::backlight>=0) {
    pinMode(DisplayPins::backlight,OUTPUT);
    digitalWrite(DisplayPins::backlight,DisplayPins::backlightActiveHigh?HIGH:LOW);
  }
}

inline bool test() {
  if(!lock || xSemaphoreTake(lock,0)!=pdTRUE) return false;
  const uint16_t colors[]={0xf800,0x07e0,0x001f,0xffff};
  for(unsigned i=0;i<4;++i) lcd.fillRect(i*60,0,60,size,colors[i]);
  lcd.fillRect(96,8,48,26,0);
  lcd.setTextColor(0xffff);
  lcd.setTextSize(2);
  lcd.setCursor(102,13);
  lcd.print("TOP");
  xSemaphoreGive(lock);
  return true;
}

template<class Pixel>
bool centered(unsigned width,unsigned height,unsigned scale,Pixel pixel) {
  if(!lock || xSemaphoreTake(lock,0)!=pdTRUE) return false;
  const unsigned left=(size-width*scale)/2, top=(size-height*scale)/2;
  lcd.startWrite();
  lcd.setAddrWindow(0,0,size,size);
  for(unsigned y=0;y<size;++y) {
    memset(row,0,sizeof row);
    if(y>=top && y<top+height*scale) {
      for(unsigned x=0;x<width*scale;++x)
        if(pixel(x/scale,(y-top)/scale)) row[x+left]=0xffff;
    }
    lcd.writePixels(row,size);
  }
  lcd.endWrite();
  xSemaphoreGive(lock);
  return true;
}

inline bool pages(const uint8_t *pixels,bool text) {
  return centered(text?TextScreen::width:128,64,text?2:1,[&](unsigned x,unsigned y) {
    return pixels[y/8*128+x]&(1U<<(y%8));
  });
}

inline void legacyImage(const ImageLink::Assembler &image) {
  centered(image.width,image.height,image.width<=64 && image.height<=64?2:1,
           [&](unsigned x,unsigned y) {
    return Payload::pixel(image.bitmap(),(image.width+7)/8,x,y);
  });
}

struct JpegInput {
  const uint8_t *data;
  unsigned length, offset=0;
  unsigned side=0;
  const CirclePhoto::TileMap *map=nullptr;
};

inline UINT jpegRead(JDEC *decoder,BYTE *output,UINT length) {
  auto &input=*static_cast<JpegInput*>(decoder->device);
  const unsigned count=std::min(length,input.length-input.offset);
  if(output) memcpy(output,input.data+input.offset,count);
  input.offset+=count;
  return count;
}

inline UINT jpegBlock(JDEC *decoder,void *pixels,JRECT *bounds) {
  unsigned width=bounds->right-bounds->left+1;
  unsigned height=bounds->bottom-bounds->top+1;
  const auto *rgb=static_cast<const uint8_t*>(pixels);
  unsigned left=bounds->left,top=bounds->top,side=decoder->width;
  const unsigned stride=width;
  const auto &input=*static_cast<const JpegInput*>(decoder->device);
  if(input.map) {
    constexpr unsigned tile=CirclePhoto::tile;
    if(width!=tile||height!=tile||left%tile||top%tile) return 0;
    const unsigned index=top/tile*input.map->columns+left/tile;
    if(index>=input.map->count) return 1;
    left=input.map->x[index]; top=input.map->y[index]; side=input.side;
    width=std::min(tile,side-left); height=std::min(tile,side-top);
  }
  block(left,top,width,height,side,[&](unsigned x,unsigned y) {
    const uint8_t *p=rgb+(y*stride+x)*3;
    return uint16_t((p[0]&0xf8)<<8)|uint16_t((p[1]&0xfc)<<3)|(p[2]>>3);
  });
  return 1;
}

inline bool jpeg(const ColorPayload::Meta &meta,const uint8_t *data) {
  alignas(4) static uint8_t work[4096];
  JDEC decoder{};
  JpegInput input{data,meta.length};
  const bool circular=meta.codec==ColorPayload::CircleJpeg;
  const CirclePhoto::TileMap map(circular?meta.size:0);
  if(circular) { input.map=&map; input.side=meta.size; }
  const unsigned width=circular?map.width():meta.size, height=circular?map.height():meta.size;
  if(jd_prepare(&decoder,jpegRead,work,sizeof work,&input)!=JDR_OK ||
     decoder.width!=width || decoder.height!=height) return false;
  lcd.startWrite();
  if(circular) {
    // The JPEG atlas omits corner tiles. Clear just those tiles so the
    // previous photo stays visible until the decoder replaces each block.
    const unsigned side=meta.size, tile=CirclePhoto::tile;
    unsigned i=0;
    for(unsigned y=0;y<side;y+=tile) {
      for(unsigned x=0;x<side;x+=tile) {
        if(i<map.count && x==map.x[i] && y==map.y[i]) {
          ++i;
        } else {
          const unsigned left=edge(x,side), top=edge(y,side);
          lcd.writeFillRect(left,top,edge(std::min(x+tile,side),side)-left,
                            edge(std::min(y+tile,side),side)-top,0);
        }
      }
    }
  }
  const bool ok=jd_decomp(&decoder,jpegBlock,0)==JDR_OK;
  lcd.endWrite();
  return ok;
}

inline bool indexed(const ColorPayload::Meta &meta,const uint8_t *data,const char *&error) {
  constexpr unsigned prefix=32;
  const unsigned packedSize=(unsigned(meta.size)*meta.size+1)/2;
  if(meta.length<=prefix) return false;
  const uint8_t *packed=data+prefix;
  std::unique_ptr<uint8_t[]> decoded;
  if(meta.codec==ColorPayload::PaletteDeflate) {
    decoded.reset(new(std::nothrow) uint8_t[packedSize]);
    if(!decoded) { error="Low image memory"; return false; }
    static tinfl_decompressor state;
    tinfl_init(&state);
    size_t consumed=meta.length-prefix,produced=packedSize;
    const auto status=tinfl_decompress(&state,packed,&consumed,decoded.get(),decoded.get(),
                                       &produced,TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    if(status!=TINFL_STATUS_DONE || consumed!=meta.length-prefix || produced!=packedSize) return false;
    packed=decoded.get();
  } else if(meta.length!=prefix+packedSize) return false;
  lcd.startWrite();
  block(0,0,meta.size,meta.size,meta.size,[&](unsigned x,unsigned y) {
    const unsigned offset=y*meta.size+x;
    const unsigned index=(packed[offset/2] >> (offset%2?0:4)) & 15;
    return ColorPayload::u16(data+index*2);
  });
  lcd.endWrite();
  return true;
}

inline bool masks(const ColorPayload::Meta &meta,const uint8_t *data,const char *&error) {
  const unsigned side=meta.size;
  std::unique_ptr<uint8_t[]> indices(new(std::nothrow) uint8_t[(side*side+3)/4]);
  uint16_t palette[4];
  if(!indices) { error="Low image memory"; return false; }
  if(!CirclePhoto::masks(side,data,meta.length,indices.get(),palette,&error)) return false;
  lcd.startWrite();
  block(0,0,side,side,side,[&](unsigned x,unsigned y) {
    const unsigned index=y*side+x;
    return palette[(indices[index/4]>>(2*(index%4)))&3];
  });
  lcd.endWrite();
  return true;
}

// Error messages are string literals so the painter can pass them to the RX task.
inline const char *image(const ColorPayload::Meta &meta,const uint8_t *data) {
  if(!lock || xSemaphoreTake(lock,portMAX_DELAY)!=pdTRUE) return "LCD unavailable";
  const char *error="Bad image data";
  bool ok;
  if(meta.codec==ColorPayload::CircleMasks) ok=masks(meta,data,error);
  else if(meta.codec==ColorPayload::Jpeg||meta.codec==ColorPayload::CircleJpeg) {
    error="JPEG decode failed";
    ok=jpeg(meta,data);
  } else ok=indexed(meta,data,error);
  xSemaphoreGive(lock);
  return ok?nullptr:error;
}
}
