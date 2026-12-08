/* CPU0 Linux + physical CPU3 FreeRTOS. CPU0 EL2 alone owns the debug UART. */
#include <bao.h>
#include <cpu.h>
#include <vm.h>
#include <mem.h>
#include <shmem.h>
#include <platform.h>
#include <console.h>
#include <interrupts.h>
#include <arch/smc.h>
#include <arch/page_table.h>
#include <r8_smp.h>
#include <r19_guest.h>
#include <compact_protocol.h>
#include <snapshot_protocol.h>
#include <ipc.h>
#include <r21_isolation.h>
#include <arch/smmuv3.h>

volatile uint64_t r19_state[32] __attribute__((aligned(64)));
static volatile uint32_t* diag_words[2];
static vaddr_t control_uart=INVALID_VA;
static bool irq_reserved,reset_pending,announced,linux_announced;
static uint32_t emitted;
static uint64_t reset_tick,period;
#ifdef BAO_R8_QEMU
#define R19_TARGET 3UL
#define R19_IPC_ID 2
#define R19_SHARED_BASE 0
#define R19_DIAG_LOW 0x40000000UL
#define R19_DIAG_HIGH 0x80000000UL
static bool rx(void){return !(*(volatile uint32_t*)(control_uart+0x18)&0x10U);}
static bool tx(void){return !(*(volatile uint32_t*)(control_uart+0x18)&0x20U);}
#else
#define R19_TARGET 0x300UL
#define R19_IPC_ID 5
#define R19_SHARED_BASE 3
#define R19_DIAG_LOW 0x83400000UL
#define R19_DIAG_HIGH 0x84000000UL
static bool rx(void){return *(volatile uint32_t*)(control_uart+0x14)&1U;}
static bool tx(void){return *(volatile uint32_t*)(control_uart+0x14)&0x20U;}
#endif
static uint64_t load(unsigned i){return __atomic_load_n(&r19_state[i],__ATOMIC_ACQUIRE);}
static void publish(unsigned i,uint64_t n){__atomic_store_n(&r19_state[i],n,__ATOMIC_RELEASE);}
static uint64_t affinity(void){uint64_t x;__asm__ volatile("mrs %0,MPIDR_EL1":"=r"(x));return x&0xff00ffffffULL;}
static bool owner(void)
{
 cpuid_t id=cpu()->id;
 return id<2 && affinity()==(id?R19_TARGET:0) && cpu()->vcpu &&
  cpu()->vcpu->id==0 && cpu()->vcpu->phys_id==id && cpu()->vcpu->vm->id==id;
}

volatile uint64_t r19_reply_state[8] __attribute__((aligned(64)));
static uint64_t reply_load(unsigned i){return __atomic_load_n(&r19_reply_state[i],__ATOMIC_ACQUIRE);}
static void reply_set(unsigned i,uint64_t n){__atomic_store_n(&r19_reply_state[i],n,__ATOMIC_RELEASE);}
bool r19_guest_reply_doorbell(void)
{
 if(!owner() || cpu()->id!=1 || !load(7) || !load(16) || !load(21))return false;
 if(!reply_load(4)){reply_set(5,reply_load(5)+1);return true;}
 if(ipc_notify_send(1,0)!=0){reply_set(2,reply_load(2)+1);return false;}
 reply_set(0,reply_load(0)+1);return true;
}

static _Noreturn void fail(unsigned code){publish(9,code);r8_fail(code);}
static void put(const char* s)
{
 if(control_uart==INVALID_VA)return;
 while(*s){
  bool sent=false;
  for(unsigned n=0;n<16384;n++)if(tx()){*(volatile uint32_t*)control_uart=(uint8_t)*s;sent=true;break;}
  if(!sent)publish(31,load(31)+1);
  s++;
 }
 __asm__ volatile("dsb sy":::"memory");
}
void r21_console_put(const char* s){put(s);}
static void hex32(uint32_t value)
{
 char text[9];const char* d="0123456789abcdef";
 for(unsigned i=0;i<8;i++)text[i]=d[(value>>(28-i*4))&15];
 text[8]=0;put(text);
}

static uint32_t pcie_physical_irq_count;

