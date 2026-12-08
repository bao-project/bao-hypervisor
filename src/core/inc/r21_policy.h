#ifndef R21_POLICY_H
#define R21_POLICY_H
#include <stdint.h>
/* Only two compiled scalar instructions, with a valid final-access syndrome. */
static inline int r21_fault_allowed(uint64_t esr,uint64_t far,uint64_t ipa,
 uint64_t pc,uint64_t target,uint64_t readpc,uint64_t writepc,unsigned mode)
{
 unsigned iss=(unsigned)(esr&0x1ffffffU),dfsc=iss&63U;
 return (mode==1||mode==2) && (esr>>26)==0x24 && (esr&(1UL<<25)) &&
  (iss&(1U<<24)) && !(iss&((1U<<10)|(1U<<7)|(1U<<8))) &&
  ((iss>>22)&3U)==2 && ((iss>>16)&31U)==(mode==1?0U:1U) &&
  ((iss>>6)&1U)==(mode==2) && (dfsc&60U)==4 && far==target && ipa==target &&
  pc==(mode==1?readpc:writepc);
}
#endif
