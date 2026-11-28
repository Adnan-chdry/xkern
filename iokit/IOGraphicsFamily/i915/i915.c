#include "IOGraphicsFamily/i915/i915.h"
#include "IOGraphicsFamily/graphics.h"
#include "IOPCIFamily/pci.h"
#include "mmio.h"
#include "klog.h"
#include "types.h"
#include "string.h"

/*
 * Intel i915 display driver - GOP handoff modeset
 * ==============================================
 *
 * XKERN boots through GRUB.  On UEFI systems GRUB uses GOP to set a linear
 * framebuffer and passes its physical address, pitch and geometry to the
 * kernel in Multiboot 2 tags.  On BIOS systems the VBE framebuffer tag carries
 * the same information.  graphics_init_early/late() records that mode and the
 * software framebuffer backend draws into it.
 *
 * This driver does not change geometry.  It reprograms the Intel display
 * engine to scan out the exact framebuffer handed off by firmware.  That keeps
 * LVGL and all existing drawing code valid while giving the kernel explicit
 * ownership of display clocks/planes/pipes instead of relying on GOP state
 * surviving forever.
 *
 * Limitations / safety notes
 * --------------------------
 * - We only support the inherited GOP/VBE mode.  No EDID parsing, no mode
 *   enumeration, no dynamic resolution changes.
 * - Only pipe A / plane A are programmed.  This matches the common GOP handoff
 *   configuration; if hardware is in an unexpected state we fall back.
 * - Legacy PLL programming is best-effort and conservative.  If we cannot find
 *   a sane DPLL/FP divisor pair, we preserve the current PLL configuration and
 *   only re-arm plane/scanout registers.
 * - Gen8+ display programming is substantially more complex (CDCLK, DDI/PHY,
 *   FBC, atomic state).  We preserve GOP PLL/CDCLK setup and re-arm the pipe A
 *   scanout registers, which is the safe handoff path.
 * - All MMIO polling loops are bounded.  On timeout or invalid state the driver
 *   logs and returns failure without intentionally blanking the display.
 */

#define I915_LOG "i915"

/* -------------------------------------------------------------------------- */
/* PCI / MMIO helpers                                                         */
/* -------------------------------------------------------------------------- */

#define PCI_COMMAND_MEM_SPACE   (1u << 1)
#define PCI_COMMAND_BUS_MASTER  (1u << 2)

static inline void i915_io_delay(void)
{
    /* Port 0x80 is traditionally used for short I/O delays on PC hardware. */
    asm volatile ("outb %%al, $0x80" ::: "memory");
}

static void i915_delay_us(u32 us)
{
    /* ~1us per port I/O is a conservative approximation; bounded by count. */
    for (u32 i = 0; i < us; i++)
        i915_io_delay();
}

static void i915_delay_ms(u32 ms)
{
    for (u32 i = 0; i < ms; i++)
        i915_delay_us(1000);
}

/* Bounded poll: returns 1 if (reg & mask) == value before timeout_ms expires. */
static int i915_poll_eq(volatile void *mmio, u32 reg, u32 mask, u32 value,
                        u32 timeout_ms)
{
    for (u32 i = 0; i < timeout_ms; i++) {
        if ((mmio_read32(mmio, reg) & mask) == value)
            return 1;
        i915_delay_ms(1);
    }
    return (mmio_read32(mmio, reg) & mask) == value;
}

static void i915_pci_enable_bus_master_mem(struct pci_device *pdev)
{
    u32 cmd = pci_config_read(pdev->bus, pdev->dev, pdev->func, PCI_COMMAND);
    cmd |= PCI_COMMAND_MEM_SPACE | PCI_COMMAND_BUS_MASTER;
    pci_config_write(pdev->bus, pdev->dev, pdev->func, PCI_COMMAND, cmd);
}

/* -------------------------------------------------------------------------- */
/* Device identification                                                      */
/* -------------------------------------------------------------------------- */

enum i915_gen {
    I915_GEN_UNKNOWN = 0,
    I915_GEN4,   /* G45/GM45/Cantiga */
    I915_GEN5,   /* Ironlake */
    I915_GEN6,   /* Sandy Bridge */
    I915_GEN7,   /* Ivy Bridge / Haswell display is close enough for scanout */
    I915_GEN8,   /* Broadwell */
    I915_GEN9,   /* Skylake/Kaby/Coffee/... */
};

struct i915_device_id {
    u16 device_id;
    enum i915_gen gen;
    const char *name;
};

/*
 * Broad device-ID table.  We intentionally include representative IDs from
 * major integrated-GPU generations so handoff works on common hardware and
 * emulators exposing Intel IDs.  Unknown Intel display-class devices fall back
 * to a conservative generic path only when they look plausible.
 */
