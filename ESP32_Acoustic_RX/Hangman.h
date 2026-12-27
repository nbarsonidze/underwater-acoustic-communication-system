#pragma once
#include "FastLink.h"

namespace Hangman {
constexpr uint8_t command='H', maxWordLength=12, maxMisses=6;

struct Board {
  char visible[maxWordLength+1]{};
  uint8_t misses=0;
  bool won=false;
};

// ColorIcon payload: 'H', a little-endian A–Z guess mask, and an uppercase word.
inline bool decode(const FastLink::Frame &frame,Board &board) {
  constexpr unsigned prefix=5;
  if(frame.kind!=FastLink::ColorIcon || !frame.id || frame.index || frame.length<=prefix ||
     frame.length>prefix+maxWordLength || frame.payload[0]!=command) return false;

  const uint32_t guesses=FastLink::get32(frame.payload+1);
  if(guesses>>26) return false;
  uint32_t letters=0;
  for(unsigned i=prefix;i<frame.length;++i) {
    const uint8_t letter=frame.payload[i];
    if(letter<'A' || letter>'Z') return false;
    letters|=1UL<<(letter-'A');
  }

  Board next;
  next.won=(letters&guesses)==letters;
  for(uint32_t wrong=guesses&~letters;wrong;wrong>>=1) next.misses+=wrong&1U;
  if(next.misses>maxMisses || (next.misses==maxMisses && next.won)) return false;
  for(unsigned i=prefix;i<frame.length;++i) {
    const uint8_t letter=frame.payload[i];
    const bool revealed=guesses&(1UL<<(letter-'A'));
    next.visible[i-prefix]=revealed || next.misses==maxMisses?letter:'-';
  }
  board=next;
  return true;
}
}
