#pragma once
#include <stdint.h>
#include <string.h>

namespace ReedSolomon {
constexpr uint8_t parityBytes = 8;

class Field {
  uint8_t exp_[510], log_[256]{};
public:
  Field() {
    unsigned p = 1;
    for (unsigned i=0;i<255;++i) {
      exp_[i]=exp_[i+255]=p;
      log_[p]=i;
      p<<=1;
      if(p&256) p^=0x11d;
    }
  }
  uint8_t power(unsigned n) const { return exp_[n % 255]; }
  uint8_t multiply(uint8_t a,uint8_t b) const {
    return a&&b ? exp_[unsigned(log_[a])+log_[b]] : 0;
  }
  uint8_t divide(uint8_t a,uint8_t b) const {
    return a ? exp_[unsigned(log_[a])+255-log_[b]] : 0;
  }
};

inline const Field &field() { static const Field gf; return gf; }

inline bool syndromes(const uint8_t *word,uint8_t size,uint8_t *out) {
  bool clean=true;
  const auto &gf=field();
  for(unsigned j=0;j<parityBytes;++j) {
    uint8_t sum=0;
    for(unsigned i=0;i<size;++i) sum=gf.multiply(sum,gf.power(j))^word[i];
    out[j]=sum;
    clean=clean&&!sum;
  }
  return clean;
}

inline bool correct(uint8_t *word,uint8_t size,const bool *erased,uint8_t &repaired) {
  repaired=0;
  const auto &gf=field();
  uint8_t synd[parityBytes];
  if(syndromes(word,size,synd)) return true;

  uint8_t positions[parityBytes], known=0, modified[parityBytes];
  memcpy(modified,synd,sizeof synd);
  for(unsigned i=0;i<size;++i) if(erased[i]) {
    if(known==parityBytes) return false;
    positions[known++]=i;
    const uint8_t x=gf.power(size-1-i);
    for(unsigned j=0;j<unsigned(parityBytes-known);++j)
      modified[j]=modified[j+1]^gf.multiply(modified[j],x);
  }

  // Berlekamp–Massey on the syndromes after eliminating known erasures.
  uint8_t locator[parityBytes+1]={1}, previous[parityBytes+1]={1};
  unsigned degree=0, shift=1;
  uint8_t scale=1;
  for(unsigned n=0;n<unsigned(parityBytes-known);++n) {
    uint8_t discrepancy=modified[n];
    for(unsigned i=1;i<=degree;++i)
      discrepancy^=gf.multiply(locator[i],modified[n-i]);
    if(!discrepancy) { ++shift; continue; }
    uint8_t saved[parityBytes+1];
    memcpy(saved,locator,sizeof saved);
    const uint8_t factor=gf.divide(discrepancy,scale);
    for(unsigned i=0;i+shift<=parityBytes;++i)
      locator[i+shift]^=gf.multiply(factor,previous[i]);
    if(2*degree<=n) {
      degree=n+1-degree;
      memcpy(previous,saved,sizeof previous);
      scale=discrepancy;
      shift=1;
    } else ++shift;
  }
  if(2*degree+known>parityBytes) return false;
  uint8_t count=known;
  for(unsigned i=0;i<size;++i) if(!erased[i]) {
    const uint8_t x=gf.power(255-size+1+i);
    uint8_t value=locator[degree];
    for(unsigned j=degree;j>0;--j) value=gf.multiply(value,x)^locator[j-1];
    if(!value) {
      if(count==parityBytes) return false;
      positions[count++]=i;
    }
  }
  if(!count||count!=known+degree) return false;

  // Solve the first syndromes for the error magnitudes.
  uint8_t matrix[parityBytes][parityBytes+1]{};
  for(unsigned row=0;row<count;++row) {
    for(unsigned col=0;col<count;++col)
      matrix[row][col]=gf.power(row*(size-1-positions[col]));
    matrix[row][count]=synd[row];
  }
  for(unsigned col=0;col<count;++col) {
    unsigned pivot=col;
    while(pivot<count&&!matrix[pivot][col]) ++pivot;
    if(pivot==count) return false;
    for(unsigned j=col;j<=count;++j) {
      const uint8_t temp=matrix[col][j];
      matrix[col][j]=matrix[pivot][j];
      matrix[pivot][j]=temp;
    }
    const uint8_t divisor=matrix[col][col];
    for(unsigned j=col;j<=count;++j) matrix[col][j]=gf.divide(matrix[col][j],divisor);
    for(unsigned row=0;row<count;++row) if(row!=col) {
      const uint8_t factor=matrix[row][col];
      for(unsigned j=col;j<=count;++j)
        matrix[row][j]^=gf.multiply(factor,matrix[col][j]);
    }
  }
  for(unsigned i=0;i<count;++i) {
    word[positions[i]]^=matrix[i][count];
    repaired+=matrix[i][count]!=0;
  }
  return syndromes(word,size,synd);
}
}

