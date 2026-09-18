/**
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) Bao Project and Contributors. All rights reserved.
 */

#include <bao.h>
#include <mem.h>

#include <cpu.h>
#include <platform.h>
#include <cache.h>
#include <string.h>
#include <vm.h>
#include <fences.h>
#include <config.h>
#include <shmem.h>

extern uint8_t _image_start, _image_load_end, _image_end, _vm_image_start, _vm_image_end,
    _data_vma_start;

struct list page_pool_list;

/* The address where the Bao image is loaded in memory */
vaddr_t img_addr __attribute__((section(".datanocopy")));
/* The address where the data section is loaded in memory */
vaddr_t data_addr __attribute__((section(".datanocopy")));

static bool pp_bitmap_alloc(size_t pool_num_pages, bitmap_t** bitmap)
{
    static uint8_t bitmap_pool[PLAT_BITMAP_POOL_SIZE]
        __attribute__((aligned(sizeof(bitmap_granule_t))));
    static spinlock_t bitmap_lock = SPINLOCK_INITVAL;
    static size_t last_index = 0;
    bool allocated = false;

    /* Bitmaps are accessed a granule at a time: hand them out in whole, aligned granules. */
    size_t bitmap_bytes = BITMAP_SIZE_IN_BYTES(pool_num_pages);

    spin_lock(&bitmap_lock);

    if ((PLAT_BITMAP_POOL_SIZE - last_index) >= bitmap_bytes) {
        size_t prev_last_index = last_index;

        last_index += bitmap_bytes;
        allocated = true;
        *bitmap = (bitmap_t*)&bitmap_pool[prev_last_index];
    }

    spin_unlock(&bitmap_lock);

    return allocated;
}

static size_t calc_root_mem_size(void)
{
    if (DEFINED(MEM_NON_UNIFIED)) {
        return (size_t)(&_image_end - &_data_vma_start);
    } else {
        return (size_t)(&_image_end - &_image_start);
    }
}

bool pp_alloc(struct page_pool* pool, size_t num_pages, bool aligned, struct ppages* ppages)
{
    ppages->colors = 0;
    ppages->num_pages = 0;

    bool ok = false;

    if (num_pages == 0) {
        return true;
    }

    spin_lock(&pool->lock);

    /**
     * If we need a contigous segment aligned to its size, lets start at an already aligned index.
     */
    size_t start;
    size_t curr;
    if (aligned) {
        start = pool->base / PAGE_SIZE % num_pages;
        curr = pool->last + ((pool->last + start) % num_pages);
    } else {
        start = 0;
        curr = pool->last;
    }

    /**
     * Lets make two searches:
     *  - one starting from the last known free index.
     *  - in case this does not work, start from index 0.
     */
    for (size_t i = 0; i < 2 && !ok; i++) {
        while (pool->free != 0) {
            ssize_t bit =
                bitmap_find_consec(pool->bitmap, pool->num_pages, curr, num_pages, BITMAP_NOT_SET);

            if (bit < 0) {
                /**
                 * No num_page page sement was found. If this is the first iteration set position
                 * to 0 to start next search from index
                 * 0.
                 */
                size_t next_aligned =
                    (num_pages - ((pool->base / PAGE_SIZE) % num_pages)) % num_pages;
                curr = aligned ? next_aligned : 0;
                break;
            } else if (aligned && (((((size_t)bit) + start) % num_pages) != 0)) {
                /**
                 * If we're looking for an aligned segment and the found contigous segment is not
                 * aligned, start the search again from the last aligned index
                 */
                curr = ((size_t)bit) + ((((size_t)bit) + start) % num_pages);
            } else {
                /**
                 * We've found our pages. Fill output argument info, mark them as allocated, and
                 * update page pool bookkeeping.
                 */
                ppages->base = pool->base + (((size_t)bit) * PAGE_SIZE);
                ppages->num_pages = num_pages;
                bitmap_set_consecutive(pool->bitmap, ((size_t)bit), num_pages);
                pool->free -= num_pages;
                pool->last = ((size_t)bit) + num_pages;
                ok = true;
                break;
            }
        }
    }
    spin_unlock(&pool->lock);

    return ok;
}

static bool mem_ppages_in_pool(struct page_pool* ppool, struct ppages* ppages)
{
    return range_in_range(ppages->base, ppages->num_pages * PAGE_SIZE, ppool->base,
        ppool->num_pages * PAGE_SIZE);
}

