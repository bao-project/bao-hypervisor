/* Read-only, bounded observation of the two existing R12 SPSC rings. */
#ifndef SNAPSHOT_PROTOCOL_H
#define SNAPSHOT_PROTOCOL_H
#include <stdint.h>
#define SNAPSHOT_MAGIC 0x52313644U
#define SNAPSHOT_GOOD 0x7fU
#define SNAPSHOT_ATTEMPTS 4U
typedef uint32_t (*snapshot_reader)(const volatile void*,unsigned);
/* Word0=sequence,1..4=head/tail pairs,5..12=request,13..20=reply,
 * 21=flags,22/23=slot indices,24=magic,25=TX skips,26=envelope CRC.
 * Caller admits only CPU0 owner with validated fixed shared mapping.
 * No Guest record is constructed or validated here; copy stored words only.
 */
static inline void snapshot_collect(snapshot_reader read,const volatile void* ctx,uint32_t w[27])
{
 for(unsigned attempt=0;attempt<SNAPSHOT_ATTEMPTS;attempt++){
  uint32_t h=read(ctx,0x1000/4),t=read(ctx,(0x1000+64)/4);
  uint32_t rh=read(ctx,0x2000/4),rt=read(ctx,(0x2000+64)/4);
  w[1]=h;w[2]=t;w[3]=rh;w[4]=rt;
  uint32_t flags=3U;
  if(h || t)flags|=4U;
  if(rh || rt)flags|=8U;
  if(h-t<=8U)flags|=16U;
  if(rh-rt<=8U)flags|=32U;
  w[22]=w[23]=0xffffffffU;
  for(unsigned i=5;i<=20;i++)w[i]=0;
  if((flags&20U)==20U){
   unsigned slot=(h-1U)&7U;w[22]=slot;
   for(unsigned i=0;i<8;i++)w[5+i]=read(ctx,(0x1000+128+slot*32)/4+i);
  }
  if((flags&40U)==40U){
   unsigned slot=(rh-1U)&7U;w[23]=slot;
   for(unsigned i=0;i<8;i++)w[13+i]=read(ctx,(0x2000+128+slot*32)/4+i);
  }
  uint32_t h2=read(ctx,0x1000/4),t2=read(ctx,(0x1000+64)/4);
  uint32_t rh2=read(ctx,0x2000/4),rt2=read(ctx,(0x2000+64)/4);
  if(h==h2 && t==t2 && rh==rh2 && rt==rt2)flags|=64U;
  w[21]=flags;w[24]=SNAPSHOT_MAGIC;
  if(flags&64U)break;
 }
}
#endif
