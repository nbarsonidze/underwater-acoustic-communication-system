#pragma once
#include "LinkV2.h"

// A bounded recent-message cache. Sequence numbers alone wrap after 256 sends.
class Deduplicator {
  struct Entry { uint32_t when=0; uint8_t sequence=0,length=0,payload[LinkV2::maxPayload]{}; bool used=false; } entries[16];
  uint8_t next=0;
public:
  void clear() { for(auto &e:entries) e.used=false; next=0; }
  bool seen(uint8_t sequence,const uint8_t *payload,uint8_t length,uint32_t now) {
    for(auto &e:entries) {
      if(e.used&&uint32_t(now-e.when)<120000&&e.sequence==sequence&&e.length==length&&!memcmp(e.payload,payload,length)) {
        e.when=now; return true;
      }
    }
    Entry &e=entries[next]; next=(next+1)%16;
    e.when=now; e.sequence=sequence; e.length=length; memcpy(e.payload,payload,length); e.used=true;
    return false;
  }
};
