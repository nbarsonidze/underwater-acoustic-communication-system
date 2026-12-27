#define LINK_HOST_TEST
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>
#include "../ESP32_Acoustic_RX/ColorPayload.h"
#include "../ESP32_Acoustic_RX/CirclePhoto.h"
#include "../ESP32_Acoustic_RX/TextScreen.h"

using Payload::Status;

std::vector<uint8_t> unhex(const std::string &line) {
  std::vector<uint8_t> bytes;
  for(size_t i=0;i<line.size();i+=2) bytes.push_back(std::stoi(line.substr(i,2),nullptr,16));
  return bytes;
}

void testCodedPhotos(const std::string &directory) {
  std::ifstream input(directory+"/coded-color.txt");
  std::string raw;
  unsigned count, cases=0;
  while(input>>count>>raw) {
    const auto expected=unhex(raw);
    std::vector<FastLink::Frame> frames;
    for(unsigned i=0;i<count;++i) {
      unsigned kind,index;
      assert(input>>kind>>index>>raw);
      const auto bytes=unhex(raw);
      FastLink::Frame frame;
      frame.id=123;
      frame.kind=kind;
      frame.index=index;
      frame.length=bytes.size();
      memcpy(frame.payload,bytes.data(),bytes.size());
      frames.push_back(frame);
    }
    auto verify=[&](ColorPayload::Assembler &assembler) {
      const auto image=assembler.take();
      assert(image.meta.length==expected.size() && image.meta.size==240);
      assert(image.meta.codec==ColorPayload::Jpeg);
      assert(!memcmp(expected.data(),image.data.get(),expected.size()));
      assert(assembler.current()==0);
    };
    const unsigned chunks=(expected.size()+Payload::manifestSize+ColorPayload::codedBlock-1)/ColorPayload::codedBlock;
    const unsigned fullStripe=std::min(chunks,ColorPayload::stripeSize);
    const unsigned repairs=ColorPayload::repairCount(fullStripe);
    const unsigned stripes=(chunks+ColorPayload::stripeSize-1)/ColorPayload::stripeSize;
    // A burst of this length loses at most the available repair packets in each stripe.
    const unsigned burst=stripes==1?repairs:3;
    auto receive=[&](auto lost) {
      ColorPayload::Assembler assembler;
      bool complete=false;
      // Reverse arrival order also tests receiving repair packets before source packets.
      for(unsigned i=count;i-- > 0;) {
        if(lost(i)) continue;
        const auto status=assembler.accept(frames[i]);
        if(status==Status::Verified) { complete=true; break; }
        assert(status==Status::Partial);
      }
      assert(complete);
      verify(assembler);
    };
    for(unsigned first=0;first+burst<=count;++first)
      receive([=](unsigned i) { return i>=first && i<first+burst; });
    if(count==6) for(unsigned first=0;first<count;++first) for(unsigned second=first+1;second<count;++second)
      receive([=](unsigned i) { return i==first || i==second; });
    if(chunks>1) {
      ColorPayload::Assembler partial;
      for(const auto &frame:frames) {
        if(frame.kind!=FastLink::ColorCodedData || (!frame.index && !frame.payload[0])) continue;
        assert(partial.accept(frame)==Status::Partial);
      }
      assert(partial.canReportMissing() && !partial.hasManifest() && partial.missing(0));
      for(const auto &frame:frames) if(frame.kind==FastLink::ColorCodedData && !frame.index && !frame.payload[0]) {
        if(partial.accept(frame)==Status::Verified) {
          verify(partial);
          break;
        }
      }
      assert(partial.current()==0);
    }

    ColorPayload::Assembler corrupted;
    Status status=Status::Partial;
    for(auto frame:frames) if(frame.kind==FastLink::ColorCodedData) {
      if(frame.index==0 && frame.payload[0]==0) frame.payload[frame.length-1]^=1;
      status=corrupted.accept(frame);
    }
    assert(status==Status::BadCrc && corrupted.current()==0);
    for(const auto &frame:frames) if(frame.kind==FastLink::ColorCodedData) status=corrupted.accept(frame);
    assert(status==Status::Verified);
    verify(corrupted);
    ++cases;
  }
  assert(cases==5);
  puts("PASS coded photos, burst loss, late header, selective repair and CRC restart");
}

