/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <vmm.h>
#include <r8_smp.h>
#include <r19_guest.h>
#include <vm.h>
#include <config.h>
#include <cpu.h>
#include <spinlock.h>
#include <fences.h>
#include <string.h>
#include <shmem.h>
#if defined(BAO_LINUX_EXTERNAL)
#include <guest_recovery.h>
#endif

static struct vm_assignment {
    spinlock_t lock;
    struct cpu_synctoken root_sync;
    bool master;
    size_t ncpus;
    cpumap_t cpus;
    struct vm_allocation vm_alloc;
    struct vm_install_info vm_install_info;
    volatile bool install_info_ready;
} vm_assign[CONFIG_VM_NUM];

static bool vmm_assign_vcpu(bool* master, vmid_t* vm_id)
{
    bool assigned = false;
    *master = false;
    /* Assign cpus according to vm affinity. */
    for (size_t i = 0; i < config.vmlist_size && !assigned; i++) {
        if (config.vmlist[i].cpu_affinity & (1UL << cpu()->id)) {
            spin_lock(&vm_assign[i].lock);
            if (!vm_assign[i].master) {
                vm_assign[i].master = true;
                vm_assign[i].ncpus++;
                vm_assign[i].cpus |= (1UL << cpu()->id);
                *master = true;
                assigned = true;
                *vm_id = i;
            } else if (vm_assign[i].ncpus < config.vmlist[i].platform.cpu_num) {
                assigned = true;
                vm_assign[i].ncpus++;
                vm_assign[i].cpus |= (1UL << cpu()->id);
                *vm_id = i;
            }
            spin_unlock(&vm_assign[i].lock);
        }
    }

    cpu_sync_barrier(&cpu_glb_sync);

    /* Assign remaining cpus not assigned by affinity. */
    if (assigned == false) {
        for (size_t i = 0; i < config.vmlist_size && !assigned; i++) {
            spin_lock(&vm_assign[i].lock);
            if (vm_assign[i].ncpus < config.vmlist[i].platform.cpu_num) {
                if (!vm_assign[i].master) {
                    vm_assign[i].master = true;
                    vm_assign[i].ncpus++;
                    *master = true;
                    assigned = true;
                    vm_assign[i].cpus |= (1UL << cpu()->id);
                    *vm_id = i;
                } else {
                    assigned = true;
                    vm_assign[i].ncpus++;
                    vm_assign[i].cpus |= (1UL << cpu()->id);
                    *vm_id = i;
                }
            }
            spin_unlock(&vm_assign[i].lock);
        }
    }

    return assigned;
}

static bool vmm_alloc_vm(struct vm_allocation* vm_alloc, struct vm_config* vm_config)
{
    /**
     * We know that we will allocate a block aligned to the PAGE_SIZE, which is guaranteed to
     * fulfill the alignment of all types. However, to guarantee the alignment of all fields, when
     * we calculate the size of a field in the vm_allocation struct, we must align the previous
     * total size calculated until that point, to the alignment of the type of the next field.
     */

    size_t total_size = sizeof(struct vm);
    size_t vcpus_offset = ALIGN(total_size, _Alignof(struct vcpu));
    total_size = vcpus_offset + (vm_config->platform.cpu_num * sizeof(struct vcpu));
    total_size = ALIGN(total_size, PAGE_SIZE);

    void* allocation = mem_alloc_page(NUM_PAGES(total_size), SEC_HYP_VM, MEM_ALIGN_NOT_REQ);
    if (allocation == NULL) {
        return false;
    }
    memset((void*)allocation, 0, total_size);

    vm_alloc->base = (vaddr_t)allocation;
    vm_alloc->size = total_size;
    vm_alloc->vm = (struct vm*)vm_alloc->base;
    vm_alloc->vcpus = (struct vcpu*)(vm_alloc->base + vcpus_offset);

    return true;
}

static struct vm_allocation* vmm_alloc_install_vm(vmid_t vm_id, bool master)
{
    struct vm_allocation* vm_alloc = &vm_assign[vm_id].vm_alloc;
    struct vm_config* vm_config = &config.vmlist[vm_id];
    if (master) {
        if (!vmm_alloc_vm(vm_alloc, vm_config)) {
            ERROR("Failed to allocate vm internal structures\n");
        }
        vm_assign[vm_id].vm_install_info = vmm_get_vm_install_info(vm_alloc);
        fence_ord_write();
        vm_assign[vm_id].install_info_ready = true;
    } else {
        while (!vm_assign[vm_id].install_info_ready) { }
        fence_ord_read();
        vmm_vm_install(&vm_assign[vm_id].vm_install_info);
    }

    return vm_alloc;
}

void vmm_init()
{
    vmm_arch_init();
    vmm_io_init();
    shmem_init();
    remio_init();

    if (cpu_is_master()) {
        for (size_t i = 0; i < CONFIG_VM_NUM; i++) {
            vm_assign[i].lock = SPINLOCK_INITVAL;
            cpu_sync_init(&vm_assign[i].root_sync, config.vmlist[i].platform.cpu_num);
        }
    }

    cpu_sync_barrier(&cpu_glb_sync);

    bool master = false;
    vmid_t vm_id = INVALID_VMID;
    if (vmm_assign_vcpu(&master, &vm_id)) {
        struct vm_allocation* vm_alloc = vmm_alloc_install_vm(vm_id, master);
        struct vm_config* vm_config = &config.vmlist[vm_id];
        struct vm* vm = vm_init(vm_alloc, &vm_assign[vm_id].root_sync, vm_config, master, vm_id);
        cpu_sync_barrier(&vm->sync);
#if defined(BAO_RK3588_CPU0_SMOKE_STOP_BEFORE_GIC)
        unsigned long hcr, vtcr, vttbr, sctlr, par;
        const unsigned long probe_ipa = vm_config->entry + 0x1000UL;
        __asm__ volatile("isb\nmrs %0, HCR_EL2\nmrs %1, VTCR_EL2\n"
            "mrs %2, VTTBR_EL2\nmrs %3, SCTLR_EL1"
            : "=r"(hcr), "=r"(vtcr), "=r"(vttbr), "=r"(sctlr));
        __asm__ volatile("at S12E1R, %1\nisb\nmrs %0, PAR_EL1"
            : "=r"(par) : "r"(probe_ipa) : "memory");
        const unsigned long pa = par & 0x000fffffffffF000UL;
        unsigned long expected_pa = 0;
        for (size_t i = 0; i < vm_config->platform.region_num; i++) {
            const struct vm_mem_region* region = &vm_config->platform.regions[i];
            if (region->place_phys && probe_ipa >= region->base &&
                probe_ipa - region->base < region->size) {
                expected_pa = region->phys + (probe_ipa - region->base);
            }
        }
        console_printk("GUEST_S2 HCR=0x%lx VTCR=0x%lx VTTBR=0x%lx SCTLR=0x%lx IPA=0x%lx PAR=0x%lx PA=0x%lx\n",
            hcr, vtcr, vttbr, sctlr, probe_ipa, par, pa);
        if (!(hcr & 1UL) || (sctlr & 1UL) || (par & 1UL) || pa == probe_ipa ||
            expected_pa == 0 || pa != expected_pa) {
            console_printk("GUEST_STAGE2_EXPECTED_PA=0x%lx\n", expected_pa);
            console_printk("GUEST_STAGE2_CHECK_FAILED\n");
            r8_fail(25);
        }

#endif
        if(!r19_guest_diag_attach(vm))r8_fail(26);
        r19_guest_enter();
        vcpu_run(cpu()->vcpu);
    } else {
        r8_fail(31);
    }
}