void r19_pcie_irq_seen(void)
{
 /* The Linux vCPU and its PCIe physical interrupt are local to CPU0. */
 pcie_physical_irq_count++;
}

static void pcie_dma_trace(const volatile uint32_t* words)
{
 static const char* const names[]={
  "CTRL_RET", "CTRL_MAGIC", "CTRL_IRQS", "LOOP_IRQS",
  "H2D_START", "H2D_STOP", "D2H_START", "D2H_STOP",
  "LINUX_PARENT_IRQS", "LINUX_CHILD_IRQS", "APB_STATUS", "APB_MASK",
  "PAYLOAD_MODE", "PAYLOAD_REPLIES", "PAYLOAD_CRC", "EXPECTED_CRC",
  "ECHO_SMALL_RET", "ECHO_BULK_RET",
  "ECHO_SIZES", "ECHO_FIRST_BAD", "PAYLOAD_CHUNK", "ECHO_BULK_REQUEST", "ECHO_BULK_REPLY"
 };
 const volatile uint32_t* trace=words+0xe00/sizeof(*words);
 put("R21_DMA_TRACE");
 for(unsigned i=0;i<sizeof(names)/sizeof(names[0]);i++){
  put(" ");put(names[i]);put("=");hex32(trace[i]);
 }
 put(" EL2_IRQS=");hex32(__atomic_load_n(&pcie_physical_irq_count,__ATOMIC_RELAXED));
 put("\r\n");
}

static void wifi_soak_poll(volatile uint32_t* words)
{
 if(!words)return;
 const volatile uint32_t* stage=words+0xcf0/sizeof(*words);
 if(__atomic_load_n(stage,__ATOMIC_ACQUIRE)!=5)return;
 volatile uint32_t* row=words+0xc00/sizeof(*words);
 uint32_t seq=__atomic_load_n(&row[0],__ATOMIC_ACQUIRE);
 if(seq<0x100U || seq>=0x100U+65U || seq==__atomic_load_n(&row[1],__ATOMIC_RELAXED))return;
 static const char* const fields[]={
  "SIZE", "STATUS", "RX", "TX", "ACKED", "NOTSENT", "MSS", "RETRANS", "RX_CRC", "TX_CRC"
 };
 put("R21_WIFI_SOAK_CASE ID=");hex32(seq);
 for(unsigned i=0;i<sizeof(fields)/sizeof(fields[0]);i++){
  put(" ");put(fields[i]);put("=");hex32(row[i+2]);
 }
 put(" EL2_IRQS=");hex32(__atomic_load_n(&pcie_physical_irq_count,__ATOMIC_RELAXED));
 put("\r\n");
 __atomic_store_n(&row[1],seq,__ATOMIC_RELEASE);
}

static void wifi_traffic_status(const volatile uint32_t* words)
{
 static bool reported;
 static const char* const names[]={
  "STATUS", "PHASE", "RX_BYTES", "TX_BYTES", "RX_CRC", "TX_CRC",
  "WPA_FLAGS", "WPA_EXIT"
 };
 if(reported || !words)return;
 const volatile uint32_t* report=words+0xd00/sizeof(*words);
 static uint32_t last_stage;
 uint32_t stage=__atomic_load_n(words+0xcf0/sizeof(*words),__ATOMIC_ACQUIRE);
 if(stage!=last_stage){
  last_stage=stage;put("R21_WIFI_TRAFFIC_STAGE 0x");hex32(stage);put("\r\n");
 }

 static bool dhcp_reported;
 uint32_t dhcp_ip=__atomic_load_n(&report[12],__ATOMIC_ACQUIRE);
 if(dhcp_ip && !dhcp_reported){
  dhcp_reported=true;
  put("R21_WIFI_DHCP_ADDRESS 0x");hex32(dhcp_ip);put("\r\n");
 }
 if(__atomic_load_n(report,__ATOMIC_ACQUIRE)!=0x57494649U)return;
 reported=true;
 put("R21_WIFI_TRAFFIC");
 for(unsigned i=0;i<sizeof(names)/sizeof(names[0]);i++){
  put(" ");put(names[i]);put("=");hex32(report[i+1]);
 }
 put("\r\n");
}

