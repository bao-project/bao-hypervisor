#include <native-protocol.h>

static bool native_tap_attach(struct vm *vm, bool clear)
{
    struct shmem *shared = shmem_get(6);
    const vaddr_t ipa = 0xf5000000UL;
    const size_t bytes = 0x20000;
    paddr_t first = 0, last = 0;
    if (!shared || !shared->place_phys || !shared->reserved ||
        shared->phys != 0x837c0000UL || shared->size != bytes ||
        !mem_translate(&vm->as, ipa, &first) || first != shared->phys ||
        !mem_translate(&vm->as, ipa + bytes - PAGE_SIZE, &last) ||
        last != shared->phys + bytes - PAGE_SIZE)
        return false;
    if (clear) {
        const size_t count = NUM_PAGES(bytes);
        struct ppages pages = mem_ppages_get(first, count);
        const mem_flags_t flags = (PTE_HYP_DEV_FLAGS & ~PTE_ATTR_MSK) | PTE_ATTR(3);
        vaddr_t va = mem_alloc_map(&cpu()->as, SEC_HYP_GLOBAL, &pages, INVALID_VA, count, flags);
        if (va == INVALID_VA)
            return false;
        volatile uint32_t *words = (volatile uint32_t *)va;
        for (size_t i = 0; i < bytes / sizeof(*words); i++)
            words[i] = 0;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    console_printk("R21_VNIC_MAP VM=%lu IPA=0x%lx PA=0x%lx SIZE=0x%lx\n",
        vm->id, ipa, first, bytes);
    return true;
}

static void native_report(void)
{
    static uint32_t previous[2][NATIVE_WORDS];
    for (unsigned int vm = 0; vm < 2; vm++) {
        volatile uint32_t *words = __atomic_load_n(&diag_words[vm], __ATOMIC_ACQUIRE);
        if (!words)
            continue;
        uint32_t report[NATIVE_WORDS];
        bool changed = false;
        for (size_t i = 0; i < NATIVE_WORDS; i++) {
            report[i] = __atomic_load_n(words + NATIVE_DIAG_WORD + i, __ATOMIC_ACQUIRE);
            changed |= report[i] != previous[vm][i];
        }
        if (!report[NATIVE_STATE] || !changed)
            continue;
        put(vm ? "\r\nR21_VNIC VM=1" : "\r\nR21_VNIC VM=0");
        for (size_t i = 0; i < NATIVE_WORDS; i++) {
            put(" ");
            hex32(report[i]);
            previous[vm][i] = report[i];
        }
        put("\r\n");
    }
}
