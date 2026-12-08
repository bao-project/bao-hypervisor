/* Normal Bao two-CPU boot, sparse physical topology, cooperative wait control. */
#include <bao.h>
#include <cpu.h>
#include <console.h>
#include <vmm.h>
#include <mem.h>
#include <arch/smc.h>
#include <r8_smp.h>

extern uint8_t _image_start, _image_end;

volatile uint64_t r8_state[2][16] __attribute__((aligned(64)));
static volatile unsigned launch_vmm;
static uint64_t next_heartbeat[2];
static bool reset_pending;
static uint64_t reset_at;
static bool cpu_on_attempted;
static uint64_t count(void) { uint64_t v;__asm__ volatile("mrs %0,CNTPCT_EL0":"=r"(v));return v; }
static uint64_t freq(void) { uint64_t v;__asm__ volatile("mrs %0,CNTFRQ_EL0":"=r"(v));return v; }
#ifdef BAO_R8_QEMU
#define R8_TARGET 3UL
#define R8_PHYSICAL_CPUS 4
#define R8_UART 0xfd8000200000UL
static bool rx(void) {return !(*(volatile uint32_t*)(R8_UART+0x18)&0x10);}
static bool tx(void) {return !(*(volatile uint32_t*)(R8_UART+0x18)&0x20);}
#else
#define R8_TARGET 0x300UL
#define R8_PHYSICAL_CPUS 8
#define R8_UART 0xfd8000350000UL
static bool rx(void) {return *(volatile uint32_t*)(R8_UART+0x14)&1;}
static bool tx(void) {return *(volatile uint32_t*)(R8_UART+0x14)&0x20;}
#endif
static void raw(const char* s)
{
 while(*s) {
  for(unsigned n=0;n<16384;n++) if(tx()) {*(volatile uint32_t*)R8_UART=(uint8_t)*s;break;}
  s++;
 }
 __asm__ volatile("dsb sy":::"memory");
}
static void hex(uint64_t v)
{
 char b[17];const char* d="0123456789abcdef";
 for(unsigned i=0;i<16;i++) b[i]=d[(v>>(60-i*4))&15];
 b[16]=0;raw(b);
}
static void heartbeat(void)
{
 unsigned id=(unsigned)cpu()->id;if(id>1)return;
 uint64_t now=count(),hz=freq();
 if(hz<1000000 || hz>1000000000)return;
 if(now>=next_heartbeat[id]) {
  next_heartbeat[id]=now+hz/10;
  /* Each CPU is the sole writer of its own counter; no RMW helper needed. */
  __atomic_store_n(&r8_state[id][8],r8_state[id][8]+1,__ATOMIC_RELEASE);
 }
}
void r8_wait_poll(void)
{
 heartbeat();
 if(cpu()->id!=0 || !rx())return;
 unsigned key=*(volatile uint32_t*)R8_UART&255;
 if(key=='?') {
  raw("\r\nR8_WAIT_CONTROL_ALIVE R=REBOOT STAGE0=0x");hex(r8_state[0][0]);
  raw(" STAGE1=0x");hex(r8_state[1][0]);
  raw(" ERROR1=0x");hex(r8_state[1][1]);
  raw(" ESR1=0x");hex(r8_state[1][11]);raw(" ELR1=0x");hex(r8_state[1][12]);
  raw(" FAR1=0x");hex(r8_state[1][13]);raw("\r\n");
 } else if(key=='R') {
  reset_pending=true;reset_at=count();raw("\r\nR8_WAIT_TYPE_Y_TO_REBOOT\r\n");
 } else if(key=='Y' && reset_pending && count()-reset_at<=freq()*10) {
  reset_pending=false;raw("\r\nR8_WAIT_RESET_REQUESTED\r\n");
  (void)smc_call(0x84000009UL,0,0,0,NULL);
  raw("\r\nR8_WAIT_RESET_RETURNED\r\n");
 } else if(key!='\r' && key!='\n')reset_pending=false;
}
_Noreturn void r8_fail(unsigned code)
{
 unsigned id=(unsigned)cpu()->id;
 if(id<2)__atomic_store_n(&r8_state[id][1],code,__ATOMIC_RELEASE);
 if(id==0){raw("\r\nR8_SMP_STOP CODE=0x");hex(code);raw(" ?=STATUS R/Y=RESET\r\n");}
 for(;;){r8_wait_poll();__asm__ volatile("yield");}
}
void r8_enter(cpuid_t id)
{
 cpu()->id=id;if(id>1)r8_fail(1);
 r8_note(1);
}
void r8_note(unsigned stage)
{
 unsigned id=(unsigned)cpu()->id;
 uint64_t mpidr,el,sctlr,ttbr,vbar;
 __asm__ volatile("mrs %0,MPIDR_EL1\nmrs %1,CurrentEL\nmrs %2,SCTLR_EL2\nmrs %3,TTBR0_EL2\nmrs %4,VBAR_EL2"
  :"=r"(mpidr),"=r"(el),"=r"(sctlr),"=r"(ttbr),"=r"(vbar));
 r8_state[id][2]=mpidr;r8_state[id][3]=el;r8_state[id][4]=sctlr;
 r8_state[id][5]=ttbr;r8_state[id][6]=vbar;r8_state[id][9]=id;
 __atomic_store_n(&r8_state[id][0],stage,__ATOMIC_RELEASE);heartbeat();
}
void r8_start_secondary(paddr_t entry)
{
 if(cpu_on_attempted)r8_fail(2);
 if((int32_t)smc_call(0x8400000aUL,0xc4000003UL,0,0,NULL)<0 ||
    (int32_t)smc_call(0x8400000aUL,0xc4000004UL,0,0,NULL)<0)r8_fail(3);
 for(unsigned i=0;i<R8_PHYSICAL_CPUS;i++) {
#ifdef BAO_R8_QEMU
  unsigned long target=i;
#else
  unsigned long target=(unsigned long)i<<8;
#endif
  int32_t state=(int32_t)smc_call(0xc4000004UL,target,0,0,NULL);
  if(state!=(i==0?0:1))r8_fail(4);
 }
 raw("\r\nR8_CPU_ON TARGET=0x");hex(R8_TARGET);raw(" ENTRY=0x");hex(entry);raw("\r\n");
 cpu_on_attempted=true;
#ifndef BAO_R8_TEST_NO_SECONDARY
 cache_flush_range((vaddr_t)&_image_start, (vaddr_t)&_image_end-(vaddr_t)&_image_start);
 __asm__ volatile("dsb sy":::"memory");
 int32_t result=(int32_t)smc_call(0xc4000003UL,R8_TARGET,entry,0,NULL);
 raw("R8_CPU_ON_RC=0x");hex((uint32_t)result);raw("\r\n");
 if(result!=0)r8_fail(5);
#endif
}
unsigned r8_gicr_index(cpuid_t logical) {if(logical>1)r8_fail(6);return logical?3U:0U;}
void r8_gicr_check(uint64_t typer)
{
 unsigned id=(unsigned)cpu()->id;
 uint64_t target=id?R8_TARGET:0;
 r8_state[id][7]=typer;r8_state[id][10]=r8_gicr_index(id);
 if((typer>>32)!=target)r8_fail(7);
}
bool r8_normal_ready(void)
{
 for(unsigned id=0;id<2;id++) {
  if(__atomic_load_n(&r8_state[id][0],__ATOMIC_ACQUIRE)<5 || r8_state[id][1] ||
     (r8_state[id][2]&0xff00ffffffULL)!=(id?R8_TARGET:0) || r8_state[id][3]!=8 ||
     (r8_state[id][4]&5)!=5 || !r8_state[id][5] || !r8_state[id][6] ||
     (r8_state[id][7]>>32)!=(id?R8_TARGET:0) || r8_state[id][9]!=id ||
     r8_state[id][10]!=(id?3:0)) return false;
 }
 return r8_state[0][5]!=r8_state[1][5];
}
void r8_print(void)
{
 paddr_t pa=0;
 if(!mem_translate(&cpu()->as,(vaddr_t)r8_state,&pa))r8_fail(11);
 console_printk("R8_STATE_PA=0x%lx\n",pa);
 for(unsigned id=0;id<2;id++)
  console_printk("R8_CORE LOGICAL=%u MPIDR=0x%lx EL=0x%lx SCTLR=0x%lx TTBR=0x%lx VBAR=0x%lx GICR_SLOT=%lu TYPER=0x%lx STAGE=%lu ERROR=%lu\n",
   id,r8_state[id][2],r8_state[id][3],r8_state[id][4],r8_state[id][5],r8_state[id][6],r8_state[id][10],r8_state[id][7],r8_state[id][0],r8_state[id][1]);
 console_printk("R8_NORMAL_BAO_SMP_READY=%u MANAGED_CPUS=2 PHYSICAL_CPUS=0,3\n",r8_normal_ready()?1U:0U);
}
void r8_release_vmm(void) {__atomic_store_n(&launch_vmm,1,__ATOMIC_RELEASE);}
_Noreturn void r8_secondary_wait(void)
{
 while(!__atomic_load_n(&launch_vmm,__ATOMIC_ACQUIRE)){r8_wait_poll();__asm__ volatile("yield");}
 vmm_init();r8_idle();
}
_Noreturn void r8_idle(void)
{
 r8_note(6);
 for(;;){r8_wait_poll();__asm__ volatile("yield");}
}
void r8_cpu3_sample(uint32_t* seq,uint32_t* error,uint32_t* aff,uint32_t* el)
{
 *seq=(uint32_t)__atomic_load_n(&r8_state[1][8],__ATOMIC_ACQUIRE);
 *error=(uint32_t)__atomic_load_n(&r8_state[1][1],__ATOMIC_ACQUIRE);
 *aff=(uint32_t)(r8_state[1][2]&0xffffff);*el=(uint32_t)r8_state[1][3];
}
uint32_t r8_cpu3_stage(void) {return (uint32_t)__atomic_load_n(&r8_state[1][0],__ATOMIC_ACQUIRE);}