/* The Linux initrd publishes this once in its private diagnostic shared page. */
static void pcie_guest_status(const volatile uint32_t* words)
{
 static bool reported;
 static const char* const names[]={
  "STATUS", "LTSSM", "BUSES", "ROOT_CMD", "ID",
  "ENDPOINT_CMD", "CLASS_REV", "BAR0", "BAR1", "HOST_ENUM",
  "WIFI_BIND", "DRIVER_BOUND", "WLAN_READY", "FINAL_CMD", "INTX_IRQ",
  "DMA_RESULT", "DMA_STATUS", "DMA_BYTES", "DMA_US", "DMA_ARM"
 };
 if(reported || !words)return;
 const volatile uint32_t* report=words+0xf00/sizeof(*words);
 if(__atomic_load_n(report,__ATOMIC_ACQUIRE)!=0x50434945U)return;
 reported=true;
 put("R21_PCIE_GUEST");
 for(unsigned i=0;i<sizeof(names)/sizeof(names[0]);i++){
  put(" ");put(names[i]);put("=");hex32(report[i+1]);
 }
 put("\r\n");
 pcie_dma_trace(words);
}

static void pcie_wifi_progress(const volatile uint32_t* words)
{
 static unsigned last_phase, last_seq;
 if(!words)return;
 const volatile uint32_t* report=words+0xf00/sizeof(*words);
 unsigned phase=__atomic_load_n(report+21,__ATOMIC_ACQUIRE);
 if(phase && phase!=last_phase) {
  last_phase=phase;
  put("R21_PCIE_WIFI_PHASE 0x");hex32(phase);put("\r\n");
 }
 unsigned seq=__atomic_load_n(report+22,__ATOMIC_ACQUIRE);
 if(!seq || seq==last_seq)return;
 last_seq=seq;
 const volatile char* message=(const volatile char*)(report+23);
 if(*message) {
  char chunk[157];
  unsigned i;
  for(i=0;i<156 && message[i];i++) {
   char c=message[i];
   chunk[i]=c>=32 && c<=126 ? c : ' ';
  }
  chunk[i]='\0';
  put("R21_PCIE_WIFI_MSG ");put(chunk);put("\r\n");
 }
}

static void pcie_smmu_events(void)
{
#if SMMU_VERSION == 3
 static unsigned shown;
 for(unsigned i=0;i<8;i++) {
  uint32_t sid, type;
  if(!smmuv3_pop_event(&sid,&type))break;
  if(shown>=8)continue;
  shown++;
  put("R21_SMMU_EVENT SID=0x");hex32(sid);put(" TYPE=0x");hex32(type);
  put("\r\n");
 }
#endif
}

static char compact_cached[COMPACT_BUFFER_BYTES];
static bool compact_valid;
static void compact_status(const uint32_t data[14],const uint32_t linux_data[64])
{
 uint32_t seq,error,aff,el;r8_cpu3_sample(&seq,&error,&aff,&el);
 uint32_t w[COMPACT_WORDS]={
  (uint32_t)load(29)+1U,
  linux_data[1],data[1],data[2],data[3],(uint32_t)load(14),linux_data[12],(uint32_t)load(5),
  linux_data[2],linux_data[3],data[5],data[6],linux_data[5],linux_data[10],data[8],
  (uint32_t)load(23),(uint32_t)load(24),data[10],data[11],linux_data[14],
  data[4],error|(uint32_t)load(9),linux_data[4]|linux_data[16]|linux_data[17],data[7],(uint32_t)load(25)|(uint32_t)reply_load(2),0,0
 };
 if(w[0]==0)w[0]=1;
 w[25]=(linux_data[0]==0x42414f4cU?1U:0U)|(data[0]==0x46525453U?2U:0U)|
  (r8_cpu3_stage()==7?4U:0U)|(load(8)==7?8U:0U)|(load(17)==1?16U:0U)|
  (r8_normal_ready()?32U:0U)|(data[13]==1?64U:0U)|(load(27)==1?128U:0U)|
  ((linux_data[6]>0 && linux_data[6]<=16)?256U:0U)|((linux_data[18]==53 && linux_data[19]==0x52313956U)?512U:0U)|(load(31)?0x80000000U:0U);
 w[26]=compact_crc(w);compact_encode(compact_cached,w);compact_valid=true;
 publish(29,w[0]);publish(30,w[26]);
 put("\r\n");put(compact_cached);
}


