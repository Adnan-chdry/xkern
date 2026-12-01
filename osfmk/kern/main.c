/**
    OpenArc-1 (xkern-26.0.8)
    This version of xkern is based on Ark kernel written in 2024
    same author.just some new changes and modern design decisions.
                                                      ~ openArc-1
**/

#include "../etc/ascii_art.h"
#include <kernel.config>
#include "hw_class.h"
#include "progbar.h"
#include "uni.h" /* includes all the header files */
#include "litter.h"
#include "klibc.h"
#include "game.h"
#include "size_fmt.h"
#include "pizza.h"
#include "doom.h"
#include "xrecovery.h"
#include "xdesktop.h"
#include "IOGraphicsFamily/graphics.h"
#include "IOGraphicsFamily/i915/i915.h"
#include "IOGraphicsFamily/nconsole.h"
#include "boot.h"
#include "config.h"
#include "xkos_gui/dbus/dbus.h"
#include "xkos_gui/de/xkos_de.h"
#include <hw-report.h>
#include "crypto/crypto_hash.h"
#include "crypto/crypto_cipher.h"
#include "../userDEMO.h"
#include <sysrc.h>

extern void smp_init(void);
extern void mem_e820_main(struct e820_entry *map, uint32_t count);
extern void multiboot2_parse(u64 mbi_phys, struct multiboot_info *out);

static struct e820_entry g_e820_entries[E820_MAX_ENTRIES];
static struct ramfs g_initram_fs;
static struct multiboot_info saved_mbi;

/* ---- early boot helpers ------------------------------------------------ */

static uint32_t parse_mmap(struct multiboot_info *mbi)
{
    uint32_t count = 0;

    if (!(mbi->flags & MULTIBOOT_MMAP))
        return 0;

    for (u32 i = 0; i < mbi->mmap_count && count < E820_MAX_ENTRIES; i++) {
        const struct boot_mem_map_entry *entry = &mbi->mmap_addr[i];

        g_e820_entries[count].base = entry->base;
        g_e820_entries[count].length = entry->length;
        g_e820_entries[count].type = entry->type;
        g_e820_entries[count].attr = 0;
        count++;
    }

    return count;
}

static void print_boot_info(u64 mbi_phys, const struct multiboot_info *info)
{
    klibc.printf("boot info: 0x%lx\n", (unsigned long)mbi_phys);
    klibc.printf("boot flags: 0x%08x\n", info->flags);
    klibc.printf("Framebuffer flag %s\n",
                 (info->flags & MULTIBOOT_FRAMEBUFFER) ? "SET" : "NOT SET");
}

static void gdt_details(void)
{
    struct gdtr {
        uint16_t limit;
        uint64_t base;
    } __attribute__((packed)) gdtr;

    __asm__ volatile ("sgdt %0" : "=m"(gdtr));

    klog("kernel.Gdt", "base = 0x%llx, limit = 0x%04x",
         (unsigned long long)gdtr.base, gdtr.limit);
}

/* ---- framebuffer / console -------------------------------------------- */

