/* Read-only Stage-2 lookup, using Bao's current-VM recursive page-table slot.
 * mem_translate(AS_VM, ...) executes AT S12E1W and also depends on Guest S1.
 * Never use this helper for another CPU's VM or modify translation registers.
 */
#ifndef R21_STAGE2_H
#define R21_STAGE2_H
#include <cpu.h>
#include <vm.h>
#include <page_table.h>

enum r21_s2_result {
    R21_S2_INVALID = -1,
    R21_S2_ABSENT = 0,
    R21_S2_PRESENT = 1,
};

static inline enum r21_s2_result r21_stage2_lookup(struct vm* vm,
    vaddr_t ipa, paddr_t* pa)
{
    if (!vm || !cpu()->vcpu || cpu()->vcpu->vm != vm ||
        cpu()->id >= 2 || vm->id != cpu()->id) {
        return R21_S2_INVALID;
    }
    struct page_table* pt = &vm->as.pt;
    if (!pt->dscr || !pt->root || pt->dscr->lvls == 0 ||
        pt->dscr->lvls > 4 || pt->dscr->lvl_wdt[0] >= 64 ||
        pt->dscr->lvl_wdt[0] == 0 ||
        ((uint64_t)ipa >> pt->dscr->lvl_wdt[0]) != 0) {
        return R21_S2_INVALID;
    }
    for (size_t level = 0; level < pt->dscr->lvls; ++level) {
        /* A child is addressed only after its parent was a valid table. */
        pte_t* entry = pt_get_pte(pt, level, ipa);
        if (!entry) {
            return R21_S2_INVALID;
        }
        pte_t value = __atomic_load_n(entry, __ATOMIC_ACQUIRE);
        if (!pte_valid(&value)) {
            return R21_S2_ABSENT;
        }
        if (pte_page(pt, &value, level)) {
            size_t span = pt_lvlsize(pt, level);
            paddr_t base = pte_addr(&value);
            if (base & (span - 1)) {
                return R21_S2_INVALID;
            }
            if (pa) {
                *pa = base | (ipa & (span - 1));
            }
            return R21_S2_PRESENT;
        }
        if (!pte_table(pt, &value, level)) {
            return R21_S2_INVALID;
        }
    }
    return R21_S2_INVALID;
}
#endif