static const struct i915_device_id i915_ids[] = {
    /* Gen4 - G45/GM45 */
    { 0x2A42, I915_GEN4, "GM45" },
    { 0x2A43, I915_GEN4, "GM45" },
    { 0x2E02, I915_GEN4, "IGD"  },
    { 0x2E12, I915_GEN4, "G45"  },
    { 0x2E22, I915_GEN4, "G41"  },
    { 0x2E32, I915_GEN4, "G41"  },
    { 0x2E42, I915_GEN4, "B43"  },
    { 0x2E92, I915_GEN4, "B43"  },

    /* Gen5 - Ironlake */
    { 0x0042, I915_GEN5, "Ironlake Desktop" },
    { 0x0046, I915_GEN5, "Ironlake Mobile"  },

    /* Gen6 - Sandy Bridge */
    { 0x0102, I915_GEN6, "Sandy Bridge Desktop" },
    { 0x0106, I915_GEN6, "Sandy Bridge Mobile"  },
    { 0x010A, I915_GEN6, "Sandy Bridge Server"  },
    { 0x0112, I915_GEN6, "Sandy Bridge GT2 Desktop" },
    { 0x0116, I915_GEN6, "Sandy Bridge GT2 Mobile"  },
    { 0x0122, I915_GEN6, "Sandy Bridge GT2 Desktop" },
    { 0x0126, I915_GEN6, "Sandy Bridge GT2 Mobile"  },

    /* Gen7 - Ivy Bridge / Valley View / Haswell */
    { 0x0152, I915_GEN7, "Ivy Bridge GT1 Desktop" },
    { 0x0156, I915_GEN7, "Ivy Bridge GT1 Mobile"  },
    { 0x0162, I915_GEN7, "Ivy Bridge GT2 Desktop" },
    { 0x0166, I915_GEN7, "Ivy Bridge GT2 Mobile"  },
    { 0x0F31, I915_GEN7, "Valley View" },
    { 0x0402, I915_GEN7, "Haswell GT1 Desktop" },
    { 0x0406, I915_GEN7, "Haswell GT1 Mobile"  },
    { 0x0412, I915_GEN7, "Haswell GT2 Desktop" },
    { 0x0416, I915_GEN7, "Haswell GT2 Mobile"  },
    { 0x041E, I915_GEN7, "Haswell GT2 Desktop" },
    { 0x0A06, I915_GEN7, "Haswell ULT GT1 Mobile" },
    { 0x0A16, I915_GEN7, "Haswell ULT GT2 Mobile" },
    { 0x0A26, I915_GEN7, "Haswell ULT GT3 Mobile" },
    { 0x0D26, I915_GEN7, "Haswell CRW GT3 Mobile" },

    /* Gen8 - Broadwell */
    { 0x1606, I915_GEN8, "Broadwell ULT GT1" },
    { 0x1616, I915_GEN8, "Broadwell ULT GT2" },
    { 0x161E, I915_GEN8, "Broadwell ULX GT2" },
    { 0x1626, I915_GEN8, "Broadwell ULT GT3" },
    { 0x162B, I915_GEN8, "Broadwell Iris" },
    { 0x1622, I915_GEN8, "Broadwell GT3" },

    /* Gen9 - Skylake/Kaby/Coffee/Comet/Whiskey/Amber Lake etc. */
    { 0x1906, I915_GEN9, "Skylake ULT GT1" },
    { 0x1916, I915_GEN9, "Skylake ULT GT2" },
    { 0x191E, I915_GEN9, "Skylake ULX GT2" },
    { 0x1926, I915_GEN9, "Skylake ULT GT3" },
    { 0x1912, I915_GEN9, "Skylake DT GT2"  },
    { 0x191B, I915_GEN9, "Skylake Halo GT2" },
    { 0x5916, I915_GEN9, "Kaby Lake ULT GT2" },
    { 0x5917, I915_GEN9, "Kaby Lake Mobile GT2" },
    { 0x5912, I915_GEN9, "Kaby Lake DT GT2" },
    { 0x591E, I915_GEN9, "Kaby Lake ULX GT2" },
    { 0x3EA0, I915_GEN9, "Whiskey Lake GT2" },
    { 0x3E92, I915_GEN9, "Coffee Lake GT2" },
    { 0x3E9B, I915_GEN9, "Coffee Lake Halo GT2" },
    { 0x9BC4, I915_GEN9, "Comet Lake GT2" },
};

static const struct i915_device_id *i915_lookup(u16 device_id)
{
    for (u32 i = 0; i < (u32)(sizeof(i915_ids) / sizeof(i915_ids[0])); i++) {
        if (i915_ids[i].device_id == device_id)
            return &i915_ids[i];
    }
    return (const struct i915_device_id *)0;
}

static enum i915_gen i915_guess_gen(u16 device_id)
{
    /*
     * Conservative fallback for Intel display-class devices not in the table.
     * We only use it to pick a scanout-rearm path; PLL programming is avoided
     * unless we positively matched a known generation.
     */
    if (device_id >= 0x1600 && device_id <= 0x163F) return I915_GEN8;
    if (device_id >= 0x1900 && device_id <= 0x9FFF) return I915_GEN9;
    if (device_id >= 0x0A00 && device_id <= 0x0FFF) return I915_GEN7;
    if (device_id >= 0x0400 && device_id <= 0x06FF) return I915_GEN7;
    if (device_id >= 0x0100 && device_id <= 0x01FF) return I915_GEN6;
    if (device_id >= 0x0040 && device_id <= 0x005F) return I915_GEN5;
    if (device_id >= 0x2A00 && device_id <= 0x2FFF) return I915_GEN4;
    return I915_GEN_UNKNOWN;
}