int main(int argc,char **argv) {
  assert(argc==2);
  std::ifstream input(std::string(argv[1])+"/color.txt");
  std::string raw;
  unsigned block,count,cases=0;
  while(input>>block>>count>>raw) {
    const auto expected=unhex(raw);
    std::vector<FastLink::Frame> frames;
    for(unsigned i=0;i<count;++i) {
      unsigned kind,index;
      assert(input>>kind>>index>>raw);
      const auto bytes=unhex(raw);
      FastLink::Frame frame;
      frame.id=123;
      frame.kind=kind;
      frame.index=index;
      frame.block=block;
      frame.length=bytes.size();
      memcpy(frame.payload,bytes.data(),bytes.size());
      frames.push_back(frame);
    }
    ColorPayload::Assembler assembler;
    if(frames.front().kind==FastLink::ColorInline) {
      auto invalid=frames.front();
      invalid.payload[invalid.length-1]^=1;
      assert(assembler.accept(invalid)==Status::BadCrc);
      assert(assembler.accept(frames.front())==Status::Verified);
    } else {
      assert(expected.size()/(block-3)>256);
      FastLink::Frame missing;
      for(unsigned i=1;i<frames.size();++i) {
        const auto &frame=frames[i];
        if(frame.kind==FastLink::ColorData) {
          const unsigned index=frame.index|(unsigned(frame.payload[0])<<8);
          if(index==256) { missing=frame; continue; }
          if(index==0 || index==257) continue;
        }
        assert(assembler.accept(frame)==Status::Partial);
      }
      assert(assembler.hasManifest());
      assert(!assembler.missing(0) && assembler.missing(256) && assembler.missing(257));
      assert(assembler.accept(missing)==Status::Verified);
      assert(assembler.recovered==2);

      ColorPayload::Assembler corrupted;
      bool crcFailed=false;
      for(auto frame:frames) {
        if(frame.kind==FastLink::ColorParity) continue;
        if(frame.kind==FastLink::ColorData && frame.index==0 && frame.payload[0]==1)
          frame.payload[3]^=1;
        crcFailed|=corrupted.accept(frame)==Status::BadCrc;
      }
      assert(crcFailed && corrupted.missing(256));
    }
    const auto image=assembler.take();
    assert(image.meta.length==expected.size());
    assert(!memcmp(expected.data(),image.data.get(),expected.size()));
    ++cases;
  }
  assert(cases==3);
  puts("PASS color framing, CRC, two block sizes, chunk 256, parity and manual resend");
  testCodedPhotos(argv[1]);

  std::ifstream circles(std::string(argv[1])+"/circles.txt");
  std::string pixels, tiles;
  unsigned side, images=0;
  while(circles>>side>>raw>>pixels>>tiles) {
    const auto data=unhex(raw), expectedPixels=unhex(pixels), mapping=unhex(tiles);
    std::vector<uint8_t> indices((side*side+3)/4);
    uint16_t palette[4];
    assert(CirclePhoto::masks(side,data.data(),data.size(),indices.data(),palette));
    for(unsigned i=0;i<side*side;++i) {
      const unsigned color=(indices[i/4]>>(2*(i%4)))&3;
      assert(palette[color]==CirclePhoto::word(expectedPixels.data()+2*i));
    }
    assert(!CirclePhoto::masks(side,data.data(),data.size()-1,indices.data(),palette));
    const CirclePhoto::TileMap map(side);
    assert(map.count*2==mapping.size());
    for(unsigned i=0;i<map.count;++i)
      assert(map.x[i]==mapping[2*i]&&map.y[i]==mapping[2*i+1]);
    ++images;
  }
  assert(images==2);
  puts("PASS circular mask decoding and JPEG tile maps match desktop");

  std::ifstream text(std::string(argv[1])+"/text.txt");
  std::string expected;
  unsigned layouts=0;
  while(text>>raw>>expected) {
    const auto characters=unhex(raw), want=unhex(expected);
    uint8_t screen[1024];
    assert(TextScreen::page(characters.data(),characters.size(),0,screen)==characters.size());
    assert(want.size()==sizeof screen && !memcmp(screen,want.data(),sizeof screen));
    ++layouts;
  }
  assert(layouts==6);
  puts("PASS centered text preview matches the receiver");
}