static char payload_cached[COMPACT_BUFFER_BYTES];
static bool payload_valid;
static uint32_t payload_sequence;
static volatile uint32_t* payload_words;
static uint32_t payload_read_word(const volatile void* ctx,unsigned index)
{
 const volatile uint32_t* words=(const volatile uint32_t*)ctx;
 return __atomic_load_n(words+index,__ATOMIC_ACQUIRE);
}
static void payload_status(void)
{
 uint32_t w[COMPACT_WORDS]={0};
 payload_sequence++;if(!payload_sequence)payload_sequence=1;
 w[0]=payload_sequence;w[24]=0x52313957U;w[25]=(uint32_t)load(31);
 if(payload_words!=NULL && owner() && cpu()->id==0 && load(21) && load(7) && load(16))
 {
   w[1]=payload_words[0xf000/4];w[2]=payload_words[0xf004/4];
   w[3]=payload_words[0xf008/4];w[4]=payload_words[0xf00c/4];
   w[5]=payload_words[0xf01c/4];w[6]=payload_words[0xf020/4];w[7]=payload_words[0xf024/4];
   w[8]=payload_words[0x100/4];w[9]=payload_words[0x1000/4];
   w[10]=payload_words[0x4100/4];w[11]=payload_words[0x5000/4];
   for(unsigned i=0;i<12;i++)w[12+i]=payload_read_word(payload_words,0x8000/4+i);
  }
 w[26]=compact_crc(w);compact_encode(payload_cached,w);payload_cached[3]='D';payload_valid=true;
 put("\r\n");put(payload_cached);
}

static char app_cached[COMPACT_BUFFER_BYTES];
static bool app_valid;
static uint32_t app_sequence;
static void app_status(const uint32_t l[64])
{
 uint32_t w[COMPACT_WORDS]={0};app_sequence++;if(!app_sequence)app_sequence=1;
 w[0]=app_sequence;w[1]=l[3];
 for(unsigned i=0;i<16;i++)w[2+i]=l[48+i];
 w[18]=l[1];w[19]=l[2];w[20]=l[12];w[21]=l[8];w[22]=l[4]|l[17];
 w[23]=(uint32_t)load(14);w[24]=0x52313941U;w[25]=(uint32_t)load(31);
 w[26]=compact_crc(w);compact_encode(app_cached,w);app_cached[3]='J';app_valid=true;
 put("\r\n");put(app_cached);
}


static char business_cached[2][COMPACT_BUFFER_BYTES];
static bool business_valid[2];
static uint32_t business_sequence[2];
static void business_status(unsigned id)
{
 uint32_t w[COMPACT_WORDS]={0};business_sequence[id]++;if(!business_sequence[id])business_sequence[id]=1;
 w[0]=business_sequence[id];
 volatile uint32_t* ptr=__atomic_load_n(&diag_words[id],__ATOMIC_ACQUIRE);
 if(ptr){for(unsigned i=1;i<25;i++)w[i]=__atomic_load_n(ptr+64+i,__ATOMIC_ACQUIRE);w[25]=__atomic_load_n(ptr+64,__ATOMIC_ACQUIRE);}
 w[26]=compact_crc(w);compact_encode(business_cached[id],w);
 business_cached[id][1]='2';business_cached[id][2]='0';business_cached[id][3]=id?'I':'B';business_valid[id]=true;
 put("\r\n");put(business_cached[id]);
}

#include "native-el2.inc"