static void kernel_framebuff_init(struct multiboot_info *mbi)
{
    klibc.printf("Framebuffer flag: %s\n",
                 (mbi->flags & MULTIBOOT_FRAMEBUFFER) ? "SET" : "NOT SET");
    klibc.printf("Framebuffer address: 0x%llx\n",
                 (unsigned long long)mbi->framebuffer_addr);
    klibc.printf("Framebuffer width:   %u\n", mbi->framebuffer_width);
    klibc.printf("Framebuffer height:  %u\n", mbi->framebuffer_height);
    klibc.printf("Framebuffer pitch:   %u\n", mbi->framebuffer_pitch);
    klibc.printf("Framebuffer bpp:     %u\n", mbi->framebuffer_bpp);
    klibc.printf("Framebuffer type:    %u\n", mbi->framebuffer_type);
    klibc.printf("Red position:        %u\n",
                 mbi->framebuffer_red_field_position);
    klibc.printf("Red mask:            %u\n",
                 mbi->framebuffer_red_mask_size);
    klibc.printf("Green position:      %u\n",
                 mbi->framebuffer_green_field_position);
    klibc.printf("Green mask:          %u\n",
                 mbi->framebuffer_green_mask_size);
    klibc.printf("Blue position:       %u\n",
                 mbi->framebuffer_blue_field_position);
    klibc.printf("Blue mask:           %u\n",
                 mbi->framebuffer_blue_mask_size);

    if (!(mbi->flags & MULTIBOOT_FRAMEBUFFER) ||
        mbi->framebuffer_type == MULTIBOOT_FRAMEBUFFER_TYPE_EGA_TEXT ||
        mbi->framebuffer_pitch == 0) {
        klog("kernel.HWframe", "no graphics framebuffer, using VGA text mode");
        return;
    }

    graphics_init_late(mbi);

    /* Spleen 6x12 is the default console font.  Keep boot-arg overrides so
     * the old 9x8 bitmap font is still available if a mode needs it. */
    font_select(FONT_6X12);
    if (mbi->flags & MULTIBOOT_CMDLINE && mbi->cmdline) {
        if (strstr(mbi->cmdline, "console=font9x8"))
            font_select(FONT_9X8);
        else if (strstr(mbi->cmdline, "console=font6x12"))
            font_select(FONT_6X12);
    }

    font_init(mbi);
    //framebuffer_clear(0x000000);

    klog("kernel.HWframe", "framebuffer initialized: %ux%u %u bpp @ 0x%llx",
         mbi->framebuffer_width, mbi->framebuffer_height,
         mbi->framebuffer_bpp,
         (unsigned long long)mbi->framebuffer_addr);

    /* Native framebuffer console owns printf/klog from here; serial keeps
     * its own independent mirror. */
    if (nconsole_init(mbi->framebuffer_width, mbi->framebuffer_height)) {
        klog("kernel.console", "native console active %ux%u",
             mbi->framebuffer_width, mbi->framebuffer_height);
        klog("kernel.font", "console font: %s",
             font_current() == FONT_6X12 ? "spleen 6x12" : "classic 9x8");
        klibc.printf("%s\n", version);
    } else {
        klog("kernel.console", "native console unavailable, bitmap font in use");
    }
}

#if I915_DEBUG == 1
/* i915-only debug boots stop here: no USB, no service manager, no getty. */
static void i915_debug_halt(void)
{
    klog("i915.debug", "i915-only debug: halting after handoff");
    for (;;)
        asm volatile ("cli; hlt");
}
#endif

/* ---- self-tests and hardware enumeration ------------------------------- */

