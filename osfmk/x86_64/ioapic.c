#include "smp.h"
#include "acpi/acpi.h"
#include "klog.h"
#include "paging.h"

static volatile u8 *ioapic_base;
static u32 ioapic_gsi_base;
static u32 ioapic_max_redir;
static u8  ioapic_dest_apic_id;

/* ISA IRQ -> GSI map.  Identity by default; MADT Interrupt Source Overrides
 * rewrite it (IRQ0 commonly lands on GSI2 on modern chipsets). */
static u32 isa_gsi[256];

static inline void mmio_write32(volatile u8 *base, u32 offset, u32 val)
{
    *(volatile u32 *)(base + offset) = val;
}

static inline u32 mmio_read32(volatile u8 *base, u32 offset)
{
    return *(volatile u32 *)(base + offset);
}

u32 ioapic_read(u32 reg)
{
    mmio_write32(ioapic_base, IOAPIC_REGSEL, reg);
    return mmio_read32(ioapic_base, IOAPIC_WIN);
}

void ioapic_write(u32 reg, u32 val)
{
    mmio_write32(ioapic_base, IOAPIC_REGSEL, reg);
    mmio_write32(ioapic_base, IOAPIC_WIN, val);
}

static void ioapic_program_redir(u32 gsi, u8 vector, u8 dest_apic_id, int masked)
{
    u32 reg;
    u32 low;

    if (!ioapic_base)
        return;
    if (gsi < ioapic_gsi_base)
        return;
    gsi -= ioapic_gsi_base;
    if (gsi > ioapic_max_redir)
        return;

    /* Legacy ISA behaviour: edge triggered, active high, physical dest. */
    low = vector | (0u << 13) | (0u << 15);
    if (masked)
        low |= (1u << 16);

    reg = IOAPIC_REDIR_BASE + gsi * 2;
    ioapic_write(reg, low);
    ioapic_write(reg + 1, (u32)dest_apic_id << 24);
}

/* Called by pic_enable_irq() so one unmask covers both controllers. */
void ioapic_enable_irq(u8 irq)
{
    if (!ioapic_base || irq >= 256)
        return;

    ioapic_program_redir(isa_gsi[irq], 0x20 + irq,
                         ioapic_dest_apic_id, 0);
}

/* Kept for callers that want to reprogram a whole redirection table. */
void ioapic_set_redirect(u8 vector, u8 dest_apic_id, int masked)
{
    for (u32 gsi = ioapic_gsi_base;
         gsi <= ioapic_gsi_base + ioapic_max_redir; gsi++)
        ioapic_program_redir(gsi, vector, dest_apic_id, masked);
}

void ioapic_mask_all(void)
{
    if (!ioapic_base)
        return;

    u32 max = ioapic_read(IOAPIC_VER_REG) >> 16 & 0xFF;
    if (max == 0)
        max = 23;

    for (u32 i = 0; i <= max; i++) {
        u32 reg = IOAPIC_REDIR_BASE + i * 2;
        ioapic_write(reg, (1u << 16));
        ioapic_write(reg + 1, 0);
    }
}

static void ioapic_build_isa_map(void)
{
    for (u32 i = 0; i < 256; i++)
        isa_gsi[i] = i;

    if (!acpi_madt)
        return;

    u8 *ptr = (u8 *)acpi_madt + sizeof(struct madt);
    u32 length = acpi_madt->header.length;
    u32 offset = sizeof(struct madt);

    while (offset + sizeof(struct madt_entry_header) <= length) {
        struct madt_entry_header *entry = (struct madt_entry_header *)ptr;
        if (entry->length == 0)
            break;

        if (entry->type == MADT_TYPE_INT_SRC_OVERRIDE &&
            entry->length >= sizeof(struct madt_int_src_override)) {
            struct madt_int_src_override *iso =
                (struct madt_int_src_override *)entry;
            if (iso->bus == 0 && iso->source < 256) {
                isa_gsi[iso->source] = iso->gsi;
                klog("smp", "IRQ %u -> GSI %u", iso->source, iso->gsi);
            }
        }

        ptr += entry->length;
        offset += entry->length;
    }
}

void ioapic_init(u8 dest_apic_id)
{
    ioapic_base = 0;
    ioapic_gsi_base = 0;
    ioapic_max_redir = 23;
    ioapic_dest_apic_id = dest_apic_id;
    ioapic_build_isa_map();

    if (!acpi_madt) {
        klog("smp", "no MADT, skipping I/O APIC init");
        return;
    }

    u8 *ptr = (u8 *)acpi_madt + sizeof(struct madt);
    u32 length = acpi_madt->header.length;
    u32 offset = sizeof(struct madt);

    while (offset + sizeof(struct madt_entry_header) <= length) {
        struct madt_entry_header *entry = (struct madt_entry_header *)ptr;
        if (entry->length == 0)
            break;
        if (entry->type == MADT_TYPE_IO_APIC &&
            entry->length >= sizeof(struct madt_ioapic)) {
            struct madt_ioapic *io = (struct madt_ioapic *)entry;
            ioapic_base = (volatile u8 *)(u64)io->ioapic_addr;
            ioapic_gsi_base = io->gsi_base;
            klog("smp", "I/O APIC id=%u addr=0x%x gsi_base=%u",
                 io->ioapic_id, io->ioapic_addr, io->gsi_base);
            break;
        }
        ptr += entry->length;
        offset += entry->length;
    }

    if (!ioapic_base) {
        klog("smp", "no I/O APIC found in MADT");
        return;
    }

    paging_map_region((u64)ioapic_base, (u64)ioapic_base,
                      0x1000, PAGE_CACHE_WC);

    u32 ver = ioapic_read(IOAPIC_VER_REG);
    ioapic_max_redir = (ver >> 16) & 0xFF;
    if (ioapic_max_redir == 0)
        ioapic_max_redir = 23;
    klog("smp", "I/O APIC version=0x%x max_redir=%u",
         ver & 0xFF, ioapic_max_redir);

    /* Do NOT mask every redirection entry.  Firmware may already be using
     * this APIC, and masking all of it is what made the PIT disappear on
     * real hardware.  Only take ownership of the IRQs we actually use. */
    ioapic_enable_irq(0);   /* PIT / scheduler tick */
    ioapic_enable_irq(1);   /* keyboard */
    ioapic_enable_irq(12);  /* PS/2 mouse */
    klog("smp", "I/O APIC legacy IRQs enabled: 0->GSI%u 1->GSI%u 12->GSI%u",
         isa_gsi[0], isa_gsi[1], isa_gsi[12]);
}
