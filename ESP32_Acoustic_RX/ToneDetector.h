#pragma once
#include <math.h>
#include <stdint.h>

// Raw ADC -> one narrow-band amplitude estimate per approximately 0.5 ms.
// Times use the measured sampling rate, not rounded-to-1ms increments.
class ToneDetector {
  float coefficient[3]{}, previous[3]{}, older[3]{};
  float firstP=0,firstQ=0,ppmTone[2]{},advance[3]{};
  float dc=0, step=0;
  uint16_t size=200, used=0;
  bool haveDc=false;
  double timeUs=0, durationUs=500;
public:
  void configure(float rate,float carrier) {
    size=uint16_t(rate/2000.0f+0.5f);
    durationUs=double(size)*1000000.0/rate;
    step=1-expf(-6.283185307f*300.0f/rate);
    for(int k=0;k<3;++k) coefficient[k]=2*cosf(6.283185307f*(carrier+(k-1)*550.0f)/rate);
    const float omega=6.283185307f*carrier/rate;
    const unsigned second=size-size/2;
    for(unsigned j=0;j<3;++j) advance[j]=sinf((second+1-j)*omega)/sinf(omega);
    reset();
  }
  void reset() {
    used=0; haveDc=false;
    for(int k=0;k<3;++k) previous[k]=older[k]=0;
  }
  float ppmAmplitude(unsigned half) const { return ppmTone[half]; }
  bool feed(uint16_t raw,float &amplitude,double &midUs,double &widthUs) {
    if(!haveDc) { dc=raw; haveDc=true; }
    const float ac=raw-dc; dc += ac*step;
    for(int k=0;k<3;++k) {
      const float next=ac+coefficient[k]*previous[k]-older[k];
      older[k]=previous[k]; previous[k]=next;
    }
    ++used;
    if(used==size/2) {
      firstP=previous[1]; firstQ=older[1];
      ppmTone[0]=2*sqrtf(fmaxf(0,firstP*firstP+firstQ*firstQ-coefficient[1]*firstP*firstQ))/(size/2);
    }
    if(used<size) return false;
    // Isolate the second half of the center bin by subtracting the first
    // half's free response. Combine magnitudes so a reflected carrier that
    // changes phase between halves cannot cancel the entire PPM pulse.
    const float p=previous[1]-(advance[0]*firstP-advance[1]*firstQ);
    const float q=older[1]-(advance[1]*firstP-advance[2]*firstQ);
    ppmTone[1]=2*sqrtf(fmaxf(0,p*p+q*q-coefficient[1]*p*q))/(size-size/2);
    used=0; float power=0;
    for(int k=0;k<3;++k) {
      const float a=previous[k],b=older[k];
      power=fmaxf(power,a*a+b*b-coefficient[k]*a*b);
      previous[k]=older[k]=0;
    }
    amplitude=2*sqrtf(fmaxf(power,0))/size;
    widthUs=durationUs; midUs=timeUs+durationUs/2; timeUs+=durationUs;
    return true;
  }
};
