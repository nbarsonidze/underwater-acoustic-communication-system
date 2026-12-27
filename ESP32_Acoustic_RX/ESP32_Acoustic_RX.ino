#include <Arduino.h>
#include <stdlib.h>
#include <string.h>
#include "esp_adc/adc_continuous.h"
#include "esp_timer.h"
#include "soc/soc_caps.h"
#include "LinkV2.h"
#include "ToneDetector.h"
#include "Receiver.h"
#include "Deduplicator.h"
#include "ImageLink.h"
#ifdef ARDUINO_ARCH_ESP32
#include <esp_system.h>
#include "DesktopLink.h"
#include "ReceiveLeds.h"
#else
#include "OledOutput.h"
#endif
ImageLink::Assembler imageReceiver;
bool imagePending=false;
uint32_t oledLastBursts=0,oledLastActivity=0;

#if !defined(CONFIG_IDF_TARGET_ESP32)
#error "Select ESP32 Dev Module for an original ESP32 with GPIO34. Requires Arduino-ESP32 3.x."
#endif
static_assert(SOC_ADC_DIGI_RESULT_BYTES==2,"Expected original ESP32 TYPE1 samples.");
constexpr uint8_t adcChannel=6; // GPIO34.
adc_continuous_handle_t adc;
alignas(4) uint8_t buffer[2048];
LinkV2::Receiver receiver;
ToneDetector detector;
float measuredRate=400000,carrier=LinkV2::actualCarrier(75000);
volatile uint32_t overflows=0;
uint32_t seenOverflows=0,adcErrors=0,lastReport=0,lastBursts=0,uniqueFrames=0,duplicateFrames=0;
uint32_t correctedTotal=0,crcFailures=0,fecFailures=0,headerFailures=0;
uint32_t listRecovered=0,adcRestarts=0;
uint16_t rawMin=4095,rawMax=0;
Deduplicator duplicates;
bool announced=false;
char line[64]; uint8_t lineLength=0; bool tooLong=false;