static bool mem_are_ppages_reserved_in_pool(struct page_pool* ppool, struct ppages* ppages)
{
    bool reserved = false;
    bool rgn_found = mem_ppages_in_pool(ppool, ppages);
    if (rgn_found) {
        size_t pageoff = (ppages->base - ppool->base) / PAGE_SIZE;

        // verify these pages arent allocated yet
        bool is_alloced = bitmap_get(ppool->bitmap, pageoff);
        size_t avlbl_contig_pp =
            bitmap_count_consecutive(ppool->bitmap, ppool->num_pages, pageoff, ppages->num_pages);

        if (is_alloced || avlbl_contig_pp < ppages->num_pages) {
            reserved = true;
        }
    }

    return reserved;
}

static bool mem_reserve_ppool_ppages(struct page_pool* pool, struct ppages* ppages)
{
    bool reserved = false;
    bool is_in_rgn = mem_ppages_in_pool(pool, ppages);
    if (is_in_rgn && !mem_are_ppages_reserved_in_pool(pool, ppages)) {
        size_t pageoff = (ppages->base - pool->base) / PAGE_SIZE;
        bitmap_set_consecutive(pool->bitmap, pageoff, ppages->num_pages);
        pool->free -= ppages->num_pages;
        reserved = true;
    }

    return reserved;
}

void* mem_alloc_page(size_t num_pages, as_sec_t sec, bool phys_aligned)
{
    vaddr_t vpage = INVALID_VA;
    struct ppages ppages = mem_alloc_ppages(cpu()->as.colors, num_pages, phys_aligned);

    if (ppages.num_pages == num_pages) {
        vpage = mem_alloc_map(&cpu()->as, sec, &ppages, INVALID_VA, num_pages, PTE_HYP_FLAGS);
    }

    return (vpage == INVALID_VA) ? NULL : (void*)vpage;
}

static bool root_pool_set_up_bitmap(struct page_pool* root_pool)
{
    return pp_bitmap_alloc(root_pool->num_pages, &root_pool->bitmap);
}

static bool pp_root_reserve_hyp_image_load(struct page_pool* root_pool)
{
    size_t image_load_size = (size_t)(&_image_load_end - &_image_start);

    struct ppages images_load_ppages = mem_ppages_get_span(img_addr, image_load_size);

    return mem_reserve_ppool_ppages(root_pool, &images_load_ppages);
}

static bool pp_root_reserve_hyp_image_noload(struct page_pool* root_pool)
{
    size_t image_load_size = (size_t)(&_image_load_end - &_image_start);
    size_t image_noload_size = (size_t)(&_image_end - &_image_load_end);
    size_t vm_image_size = (size_t)(&_vm_image_end - &_vm_image_start);
    paddr_t image_noload_addr = img_addr + image_load_size + vm_image_size;

    struct ppages images_noload_ppages = mem_ppages_get_span(image_noload_addr, image_noload_size);

    return mem_reserve_ppool_ppages(root_pool, &images_noload_ppages);
}

static bool pp_root_reserve_cpus(struct page_pool* root_pool)
{
    size_t cpu_size = platform.cpu_num * mem_cpu_boot_alloc_size();
    paddr_t cpu_base_addr;

    if (DEFINED(MEM_NON_UNIFIED)) {
        size_t data_size = (size_t)(&_image_end - &_data_vma_start);
        cpu_base_addr = (paddr_t)&_data_vma_start + data_size;
    } else {
        size_t image_load_size = (size_t)(&_image_load_end - &_image_start);
        size_t image_noload_size = (size_t)(&_image_end - &_image_load_end);
        size_t vm_image_size = (size_t)(&_vm_image_end - &_vm_image_start);

        paddr_t image_noload_addr = img_addr + image_load_size + vm_image_size;
        cpu_base_addr = image_noload_addr + image_noload_size;
    }

    struct ppages cpu_ppages = mem_ppages_get_span(cpu_base_addr, cpu_size);

    return mem_reserve_ppool_ppages(root_pool, &cpu_ppages);
}

static bool pp_root_reserve_hyp_data(struct page_pool* root_pool)
{
    size_t data_size = (size_t)(&_image_end - &_data_vma_start);
    paddr_t data_base_addr = (paddr_t)&_data_vma_start;

    struct ppages data_ppages = mem_ppages_get_span(data_base_addr, data_size);

    return mem_reserve_ppool_ppages(root_pool, &data_ppages);
}

