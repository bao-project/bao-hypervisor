/* R14 debug wire format: CRC covers 26 canonical little-endian words. */
#ifndef COMPACT_PROTOCOL_H
#define COMPACT_PROTOCOL_H
#include <stdint.h>
#define COMPACT_WORDS 27U
#define COMPACT_TEXT_BYTES 223U
#define COMPACT_BUFFER_BYTES 224U
static inline uint32_t compact_crc(const uint32_t* words)
{
 uint32_t crc=0xffffffffU;
 for(unsigned i=0;i<26;i++)for(unsigned byte=0;byte<4;byte++){
  crc^=(words[i]>>(byte*8))&255U;
  for(unsigned bit=0;bit<8;bit++)crc=(crc>>1)^((0U-(crc&1U))&0xedb88320U);
 }
 return crc^0xffffffffU;
}
static inline void compact_encode(char out[COMPACT_BUFFER_BYTES],const uint32_t words[COMPACT_WORDS])
{
 static const char digits[]="0123456789abcdef";
 out[0]='R';out[1]='1';out[2]='9';out[3]='S';out[4]=':';
 for(unsigned i=0;i<COMPACT_WORDS;i++)for(unsigned j=0;j<8;j++)out[5+8*i+j]=digits[(words[i]>>(28-4*j))&15U];
 out[221]='\r';out[222]='\n';out[223]=0;
}
#endif