static void crypto_self_test(void)
{
    u8 digest[SHA256_DIGEST_SIZE];
    u8 ct[64], pt[64];
    char hex[65];
    const u8 msg[] = "xkern crypto init";
    const u8 aes_key[32] = {
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
        16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31
    };
    const u8 aes_iv[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    aes_ctx enc, dec;
    u32 ct_len, pt_len;
    char size[24];

    klog("crypto", "cryptography proc has started");
    klibc.printf("[crypto] starting self-test\n");

    sha256_hash(msg, sizeof(msg) - 1, digest);
    crypto_bytes_to_hex(digest, SHA256_DIGEST_SIZE, hex, sizeof(hex));
    klibc.printf("[crypto] SHA-256: %s\n", hex);

    aes_init(&enc, CIPHER_AES_256, MODE_CBC, aes_key, 32, aes_iv, 16);
    ct_len = aes_encrypt(&enc, msg, sizeof(msg) - 1, ct, sizeof(ct));
    size_string(ct_len, size, sizeof(size));
    klibc.printf("[crypto] AES encrypt done: %s\n", size);

    aes_init(&dec, CIPHER_AES_256, MODE_CBC, aes_key, 32, aes_iv, 16);
    pt_len = aes_decrypt(&dec, ct, ct_len, pt, sizeof(pt));
    size_string(pt_len, size, sizeof(size));
    klibc.printf("[crypto] AES decrypt done: %s\n", size);

    if (pt_len == sizeof(msg) - 1 && memcmp(pt, msg, pt_len) == 0)
        klibc.printf("[crypto] AES-256-CBC round-trip OK\n");
    else
        klibc.printf("[crypto] AES-256-CBC round-trip FAILED\n");
}

static void true_smbios_init(void)
{
    struct smbios_info smbios;

    if (smbios_init(&smbios)) {
        klog("qsmBIOS", "model found at %u.%u", smbios.major, smbios.minor);
        smbios_print(&smbios);
    } else {
        klog("smBIOS", "appropriate address not found");
    }
}

/* Late init runs with interrupts and IDT/PIC already available.  Devices are
 * brought up before their IRQ gates are installed, and the sysrc handoff is
 * deliberately outside the USB_DEBUG branch so the service graph always starts. */
static void __init(void)
{
    devfs_init(); //start the init for devfs

#if (PS2_HW == 1) && (I915_DEBUG == 0)
    atkbd_init();
    atkbd_register_irq();
#endif

    true_smbios_init();
    pci_scan();
    pci_list();

#if I915_HW == 1
    /* GOP/VBE handed us a framebuffer; i915 re-programs its own scanout to
     * that same mode.  Non-Intel hardware keeps the software backend.
     * -nogpu is an escape hatch for machines with buggy GOP/BIOS handoff. */
    if (!litter_has("nogpu"))
        i915_init();
    else
        klog("kernel.GPU", "boot-args: -nogpu, native modeset skipped");
#endif
    klog("kernel.GPU", "display backend: %s (%ux%u)",
         graphics_backend(), graphics_width(), graphics_height());

#if NCONSOLE_JUMPER == 1
    /* The EDID/i915 path may have replaced the GOP mode after nconsole was
     * first initialised.  Rebind it so glyph geometry matches the GPU mode. */
    if (graphics_width() != saved_mbi.framebuffer_width ||
        graphics_height() != saved_mbi.framebuffer_height) {
        nconsole_stop();
        font_set_geometry(graphics_width(), graphics_height());
        if (nconsole_init(graphics_width(), graphics_height())) {
            nconsole_settle();
            klog("kernel.console", "nconsole jumped to GPU mode %ux%u",
                 graphics_width(), graphics_height());
        }
    }
#endif

#if I915_DEBUG == 1
    /* Stop before any additional device/service bring-up so serial output
     * only contains memory, PCI, and i915 handoff diagnostics. */
    i915_debug_halt();
#else
#if USB_HW == 1
    if (litter_usb_enabled())
        usb_setup(); /* requires pci_scan() */
    else
        klog("kernel.usb", "boot-args: -nousb, USB bring-up skipped");
#endif

#if USB_DEBUG == 1
    nconsole_settle();
#else
    io_storage_init();

    /* scan hardware and populate /dev nodes */
    hw_report_scan();

#if PS2_HW == 1
    atmouse_init();
    atmouse_register_irq();
#endif

    HW_INF();

#if VGA_CONSOLE == 0
    nconsole_settle();
#endif

    /* switch from console0 (plymouth splash) to console1 (kernel text) */
#if !BOOT_DISABLE_CONSOLE_SWITCH
    switch_console();
#endif
    print_logo();

#if VGA_CONSOLE == 1
    vga_clear();
#endif

#if KERNEL_PANIC_TEST == 1
    panic("kernel panic testing not fatal");
#endif
#endif /* USB_DEBUG == 0 */

    /* sysrc is created as PID 1 here and never returns: sched_boot() takes
     * over.  /init is PID 2 and stays paused until sysrc finishes. */
    if(!litter_has("noinit"))
    initram_getty_init(ramfs_get());
    else klog("litter","init skipped because of -noinit flag");
#endif /* I915_DEBUG == 0 */
}

/* ---- kernel entry ------------------------------------------------------ */

void kernel_main(u64 mbi_phys)
{
    uint32_t count;

    multiboot2_parse(mbi_phys, &saved_mbi);
    kernel_framebuff_init(&saved_mbi);
    klibc.printf("%s\n", version);

    /* memory and boot modules */
    count = parse_mmap(&saved_mbi);
    initram_collect(&saved_mbi, &g_initram_fs);
    mem_e820_main(g_e820_entries, count);
    pmm_init(g_e820_entries, count);
    paging_init();
    dma_init();
    tsc_init();

    /* core and console */
    logger_init();
    dinit_init();
    gdt_details();
    cpu_init();
    print_boot_info(mbi_phys, &saved_mbi);

    //restore_console0();

    /* ACPI, initramfs, and interrupt routing */
    acpi_init();
    initram_reserve();
    initram_unpack(ramfs_get());
    pic_init();
    idt_init();
    pit_init(1000);
    pit_register_irq();
    smp_init();
    syscall_init();
    kernel_fpu_init();

    klog("Kernel", "proc_done");
    crypto_self_test();

    user(litter_boot_user());

    /* __init() hands off to the scheduler and does not return. */
    klog("kernel", "kernel_main() done");
    __init();
}