static bool pp_root_reserve_hyp_mem(struct page_pool* root_pool)
{
    if (DEFINED(MEM_NON_UNIFIED)) {
        bool hyp_data_mem = pp_root_reserve_hyp_data(root_pool);
        bool cpus_mem = pp_root_reserve_cpus(root_pool);
        return hyp_data_mem && cpus_mem;

    } else {
        bool hyp_image_load_mem = pp_root_reserve_hyp_image_load(root_pool);
        bool hyp_image_noload_mem = pp_root_reserve_hyp_image_noload(root_pool);
        bool cpus_mem = pp_root_reserve_cpus(root_pool);
        return hyp_image_load_mem && hyp_image_noload_mem && cpus_mem;
    }
}

static bool pp_root_init(struct mem_region* root_region)
{
    struct page_pool* root_pool = &root_region->page_pool;
    root_pool->base = ALIGN(root_region->base, PAGE_SIZE);
    /**
     * The pool starts at the first page boundary inside the region, so the region must still
     * hold at least one whole page from there. Sizes are compared, not end addresses, since the
     * end of a region can wrap (e.g. a region up to 4 GiB on a 32-bit target).
     */
    size_t head = root_pool->base - root_region->base;
    if (root_region->size < (head + PAGE_SIZE)) {
        return false;
    }
    root_pool->num_pages = (root_region->size - head) / PAGE_SIZE;
    root_pool->free = root_pool->num_pages;

    if (!root_pool_set_up_bitmap(root_pool)) {
        return false;
    }
    if (!pp_root_reserve_hyp_mem(root_pool)) {
        return false;
    }

    root_pool->last = 0;
    return true;
}

static bool pp_init(struct page_pool* pool, paddr_t base, size_t size)
{
    if (pool == NULL) {
        return false;
    }

    memset((void*)pool, 0, sizeof(struct page_pool));
    pool->base = ALIGN(base, PAGE_SIZE);
    /**
     * The pool starts at the first page boundary inside the region, so the region must still
     * hold at least one whole page from there. Sizes are compared, not end addresses, since the
     * end of a region can wrap (e.g. a region up to 4 GiB on a 32-bit target).
     */
    size_t head = pool->base - base;
    if (size < (head + PAGE_SIZE)) {
        return false;
    }
    pool->num_pages = (size - head) / PAGE_SIZE;

    if (!pp_bitmap_alloc(pool->num_pages, &pool->bitmap)) {
        return false;
    }

    pool->last = 0;
    pool->free = pool->num_pages;
    pool->lock = SPINLOCK_INITVAL;

    return true;
}

static bool mem_vm_img_in_phys_rgn(struct vm_config* vm_config)
{
    bool img_in_rgn = false;

    for (size_t i = 0; i < vm_config->platform.region_num; i++) {
        if (vm_config->platform.regions[i].place_phys) {
            vaddr_t rgn_base = vm_config->platform.regions[i].phys;
            size_t rgn_size = vm_config->platform.regions[i].size;
            paddr_t img_base = vm_config->image.load_addr;
            size_t img_size = vm_config->image.size;
            if (range_in_range(img_base, img_size, rgn_base, rgn_size)) {
                img_in_rgn = true;
                break;
            }
        }
    }

    return img_in_rgn;
}

static bool mem_hyp_image_no_load_reserved;

static void mem_init_reserved(void)
{
    if (DEFINED(MEM_NON_UNIFIED)) {
        mem_hyp_image_no_load_reserved = false;
    }

    for (size_t i = 0; i < config.vmlist_size; i++) {
        struct vm_config* vm_cfg = &config.vmlist[i];

        // If the vm image is part of a statically allocated region of the same
        // vm, we defer the reservation of this memory to when we reserve the
        // physical region below. Note that this not allow partial overlaps. If
        // the image must be entirely inside a statically allocated region, or
        // completely outside of it. This avoid overcamplicating the
        // reservation logic while still covering all the useful use cases.
        if (mem_vm_img_in_phys_rgn(vm_cfg)) {
            vm_cfg->image.reserved = true;
        } else {
            vm_cfg->image.reserved = false;
        }
    }

    for (size_t i = 0; i < config.vmlist_size; i++) {
        struct vm_config* vm_cfg = &config.vmlist[i];
        for (size_t j = 0; j < vm_cfg->platform.region_num; j++) {
            struct vm_mem_region* reg = &vm_cfg->platform.regions[j];
            if (reg->place_phys) {
                reg->reserved = false;
            }
        }
    }

    for (size_t i = 0; i < config.shmemlist_size; i++) {
        struct shmem* shmem = &config.shmemlist[i];
        if (shmem->place_phys) {
            shmem->reserved = false;
        }
    }
}

