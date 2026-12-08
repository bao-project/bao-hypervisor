#ifndef R8_SMP_H
#define R8_SMP_H
#ifndef __ASSEMBLER__
#include <bao.h>
void r8_enter(cpuid_t);
void r8_note(unsigned);
void r8_wait_poll(void);
void r8_start_secondary(paddr_t);
_Noreturn void r8_fail(unsigned);
bool r8_normal_ready(void);
void r8_print(void);
void r8_release_vmm(void);
_Noreturn void r8_secondary_wait(void);
_Noreturn void r8_idle(void);
unsigned r8_gicr_index(cpuid_t);
void r8_gicr_check(uint64_t);
void r8_cpu3_sample(uint32_t*,uint32_t*,uint32_t*,uint32_t*);
uint32_t r8_cpu3_stage(void);
#endif
#endif