/* -------------------------------------------------------------------------- */
/* Register definitions                                                       */
/* -------------------------------------------------------------------------- */

/* VGA control - used to disable VGA plane during takeover. */
#define I915_VGA_CONTROL            0x41000
#define VGA_CONTROL_VGA_DISPLAY_DISABLE (1u << 31)

/* Legacy pipe A timing registers (Gen4-7). */
#define I915_HTOTAL_A               0x60000
#define I915_HBLANK_A               0x60004
#define I915_HSYNC_A                0x60008
#define I915_VTOTAL_A               0x6000C
#define I915_VBLANK_A               0x60010
#define I915_VSYNC_A                0x60014
#define I915_PIPEASRC               0x6001C

#define I915_PIPEACONF              0x70008
#define I915_PIPEACONF_ENABLE       (1u << 31)
#define I915_PIPEACONF_STATE        (1u << 30)

#define I915_PIPEASTAT              0x70024
#define I915_PIPE_VBLANK_STATUS     (1u << 1)
#define I915_PIPE_VSYNC_STATUS      (1u << 9)

/* Legacy display plane A registers. */
#define I915_DSPACNTR               0x70180
#define I915_DSPACNTR_ENABLE        (1u << 31)
#define I915_DSPACNTR_GAMMA         (1u << 30)
#define I915_DSPACNTR_FMT_MASK      (0xFu << 26)
#define I915_DSPACNTR_FMT_8BPP      (0x2u << 26)
#define I915_DSPACNTR_FMT_16BPP     (0x5u << 26) /* BGR565 */
#define I915_DSPACNTR_FMT_32BPP     (0x6u << 26) /* xRGB8888 */
#define I915_DSPABASE               0x70184
#define I915_DSPASTRIDE             0x70188
#define I915_DSPASIZE               0x70190
#define I915_DSPASURF               0x7019C

/* Legacy DPLL/FP registers (pipe A). */
#define I915_DPLL_A                 0x06014
#define I915_DPLL_VCO_ENABLE        (1u << 31)
#define I915_DPLL_P1_FORCE_DIV2     (1u << 23)
#define I915_DPLL_P2_SHIFT          24 /* not used; keep simple */
#define I915_DPLL_MODE_DAC_SERIAL   (1u << 16)
#define I915_DPLL_P1_SHIFT          16
#define I915_DPLL_P1_MASK           (0xFFu << 16)
#define I915_DPLL_POST_DIV_SHIFT    16
#define I915_FP0_A                  0x06040
#define I915_FP1_A                  0x06044

/* Gen8+ pipe/plane registers (pipe A / plane 1). */
#define I915_GEN8_PIPEACONF         0x70008
#define I915_GEN8_PIPE_MISC_A       0x70030
#define I915_GEN8_CDCLK_CTL         0x46000

#define I915_PLANE_CTL_1_A          0x70180
#define I915_PLANE_CTL_ENABLE       (1u << 31)
#define I915_PLANE_CTL_FORMAT_MASK  (0xFu << 24)
#define I915_PLANE_CTL_XRGB_8888    (0x4u << 24)
#define I915_PLANE_CTL_RGB_565      (0x1u << 24)
#define I915_PLANE_CTL_INDEXED      (0xCu << 24)

#define I915_PLANE_STRIDE_1_A       0x70188
#define I915_PLANE_POS_1_A          0x7018C
#define I915_PLANE_SIZE_1_A         0x70190
#define I915_PLANE_SURF_1_A         0x7019C

/* Gen8+ pipe timing base: pipe A still uses 0x60000 offsets in most docs,
 * the prompt mentions pipe A base 0x68000 for modern path - keep a note and
 * use the standard pipe A timing offsets for re-arm while preserving PLL. */
#define I915_GEN8_HTOTAL_A          0x60000
#define I915_GEN8_HBLANK_A          0x60004
#define I915_GEN8_HSYNC_A           0x60008
#define I915_GEN8_VTOTAL_A          0x6000C
#define I915_GEN8_VBLANK_A          0x60010
#define I915_GEN8_VSYNC_A           0x60014
#define I915_GEN8_PIPEASRC          0x6001C

/* -------------------------------------------------------------------------- */
/* Driver state                                                               */
/* -------------------------------------------------------------------------- */

struct i915_state {
    struct pci_device *pdev;
    const struct i915_device_id *id;
    enum i915_gen gen;
    volatile void *mmio;
    u64 mmio_phys;
    u64 mmio_size;
    int ready;
    struct graphics_mode mode;
};

static struct i915_state g_i915;

static u32 i915_read(u32 reg)
{
    return mmio_read32(g_i915.mmio, reg);
}