static bool mem_check_reserved(void)
{
    if (DEFINED(MEM_NON_UNIFIED)) {
        if (!mem_hyp_image_no_load_reserved) {
            return false;
        }
    }

    for (size_t i = 0; i < config.vmlist_size; i++) {
        struct vm_config* vm_cfg = &config.vmlist[i];
        if (!vm_cfg->image.reserved) {
            return false;
        }
    }

    for (size_t i = 0; i < config.vmlist_size; i++) {
        struct vm_config* vm_cfg = &config.vmlist[i];
        for (size_t j = 0; j < vm_cfg->platform.region_num; j++) {
            struct vm_mem_region* reg = &vm_cfg->platform.regions[j];
            if (reg->place_phys) {
                if (!reg->reserved) {
                    return false;
                }
            }
        }
    }

    for (size_t i = 0; i < config.shmemlist_size; i++) {
        struct shmem* shmem = &config.shmemlist[i];
        if (shmem->place_phys) {
            if (!shmem->reserved) {
                return false;
            }
        }
    }

    return true;
}

static void mem_reserve_physical_memory(struct page_pool* pool)
{
    if (DEFINED(MEM_NON_UNIFIED)) {
        if (pp_root_reserve_hyp_image_load(pool)) {
            mem_hyp_image_no_load_reserved = true;
        }
    }

    for (size_t i = 0; i < config.vmlist_size; i++) {
        struct vm_config* vm_cfg = &config.vmlist[i];
        struct ppages ppages = mem_ppages_get_span(vm_cfg->image.load_addr, vm_cfg->image.size);

        if (!vm_cfg->image.reserved && mem_reserve_ppool_ppages(pool, &ppages)) {
            vm_cfg->image.reserved = true;
            /* A built-in image has its binary's size and the linker pads it to whole pages. */
            if (!IS_ALIGNED(vm_cfg->image.load_addr, PAGE_SIZE) ||
                (vm_cfg->image.separately_loaded && !IS_ALIGNED(vm_cfg->image.size, PAGE_SIZE))) {
                WARNING("vm %zu image at 0x%lx size 0x%zx is not page aligned\n", i,
                    (unsigned long)vm_cfg->image.load_addr, vm_cfg->image.size);
            }
        }
    }

    /* for every vm config */
    for (size_t i = 0; i < config.vmlist_size; i++) {
        struct vm_config* vm_cfg = &config.vmlist[i];
        /* for every mem region */
        for (size_t j = 0; j < vm_cfg->platform.region_num; j++) {
            struct vm_mem_region* reg = &vm_cfg->platform.regions[j];
            if (reg->place_phys && !reg->reserved) {
                struct ppages ppages = mem_ppages_get_span(reg->phys, reg->size);
                if (mem_reserve_ppool_ppages(pool, &ppages)) {
                    reg->reserved = true;
                    if (!IS_ALIGNED(reg->phys, PAGE_SIZE) || !IS_ALIGNED(reg->size, PAGE_SIZE)) {
                        WARNING("vm %zu region %zu at 0x%lx size 0x%zx is not page aligned\n", i, j,
                            (unsigned long)reg->phys, reg->size);
                    }
                }
            }
        }
    }

    for (size_t i = 0; i < config.shmemlist_size; i++) {
        struct shmem* shmem = &config.shmemlist[i];
        if (shmem->place_phys && !shmem->reserved) {
            /* The guests map a shared memory from its base, so the base cannot be rounded. */
            if (!IS_ALIGNED(shmem->phys, PAGE_SIZE)) {
                ERROR("shared memory %zu at 0x%lx is not page aligned\n", i,
                    (unsigned long)shmem->phys);
            }
            struct ppages ppages = mem_ppages_get(shmem->phys, NUM_PAGES(shmem->size));
            if (mem_reserve_ppool_ppages(pool, &ppages)) {
                shmem->reserved = true;
                if (!IS_ALIGNED(shmem->size, PAGE_SIZE)) {
                    WARNING("shared memory %zu size 0x%zx is not page aligned\n", i, shmem->size);
                }
            }
        }
    }
}

static bool mem_create_ppools(struct mem_region* root_mem_region)
{
    for (size_t i = 0; i < platform.region_num; i++) {
        if (&platform.regions[i] != root_mem_region) {
            struct mem_region* reg = &platform.regions[i];
            struct page_pool* pool = &reg->page_pool;
            if (pool != NULL) {
                if (!pp_init(pool, reg->base, reg->size)) {
                    return false;
                }
                mem_reserve_physical_memory(pool);
                list_push(&page_pool_list, &pool->node);
            }
        }
    }

    return true;
}

