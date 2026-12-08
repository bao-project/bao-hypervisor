/* Controlled Stage-2 denial and bounded vCPU continuation. No S2 map changes. */
#include <bao.h>
#include <cpu.h>
#include <vm.h>
#include <mem.h>
#include <spinlock.h>
#include <compact_protocol.h>
#include <r21_isolation.h>
#include <r21_sites.h>
#include <r21_policy.h>
#include <r21_stage2.h>

extern volatile uint64_t r19_state[32];
extern void r21_console_put(const char*);
static volatile uint32_t* diagnostics[2];
static paddr_t physical[2];
static volatile uint64_t private_proof[2];
static spinlock_t latch=SPINLOCK_INITVAL;
static volatile uint64_t phase,generation,mode,faults,release_request;
static uint64_t arm_tick;
static uint32_t record[26];
static uint32_t snapshot_seq;
static char cached[COMPACT_BUFFER_BYTES];
static bool cache_valid;
#define CANARY 0x51c0ffeeU
static void lock(void){spin_lock(&latch);}
static void unlock(void){spin_unlock(&latch);}
static uint64_t get(volatile uint64_t* p){return __atomic_load_n(p,__ATOMIC_ACQUIRE);}
static void set(volatile uint64_t* p,uint64_t v){__atomic_store_n(p,v,__ATOMIC_RELEASE);}
static uint64_t ticks(void){return __atomic_load_n(&r19_state[14],__ATOMIC_ACQUIRE);}
static uint64_t counter(void){uint64_t x;__asm__ volatile("mrs %0,CNTPCT_EL0":"=r"(x));return x;}
static uint64_t frequency(void){uint64_t x;__asm__ volatile("mrs %0,CNTFRQ_EL0":"=r"(x));return x;}
static volatile uint32_t* diag(unsigned id){return __atomic_load_n(&diagnostics[id],__ATOMIC_ACQUIRE);}
static volatile uint32_t* guest(void){volatile uint32_t* p=diag(1);return p?p+128:NULL;}
static volatile uint32_t* guard(void){volatile uint32_t* p=diag(0);return p?p+512:NULL;}
static uint64_t target(void){return physical[0]+0x800;}
static bool layout(void)
{
 paddr_t a=0,c=0;cpuid_t id=cpu()->id;
 /* Bao VM structures/root pointers live in per-VM virtual sections. Never
  * dereference another CPU's VM pointer using this CPU's address space. */
 return id<2&&diag(0)&&diag(1)&&get(&private_proof[0])&&get(&private_proof[1])&&
  cpu()->vcpu&&cpu()->vcpu->vm->id==id&&physical[0]!=physical[1]&&
  r21_stage2_lookup(cpu()->vcpu->vm,0xf0008800UL,&a)==R21_S2_PRESENT&&a==physical[id]+0x800&&
  (id==0||r21_stage2_lookup(cpu()->vcpu->vm,target(),&c)==R21_S2_ABSENT)&&target()<0x100000000ULL;
}
void r21_attach(struct vm* vm,volatile uint32_t* diag,paddr_t pa)
{
 if(vm->id<2){paddr_t own=0;physical[vm->id]=pa;
  set(&private_proof[vm->id],r21_stage2_lookup(vm,0xf0008800UL,&own)==R21_S2_PRESENT&&own==pa+0x800);
  __atomic_store_n(&diagnostics[vm->id],diag,__ATOMIC_RELEASE);}
}
static void snapshot(void)
{
 uint32_t w[COMPACT_WORDS]={0};lock();for(unsigned i=1;i<25;i++)w[i]=record[i];
 w[0]=++snapshot_seq;w[1]=(uint32_t)get(&phase);w[2]=(uint32_t)get(&generation);
 w[3]=(uint32_t)get(&mode);w[4]=(uint32_t)get(&faults);
 volatile uint32_t* g=guest();volatile uint32_t* c=guard();
 if(c)w[16]=*c;
 if(g&&w[2]&&g[6]==w[2]&&g[9]==2&&g[10]==0&&g[13]==0xa55a1234U&&g[14]==0xa55a1234U)w[24]|=8;
 if(c&&w[2]&&*c==CANARY)w[24]|=2;
 unlock();w[25]=0x52323146U;w[26]=compact_crc(w);compact_encode(cached,w);
 cached[1]='2';cached[2]='1';cached[3]='F';cache_valid=true;r21_console_put("\r\n");r21_console_put(cached);
}
bool r21_control(unsigned key)
{
 if(key=='Z'){snapshot();return true;}
 if(key=='Q'){r21_console_put("\r\n");r21_console_put(cache_valid?cached:"R21_NO_SNAPSHOT END\r\n");return true;}
 if(key!='A'&&key!='W'&&key!='X'&&key!='H')return false;
 if(cpu()->id!=0)return true;
 if(key=='H'){
  if(get(&phase)==3||get(&phase)==2){set(&release_request,get(&generation));r21_console_put("\r\nR21_RELEASE_REQUESTED END\r\n");}
  else {r21_console_put("\r\nR21_RELEASE_NOT_HELD END\r\n");}
  return true;
 }
 uint64_t p=get(&phase);volatile uint32_t* g=guest();
 if(key=='A'||key=='W'){
  if(p!=0&&p!=4){r21_console_put("\r\nR21_REJECT BUSY END\r\n");return true;}
  if(!layout()){r21_console_put("\r\nR21_REJECT LAYOUT END\r\n");return true;}
  if(!g||g[11]!=0x52323147U||g[12]!=1||g[13]!=0xa55a1234U||g[4]!=R21_READ_PC||g[5]!=R21_WRITE_PC){r21_console_put("\r\nR21_REJECT SITES END\r\n");return true;}
  lock();for(unsigned i=1;i<25;i++)record[i]=0;
  *guard()=CANARY;__asm__ volatile("dsb sy":::"memory");
  set(&generation,get(&generation)+1);set(&mode,key=='A'?1:2);set(&release_request,0);
  record[13]=(uint32_t)target();record[14]=(uint32_t)(target()>>32);record[15]=CANARY;record[24]=1;
  arm_tick=ticks();set(&phase,1);unlock();r21_console_put(key=='A'?"\r\nR21_ARMED READ X=EXECUTE H=RELEASE END\r\n":"\r\nR21_ARMED WRITE X=EXECUTE H=RELEASE END\r\n");return true;
 }
 if(p!=1||ticks()-arm_tick>100){if(p==1)set(&phase,0);r21_console_put("\r\nR21_REJECT NOT_ARMED_OR_EXPIRED END\r\n");return true;}
 if(!layout()||*guard()!=CANARY){r21_console_put("\r\nR21_REJECT GUARD END\r\n");set(&phase,0);return true;}
 g[1]=(uint32_t)get(&mode);g[2]=(uint32_t)target();g[3]=(uint32_t)(target()>>32);
 set(&phase,2);__asm__ volatile("dsb sy":::"memory");g[0]=(uint32_t)get(&generation);
 r21_console_put("\r\nR21_PROBE_POSTED END\r\n");return true;
}
bool r21_abort(uint64_t esr,uint64_t far,uint64_t hpfar,uint64_t ipa)
{
 if(!cpu()->vcpu||cpu()->id!=1||cpu()->vcpu->vm->id!=1||get(&phase)!=2)return false;
 uint64_t pc=vcpu_readpc(cpu()->vcpu),m=get(&mode),gen=get(&generation);
 if(!r21_fault_allowed(esr,far,ipa,pc,target(),R21_READ_PC,R21_WRITE_PC,(unsigned)m)||!layout())return false;
 uint64_t hz=frequency();if(hz<1000000||hz>1000000000)return false;
 lock();set(&faults,get(&faults)+1);record[5]=(uint32_t)esr;record[6]=(uint32_t)(esr>>32);
 record[7]=(uint32_t)far;record[8]=(uint32_t)(far>>32);record[9]=(uint32_t)hpfar;record[10]=(uint32_t)(hpfar>>32);
 record[11]=(uint32_t)pc;record[12]=(uint32_t)(pc>>32);record[17]=(uint32_t)ticks();
 record[19]=diag(1)[3];record[20]=diag(0)[1];record[24]|=4;
 if(*guard()!=CANARY){record[23]|=1;}
 set(&phase,3);unlock();
 uint64_t start=counter();unsigned why=1;
 while(get(&release_request)!=gen){if(counter()-start>=hz*5){why=2;break;}__asm__ volatile("yield");}
 lock();record[18]=(uint32_t)ticks();record[21]=diag(1)[3];record[22]=diag(0)[1];
 if(*guard()!=CANARY){record[23]|=2;}
 record[24]|=why<<8;set(&phase,4);unlock();
 if(m==1)vcpu_writereg(cpu()->vcpu,0,0xb10c0dedU);
 vcpu_writepc(cpu()->vcpu,pc+4);return true;
}