static void i915_write(u32 reg, u32 value)
{
    mmio_write32((volatile void *)g_i915.mmio, reg, value);
}

static u32 i915_pipeconf_reg(void)
{
    return (g_i915.gen >= I915_GEN8) ? I915_GEN8_PIPEACONF : I915_PIPEACONF;
}

/* -------------------------------------------------------------------------- */
/* Timing / PLL helpers                                                       */
/* -------------------------------------------------------------------------- */

struct i915_timings {
    u32 hactive, htotal, hblank_start, hblank_end, hsync_start, hsync_end;
    u32 vactive, vtotal, vblank_start, vblank_end, vsync_start, vsync_end;
    u32 pixel_clock_khz;
};

/*
 * Derive conservative CRTC timings from the inherited framebuffer mode.
 *
 * GRUB/GOP gives us width/height/pitch/bpp but no explicit EDID timings.
 * We synthesize a simple CVT-like blanking layout and estimate pixel clock
 * from pitch/bpp and a 60Hz refresh target.  This is only used for legacy
 * DPLL programming; the Gen8+ path preserves GOP PLL setup.
 */
static int i915_build_timings(const struct graphics_mode *mode,
                              struct i915_timings *t)
{
    if (!mode || !mode->width || !mode->height || !mode->pitch || !mode->bpp)
        return 0;

    u32 bpp_bytes = mode->bpp / 8;
    if (bpp_bytes == 0)
        return 0;

    memset(t, 0, sizeof(*t));
    t->hactive = mode->width;
    t->vactive = mode->height;

    /* Conservative blanking: 20% horizontal, 5% vertical, minimum guard bands. */
    u32 hblank = t->hactive / 5;
    if (hblank < 160) hblank = 160;
    u32 hsync = 32;
    u32 hfront = 16;
    u32 hback = hblank - hsync - hfront;
    if (hback < 48) { hback = 48; hblank = hfront + hsync + hback; }

    u32 vblank = t->vactive / 20;
    if (vblank < 20) vblank = 20;
    u32 vsync = 3;
    u32 vfront = 1;
    u32 vback = vblank - vsync - vfront;
    if (vback < 10) { vback = 10; vblank = vfront + vsync + vback; }

    t->htotal = t->hactive + hblank;
    t->vtotal = t->vactive + vblank;

    t->hblank_start = t->hactive;
    t->hblank_end = t->htotal;
    t->hsync_start = t->hactive + hfront;
    t->hsync_end = t->hsync_start + hsync;

    t->vblank_start = t->vactive;
    t->vblank_end = t->vtotal;
    t->vsync_start = t->vactive + vfront;
    t->vsync_end = t->vsync_start + vsync;

    /* Estimate pixel clock: pixels per line * lines * refresh / 1000. */
    u32 refresh = 60;
    u64 pclk = (u64)t->htotal * (u64)t->vtotal * (u64)refresh;
    t->pixel_clock_khz = (u32)(pclk / 1000ull);

    /* Pitch-based sanity: at least width*bpp bytes must fit in pitch. */
    if (mode->pitch < t->hactive * bpp_bytes)
        return 0;
    return 1;
}

/*
 * Legacy DPLL/FP calculation.
 *
 * This is intentionally simplified.  Real i915 PLL programming depends on
 * reference clock (usually 96MHz on Gen4/5, 120MHz on some platforms), VCO
 * limits, and panel/link constraints.  We search for a reasonable divisor pair
 * around a 96MHz reference.  If no good pair is found, caller should preserve
 * the GOP-programmed PLL.
 */
struct i915_dpll_values {
    u32 dpll;
    u32 fp0;
    u32 fp1;
    int ok;
};

static u32 i915_fp(u32 m1, u32 m2, u32 n)
{
    return ((n & 0x3Fu) << 16) | ((m1 & 0x3Fu) << 8) | (m2 & 0x3Fu);
}

static struct i915_dpll_values i915_calc_dpll(u32 pixel_clock_khz)
{
    struct i915_dpll_values v;
    memset(&v, 0, sizeof(v));

    const u32 ref_khz = 96000; /* common non-SSC reference */
    u32 best_err = ~0u;

    for (u32 n = 2; n <= 6; n++) {
        for (u32 m1 = 10; m1 <= 20; m1++) {
            for (u32 m2 = 5; m2 <= 9; m2++) {
                u32 m = 5 * (m1 + 2) + (m2 + 2);
                u32 vco = (ref_khz * m) / (n + 2);
                if (vco < 1400000 || vco > 2800000)
                    continue;

                /* p1 divisor 1..8, p2 divisor 10 or 5 (encoded as DAC/serial). */
                for (u32 p1 = 2; p1 <= 8; p1++) {
                    for (u32 p2div = 0; p2div < 2; p2div++) {
                        u32 p2 = p2div ? 5 : 10;
                        u32 p = p1 * p2;
                        u32 pclk = vco / p;
                        u32 err = (pclk > pixel_clock_khz) ? (pclk - pixel_clock_khz)
                                                          : (pixel_clock_khz - pclk);
                        if (err < best_err) {
                            best_err = err;
                            u32 fp = i915_fp(m1, m2, n);
                            /* Do not set DAC_SERIAL here: bit 16 is part of
                             * the P1 field on Gen4/5 and would corrupt it. */
                            u32 dpll = I915_DPLL_VCO_ENABLE;
                            /* P1 encoding: bits 16-21 for many gens; use simple field. */
                            dpll |= ((p1 - 2) & 0x3Fu) << 16;
                            if (p2 == 5)
                                dpll |= (1u << 24); /* DPLL_P2_5 for legacy */
                            else
                                dpll |= (2u << 24); /* DPLL_P2_10 */
                            v.dpll = dpll;
                            v.fp0 = fp;
                            v.fp1 = fp;
                            v.ok = 1;
                        }
                    }
                }
            }
        }
    }