static struct mem_region* mem_find_root_region(void)
{
    size_t root_mem_size = calc_root_mem_size();

    /* Find the root memory region */
    struct mem_region* root_mem_region = NULL;
    for (size_t i = 0; i < platform.region_num; i++) {
        struct mem_region* region = &(platform.regions[i]);
        bool is_in_rgn;
        vaddr_t root_base_addr;
        if (DEFINED(MEM_NON_UNIFIED)) {
            root_base_addr = data_addr;
        } else {
            root_base_addr = img_addr;
        }
        is_in_rgn = range_in_range(root_base_addr, root_mem_size, region->base, region->size);

        if (is_in_rgn) {
            root_mem_region = region;
            break;
        }
    }

    return root_mem_region;
}

static bool mem_setup_root_pool(struct mem_region** root_mem_region)
{
    *root_mem_region = mem_find_root_region();
    if (*root_mem_region == NULL) {
        return false;
    }

    return pp_root_init(*root_mem_region);
}

__attribute__((weak)) void mem_color_hypervisor(const paddr_t load_addr,
    struct mem_region* root_region)
{
    UNUSED_ARG(load_addr);
    UNUSED_ARG(root_region);

    WARNING("Trying to color hypervisor, but implementation does not suuport "
            "it\n");
}

__attribute__((weak)) bool mem_map_reclr(struct addr_space* as, vaddr_t va, struct ppages* ppages,
    size_t num_pages, mem_flags_t flags)
{
    UNUSED_ARG(as);
    UNUSED_ARG(va);
    UNUSED_ARG(ppages);
    UNUSED_ARG(num_pages);
    UNUSED_ARG(flags);

    ERROR("Trying to recolor section but there is no coloring implementation\n");
}

/**
 * Called after mem_map installs new (previously invalid) PTEs, before the
 * address space locks are released. Architectures whose page-table walkers may
 * cache invalid entries must override this to make the new mappings visible.
 * The default is a no-op: Armv8, for instance, forbids caching invalid
 * translations, so an invalid->valid transition needs no TLB maintenance.
 */
__attribute__((weak)) void mem_arch_map_sync_tlbs(struct addr_space* as, vaddr_t va,
    size_t num_pages)
{
    UNUSED_ARG(as);
    UNUSED_ARG(va);
    UNUSED_ARG(num_pages);
}

__attribute__((weak)) bool pp_alloc_clr(struct page_pool* pool, size_t num_pages, colormap_t colors,
    struct ppages* ppages)
{
    UNUSED_ARG(pool);
    UNUSED_ARG(num_pages);
    UNUSED_ARG(colors);
    UNUSED_ARG(ppages);

    ERROR("Trying to allocate colored pages but there is no coloring "
          "implementation\n");
}

struct ppages mem_alloc_ppages(colormap_t colors, size_t num_pages, bool aligned)
{
    struct ppages pages = { .num_pages = 0 };

    list_foreach (page_pool_list, struct page_pool, pool) {
        bool ok = (!all_clrs(colors) && !aligned) ? pp_alloc_clr(pool, num_pages, colors, &pages) :
                                                    pp_alloc(pool, num_pages, aligned, &pages);
        if (ok) {
            break;
        }
    }

    return pages;
}

void mem_init(void)
{
    mem_prot_init();

    static struct mem_region* root_mem_region = NULL;

    if (cpu_is_master()) {
        cache_enumerate();

        if (!mem_setup_root_pool(&root_mem_region)) {
            ERROR("couldn't not initialize root pool\n");
        }

        /* Insert root pool in pool list */
        list_init(&page_pool_list);
        list_push(&page_pool_list, &(root_mem_region->page_pool.node));

        config_init();

        mem_init_reserved();

        mem_reserve_physical_memory(&root_mem_region->page_pool);
    }

    cpu_sync_and_clear_msgs(&cpu_glb_sync);

    if (!all_clrs(config.hyp.colors)) {
        mem_color_hypervisor(img_addr, root_mem_region);
    }

    if (cpu_is_master()) {
        if (!mem_create_ppools(root_mem_region)) {
            ERROR("couldn't create additional page pools\n");
        }

        if (!mem_check_reserved()) {
            ERROR("Failed to reserved static allocated memory\n");
        }
    }

    /* Wait for master core to initialize memory management */
    cpu_sync_and_clear_msgs(&cpu_glb_sync);
}
