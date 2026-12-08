#include <config.h>
struct config config={
 .shmemlist_size=7,.shmemlist=(struct shmem[]){
  {.place_phys=true,.phys=0x80000000,.size=0x18000},
  {.place_phys=true,.phys=0x83198000,.size=0x268000},
  {.place_phys=true,.phys=0x837f0000,.size=0x10000},
  {.place_phys=true,.phys=0x83780000,.size=0x10000},
  {.place_phys=true,.phys=0x83790000,.size=0x10000},
  {.place_phys=true,.phys=0x837a0000,.size=0x10000},
  {.place_phys=true,.phys=0x837c0000,.size=0x20000},
 },
 .vmlist_size=2,.vmlist=(struct vm_config[]){
  {.image=VM_IMAGE_LOADED(0x40000000,0x80018000,50479104U),.entry=0x40000000,.cpu_affinity=1,
   .platform={.cpu_num=1,
    .region_num=1,.regions=(struct vm_mem_region[]){{.base=0x40000000,.size=0x7ff0000,.place_phys=true,.phys=0x90000000}},
    .ipc_num=4,.ipcs=(struct ipc[]){{.base=0xf0000000,.size=0x10000,.shmem_id=3},{.base=0xf0010000,.size=0x10000,.shmem_id=5,.interrupt_num=1,.interrupts=(irqid_t[]){53}},{.base=0x47ff0000,.size=0x10000,.shmem_id=5},{.base=0xf5000000,.size=0x20000,.shmem_id=6}},
    .dev_num=1,.devs=(struct vm_dev_region[]){{.interrupt_num=1,.interrupts=(irqid_t[]){27}}},
    .arch={.gic={.gicd_addr=0xfe600000,.gicr_addr=0xfe680000}},
   }},
  {.image=VM_IMAGE_LOADED(0x40000000,0xa0000000,50479104U),.entry=0x40000000,.cpu_affinity=2,
   .platform={.cpu_num=1,
    .region_num=1,.regions=(struct vm_mem_region[]){{.base=0x40000000,.size=0x8000000,.place_phys=true,.phys=0x98000000}},
    .ipc_num=3,.ipcs=(struct ipc[]){{.base=0xf0000000,.size=0x10000,.shmem_id=4},{.base=0xf0010000,.size=0x10000,.shmem_id=5,.interrupt_num=1,.interrupts=(irqid_t[]){52}},{.base=0xf5000000,.size=0x20000,.shmem_id=6}},
    .dev_num=1,.devs=(struct vm_dev_region[]){{.interrupt_num=1,.interrupts=(irqid_t[]){27}}},
    .arch={.gic={.gicd_addr=0xfe600000,.gicr_addr=0xfe680000}},
   }},
 },
};