    /* Accept within 1% - otherwise keep GOP PLL. */
    if (v.ok) {
        u32 tol = pixel_clock_khz / 100;
        if (best_err > tol)
            v.ok = 0;
    }

    return v;
}

/* -------------------------------------------------------------------------- */
/* Modeset                                                                    */
/* -------------------------------------------------------------------------- */

static int i915_plane_format(const struct graphics_mode *mode, u32 *legacy_fmt,
                             u32 *gen8_fmt)
{
    if (mode->bpp == 32) {
        *legacy_fmt = I915_DSPACNTR_FMT_32BPP;
        *gen8_fmt = I915_PLANE_CTL_XRGB_8888;
        return 1;
    }
    if (mode->bpp == 16) {
        *legacy_fmt = I915_DSPACNTR_FMT_16BPP;
        *gen8_fmt = I915_PLANE_CTL_RGB_565; /* SKL format 1 = RGB565 */
        return 1;
    }
    if (mode->bpp == 8) {
        *legacy_fmt = I915_DSPACNTR_FMT_8BPP;
        *gen8_fmt = I915_PLANE_CTL_INDEXED;
        return 1;
    }
    return 0;
}

static int i915_wait_pipe_off(void)
{
    u32 conf = i915_pipeconf_reg();
    /* Wait for pipe state to clear after disabling. */
    for (u32 i = 0; i < 100; i++) {
        u32 v = i915_read(conf);
        if (!(v & I915_PIPEACONF_STATE))
            return 1;
        i915_delay_ms(1);
    }
    return !(i915_read(conf) & I915_PIPEACONF_STATE);
}

static int i915_wait_vblank(void)
{
    /* Poll for vblank status bit toggle/set; bounded. */
    for (u32 i = 0; i < 50; i++) {
        u32 st = i915_read(I915_PIPEASTAT);
        if (st & I915_PIPE_VBLANK_STATUS)
            return 1;
        i915_delay_ms(1);
    }
    return 0;
}

