#include "smp.h"
#include "acpi/acpi.h"
#include "klog.h"
#include "paging.h"

#define IA32_APIC_BASE_MSR 0x1B
#define APIC_BASE_X2APIC   (1ull << 10)
#define APIC_BASE_ENABLE   (1ull << 11)
#define X2APIC_EOI_MSR     0x83F

static volatile u32 *lapic_base;

/* Published for the assembly IRQ stubs.  Zero until the APIC page is mapped;
 * the stubs must never poke the architectural 0xFEE000B0 address blindly. */
volatile u64 g_lapic_eoi_addr;

static inline u64 msr_read(u32 msr)
{
    u32 lo, hi;

    asm volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((u64)hi << 32) | lo;
}

static inline void msr_write(u32 msr, u64 val)
{
    asm volatile ("wrmsr" :: "c"(msr), "a"((u32)val), "d"((u32)(val >> 32)));
}

u32 lapic_read(u32 reg)
{
    return *(volatile u32 *)((u8 *)lapic_base + reg);
}

void lapic_write(u32 reg, u32 val)
{
    *(volatile u32 *)((u8 *)lapic_base + reg) = val;
}

void lapic_eoi(void)
{
    u64 eoi = g_lapic_eoi_addr;
    u64 msr;

    /* Kernel path: use the page lapic_init() actually mapped. */
    if (eoi) {
        *(volatile u32 *)eoi = 0;
        return;
    }

    /* Loader/early-boot path: the APIC page is not mapped by us yet, but
     * IA32_APIC_BASE is always below 4 GiB and GRUB identity-maps that
     * range.  Do not skip this EOI: an unacked vector 0x20 blocks all later
     * ticks and looks like a freeze right after IRQ0 is unmasked. */
    msr = msr_read(IA32_APIC_BASE_MSR);
    if (msr & APIC_BASE_X2APIC) {
        msr_write(X2APIC_EOI_MSR, 0);
        return;
    }

    eoi = ((msr & 0xFull) << 32) | (msr & 0xFFFFF000ull);
    *(volatile u32 *)(eoi + LAPIC_EOI) = 0;
}

u8 lapic_get_id(void)
{
    return (u8)(lapic_read(LAPIC_ID) >> 24);
}

void lapic_enable(void)
{
    lapic_write(LAPIC_TPR, 0x00);
    lapic_write(LAPIC_SPURIOUS, 0x100 | 0xFF);
    lapic_write(LAPIC_LVT_LINT0, 0x0700);
    lapic_write(LAPIC_LVT_LINT1, 0x0400);
}

void lapic_send_ipi(u32 dest, u32 vector, u32 delivery, u32 shorthand)
{
    lapic_write(LAPIC_ICR_HIGH, dest << 24);
    lapic_write(LAPIC_ICR_LOW, vector | (delivery << 8) | (shorthand << 18));
}

void lapic_init(void)
{
    u64 msr = msr_read(IA32_APIC_BASE_MSR);
    u64 base;

    g_lapic_eoi_addr = 0;

    /* Modern firmware may leave the local APIC in x2APIC mode, where all
     * MMIO register accesses are invalid.  Force xAPIC before touching
     * LVT/EOI; the IRQ stubs use the mapped MMIO window. */
    if (msr & APIC_BASE_X2APIC) {
        msr &= ~APIC_BASE_X2APIC;
        msr |= APIC_BASE_ENABLE;
        msr_write(IA32_APIC_BASE_MSR, msr);
        klog("smp", "LAPIC switched from x2APIC to xAPIC");
    }

    base = (msr & 0xFFFFF000ull) | ((msr & 0xFull) << 32);
    if (!base)
        base = LAPIC_BASE_DEFAULT;
    lapic_base = (volatile u32 *)(u64)base;

    if (acpi_madt) {
        u8 *ptr = (u8 *)acpi_madt + sizeof(struct madt);
        u32 length = acpi_madt->header.length;
        u32 offset = sizeof(struct madt);

        while (offset + sizeof(struct madt_entry_header) <= length) {
            struct madt_entry_header *entry = (struct madt_entry_header *)ptr;
            if (entry->length == 0)
                break;
            if (entry->type == MADT_TYPE_LOCAL_APIC_ADDR) {
                struct madt_lapic_addr *la = (struct madt_lapic_addr *)entry;
                lapic_base = (volatile u32 *)(u64)la->lapic_addr;
                klog("smp", "LAPIC MMIO remapped to 0x%lx", (unsigned long)la->lapic_addr);
                break;
            }
            ptr += entry->length;
            offset += entry->length;
        }
    }

    /* Map the address we actually use, not always the compile-time default. */
    u64 map_base = (u64)lapic_base & ~0xFFFull;
    paging_map_region(map_base, map_base, 0x1000, PAGE_CACHE_WC);

    /* Publish the EOI address before enabling the LVT; an interrupt that
     * arrives during lapic_enable() now has a valid EOI path. */
    g_lapic_eoi_addr = map_base + LAPIC_EOI;

    lapic_enable();
    klog("smp", "LAPIC enabled at 0x%llx (id=%u)",
         (u64)lapic_base, lapic_get_id());
}