static bool ipc_attach(struct vm* vm)
{
 cpuid_t id=cpu()->id;struct shmem* shared=shmem_get(R19_IPC_ID);paddr_t pa=0;
 if(!shared || !shared->place_phys || !shared->reserved || shared->size!=0x10000 ||
    shared->phys<R19_DIAG_LOW || shared->phys+0x10000>R19_DIAG_HIGH ||
    !mem_translate(&vm->as,0xf0010000UL,&pa) || pa!=shared->phys)return false;
 if(id==0){
  if(!native_tap_attach(vm, true))return false;
  struct ppages pages=mem_ppages_get(shared->phys,16);
  mem_flags_t flags=(PTE_HYP_DEV_FLAGS&~PTE_ATTR_MSK)|PTE_ATTR(3);
  vaddr_t va=mem_alloc_map(&cpu()->as,SEC_HYP_GLOBAL,&pages,INVALID_VA,16,flags);
  if(va==INVALID_VA)return false;
  volatile uint32_t* words=(volatile uint32_t*)va;
  for(unsigned i=0;i<0x10000/4;i++)words[i]=0;
  __asm__ volatile("dsb sy":::"memory");payload_words=words;publish(22,pa);publish(27,1);reply_set(4,1);publish(21,1);
 }else{while(!load(21))__asm__ volatile("yield");if(load(22)!=pa || !native_tap_attach(vm, false))return false;}
 console_printk("R19_IPC_MAP VM=%lu IPA=0xf0010000 PA=0x%lx SHARED_ID=%u RAM_ONLY=1\n",id,pa,R19_IPC_ID);
 return true;
}

bool r19_guest_diag_attach(struct vm* vm)
{
 cpuid_t id=cpu()->id;
 if(id>=2 || vm->id!=id || affinity()!=(id?R19_TARGET:0) || load(id?7:16) ||
    __atomic_load_n(&diag_words[id],__ATOMIC_ACQUIRE)!=NULL)return false;
 struct shmem* shared=shmem_get(R19_SHARED_BASE+id);paddr_t pa=0;
 if(!shared || !shared->place_phys || !shared->reserved || shared->size!=0x10000 ||
    shared->phys<R19_DIAG_LOW || shared->phys+0x10000>R19_DIAG_HIGH ||
    !mem_translate(&vm->as,0xf0008000UL,&pa) || pa!=shared->phys+0x8000)return false;
 struct ppages pages=mem_ppages_get(shared->phys,16);
 const mem_flags_t flags=(PTE_HYP_DEV_FLAGS&~PTE_ATTR_MSK)|PTE_ATTR(0);
 vaddr_t va=mem_alloc_map(&cpu()->as,SEC_HYP_GLOBAL,&pages,INVALID_VA,16,flags);
 if(va==INVALID_VA)return false;
 volatile uint32_t* words=(volatile uint32_t*)va;
 for(size_t i=0;i<0x10000/sizeof(uint32_t);i++)words[i]=0;
 __asm__ volatile("dsb sy":::"memory");
 publish(id?10:18,pa);
 __atomic_store_n(&diag_words[id],(volatile uint32_t*)(va+0x8000),__ATOMIC_RELEASE);
 r21_attach(vm,(volatile uint32_t*)(va+0x8000),pa);
 if(!ipc_attach(vm))return false;
 console_printk("R19_GUEST_DIAG_MAP VM=%lu IPA=0xf0008000 PA=0x%lx RAM_ONLY=1\n",id,pa);
 return true;
}
void r19_guest_enter(void)
{
 if(!owner() || __atomic_load_n(&diag_words[cpu()->id],__ATOMIC_ACQUIRE)==NULL)fail(20);
 cpuid_t id=cpu()->id;uint64_t raw;
 __asm__ volatile("mrs %0,MPIDR_EL1":"=r"(raw));r8_note(7);
 console_printk("R19_GUEST_OWNER VM=%lu LOGICAL=%lu MPIDR=0x%lx VCPU=0 PHYSICAL_CPU=%u\n",id,id,raw,id?3U:0U);
 if(id){publish(0,0x5231394441544133UL);publish(1,id);publish(2,raw);publish(3,0);publish(7,1);}
 else{
  publish(16,1);publish(20,raw);paddr_t pa=0;
  if(!mem_translate(&cpu()->as,(vaddr_t)r19_state,&pa))fail(24);
  console_printk("R19_STATE_PA=0x%lx\nR19_WAIT_CPU3_OWNER S=COMPACT T=REPLAY D=RAW E=RAW_REPLAY ?=LEGACY R/Y=RESET\n",pa);
  while(!load(7)){r8_wait_poll();__asm__ volatile("yield");}
  if(load(10)==load(18) || !load(10) || !load(18))fail(28);
  console_printk("R19_DUAL_GUEST_READY LINUX0_PCPU=0 LINUX1_PCPU=3 IRQ26=HOST IRQ27=PER_GUEST\n");
 }
}
bool r19_guest_doorbell(void)
{
 if(!owner() || cpu()->id!=0 || !load(7) || !load(16) || !load(21))return false;
 if(!load(27)){publish(28,load(28)+1);return true;}
 if(ipc_notify_send(1,0)!=0){publish(25,load(25)+1);return false;}
 publish(23,load(23)+1);return true;
}
void r19_ipc_delivered(size_t shared_id,size_t event_id,irqid_t irq)
{
 if(!owner() || shared_id!=R19_IPC_ID || event_id!=0)fail(32);
 if(cpu()->id==1 && irq==52){publish(24,load(24)+1);return;}
 if(cpu()->id==0 && irq==53){reply_set(1,reply_load(1)+1);return;}
 fail(33);
}
void r19_ipi_seen(void)
{
 if(cpu()->id==1 && affinity()==R19_TARGET)publish(26,load(26)+1);
 if(cpu()->id==0 && affinity()==0)reply_set(3,reply_load(3)+1);
}