static int i915_modeset_legacy(const struct graphics_mode *mode)
{
    struct i915_timings t;
    u32 legacy_fmt = 0, gen8_fmt = 0;

    if (!i915_build_timings(mode, &t))
        return 0;
    if (!i915_plane_format(mode, &legacy_fmt, &gen8_fmt))
        return 0;
    if (mode->address > 0xFFFFFFFFull) {
        klog(I915_LOG, "scanout address above 4G not supported by legacy path");
        return 0;
    }

    u32 stride = mode->pitch;
    u32 base = (u32)mode->address;

    /* Disable VGA plane to avoid VGA memory arbitration interfering. */
    i915_write(I915_VGA_CONTROL, VGA_CONTROL_VGA_DISPLAY_DISABLE);
    (void)i915_read(I915_VGA_CONTROL);

    /* Disable plane first, then pipe.  This is the safest ordered sequence. */
    u32 dspcntr = i915_read(I915_DSPACNTR);
    i915_write(I915_DSPACNTR, dspcntr & ~I915_DSPACNTR_ENABLE);
    i915_write(I915_DSPABASE, base); /* posting read/write to latch disable */
    (void)i915_read(I915_DSPACNTR);

    i915_wait_vblank();

    u32 pipeconf = i915_read(I915_PIPEACONF);
    if (pipeconf & I915_PIPEACONF_ENABLE) {
        i915_write(I915_PIPEACONF, pipeconf & ~I915_PIPEACONF_ENABLE);
        (void)i915_read(I915_PIPEACONF);
        if (!i915_wait_pipe_off()) {
            klog(I915_LOG, "pipe A did not disable within timeout, keeping GOP state");
            /* Try to re-enable plane with current base as a best-effort restore. */
            i915_write(I915_DSPASURF, base);
            i915_write(I915_DSPACNTR, dspcntr);
            return 0;
        }
    }

    /* Program DPLL/FP if we can compute a sane value; otherwise preserve GOP. */
    struct i915_dpll_values dpll = i915_calc_dpll(t.pixel_clock_khz);
    /* Haswell/Valley View use a different PLL tree (WRPLL/LSPLL), and a
     * guessed generation has no trustworthy register encoding.  Only touch
     * the classic DPLL on positively identified Gen4-6 parts; newer parts
     * keep the GOP-programmed clocks. */
    if (dpll.ok && g_i915.id && g_i915.gen <= I915_GEN6) {
        i915_write(I915_FP0_A, dpll.fp0);
        i915_write(I915_FP1_A, dpll.fp1);
        i915_write(I915_DPLL_A, dpll.dpll & ~I915_DPLL_VCO_ENABLE);
        (void)i915_read(I915_DPLL_A);
        i915_delay_us(150);
        i915_write(I915_DPLL_A, dpll.dpll);
        (void)i915_read(I915_DPLL_A);
        i915_delay_us(150);
        klog(I915_LOG, "legacy DPLL programmed for ~%u kHz", t.pixel_clock_khz);
    } else {
        klog(I915_LOG, "keeping GOP DPLL (no conservative match for %u kHz)",
             t.pixel_clock_khz);
    }

    /* Program pipe timings.  Register format: (end-1)<<16 | (start-1). */
    i915_write(I915_HTOTAL_A, ((t.htotal - 1) << 16) | (t.hactive - 1));
    i915_write(I915_HBLANK_A, ((t.hblank_end - 1) << 16) | (t.hblank_start - 1));
    i915_write(I915_HSYNC_A,  ((t.hsync_end - 1) << 16) | (t.hsync_start - 1));
    i915_write(I915_VTOTAL_A, ((t.vtotal - 1) << 16) | (t.vactive - 1));
    i915_write(I915_VBLANK_A, ((t.vblank_end - 1) << 16) | (t.vblank_start - 1));
    i915_write(I915_VSYNC_A,  ((t.vsync_end - 1) << 16) | (t.vsync_start - 1));
    i915_write(I915_PIPEASRC, ((t.hactive - 1) << 16) | (t.vactive - 1));

    /* Program plane.  Stride must be aligned; GOP pitch is usually suitable. */
    i915_write(I915_DSPASTRIDE, stride);
    i915_write(I915_DSPASIZE, ((mode->height - 1) << 16) | (mode->width - 1));

    u32 new_dspcntr = I915_DSPACNTR_ENABLE | I915_DSPACNTR_GAMMA | legacy_fmt;
    i915_write(I915_DSPACNTR, new_dspcntr);
    i915_write(I915_DSPABASE, base);
    (void)i915_read(I915_DSPABASE);

    /* Enable pipe. */
    pipeconf = i915_read(I915_PIPEACONF);
    i915_write(I915_PIPEACONF, pipeconf | I915_PIPEACONF_ENABLE);
    (void)i915_read(I915_PIPEACONF);

    /* Wait for pipe to become active. */
    if (!i915_poll_eq(g_i915.mmio, I915_PIPEACONF, I915_PIPEACONF_STATE,
                      I915_PIPEACONF_STATE, 100)) {
        klog(I915_LOG, "pipe A enable timeout, scanout may be inactive");
        return 0;
    }

    /* Arm surface.  DSPASURF triggers the plane update on modern behavior;
     * DSPABASE write above also arms on older hardware. */
    i915_write(I915_DSPASURF, base);
    (void)i915_read(I915_DSPASURF);

    klog(I915_LOG, "legacy pipe A programmed: %ux%u pitch=%u bpp=%u base=%p",
         mode->width, mode->height, mode->pitch, mode->bpp, (void *)(uptr)base);
    return 1;
}

static int i915_modeset_gen8(const struct graphics_mode *mode)
{
    u32 legacy_fmt = 0, gen8_fmt = 0;
    if (!i915_plane_format(mode, &legacy_fmt, &gen8_fmt))
        return 0;
    if (mode->address > 0xFFFFFFFFull) {
        klog(I915_LOG, "scanout address above 4G not supported");
        return 0;
    }

    /*
     * Gen8+ (BDW/SKL+) has universal planes and a more complex clocking tree
     * (CDCLK, DPLL, DDI).  GOP/UEFI has already programmed a working path.
     * We preserve GOP PLL/CDCLK setup and only re-arm pipe A / plane 1 A to
     * scan out the inherited framebuffer.  This is the least risky handoff.
     */
    u32 base = (u32)mode->address;
    u32 stride = mode->pitch;
    (void)legacy_fmt;

    /* Read CDCLK_CTL for diagnostics; do not modify it. */
    u32 cdclk = i915_read(I915_GEN8_CDCLK_CTL);
    klog(I915_LOG, "Gen8+ preserving GOP PLL/CDCLK (CDCLK_CTL=%08x)", cdclk);

    /* Disable VGA plane. */
    i915_write(I915_VGA_CONTROL, VGA_CONTROL_VGA_DISPLAY_DISABLE);
    (void)i915_read(I915_VGA_CONTROL);

    /* Re-arm universal plane 1 A.  Disable, program, enable. */
    u32 plane_ctl = i915_read(I915_PLANE_CTL_1_A);
    i915_write(I915_PLANE_CTL_1_A, plane_ctl & ~I915_PLANE_CTL_ENABLE);
    i915_write(I915_PLANE_SURF_1_A, base);
    (void)i915_read(I915_PLANE_CTL_1_A);
    i915_wait_vblank();

    /* Program plane geometry.  POS is 0,0; SIZE and STRIDE are in pixels/bytes
     * per the universal plane format.  STRIDE is in 64-byte units on some gens,
     * but on BDW/SKL universal planes the stride register expects line stride;
     * we write pitch bytes and rely on GOP-compatible alignment. */
    i915_write(I915_PLANE_POS_1_A, 0);
    i915_write(I915_PLANE_SIZE_1_A, ((mode->height - 1) << 16) | (mode->width - 1));
    i915_write(I915_PLANE_STRIDE_1_A, stride);

    u32 new_ctl = I915_PLANE_CTL_ENABLE | gen8_fmt;
    i915_write(I915_PLANE_CTL_1_A, new_ctl);
    i915_write(I915_PLANE_SURF_1_A, base);
    (void)i915_read(I915_PLANE_SURF_1_A);

    /* Ensure pipe A is enabled (GOP should have it enabled). */
    u32 pipeconf = i915_read(I915_GEN8_PIPEACONF);
    if (!(pipeconf & I915_PIPEACONF_ENABLE)) {
        klog(I915_LOG, "pipe A disabled under GOP; refusing to force-enable on Gen8+");
        /* Best-effort: leave plane armed but report failure so caller keeps SW. */
        return 0;
    }

    klog(I915_LOG, "Gen8+ pipe A/plane 1 re-armed: %ux%u pitch=%u bpp=%u base=%p",
         mode->width, mode->height, mode->pitch, mode->bpp, (void *)(uptr)base);
    return 1;
}