bool IRAM_ATTR adcOverflow(adc_continuous_handle_t,const adc_continuous_evt_data_t *,void *) {
  overflows=overflows+1U; return false;
}
void startAdc() {
  adc_continuous_handle_cfg_t h{}; h.max_store_buf_size=65536; h.conv_frame_size=512;
  ESP_ERROR_CHECK(adc_continuous_new_handle(&h,&adc));
  adc_digi_pattern_config_t p{};
  p.atten=ADC_ATTEN_DB_12; p.channel=adcChannel; p.unit=ADC_UNIT_1; p.bit_width=SOC_ADC_DIGI_MAX_BITWIDTH;
  adc_continuous_config_t c{};
  c.pattern_num=1; c.adc_pattern=&p; c.sample_freq_hz=400000;
  c.conv_mode=ADC_CONV_SINGLE_UNIT_1; c.format=ADC_DIGI_OUTPUT_FORMAT_TYPE1;
  ESP_ERROR_CHECK(adc_continuous_config(adc,&c));
  adc_continuous_evt_cbs_t callbacks{}; callbacks.on_pool_ovf=adcOverflow;
  ESP_ERROR_CHECK(adc_continuous_register_event_callbacks(adc,&callbacks,nullptr));
  ESP_ERROR_CHECK(adc_continuous_start(adc));
}
float measureRate() {
  uint32_t bytes=0;
  // Discard the first frame; measure between completed read boundaries.
  ESP_ERROR_CHECK(adc_continuous_read(adc,buffer,sizeof(buffer),&bytes,100));
  const int64_t start=esp_timer_get_time(); uint32_t samples=0; int64_t elapsed=0;
  do {
    ESP_ERROR_CHECK(adc_continuous_read(adc,buffer,sizeof(buffer),&bytes,100));
    samples+=bytes/SOC_ADC_DIGI_RESULT_BYTES; elapsed=esp_timer_get_time()-start;
  } while(elapsed<2000000);
  return samples*1000000.0f/elapsed;
}
void resetDetection(bool calibrate) { detector.reset(); receiver.reset(calibrate); announced=!calibrate; }
void restartAdc() {
  // Drop queued samples across the gap before resuming detection.
  ESP_ERROR_CHECK(adc_continuous_stop(adc));
  ESP_ERROR_CHECK(adc_continuous_flush_pool(adc));
  resetDetection(false); seenOverflows=overflows; ++adcRestarts;
#ifdef ARDUINO_ARCH_ESP32
  DesktopLink::modem.sampleGap();
#endif
  ESP_ERROR_CHECK(adc_continuous_start(adc));
}
void clearStats() {
  receiver.bursts=receiver.syncs=receiver.good=receiver.bad=receiver.erasures=receiver.energySyncs=receiver.combined=0;
  uniqueFrames=duplicateFrames=correctedTotal=crcFailures=fecFailures=headerFailures=listRecovered=0;
  lastBursts=0; duplicates.clear(); receiver.forgetCopies();
}
void settings() {
  Serial.printf("RX profile=%s repair=%s list=%s combine=%s sync=%s threshold=%.1f (minimum %.1f) carrier=%.1f fs=%.1f clock=%.6f\n",
    LinkV2::profile(receiver.profileIndex).name,receiver.repair?"on":"off",receiver.listRepair?"on":"off",receiver.combine?"on":"off",receiver.adaptiveSync?"adaptive":"edges",
    receiver.threshold(),receiver.minimum,carrier,measuredRate,receiver.clockRatio());
}
void printReceivedText(const uint8_t *data, uint8_t length) {
  constexpr char hex[]="0123456789abcdef";
  uint8_t escaped[4*LinkV2::maxPayload];
  size_t size=0;
  for(uint8_t i=0;i<length;++i) {
    const uint8_t byte=data[i];
    // Leave UTF-8 intact and escape bytes that can break serial line framing.
    if(byte<0x20 || byte==0x7f) {
      escaped[size++]='\\';
      escaped[size++]='x';
      escaped[size++]=hex[byte>>4];
      escaped[size++]=hex[byte&15];
    } else {
      escaped[size++]=byte;
    }
  }
  Serial.write(escaped,size);
  Serial.println();
}
void reportEvent(const LinkV2::Event &e) {
  if(!e.valid) {
#ifdef ARDUINO_ARCH_ESP32
    if(ColorDesktop::expected && ColorDesktop::expectingRange) {
      switch(e.failure) {
        case LinkV2::Failure::Header: ColorDesktop::lastFrameError="Bad frame header"; break;
        case LinkV2::Failure::Crc: ColorDesktop::lastFrameError="Frame CRC failed"; break;
        case LinkV2::Failure::Stream: ColorDesktop::lastFrameError="Audio sample gap"; break;
        default: ColorDesktop::lastFrameError="Frame decode error"; break;
      }
    }
#endif
    if(e.failure==LinkV2::Failure::Crc) ++crcFailures;
    else if(e.failure==LinkV2::Failure::Header) ++headerFailures;
    else ++fecFailures;
    Serial.printf("DROP reason=%u flips=%u erased=%u list_words=%u trials=%u\n",unsigned(e.failure),unsigned(e.flips),unsigned(e.erasures),unsigned(e.listWords),unsigned(e.listTrials));
    return;
  }
  const bool duplicate=duplicates.seen(e.sequence,e.payload,e.length,millis());
  if(duplicate) ++duplicateFrames; else ++uniqueFrames;
  correctedTotal+=e.correctedWords;
  if(e.listWords) ++listRecovered;
#ifdef ARDUINO_ARCH_ESP32
  if(DesktopLink::legacy(e.payload,e.length)) return;
#endif
  const ImageLink::Result imageResult=imageReceiver.accept(e.payload,e.length);
  if(imageResult!=ImageLink::Result::NotImage){
    if(imageResult==ImageLink::Result::Complete) {
      imagePending=true;
#ifdef ARDUINO_ARCH_ESP32
      ReceiveLeds::received();
#endif
    } else if(imageResult!=ImageLink::Result::Duplicate)imagePending=false;
    Serial.printf("IMAGE result=%u chunks=%u/%u recovered=%u CRC32=%s\n",unsigned(imageResult),unsigned(imageReceiver.received()),unsigned(imageReceiver.count),unsigned(imageReceiver.recovered),imageReceiver.complete()?"OK":"pending");
    return;
  }
  Serial.printf("RX seq=%u duplicate=%u copies_used=%u corrected_words=%u flips=%u erased=%u list_words=%u trials=%u text=",
    unsigned(e.sequence),duplicate?1:0,unsigned(e.copiesUsed),unsigned(e.correctedWords),unsigned(e.flips),unsigned(e.erasures),unsigned(e.listWords),unsigned(e.listTrials));
  printReceivedText(e.payload,e.length);
#ifdef ARDUINO_ARCH_ESP32
  if(!duplicate) ReceiveLeds::received();
  if(!duplicate && !ColorDesktop::pending) {
    ColorDesktop::cancelEffect();
    ColorDesktop::clearNotice();
    TextScreen::page(e.payload,e.length,0,DesktopLink::framebuffer);
    RoundOutput::pages(DesktopLink::framebuffer,true);
    DesktopLink::current.id=0;
    DesktopLink::dumpActive=false;
    DesktopLink::nextText=DesktopLink::current.length;
    ColorDesktop::displayed=false;
    ColorDesktop::verified=0;
  }
#endif
}
void command() {
#ifdef ARDUINO_ARCH_ESP32
  if((!DesktopLink::modem.active()||!strncmp(line,"photo ",6)||!strncmp(line,"ppm listen ",11)||
      !strcmp(line,"identify"))&&DesktopLink::command(line)) return;
#endif
  if(!strcmp(line,"status")) { settings(); return; }
  if(receiver.active()) { Serial.println("Wait for packet completion; stop Nano before changing RX settings."); return; }
  if(!strcmp(line,"clear")) { clearStats(); Serial.println("COUNTERS CLEARED. Recent-duplicate cache cleared."); return; }
  if(!strcmp(line,"combine on")||!strcmp(line,"combine off")) {
    receiver.combine=!strcmp(line,"combine on"); receiver.forgetCopies(); settings(); return;
  }
  if(!strcmp(line,"sync adaptive")||!strcmp(line,"sync edges")){receiver.adaptiveSync=!strcmp(line,"sync adaptive");resetDetection(false);settings();return;}
  if(!strcmp(line,"image clear")){imageReceiver.reset();imagePending=false;Serial.println("IMAGE ASSEMBLY CLEARED");return;}
  if(!strcmp(line,"algorithm raw")||!strcmp(line,"algorithm hamming")||!strcmp(line,"algorithm list")){
    receiver.repair=true;receiver.listRepair=!strcmp(line,"algorithm list");receiver.forgetCopies();settings();return;
  }
  if(!strncmp(line,"profile ",8)&&LinkV2::profileId(line+8)>=0) {
    receiver.profileIndex=LinkV2::profileId(line+8); resetDetection(false); settings();
  } else if(!strcmp(line,"repair on")||!strcmp(line,"repair off")) { receiver.repair=!strcmp(line,"repair on"); receiver.forgetCopies(); settings(); }
  else if(!strcmp(line,"list on")||!strcmp(line,"list off")) { receiver.listRepair=!strcmp(line,"list on"); receiver.forgetCopies(); settings(); }
  else if(!strcmp(line,"calibrate")) { resetDetection(true); Serial.println("Keep Nano stopped until READY."); }
  else if(!strncmp(line,"threshold ",10)) {
    char *end; const float value=strtof(line+10,&end);
    if(*end||!isfinite(value)||value<2||value>1000) Serial.println("Use threshold 2..1000 (ADC tone-amplitude units).");
    else { receiver.minimum=value; settings(); }
  } else if(!strncmp(line,"freq ",5)) {
    char *end; const unsigned long hz=strtoul(line+5,&end,10);
    if(*end||hz<68000||hz>82000) Serial.println("Use freq 68000..82000, same requested number as Nano.");
    else {
      carrier=LinkV2::actualCarrier(hz); detector.configure(measuredRate,carrier); resetDetection(false); settings();
    }
  } else Serial.println("RX: status | clear | calibrate | profile long/robust/normal/fast/turbo | combine on/off | repair on/off | list on/off | threshold 8 | freq 75000");
}
void setup() {
  receiver.profileIndex=LinkV2::rangeProfile;
#ifdef ARDUINO_ARCH_ESP32
  Serial.setTxBufferSize(1024);
#endif
  Serial.begin(115200); delay(250);
#ifdef ARDUINO_ARCH_ESP32
  const auto reason=esp_reset_reason();
  switch(reason) {
    case ESP_RST_BROWNOUT: ColorDesktop::bootIssue="Power dipped"; break;
    case ESP_RST_PANIC: ColorDesktop::bootIssue="Firmware crashed"; break;
    case ESP_RST_SW: ColorDesktop::bootIssue="Software restart"; break;
    case ESP_RST_EXT: ColorDesktop::bootIssue="External reset"; break;
    case ESP_RST_TASK_WDT:
    case ESP_RST_INT_WDT:
    case ESP_RST_WDT: ColorDesktop::bootIssue="Watchdog reset"; break;
    default: break;
  }
  Serial.printf("RX BOOT build=ppm-sync-2-led10 reset_reason=%d %s\n",int(reason),
                ColorDesktop::bootIssue?ColorDesktop::bootIssue:"");
#endif
  Serial.println("Underwater IR2110 link RX v2.6. Soft-copy recovery, GPIO34. Keep Nano stopped. Measuring ADC clock...");
#ifdef ARDUINO_ARCH_ESP32
  ReceiveLeds::begin();
  RoundOutput::begin(ColorDesktop::bootIssue);
  DesktopLink::begin();
#else
  initOled();
#endif
  startAdc(); measuredRate=measureRate();
  if(measuredRate<250000||measuredRate>500000) {
    Serial.println("Unexpected ADC rate; verify original ESP32 board and Arduino-ESP32 3.x.");
    while(true) delay(1000);
  }
  detector.configure(measuredRate,carrier); settings(); lastReport=millis();
}
void loop() {
  uint32_t bytes=0;
  // A Wave draw can take 25 ms. Only schedule another animation frame after
  // draining the samples queued during the last one.
  esp_err_t r=adc_continuous_read(adc,buffer,sizeof(buffer),&bytes,0);
  const bool caughtUp=r==ESP_ERR_TIMEOUT;
  if(caughtUp) r=adc_continuous_read(adc,buffer,sizeof(buffer),&bytes,20);
  const uint32_t currentOverflows=overflows;
  if(currentOverflows!=seenOverflows||(r!=ESP_OK&&r!=ESP_ERR_TIMEOUT)) {
    if(r!=ESP_OK&&r!=ESP_ERR_TIMEOUT) ++adcErrors;
    restartAdc();
  } else if(r==ESP_OK) {
    for(uint32_t i=0;i+SOC_ADC_DIGI_RESULT_BYTES<=bytes;i+=SOC_ADC_DIGI_RESULT_BYTES) {
      uint16_t word; memcpy(&word,buffer+i,2);
      if((word>>12)!=adcChannel) continue;
      const uint16_t raw=word&4095;
      if(raw<rawMin) rawMin=raw;
      if(raw>rawMax) rawMax=raw;
      float amplitude; double t,width;
      if(detector.feed(raw,amplitude,t,width)) {
        receiver.feed(amplitude,t,width);
#ifdef ARDUINO_ARCH_ESP32
        if(receiver.ready()) {
          DesktopLink::modem.feed(amplitude,width,receiver.noise(),detector.ppmAmplitude(0),detector.ppmAmplitude(1));
        }
#endif
      }
    }
  }
  LinkV2::Event event;
  if(receiver.take(event)) reportEvent(event);
#ifdef ARDUINO_ARCH_ESP32
  DesktopLink::service(receiver.active(),caughtUp);
  ReceiveLeds::update(receiver.active()||DesktopLink::modem.active());
#endif
  if(receiver.bursts!=oledLastBursts){oledLastBursts=receiver.bursts;oledLastActivity=millis();}
  if(imagePending&&!receiver.active()&&millis()-oledLastActivity>=50) {
#ifdef ARDUINO_ARCH_ESP32
    if(!ColorDesktop::pending) {
      ColorDesktop::cancelEffect();
      ColorDesktop::clearNotice();
      RoundOutput::legacyImage(imageReceiver);
      ColorDesktop::displayed=false;
      ColorDesktop::verified=0;
      DesktopLink::current.id=0;
      DesktopLink::dumpActive=false;
      DesktopLink::nextText=DesktopLink::current.length;
      imagePending=false;
    }
#else
    showImage(imageReceiver);
    imagePending=false;
#endif
  }
  if(receiver.ready()&&!announced) { announced=true; Serial.println("READY. Nano: arm, then send HELLO."); }
  while(Serial.available()) {
    const char c=Serial.read();
    if(c=='\r'||c=='\n') {
      if(tooLong) Serial.println("Line too long.");
      else if(lineLength) { line[lineLength]=0; command(); }
      lineLength=0; tooLong=false;
    } else if(lineLength<sizeof(line)-1) line[lineLength++]=c;
    else tooLong=true;
  }
  if(millis()-lastReport>=1000) {
    lastReport=millis();
    Serial.printf("p=%s stage=%s pre=%u b=%lu tone=%.1f floor=%.1f thr=%.1f q=%.2f adc=%u..%u sync=%lu ok=%lu unique=%lu dup=%lu bad=%lu erased=%lu list=%lu combined=%lu esync=%lu ovf=%lu err=%lu restart=%lu\n",
      LinkV2::profile(receiver.profileIndex).name,receiver.stage(),unsigned(receiver.preamblePeak),
      (unsigned long)(receiver.bursts-lastBursts),receiver.peak,receiver.noise(),receiver.threshold(),receiver.active()?receiver.lastQuality:0.0f,
      unsigned(rawMin),unsigned(rawMax),(unsigned long)receiver.syncs,(unsigned long)receiver.good,(unsigned long)uniqueFrames,
      (unsigned long)duplicateFrames,(unsigned long)receiver.bad,(unsigned long)receiver.erasures,(unsigned long)listRecovered,(unsigned long)receiver.combined,(unsigned long)receiver.energySyncs,
      (unsigned long)overflows,(unsigned long)adcErrors,(unsigned long)adcRestarts);
    lastBursts=receiver.bursts; receiver.peak=0; receiver.preamblePeak=0; rawMin=4095; rawMax=0;
#ifdef ARDUINO_ARCH_ESP32
    DesktopLink::status();
#endif
  }
}