bool r19_guest_hvc(uint64_t payload,size_t length)
{
 if(!owner() || !load(cpu()->id?7:16) || !length || length>8)return false;
 if(cpu()->id==0){
  publish(19,load(19)+1);
  if(length==7 && payload==0x000a4b4f5f435648ULL)publish(17,1); /* HVC_OK\n */
 }else{
  publish(6,load(6)+1);publish(11,payload);publish(12,length);
  uint64_t bit=0;
  if(length==8 && payload==0x0a4b4f5f534f5452ULL)bit=1;
  if(length==7 && payload==0x000a415f4b534154ULL)bit=2;
  if(length==7 && payload==0x000a425f4b534154ULL)bit=4;
  if(bit)publish(8,load(8)|bit);
 }
 return true;
}
void r19_guest_irq27(void)
{
 if(!owner() || !load(cpu()->id?7:16))fail(21);
 unsigned index=cpu()->id?5:4;publish(index,load(index)+1);
}
static void control_irq(irqid_t id)
{
 if(id!=26 || cpu()->id!=0 || affinity()!=0)fail(22);
 __asm__ volatile("msr CNTHP_TVAL_EL2,%0\nmsr CNTHP_CTL_EL2,%1\nisb"::"r"(period),"r"(1UL):"memory");
 publish(14,load(14)+1);
 uint32_t mask=(uint32_t)load(8);
 if(load(17) && !(emitted&8)){put("\r\n[BAO_HVC_GUEST] HVC_OK\r\n");emitted|=8;}
 if((mask&1) && !(emitted&1)){put("\r\n[BAO_HVC_GUEST] RTOS_OK\r\n");emitted|=1;}
 if((mask&2) && !(emitted&2)){put("[BAO_HVC_GUEST] TASK_A\r\n");emitted|=2;}
 if((mask&4) && !(emitted&4)){put("[BAO_HVC_GUEST] TASK_B\r\n");emitted|=4;}
 uint32_t data[14]={0},linux_data[64]={0};
 volatile uint32_t* words=__atomic_load_n(&diag_words[1],__ATOMIC_ACQUIRE);
 if(words)for(unsigned i=0;i<14;i++)data[i]=__atomic_load_n(words+i,__ATOMIC_ACQUIRE);
 words=__atomic_load_n(&diag_words[0],__ATOMIC_ACQUIRE);
 if(words)for(unsigned i=0;i<64;i++)linux_data[i]=__atomic_load_n(words+i,__ATOMIC_ACQUIRE);
 native_report();
 if(platform.arch.smmu.base)pcie_smmu_events();
 pcie_wifi_progress(words);
 pcie_guest_status(words);
 wifi_soak_poll(words);
 wifi_traffic_status(words);
 if(!announced && mask==7 && data[0]==0x46525453 && data[1]){
  announced=true;put("FREERTOS_HEARTBEAT TASK_A=0x");hex32(data[1]);put("\r\n");
 }
 if(!linux_announced && load(17) && linux_data[0]==0x42414f4c && linux_data[1]){
  linux_announced=true;put("LINUX_HEARTBEAT SEQ=0x");hex32(linux_data[1]);put("\r\n");
 }
 if(control_uart==INVALID_VA || !rx())return;
 unsigned key=*(volatile uint32_t*)control_uart&255;
 if(r21_control(key)){reset_pending=false;return;}
 if(key=='S'){
  reset_pending=false;compact_status(data,linux_data);
 }else if(key=='T'){
  reset_pending=false;put("\r\n");put(compact_valid?compact_cached:"R19_NO_SNAPSHOT\r\n");
 }else if(key=='D'){
  reset_pending=false;payload_status();
 }else if(key=='E'){
  reset_pending=false;put("\r\n");put(payload_valid?payload_cached:"R19_NO_PAYLOAD_SNAPSHOT\r\n");
 }else if(key=='J'){
  reset_pending=false;app_status(linux_data);
 }else if(key=='L'){
  reset_pending=false;put("\r\n");put(app_valid?app_cached:"R19_NO_APP_SNAPSHOT\r\n");
 }else if(key=='B' || key=='I'){
  reset_pending=false;business_status(key=='I'?1:0);
 }else if(key=='C' || key=='O'){
  unsigned business_id=key=='O'?1:0;reset_pending=false;put("\r\n");put(business_valid[business_id]?business_cached[business_id]:"R20_NO_BUSINESS_SNAPSHOT\r\n");
 }else if(key=='M'){
  reset_pending=false;
  put("\r\nEL2_MENU R19 APP=R21 BASE=R20 A=ARM_READ W=ARM_WRITE X=EXECUTE H=RELEASE Z=FAULT Q=REPLAY B=BUSINESS C=REPLAY I=SERVER O=REPLAY S=SYSTEM T=REPLAY J=APP L=APP_REPLAY D=WIRE E=WIRE_REPLAY R=ARM_REBOOT Y=CONFIRM ?=DETAIL\r\n");
 }else if(key=='?'){
  put("\r\nEL2_CONTROL_ALIVE R=REBOOT GUEST=DUAL LINUX_MAGIC=0x");hex32(linux_data[0]);
  put(" LINUX_SEQ=0x");hex32(linux_data[1]);put(" RTOS_MAGIC=0x");hex32(data[0]);
  put(" TASK_A=0x");hex32(data[1]);put(" TASK_B=0x");hex32(data[2]);put(" TICKS=0x");hex32(data[3]);put(" ERROR=0x");hex32(data[4]);
  put(" HOST_IRQ=0x");hex32((uint32_t)load(14));put(" IRQ27_CPU0=0x");hex32((uint32_t)load(4));
  put(" IRQ27_CPU3=0x");hex32((uint32_t)load(5));put(" CPU3_STAGE=0x");hex32(r8_cpu3_stage());
  uint32_t seq,error,aff,el;r8_cpu3_sample(&seq,&error,&aff,&el);
  put(" CPU3_ERROR=0x");hex32(error|(uint32_t)load(9));
  put(" HVC_MASK=0x");hex32(mask);put(" LINUX_HVC=0x");hex32((uint32_t)load(17));
  put(" NORMAL_BAO=0x");hex32(r8_normal_ready()?1U:0U);put("\r\n");
  put("R19_RING_ALIVE TX=0x");hex32(linux_data[2]);put(" ACK=0x");hex32(linux_data[3]);
  put(" RX=0x");hex32(data[5]);put(" REPLY=0x");hex32(data[6]);put(" DROP=0x");hex32(linux_data[5]);
  put(" HWM=0x");hex32(linux_data[6]);put(" LERR=0x");hex32(linux_data[4]);put(" RERR=0x");hex32(data[7]);
  put(" LSEQ=0x");hex32(linux_data[10]);put(" RSEQ=0x");hex32(data[8]);put(" READY=0x");hex32(data[13]);put("\r\n");
  put("R19_NOTIFY_ALIVE SENT=0x");hex32((uint32_t)load(23));put(" DELIVERED=0x");hex32((uint32_t)load(24));
  put(" IRQ52=0x");hex32(data[10]);put(" WAKE=0x");hex32(data[11]);put(" CPU3_IPI=0x");hex32((uint32_t)load(26));
  put(" SEND_ERROR=0x");hex32((uint32_t)load(25));put(" NOTIFY_GATE=0x");hex32((uint32_t)load(27));
  put(" MODE=IRQ_ONLY\r\n");
  put("R19_REPLY_ALIVE SENT=0x");hex32((uint32_t)reply_load(0));
  put(" DELIVERED=0x");hex32((uint32_t)reply_load(1));
  put(" IRQ53=0x");hex32(linux_data[12]);put(" READ_WAKE=0x");hex32(linux_data[14]);
  put(" WAITING=0x");hex32(linux_data[15]);put(" ERROR=0x");hex32((uint32_t)reply_load(2));
  put(" SUPPRESSED=0x");hex32((uint32_t)reply_load(5));put(" QEMU_KICK=0x");hex32((uint32_t)reply_load(6));put("\r\n");
 }else if(key=='R'){
  reset_pending=true;reset_tick=load(14);put("\r\nEL2_TYPE_Y_TO_REBOOT\r\n");
 }else if(key=='Y' && reset_pending && load(14)-reset_tick<=100){
  reset_pending=false;put("\r\nEL2_RESET_REQUESTED\r\n");
  (void)smc_call(0x84000009UL,0,0,0,NULL);put("\r\nEL2_RESET_RETURNED\r\n");

#ifdef BAO_R8_QEMU
 }else if(key=='P'){
  reset_pending=false;reply_set(4,0);put("\r\nR19_REPLY_GATE_PAUSED\r\n");
 }else if(key=='U'){
  reset_pending=false;reply_set(4,1);
  /* QEMU-only out-of-band kick releases data published while IRQ53 was gated. */
  vcpu_inject_irq(cpu()->vcpu,53);reply_set(6,reply_load(6)+1);
  put("\r\nR19_REPLY_GATE_RESUMED QEMU_KICK=1\r\n");
#endif
 }else if(key!='\r' && key!='\n')reset_pending=false;
}
bool r19_control_arm(void)
{
 if(cpu()->id!=0 || affinity()!=0)return false;
 if(control_uart==INVALID_VA)control_uart=mem_alloc_map_dev(&cpu()->as,SEC_HYP_GLOBAL,INVALID_VA,platform.console.base,1);
 if(control_uart==INVALID_VA)return false;
 if(!irq_reserved){if(interrupts_reserve(26,control_irq)!=26)return false;irq_reserved=true;}
 uint64_t hz,hcr;__asm__ volatile("mrs %0,CNTFRQ_EL0\nmrs %1,HCR_EL2":"=r"(hz),"=r"(hcr));
 if(hz<1000000 || hz>1000000000)return false;
 period=hz/10;reset_pending=false;
 /* Clear stale prelaunch virtual timer; each Guest later enables its own PPI27. */
 interrupts_cpu_enable(27,false);__asm__ volatile("msr CNTV_CTL_EL0,xzr\nisb":::"memory");
 interrupts_cpu_enable(26,true);hcr|=(1UL<<4);
 __asm__ volatile("msr HCR_EL2,%0\nmsr CNTHP_TVAL_EL2,%1\nmsr CNTHP_CTL_EL2,%2\nisb"::"r"(hcr),"r"(period),"r"(1UL):"memory");
 return true;
}
bool r19_control_test(void)
{
 uint64_t hcr,daif,start,now;__asm__ volatile("mrs %0,HCR_EL2\nmrs %1,DAIF":"=r"(hcr),"=r"(daif));
 if(!r19_control_arm())return false;
 uint64_t before=load(14);__asm__ volatile("mrs %0,CNTPCT_EL0":"=r"(start));
 __asm__ volatile("msr daifclr,#2\nisb":::"memory");
 do{__asm__ volatile("mrs %0,CNTPCT_EL0":"=r"(now));}while(load(14)-before<3 && now-start<period*30);
 __asm__ volatile("msr daifset,#2\nmsr CNTHP_CTL_EL2,xzr\nisb":::"memory");
 bool ok=load(14)-before>=3;
 console_printk("R19_HOST_CONTROL_TEST TICKS=%lu READY=%u\n",load(14)-before,ok?1U:0U);
 __asm__ volatile("msr HCR_EL2,%0\nmsr DAIF,%1\nisb"::"r"(hcr),"r"(daif):"memory");
 return ok;
}