static int i915_hw_modeset(const struct graphics_mode *mode)
{
    if (!g_i915.mmio || !mode)
        return 0;

    if (g_i915.gen >= I915_GEN8)
        return i915_modeset_gen8(mode);

    if (g_i915.gen >= I915_GEN4)
        return i915_modeset_legacy(mode);

    klog(I915_LOG, "unsupported generation, preserving GOP state");
    return 0;
}

/* -------------------------------------------------------------------------- */
/* graphics_ops                                                               */
/* -------------------------------------------------------------------------- */

static int i915_ops_init(const struct graphics_mode *mode)
{
    if (!mode)
        return 0;

    g_i915.mode = *mode;
    g_i915.ready = 0;

    if (!i915_hw_modeset(mode)) {
        klog(I915_LOG, "hardware modeset failed; GOP state preserved");
        return 0;
    }

    g_i915.ready = 1;
    return 1;
}

static void i915_ops_deinit(void)
{
    g_i915.ready = 0;
}

static int i915_ops_ready(void)
{
    return g_i915.ready && gfx_sw_ops.ready ? gfx_sw_ops.ready() : 0;
}

static u32 i915_ops_width(void)
{
    return gfx_sw_ops.width ? gfx_sw_ops.width() : g_i915.mode.width;
}

static u32 i915_ops_height(void)
{
    return gfx_sw_ops.height ? gfx_sw_ops.height() : g_i915.mode.height;
}

static void i915_ops_putpixel(u32 x, u32 y, u32 color)
{
    if (gfx_sw_ops.putpixel)
        gfx_sw_ops.putpixel(x, y, color);
}

static void i915_ops_putpixels(u32 x, u32 y, const u32 *pixels, u32 count)
{
    if (gfx_sw_ops.putpixels)
        gfx_sw_ops.putpixels(x, y, pixels, count);
}

static void i915_ops_fill_rect(u32 x, u32 y, u32 w, u32 h, u32 color)
{
    if (gfx_sw_ops.fill_rect)
        gfx_sw_ops.fill_rect(x, y, w, h, color);
}

static void i915_ops_clear(u32 color)
{
    if (gfx_sw_ops.clear)
        gfx_sw_ops.clear(color);
}

static void i915_ops_flush(void)
{
    if (gfx_sw_ops.flush)
        gfx_sw_ops.flush();
}

static void i915_ops_scroll_up(u32 lines)
{
    if (gfx_sw_ops.scroll_up)
        gfx_sw_ops.scroll_up(lines);
}

static void i915_ops_rect(u32 x, u32 y, u32 w, u32 h, u32 color)
{
    if (gfx_sw_ops.rect)
        gfx_sw_ops.rect(x, y, w, h, color);
}

static const struct graphics_ops i915_ops = {
    .name      = "intel i915",
    .init      = i915_ops_init,
    .deinit    = i915_ops_deinit,
    .ready     = i915_ops_ready,
    .width     = i915_ops_width,
    .height    = i915_ops_height,
    .putpixel  = i915_ops_putpixel,
    .putpixels = i915_ops_putpixels,
    .fill_rect = i915_ops_fill_rect,
    .clear     = i915_ops_clear,
    .flush     = i915_ops_flush,
    .scroll_up = i915_ops_scroll_up,
    .rect      = i915_ops_rect,
};

/* -------------------------------------------------------------------------- */
/* Public init                                                                */
/* -------------------------------------------------------------------------- */

static struct pci_device *i915_find_device(void)
{
    int count = pci_device_count();
    struct pci_device *fallback = (struct pci_device *)0;

    for (int i = 0; i < count; i++) {
        struct pci_device *pdev = pci_get_device(i);
        if (!pdev || !pdev->present)
            continue;
        if (pdev->vendor_id != PCI_VENDOR_INTEL)
            continue;
        if (pdev->class_code != PCI_CLASS_DISPLAY)
            continue;
        if (pdev->subclass != 0x00) /* VGA compatible display */
            continue;

        const struct i915_device_id *id = i915_lookup(pdev->device_id);
        if (id)
            return pdev;
        if (!fallback)
            fallback = pdev;
    }

    return fallback;
}

int i915_init(void)
{
    if (g_i915.ready) {
        klog(I915_LOG, "already initialized");
        return 1;
    }

    const struct graphics_mode *mode = graphics_mode();
    if (!mode) {
        klog(I915_LOG, "no GOP/VBE handoff mode; keeping software framebuffer");
        return 0;
    }

    struct pci_device *pdev = i915_find_device();
    if (!pdev) {
        klog(I915_LOG, "no supported Intel display controller found");
        return 0;
    }

    const struct i915_device_id *id = i915_lookup(pdev->device_id);
    enum i915_gen gen = id ? id->gen : i915_guess_gen(pdev->device_id);
    if (gen == I915_GEN_UNKNOWN) {
        klog(I915_LOG, "Intel GPU %04x:%04x not in supported generation table",
             pdev->vendor_id, pdev->device_id);
        return 0;
    }

    u32 bar0 = pdev->bar[0];
    if (bar0 == 0 || bar0 == 0xFFFFFFFFu) {
        klog(I915_LOG, "BAR0 invalid on %02x:%02x.%u", pdev->bus, pdev->dev, pdev->func);
        return 0;
    }
    if (bar0 & 0x1) {
        klog(I915_LOG, "BAR0 is I/O space, expected MMIO");
        return 0;
    }

    u64 mmio_phys = (u64)(bar0 & ~0xFu);
    u32 bar_type = (bar0 >> 1) & 0x3;
    if (bar_type == 0x2) { /* 64-bit BAR */
        u64 hi = (u64)pdev->bar[1];
        mmio_phys |= (hi << 32);
    }

    if (mmio_phys == 0) {
        klog(I915_LOG, "BAR0 physical address is zero");
        return 0;
    }

    /* Enable PCI memory decode and bus mastering before touching MMIO. */
    i915_pci_enable_bus_master_mem(pdev);
    u32 cmd = pci_config_read(pdev->bus, pdev->dev, pdev->func, PCI_COMMAND);
    if (!(cmd & PCI_COMMAND_MEM_SPACE)) {
        klog(I915_LOG, "PCI memory decode not enabled (cmd=%04x)", cmd & 0xFFFF);
        return 0;
    }

    /*
     * Map 2MB of MMIO.  Display registers used by this driver (pipe/plane/DPLL/
     * VGA/CDCLK) live well within the first 512KB-2MB on supported generations.
     */
    u64 mmio_size = 0x200000;
    volatile void *mmio = mmio_map_uc(mmio_phys, mmio_size);
    if (!mmio) {
        klog(I915_LOG, "failed to map MMIO at %p", (void *)(uptr)mmio_phys);
        return 0;
    }

    /*
     * Validate MMIO by reading a known register.  VGA0 / display ID registers
     * vary; a read of PIPEACONF returning all-ones is a strong sign of bad
     * mapping/decode.  Also read DSPACNTR as a sanity check.
     */
    u32 pipeconf = mmio_read32(mmio, I915_PIPEACONF);
    u32 dspcntr = mmio_read32(mmio, I915_DSPACNTR);
    if (pipeconf == 0xFFFFFFFFu && dspcntr == 0xFFFFFFFFu) {
        klog(I915_LOG, "MMIO reads returned 0xFFFFFFFF; BAR0 mapping invalid");
        return 0;
    }

    g_i915.pdev = pdev;
    g_i915.id = id;
    g_i915.gen = gen;
    g_i915.mmio = mmio;
    g_i915.mmio_phys = mmio_phys;
    g_i915.mmio_size = mmio_size;
    g_i915.ready = 0;

    klog(I915_LOG, "found Intel %s (%04x:%04x) gen=%u at %02x:%02x.%u BAR0=%p",
         id ? id->name : "unknown Intel display",
         pdev->vendor_id, pdev->device_id, (u32)gen,
         pdev->bus, pdev->dev, pdev->func, (void *)(uptr)mmio_phys);
    klog(I915_LOG, "GOP handoff mode: %ux%u pitch=%u bpp=%u addr=%p",
         mode->width, mode->height, mode->pitch, mode->bpp,
         (void *)(uptr)mode->address);

    if (!graphics_attach_native(&i915_ops)) {
        klog(I915_LOG, "native attachment rejected; keeping software framebuffer");
        g_i915.mmio = (volatile void *)0;
        return 0;
    }

    return 1;
}
