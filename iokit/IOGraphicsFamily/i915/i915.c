#include "IOGraphicsFamily/i915/i915.h"
#include "IOGraphicsFamily/graphics.h"
#include "IOGraphicsFamily/edid/edid.h"
#include <kernel.config>
#include "IOPCIFamily/pci.h"
#include "mmio.h"
#include "klog.h"
#include "types.h"
#include "string.h"
#include "pmm.h"
#include "paging.h"

#define I915_LOG "i915"

/*
 * Build options (normally from kernel.config):
 *   I915_DEBUG          1 = dump plane/pipe registers
 *   I915_EDID           1 = read EDID over GMBUS and log the preferred mode
 *   I915_EDID_MODESET   1 = actually switch to the EDID mode (experimental).
 *                       Off by default: the PLLs are not reprogrammed and a
 *                       new framebuffer would need GGTT mappings.  When on,
 *                       only modes that fit inside the GOP framebuffer are
 *                       used, so the existing GGTT mapping stays valid.
 */
#ifndef I915_DEBUG
#define I915_DEBUG 0
#endif
#ifndef I915_EDID
#define I915_EDID 0
#endif
#ifndef I915_EDID_MODESET
#define I915_EDID_MODESET 1
#endif
#define I915_DO_MODESET (I915_EDID == 1 && I915_EDID_MODESET == 1)

#define PCI_COMMAND_MEM_SPACE   (1u << 1)
#define PCI_COMMAND_BUS_MASTER  (1u << 2)

/* DDC over GMBUS.  Gen3..gen9 GMCH display uses 0x5100; some platforms move
 * the south display engine to 0xc5100.  Both are tried when reading EDID.
 * Gen2 (830/845/855/865) has no GMBUS (Linux bit-bangs GPIO there). */
#define I915_GMBUS_RATE_100KHZ   (0u << 8)
#define I915_GMBUS_PORT_VGADDC   2u
#define I915_GMBUS_SW_RDY        (1u << 30)
#define I915_GMBUS_HW_RDY        (1u << 11)
#define I915_GMBUS_CYCLE_NI_STOP (5u << 25)
#define I915_GMBUS_CYCLE_STOP    (4u << 25)
#define I915_GMBUS_BYTE_SHIFT    16
#define I915_GMBUS_SLAVE_SHIFT   1
#define I915_DDC_SLAVE_ADDR      0x50u

static void i915_pci_enable_bus_master_mem(struct pci_device *pdev)
{
    u32 cmd = pci_config_read(pdev->bus, pdev->dev, pdev->func, PCI_COMMAND) & 0xFFFFu;
    cmd |= PCI_COMMAND_MEM_SPACE | PCI_COMMAND_BUS_MASTER;
    pci_config_write(pdev->bus, pdev->dev, pdev->func, PCI_COMMAND, cmd);
}

enum i915_gen {
    I915_GEN_UNKNOWN = 0,
    I915_GEN2 = 2,   /* 830M, 845G, 855GM, 865G */
    I915_GEN3 = 3,   /* 915, 945, G33/Q33/Q35, Pineview */
    I915_GEN4 = 4,   /* 965, GM45, G45 */
    I915_GEN5 = 5,
    I915_GEN6 = 6,
    I915_GEN7 = 7,   /* Ivy Bridge, Haswell */
    I915_GEN8 = 8,
    I915_GEN9 = 9,
};

struct i915_device_id {
    u16 device_id;
    enum i915_gen gen;
    const char *name;
};

static const struct i915_device_id i915_ids[] = {
    /* Gen2 */
    { 0x3577, I915_GEN2, "830M"  },
    { 0x2562, I915_GEN2, "845G"  },
    { 0x3582, I915_GEN2, "855GM" },
    { 0x2572, I915_GEN2, "865G"  },

    /* Gen3 */
    { 0x2582, I915_GEN3, "915G"   },
    { 0x258A, I915_GEN3, "E7221"  },
    { 0x2592, I915_GEN3, "915GM"  },
    { 0x2772, I915_GEN3, "945G"   },
    { 0x27A2, I915_GEN3, "945GM"  },
    { 0x27AE, I915_GEN3, "945GME" },
    { 0x29B2, I915_GEN3, "Q35"    },
    { 0x29C2, I915_GEN3, "G33"    },
    { 0x29D2, I915_GEN3, "Q33"    },
    { 0xA001, I915_GEN3, "Pineview G" },
    { 0xA011, I915_GEN3, "Pineview M" },

    /* Gen4: 965 family */
    { 0x2972, I915_GEN4, "946GZ"  },
    { 0x2982, I915_GEN4, "G35"    },
    { 0x2992, I915_GEN4, "Q965"   },
    { 0x29A2, I915_GEN4, "G965"   },
    { 0x2A02, I915_GEN4, "GM965"  },
    { 0x2A12, I915_GEN4, "GME965" },

    /* Gen4: G4x family */
    { 0x2A42, I915_GEN4, "GM45" },
    { 0x2A43, I915_GEN4, "GM45" },
    { 0x2E02, I915_GEN4, "IGD"  },
    { 0x2E12, I915_GEN4, "G45"  },
    { 0x2E22, I915_GEN4, "G41"  },
    { 0x2E32, I915_GEN4, "G41"  },
    { 0x2E42, I915_GEN4, "B43"  },
    { 0x2E92, I915_GEN4, "B43"  },

    { 0x0042, I915_GEN5, "Ironlake Desktop" },
    { 0x0046, I915_GEN5, "Ironlake Mobile"  },

    { 0x0102, I915_GEN6, "Sandy Bridge Desktop" },
    { 0x0106, I915_GEN6, "Sandy Bridge Mobile"  },
    { 0x010A, I915_GEN6, "Sandy Bridge Server"  },
    { 0x0112, I915_GEN6, "Sandy Bridge GT2 Desktop" },
    { 0x0116, I915_GEN6, "Sandy Bridge GT2 Mobile"  },
    { 0x0122, I915_GEN6, "Sandy Bridge GT2 Desktop" },
    { 0x0126, I915_GEN6, "Sandy Bridge GT2 Mobile"  },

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

    { 0x1606, I915_GEN8, "Broadwell ULT GT1" },
    { 0x1616, I915_GEN8, "Broadwell ULT GT2" },
    { 0x161E, I915_GEN8, "Broadwell ULX GT2" },
    { 0x1626, I915_GEN8, "Broadwell ULT GT3" },
    { 0x162B, I915_GEN8, "Broadwell Iris" },
    { 0x1622, I915_GEN8, "Broadwell GT3" },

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

/*
 * Fallback for IDs missing from the table.  Ranges must not overlap: the old
 * 0x1900..0x9FFF "gen9" range swallowed every gen2-gen4 part (945G = 0x2772
 * was treated as gen9), which made the driver read registers that do not
 * exist on those chips.  Keep gen9 last and tightly bounded.
 */
static enum i915_gen i915_guess_gen(u16 id)
{
    if (id == 0x3577 || id == 0x2562 || id == 0x3582 || id == 0x2572)
        return I915_GEN2;
    if ((id >= 0x2580 && id <= 0x25FF) || (id >= 0x2770 && id <= 0x27FF) ||
        (id >= 0x29B0 && id <= 0x29DF) || id == 0xA001 || id == 0xA011)
        return I915_GEN3;
    if ((id >= 0x2970 && id <= 0x29AF) || (id >= 0x2A00 && id <= 0x2FFF))
        return I915_GEN4;
    if (id >= 0x0040 && id <= 0x005F)
        return I915_GEN5;
    if (id >= 0x0100 && id <= 0x01FF)
        return I915_GEN6;
    if ((id >= 0x0150 && id <= 0x016F) || (id >= 0x0400 && id <= 0x0FFF))
        return I915_GEN7;
    if (id >= 0x1600 && id <= 0x163F)
        return I915_GEN8;
    if ((id >= 0x1900 && id <= 0x19FF) || (id >= 0x5900 && id <= 0x59FF) ||
        (id >= 0x3E00 && id <= 0x3EFF) || (id >= 0x9B00 && id <= 0x9BFF))
        return I915_GEN9;
    return I915_GEN_UNKNOWN;
}

#define I915_VGA_CONTROL            0x41000
#define VGA_CONTROL_VGA_DISPLAY_DISABLE (1u << 31)

#define I915_PIPEACONF              0x70008
#define I915_PIPEACONF_ENABLE       (1u << 31)
#define I915_PIPEACONF_STATE        (1u << 30)   /* gen4+; DOUBLE_WIDE on gen2/3 */

#define I915_DSPACNTR               0x70180
#define I915_DSPACNTR_ENABLE        (1u << 31)
#define I915_DSPACNTR_TILED         (1u << 10)   /* gen4+ only */
#define I915_DSPACNTR_SEL_PIPE      (1u << 24)   /* pre-G4x: plane -> pipe select */
#define I915_DSPACNTR_FMT_MASK      (0xFu << 26)
#define I915_DSPACNTR_FMT_8BPP      (0x2u << 26)
#define I915_DSPACNTR_FMT_16BPP     (0x5u << 26)
#define I915_DSPACNTR_FMT_32BPP     (0x6u << 26)

#define I915_PLANE_CTL_ENABLE       (1u << 31)
#define I915_PLANE_CTL_FORMAT_MASK  (0xFu << 24)
#define I915_PLANE_CTL_TILED_MASK   (0x7u << 10)
#define I915_PLANE_CTL_ROT_MASK     (0x3u)
#define I915_PLANE_CTL_INDEXED      (0x0u << 24)
#define I915_PLANE_CTL_XRGB_8888    (0x4u << 24)
#define I915_PLANE_CTL_RGB_565      (0xEu << 24)

#define I915_PIPEASRC               0x6001C

struct i915_state {
    struct pci_device *pdev;
    const struct i915_device_id *id;
    enum i915_gen gen;
    u16 device_id;
    volatile void *mmio;
    u64 mmio_phys;
    u64 mmio_size;
    u64 aperture_phys;   /* GMADR; 0 if unknown */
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

/* ---- per-generation register layout helpers ----------------------------- */

/* Legacy (pre-SKL) display planes A/B/C are 0x1000 apart: 0x70180, 0x71180,
 * 0x72180.  SKL+ primary/sprite planes of pipe N start at 0x70180 + N*0x1000
 * and are 0x100 apart. */
static u32 i915_plane_base(u32 pipe, u32 plane)
{
    if (g_i915.gen >= I915_GEN9)
        return 0x70180u + pipe * 0x1000u + plane * 0x100u;
    return 0x70180u + plane * 0x1000u;
}

/* Surface address register inside a plane block.
 * gen4+ : DSPSURF   (+0x1C), DSPLINOFF (+0x04) is a separate linear offset.
 * gen2/3: DSPADDR   (+0x04) is the only base register; there is no DSPSURF. */
static u32 i915_surf_off(void)
{
    return g_i915.gen >= I915_GEN4 ? 0x1Cu : 0x04u;
}

static u32 i915_num_pipes(void)
{
    return g_i915.gen >= I915_GEN7 ? 3u : 2u;
}

static u32 i915_num_planes(void)
{
    return g_i915.gen >= I915_GEN7 ? 3u : 2u;
}

/* Plane->pipe routing is selectable (DSPCNTR bit 24) on gen2/3 and on the
 * 965 family; G4x and later hard-wire plane N to pipe N. */
static int i915_plane_pipe_selectable(void)
{
    if (g_i915.gen < I915_GEN4)
        return 1;
    return g_i915.gen == I915_GEN4 && g_i915.device_id < 0x2A40u;
}

/* The surface register holds an offset into the global GTT, not a physical
 * address.  GOP hands us aperture_base + offset, so translate it back. */
static int i915_gfx_offset(const struct graphics_mode *mode, u32 *off)
{
    if (!mode || !g_i915.aperture_phys)
        return 0;
    if (mode->address < g_i915.aperture_phys)
        return 0;
    u64 d = mode->address - g_i915.aperture_phys;
    if (d >= 0x20000000ull)
        return 0;
    *off = (u32)d;
    return 1;
}

#if I915_DEBUG == 1
static void i915_debug_dump(const char *stage)
{
    if (!g_i915.mmio)
        return;

    klog(I915_LOG, "[%s] gen=%u PIPEACONF=%08x PIPEASRC=%08x",
         stage, (u32)g_i915.gen,
         i915_read(I915_PIPEACONF), i915_read(I915_PIPEASRC));
    klog(I915_LOG, "[%s] plane A CTL=%08x STRIDE=%08x SURF/ADDR=%08x",
         stage, i915_read(I915_DSPACNTR), i915_read(I915_DSPACNTR + 0x8u),
         i915_read(I915_DSPACNTR + i915_surf_off()));
}
#else
#define i915_debug_dump(stage) ((void)0)
#endif

static int i915_plane_format(const struct graphics_mode *mode, u32 *legacy_fmt,
                             u32 *gen9_fmt);

#if I915_EDID == 1
/* ---- EDID over DDC/GMBUS (gen3+) ---------------------------------------- */

static int i915_gmbus_wait(u32 base)
{
    for (u32 i = 0; i < 200000; i++) {
        if (i915_read(base + 0x8) & I915_GMBUS_HW_RDY)
            return 1;
    }
    return 0;
}

static int i915_gmbus_read_block(u32 base, u8 port, u8 *buf)
{
    i915_write(base + 0x0, I915_GMBUS_RATE_100KHZ | (u32)port);

    /* Set the EDID offset we want to read (byte 0 of the base block). */
    i915_write(base + 0xC, 0);
    u32 cmd = I915_GMBUS_CYCLE_NI_STOP |
              (1u << I915_GMBUS_BYTE_SHIFT) |
              (I915_DDC_SLAVE_ADDR << I915_GMBUS_SLAVE_SHIFT);
    i915_write(base + 0x4, cmd);
    i915_write(base + 0x4, i915_read(base + 0x4) | I915_GMBUS_SW_RDY);
    if (!i915_gmbus_wait(base))
        goto fail;

    cmd = I915_GMBUS_CYCLE_NI_STOP |
          ((u32)EDID_BLOCK_SIZE << I915_GMBUS_BYTE_SHIFT) |
          (I915_DDC_SLAVE_ADDR << I915_GMBUS_SLAVE_SHIFT) | 1u;
    i915_write(base + 0x4, cmd);
    i915_write(base + 0x4, i915_read(base + 0x4) | I915_GMBUS_SW_RDY);

    for (u32 i = 0; i < EDID_BLOCK_SIZE; i += 4) {
        if (!i915_gmbus_wait(base))
            goto fail;
        u32 word = i915_read(base + 0xC);
        buf[i]     = (u8)(word & 0xFFu);
        buf[i + 1] = (u8)((word >> 8) & 0xFFu);
        buf[i + 2] = (u8)((word >> 16) & 0xFFu);
        buf[i + 3] = (u8)((word >> 24) & 0xFFu);
    }

    cmd = I915_GMBUS_CYCLE_STOP |
          (I915_DDC_SLAVE_ADDR << I915_GMBUS_SLAVE_SHIFT);
    i915_write(base + 0x4, cmd);
    i915_write(base + 0x4, i915_read(base + 0x4) | I915_GMBUS_SW_RDY);
    (void)i915_gmbus_wait(base);
    i915_write(base + 0x0, 0);
    return 1;

fail:
    i915_write(base + 0x0, 0);
    return 0;
}

static int i915_edid_header_ok(const u8 *edid)
{
    static const u8 header[8] = {
        0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00
    };

    for (u32 i = 0; i < sizeof(header); i++) {
        if (edid[i] != header[i])
            return 0;
    }
    return 1;
}

static int i915_read_edid(u8 *edid)
{
    static const u8 ports[] = {
        I915_GMBUS_PORT_VGADDC, /* CRT/VGA */
        3,                      /* eDP/LVDS panel */
        4, 5, 6                 /* DP/HDMI bridges */
    };
    static const u32 bases[] = { 0x5100u, 0xC5100u };

    for (u32 b = 0; b < sizeof(bases) / sizeof(bases[0]); b++) {
        /* The 0xC5100 block only exists on PCH-split platforms (gen5+). */
        if (bases[b] == 0xC5100u && g_i915.gen < I915_GEN5)
            continue;
        for (u32 p = 0; p < sizeof(ports) / sizeof(ports[0]); p++) {
            if (i915_gmbus_read_block(bases[b], ports[p], edid) &&
                i915_edid_header_ok(edid))
                return 1;
        }
    }
    return 0;
}
#endif /* I915_EDID == 1 -- GMBUS/EDID reader */

/* ---- locate the pipe/plane GOP left running ------------------------------ */

struct i915_crtc {
    u32 pipe;
    u32 conf;
    u32 src;
    u32 htotal;
    u32 hblank;
    u32 hsync;
    u32 vtotal;
    u32 vblank;
    u32 vsync;
    u32 ctl;
    u32 stride;
    u32 pos;
    u32 size;
    u32 surf;
    u32 offset;
    u32 linoff;
    u32 saved_conf;
};

static void i915_dump_crtc_scan(void)
{
    static int dumped;

    if (dumped)
        return;
    dumped = 1;

    u32 npipes = i915_num_pipes();
    u32 nplanes = i915_num_planes();

    for (u32 pipe = 0; pipe < npipes; pipe++) {
        klog(I915_LOG, "scan pipe %u CONF=%08x SRC=%08x",
             pipe, i915_read(0x70008u + pipe * 0x1000u),
             i915_read(0x6001Cu + pipe * 0x1000u));
    }

    if (g_i915.gen >= I915_GEN9) {
        for (u32 pipe = 0; pipe < npipes; pipe++) {
            for (u32 plane = 0; plane < nplanes; plane++) {
                u32 base = i915_plane_base(pipe, plane);
                klog(I915_LOG, "  scan pipe %u plane %u @%05x CTL=%08x SURF=%08x STRIDE=%08x",
                     pipe, plane, base, i915_read(base),
                     i915_read(base + i915_surf_off()), i915_read(base + 0x8u));
            }
        }
    } else {
        for (u32 plane = 0; plane < nplanes; plane++) {
            u32 base = i915_plane_base(0, plane);
            klog(I915_LOG, "  scan plane %u @%05x CTL=%08x SURF=%08x STRIDE=%08x",
                 plane, base, i915_read(base),
                 i915_read(base + i915_surf_off()), i915_read(base + 0x8u));
        }
    }
}

static void i915_fill_crtc(struct i915_crtc *c, u32 pipe, u32 base, u32 conf)
{
    u32 tbase = 0x60000u + pipe * 0x1000u;

    memset(c, 0, sizeof(*c));
    c->pipe       = pipe;
    c->conf       = 0x70008u + pipe * 0x1000u;
    c->src        = 0x6001Cu + pipe * 0x1000u;
    c->htotal     = tbase;
    c->hblank     = tbase + 0x4u;
    c->hsync      = tbase + 0x8u;
    c->vtotal     = tbase + 0xCu;
    c->vblank     = tbase + 0x10u;
    c->vsync      = tbase + 0x14u;
    c->ctl        = base;
    c->stride     = base + 0x8u;
    c->pos        = base + 0xCu;
    c->size       = base + 0x10u;
    c->surf       = base + i915_surf_off();
    c->offset     = base + 0x24u;   /* gen4+ DSPTILEOFF / gen9 PLANE_OFFSET */
    c->linoff     = base + 0x4u;    /* gen4+ DSPLINOFF; same reg as surf on gen2/3 */
    c->saved_conf = conf;
}

static int i915_find_active_crtc(const struct graphics_mode *mode,
                                 struct i915_crtc *out)
{
    int gen9 = g_i915.gen >= I915_GEN9;
    u32 npipes = i915_num_pipes();
    u32 nplanes = i915_num_planes();
    u32 total = gen9 ? npipes * nplanes : nplanes;
    u32 want_phys = (mode && mode->address <= 0xFFFFFFFFull)
                        ? (u32)(mode->address & ~0xFFFull) : 0u;
    u32 want_off = 0;
    int have_off = i915_gfx_offset(mode, &want_off);
    struct i915_crtc fallback;
    int have_fallback = 0;

    if (have_off)
        want_off &= ~0xFFFu;
    memset(&fallback, 0, sizeof(fallback));

    /* Pass 0: firmware-style enabled pipe + enabled plane.
     * Pass 1: any plane whose surface still matches the GOP buffer, even if
     * the enable bits were cleared during handoff. */
    for (u32 pass = 0; pass < 2; pass++) {
        for (u32 idx = 0; idx < total; idx++) {
            u32 pipe, plane, base, ctl;

            if (gen9) {
                pipe  = idx / nplanes;
                plane = idx % nplanes;
                base  = i915_plane_base(pipe, plane);
                ctl   = i915_read(base);
            } else {
                plane = idx;
                base  = i915_plane_base(0, plane);
                ctl   = i915_read(base);
                pipe  = i915_plane_pipe_selectable()
                            ? ((ctl & I915_DSPACNTR_SEL_PIPE) ? 1u : 0u)
                            : plane;
            }

            if (ctl == 0xFFFFFFFFu || pipe >= npipes)
                continue;

            u32 conf = i915_read(0x70008u + pipe * 0x1000u);
            if (conf == 0xFFFFFFFFu)
                continue;

            if (pass == 0) {
                if (!(conf & I915_PIPEACONF_ENABLE))
                    continue;
                if (!(ctl & I915_PLANE_CTL_ENABLE))
                    continue;
            }

            u32 surf = i915_read(base + i915_surf_off());
            /* A GGTT offset of 0 is legitimate for an enabled plane, so only
             * the fallback pass insists on a non-zero surface. */
            if (pass == 1 && !surf)
                continue;

            struct i915_crtc c;
            i915_fill_crtc(&c, pipe, base, conf);

            u32 s = surf & ~0xFFFu;
            if ((have_off && s == want_off) || (want_phys && s == want_phys)) {
                *out = c;
                return 1;
            }
            if (!have_fallback) {
                fallback = c;
                have_fallback = 1;
            }
        }

        /* An enabled pipe+plane that does not match the address is still the
         * best guess (the GOP buffer address may not translate to a GGTT
         * offset).  Take it before widening the search in pass 1. */
        if (pass == 0 && have_fallback) {
            *out = fallback;
            return 1;
        }
    }

    if (have_fallback) {
        *out = fallback;
        return 1;
    }

    i915_dump_crtc_scan();
    return 0;
}

#if I915_DO_MODESET
/* ---- Haswell (gen7 DDI) mode switch -------------------------------------
 *
 * Handles the case GOP leaves behind on desktops: transcoder A driving an
 * HDMI or DVI sink on DDI B/C/D.  Sequence (mirrors Linux haswell_crtc_*):
 *   plane off -> pipe off -> transcoder DDI func off -> DDI buffer off ->
 *   clocks off -> program an unused WRPLL -> port/transcoder clock select ->
 *   timings -> DDI buffer on -> transcoder DDI func on -> pipe on -> plane on.
 * The firmware's WRPLL is never touched, so the old state can be restored
 * if the pipe does not come up.  The framebuffer stays where GOP put it
 * (stolen memory, already mapped in the GGTT); we only verify that the GGTT
 * maps enough pages for the larger mode.  DP, eDP, analog (FDI) are left to
 * the GOP mode. */

#define HSW_WRPLL_CTL(n)        (0x46040u + (n) * 0x20u)
#define HSW_WRPLL_ENABLE        (1u << 31)
#define HSW_WRPLL_REF_LCPLL     (3u << 28)
#define HSW_PORT_CLK_SEL(p)     (0x46100u + (p) * 4u)
#define HSW_PORT_CLK_WRPLL(n)   ((4u + (n)) << 29)
#define HSW_PORT_CLK_NONE       (7u << 29)
#define HSW_TRANS_CLK_SEL_A     0x46140u
#define HSW_TRANS_DDI_FUNC_A    0x60400u
#define HSW_FUNC_ENABLE         (1u << 31)
#define HSW_FUNC_PORT_MASK      (7u << 28)
#define HSW_FUNC_PORT_NONE      (7u << 28)
#define HSW_FUNC_MODE_MASK      (7u << 24)
#define HSW_FUNC_PVSYNC         (1u << 17)
#define HSW_FUNC_PHSYNC         (1u << 16)
#define HSW_DDI_BUF_CTL(p)      (0x64000u + (p) * 0x100u)
#define HSW_DDI_BUF_ENABLE      (1u << 31)
#define HSW_DDI_BUF_IDLE        (1u << 7)
#define HSW_PF_CTL_A            0x68080u
#define HSW_GTT_OFFSET          0x200000u   /* GGTT inside BAR0 */

struct hsw_state {
    u32 portclk, transclk;
    u32 tim[7];   /* htotal hblank hsync vtotal vblank vsync src */
    u32 pf, stride, surf, ctl, buf, func, conf;
};

static int i915_is_haswell(void)
{
    if (g_i915.gen != I915_GEN7)
        return 0;
    u32 hi = g_i915.device_id & 0xFF00u;
    return hi == 0x0400u || hi == 0x0A00u || hi == 0x0C00u || hi == 0x0D00u;
}

static void i915_delay(u32 loops)
{
    for (u32 i = 0; i < loops; i++)
        (void)i915_read(I915_PIPEACONF);
}

/* WRPLL: VCO = 2700 MHz * n2 / r2 (2400..4800 MHz), HDMI/DVI DDI clock is
 * 5 * pixel clock, so VCO = 5 * p * pixel.  Integer-only (no 64-bit div). */
static int hsw_calc_wrpll(u32 pix_khz, u32 *r2, u32 *n2, u32 *p)
{
    u32 best = 0xFFFFFFFFu;
    int found = 0;

    for (u32 pp = 2; pp <= 62; pp += 2) {
        u32 target = pix_khz * 5u * pp;   /* wanted VCO, kHz */
        if (target < 2400000u || target > 4800000u)
            continue;
        for (u32 rr = 14; rr <= 112; rr++) {
            u32 nn = (target * rr + 1350000u) / 2700000u;
            if (nn < 1 || nn > 255)
                continue;
            u32 vco = (2700000u * nn) / rr;
            if (vco < 2400000u || vco > 4800000u)
                continue;
            u32 act = vco / (5u * pp);
            u32 err = act > pix_khz ? act - pix_khz : pix_khz - act;
            if (err < best) {
                best = err;
                *r2 = rr;
                *n2 = nn;
                *p = pp;
                found = 1;
            }
        }
    }
    return found && best <= pix_khz / 200u;   /* within 0.5% */
}

static int hsw_gtt_valid(u32 first_page, u32 pages)
{
    u32 gmch = pci_config_read(0, 0, 0, 0x50);        /* SNB_GMCH_CTRL */
    u32 entries = (((gmch >> 8) & 3u) << 20) / 4u;
    if (entries > 0x80000u)
        entries = 0x80000u;                           /* 2 MiB mapped */
    if (!entries || first_page + pages > entries)
        return 0;
    for (u32 i = 0; i < pages; i++) {
        if (!(i915_read(HSW_GTT_OFFSET + (first_page + i) * 4u) & 1u))
            return 0;
    }
    return 1;
}

static int hsw_wait_pipe(u32 conf_reg, int want_on)
{
    for (u32 i = 0; i < 400000; i++) {
        int on = (i915_read(conf_reg) & I915_PIPEACONF_STATE) != 0;
        if (on == want_on)
            return 1;
    }
    return 0;
}

static void hsw_output_off(const struct i915_crtc *c, u32 port)
{
    u32 ctl = i915_read(c->ctl);
    u32 surf = i915_read(c->surf);
    i915_write(c->ctl, ctl & ~I915_PLANE_CTL_ENABLE);
    i915_write(c->surf, surf);                 /* arm the disable */
    (void)i915_read(c->surf);
    i915_delay(30000);                         /* let a vblank pass */

    u32 conf = i915_read(c->conf);
    i915_write(c->conf, conf & ~I915_PIPEACONF_ENABLE);
    (void)hsw_wait_pipe(c->conf, 0);

    u32 func = i915_read(HSW_TRANS_DDI_FUNC_A);
    i915_write(HSW_TRANS_DDI_FUNC_A,
               (func & ~(HSW_FUNC_ENABLE | HSW_FUNC_PORT_MASK | HSW_FUNC_MODE_MASK)) |
               HSW_FUNC_PORT_NONE);

    u32 buf = i915_read(HSW_DDI_BUF_CTL(port));
    i915_write(HSW_DDI_BUF_CTL(port), buf & ~HSW_DDI_BUF_ENABLE);
    for (u32 i = 0; i < 100000; i++) {
        if (i915_read(HSW_DDI_BUF_CTL(port)) & HSW_DDI_BUF_IDLE)
            break;
    }

    i915_write(HSW_TRANS_CLK_SEL_A, 0);
    i915_write(HSW_PORT_CLK_SEL(port), HSW_PORT_CLK_NONE);
}

static int hsw_output_apply(const struct i915_crtc *c, u32 port,
                            const struct hsw_state *s)
{
    i915_write(HSW_PORT_CLK_SEL(port), s->portclk);
    i915_write(HSW_TRANS_CLK_SEL_A, s->transclk);

    i915_write(c->htotal, s->tim[0]);
    i915_write(c->hblank, s->tim[1]);
    i915_write(c->hsync,  s->tim[2]);
    i915_write(c->vtotal, s->tim[3]);
    i915_write(c->vblank, s->tim[4]);
    i915_write(c->vsync,  s->tim[5]);
    i915_write(c->src,    s->tim[6]);
    i915_write(HSW_PF_CTL_A, s->pf);

    i915_write(c->stride, s->stride);
    i915_write(c->surf, s->surf);

    i915_write(HSW_DDI_BUF_CTL(port), s->buf);
    i915_delay(2000);
    i915_write(HSW_TRANS_DDI_FUNC_A, s->func);

    i915_write(c->conf, (s->conf & ~I915_PIPEACONF_STATE) | I915_PIPEACONF_ENABLE);
    int ok = hsw_wait_pipe(c->conf, 1);

    i915_write(c->ctl, s->ctl | I915_PLANE_CTL_ENABLE);
    i915_write(c->surf, s->surf);              /* arm the enable */
    (void)i915_read(c->ctl);
    return ok;
}

/* dry_run=1: only check that the switch is possible. */
static int i915_hsw_modeset(const struct graphics_mode *mode,
                            const struct edid_mode *em,
                            u32 hs_pos, u32 vs_pos, int dry_run)
{
    u32 legacy_fmt = 0, gen9_fmt = 0;
    struct i915_crtc crtc;

    if (!i915_is_haswell())
        return 0;
    if (!i915_plane_format(mode, &legacy_fmt, &gen9_fmt))
        return 0;
    if (mode->pitch & 63u)
        return 0;
    if (em->htotal <= mode->width || em->vtotal <= mode->height)
        return 0;
    if (em->hsync_start >= em->htotal || em->hsync_end > em->htotal ||
        em->vsync_start >= em->vtotal || em->vsync_end > em->vtotal)
        return 0;
    if (em->pixel_clock_khz < 25000u || em->pixel_clock_khz > 297000u)
        return 0;

    if (!i915_find_active_crtc(mode, &crtc)) {
        klog(I915_LOG, "no active i915 pipe/plane; keeping GOP mode");
        return 0;
    }
    if (crtc.pipe != 0) {
        klog(I915_LOG, "active pipe is %u, only pipe A implemented; keeping GOP mode",
             crtc.pipe);
        return 0;
    }

    u32 func = i915_read(HSW_TRANS_DDI_FUNC_A);
    u32 port = (func >> 28) & 7u;
    u32 sel  = (func >> 24) & 7u;
    if (!(func & HSW_FUNC_ENABLE) || port < 1 || port > 3 || sel > 1) {
        klog(I915_LOG, "output not HDMI/DVI on DDI B-D (TRANS_DDI_FUNC=%08x port=%u mode=%u); keeping GOP mode",
             func, port, sel);
        return 0;
    }

    u32 r2 = 0, n2 = 0, p = 0;
    if (!hsw_calc_wrpll(em->pixel_clock_khz, &r2, &n2, &p)) {
        klog(I915_LOG, "no WRPLL divider for %u kHz; keeping GOP mode",
             em->pixel_clock_khz);
        return 0;
    }

    /* Pick a WRPLL no port is using. */
    u32 used = 0;
    for (u32 pt = 0; pt < 5; pt++) {
        u32 v = i915_read(HSW_PORT_CLK_SEL(pt)) >> 29;
        if (v == 4u) used |= 1u;
        if (v == 5u) used |= 2u;
    }
    u32 pll = !(used & 1u) ? 0u : (!(used & 2u) ? 1u : 2u);
    if (pll == 2u) {
        klog(I915_LOG, "both WRPLLs in use; keeping GOP mode");
        return 0;
    }

    u32 surf = i915_read(crtc.surf);
    u32 first_page = surf >> 12;
    u32 pages = (mode->pitch * mode->height + 4095u) >> 12;
    if (!hsw_gtt_valid(first_page, pages)) {
        klog(I915_LOG, "GGTT does not map %u pages at offset %08x; keeping GOP mode",
             pages, surf & ~0xFFFu);
        return 0;
    }

    if (dry_run)
        return 1;

    struct hsw_state old, nw;
    old.portclk  = i915_read(HSW_PORT_CLK_SEL(port));
    old.transclk = i915_read(HSW_TRANS_CLK_SEL_A);
    old.tim[0] = i915_read(crtc.htotal);
    old.tim[1] = i915_read(crtc.hblank);
    old.tim[2] = i915_read(crtc.hsync);
    old.tim[3] = i915_read(crtc.vtotal);
    old.tim[4] = i915_read(crtc.vblank);
    old.tim[5] = i915_read(crtc.vsync);
    old.tim[6] = i915_read(crtc.src);
    old.pf     = i915_read(HSW_PF_CTL_A);
    old.stride = i915_read(crtc.stride);
    old.surf   = surf;
    old.ctl    = i915_read(crtc.ctl);
    old.buf    = i915_read(HSW_DDI_BUF_CTL(port));
    old.func   = func;
    old.conf   = i915_read(crtc.conf);

    nw = old;
    nw.portclk  = HSW_PORT_CLK_WRPLL(pll);
    nw.transclk = (port + 1u) << 29;
    nw.tim[0] = ((em->htotal - 1) << 16) | (mode->width - 1);
    nw.tim[1] = ((em->htotal - 1) << 16) | (mode->width - 1);
    nw.tim[2] = ((em->hsync_end - 1) << 16) | (em->hsync_start - 1);
    nw.tim[3] = ((em->vtotal - 1) << 16) | (mode->height - 1);
    nw.tim[4] = ((em->vtotal - 1) << 16) | (mode->height - 1);
    nw.tim[5] = ((em->vsync_end - 1) << 16) | (em->vsync_start - 1);
    nw.tim[6] = ((mode->width - 1) << 16) | (mode->height - 1);
    nw.pf     = 0;                         /* no panel fitter: 1:1 output */
    nw.stride = mode->pitch;
    nw.ctl    = (old.ctl & ~(I915_DSPACNTR_FMT_MASK | I915_DSPACNTR_TILED)) |
                legacy_fmt;
    nw.func   = (old.func & ~(HSW_FUNC_PHSYNC | HSW_FUNC_PVSYNC)) |
                (hs_pos ? HSW_FUNC_PHSYNC : 0u) | (vs_pos ? HSW_FUNC_PVSYNC : 0u);

    klog(I915_LOG, "HSW modeset: DDI %c WRPLL%u r2=%u n2=%u p=%u for %u kHz",
         (int)('A' + port), pll + 1, r2, n2, p, em->pixel_clock_khz);
    klog(I915_LOG, "timings %ux%u H=%u/%u-%u/%u V=%u/%u-%u/%u sync h%c v%c",
         mode->width, mode->height,
         em->htotal, em->hsync_start, em->hsync_end, mode->width,
         em->vtotal, em->vsync_start, em->vsync_end, mode->height,
         hs_pos ? '+' : '-', vs_pos ? '+' : '-');

    i915_write(HSW_WRPLL_CTL(pll),
               HSW_WRPLL_ENABLE | HSW_WRPLL_REF_LCPLL |
               (n2 << 16) | (p << 8) | r2);
    (void)i915_read(HSW_WRPLL_CTL(pll));
    i915_delay(500);                           /* PLL lock */

    hsw_output_off(&crtc, port);
    if (!hsw_output_apply(&crtc, port, &nw)) {
        klog(I915_LOG, "pipe did not start; restoring GOP timing");
        hsw_output_off(&crtc, port);
        (void)hsw_output_apply(&crtc, port, &old);
        i915_write(HSW_WRPLL_CTL(pll), 0);
        return 0;
    }
    return 1;
}
#endif /* I915_DO_MODESET */

#if I915_EDID == 1
static int i915_try_edid_mode(void)
{
    u8 edid[EDID_BLOCK_SIZE];
    struct edid_mode em;

    if (g_i915.gen < I915_GEN3) {
        klog(I915_LOG, "gen2 has no GMBUS (needs GPIO bit-bang DDC); keeping GOP mode");
        return 0;
    }
    if (!i915_read_edid(edid)) {
        klog(I915_LOG, "EDID read failed; keeping GOP mode");
        return 0;
    }
    if (!edid_parse_preferred(edid, &em)) {
        klog(I915_LOG, "EDID has no usable preferred timing; keeping GOP mode");
        return 0;
    }

    if (em.width < 640 || em.width > 4096 || em.height < 400 || em.height > 2160) {
        klog(I915_LOG, "EDID mode %ux%u out of range; keeping GOP mode",
             em.width, em.height);
        return 0;
    }

    const struct graphics_mode *cur = graphics_mode();
    if (!cur)
        return 0;

    klog(I915_LOG, "EDID preferred mode %ux%u @ %u kHz",
         em.width, em.height, em.pixel_clock_khz);

    if (em.width == cur->width && em.height == cur->height) {
        klog(I915_LOG, "EDID mode matches GOP mode; nothing to change");
        return 0;
    }

#if I915_DO_MODESET
    if (!i915_is_haswell()) {
        klog(I915_LOG, "mode switching is only implemented for Haswell outputs; keeping GOP mode");
        return 0;
    }

    struct graphics_mode current = *cur;
    u32 pitch = (em.width * 4u + 63u) & ~63u;

    /* Same framebuffer address: GOP's stolen-memory buffer, already mapped
     * in the GGTT (verified for the larger size in i915_hsw_modeset). */
    struct graphics_mode new_mode = current;
    new_mode.width   = em.width;
    new_mode.height  = em.height;
    new_mode.pitch   = pitch;
    new_mode.bpp     = 32;
    new_mode.type    = 1;
    new_mode.red_mask_size    = 8;
    new_mode.red_mask_shift   = 16;
    new_mode.green_mask_size  = 8;
    new_mode.green_mask_shift = 8;
    new_mode.blue_mask_size   = 8;
    new_mode.blue_mask_shift  = 0;

    /* Sync polarity from the first detailed timing descriptor. */
    u32 hs_pos = 0, vs_pos = 0;
    if (edid[0x36] || edid[0x37]) {
        hs_pos = (edid[0x36 + 17] >> 1) & 1u;
        vs_pos = (edid[0x36 + 17] >> 2) & 1u;
    }

    if (!i915_hsw_modeset(&new_mode, &em, hs_pos, vs_pos, 1)) {
        klog(I915_LOG, "EDID mode cannot be programmed on this output; keeping GOP mode");
        return 0;
    }

    if (!graphics_set_mode(&new_mode)) {
        klog(I915_LOG, "graphics layer rejected EDID mode; keeping GOP mode");
        return 0;
    }

    if (!i915_hsw_modeset(&new_mode, &em, hs_pos, vs_pos, 0)) {
        klog(I915_LOG, "i915 could not program EDID mode; restoring GOP mode");
        (void)graphics_set_mode(&current);
        return 0;
    }

    klog(I915_LOG, "EDID mode active: %ux%u %u bpp pitch=%u clock=%u kHz",
         em.width, em.height, new_mode.bpp, pitch, em.pixel_clock_khz);
    return 1;
#else
    klog(I915_LOG, "EDID mode switch disabled (I915_EDID_MODESET=0); keeping GOP mode");
    return 0;
#endif
}
#endif /* I915_EDID == 1 */

static int i915_plane_format(const struct graphics_mode *mode, u32 *legacy_fmt,
                             u32 *gen9_fmt)
{
    if (mode->bpp == 32) {
        *legacy_fmt = I915_DSPACNTR_FMT_32BPP;
        *gen9_fmt = I915_PLANE_CTL_XRGB_8888;
        return 1;
    }
    if (mode->bpp == 16) {
        *legacy_fmt = I915_DSPACNTR_FMT_16BPP;
        *gen9_fmt = I915_PLANE_CTL_RGB_565;
        return 1;
    }
    if (mode->bpp == 8) {
        *legacy_fmt = I915_DSPACNTR_FMT_8BPP;
        *gen9_fmt = I915_PLANE_CTL_INDEXED;
        return 1;
    }

    klog(I915_LOG, "unsupported framebuffer depth %u bpp", mode->bpp);
    return 0;
}

/*
 * Verify (and if needed re-arm stride/format of) the plane GOP left enabled.
 * The surface register is never rewritten with a physical address: it holds
 * a GGTT offset that firmware already set up, so we keep it as is.
 */
static int i915_hw_modeset(const struct graphics_mode *mode)
{
    struct i915_crtc crtc;
    u32 legacy_fmt = 0, gen9_fmt = 0;

    if (!g_i915.mmio || !mode)
        return 0;
    if (g_i915.gen == I915_GEN_UNKNOWN) {
        klog(I915_LOG, "unsupported generation, preserving GOP state");
        return 0;
    }
    if (!i915_plane_format(mode, &legacy_fmt, &gen9_fmt))
        return 0;
    if (mode->pitch & 63u) {
        klog(I915_LOG, "pitch %u not 64-byte aligned; preserving GOP state",
             mode->pitch);
        return 0;
    }

    if (!i915_find_active_crtc(mode, &crtc)) {
        klog(I915_LOG, "no active i915 pipe/plane; preserving GOP scanout");
        return 0;
    }

    klog(I915_LOG, "using pipe %u, plane regs @%05x", crtc.pipe, crtc.ctl);

    u32 src = i915_read(crtc.src);
    u32 src_w = ((src >> 16) & 0xFFFFu) + 1;
    u32 src_h = (src & 0xFFFFu) + 1;
    if (src_w != mode->width || src_h != mode->height) {
        klog(I915_LOG, "active pipe source %ux%u differs from handoff mode %ux%u",
             src_w, src_h, mode->width, mode->height);
        return 0;
    }

    u32 ctl = i915_read(crtc.ctl);
    u32 surf = i915_read(crtc.surf);
    if (!(ctl & I915_PLANE_CTL_ENABLE)) {
        klog(I915_LOG, "active plane CTL=%08x SURF=%08x not enabled; preserving GOP state",
             ctl, surf);
        return 0;
    }

    u32 stride = i915_read(crtc.stride);

    if (g_i915.gen >= I915_GEN9) {
        u32 want_stride = mode->pitch / 64u;
        u32 new_ctl = (ctl & ~(I915_PLANE_CTL_FORMAT_MASK |
                               I915_PLANE_CTL_TILED_MASK |
                               I915_PLANE_CTL_ROT_MASK)) | gen9_fmt;

        if (stride == want_stride && new_ctl == ctl) {
            klog(I915_LOG, "active plane already matches handoff mode");
            return 1;
        }

        i915_write(crtc.ctl, ctl & ~I915_PLANE_CTL_ENABLE);
        i915_write(I915_VGA_CONTROL, VGA_CONTROL_VGA_DISPLAY_DISABLE);
        (void)i915_read(I915_VGA_CONTROL);

        i915_write(crtc.pos, 0);
        i915_write(crtc.offset, 0);
        i915_write(crtc.size, ((mode->height - 1) << 16) | (mode->width - 1));
        i915_write(crtc.stride, want_stride);
        i915_write(crtc.ctl, new_ctl | I915_PLANE_CTL_ENABLE);
        i915_write(crtc.surf, surf);    /* latch with the existing offset */
        (void)i915_read(crtc.ctl);
    } else {
        u32 new_ctl = ctl & ~I915_DSPACNTR_FMT_MASK;
        if (g_i915.gen >= I915_GEN4)
            new_ctl &= ~I915_DSPACNTR_TILED;   /* no tile bit on gen2/3 */
        new_ctl |= legacy_fmt;

        if (stride == mode->pitch && new_ctl == ctl) {
            klog(I915_LOG, "active plane already matches handoff mode");
            return 1;
        }

        i915_write(crtc.ctl, ctl & ~I915_DSPACNTR_ENABLE);
        i915_write(crtc.stride, mode->pitch);
        /* On gen2/3 crtc.surf == DSPADDR == crtc.linoff, so never write a
         * zero "linear offset" there: it would clear the base address. */
        if (g_i915.gen >= I915_GEN4)
            i915_write(crtc.linoff, 0);
        i915_write(crtc.surf, surf);
        i915_write(crtc.ctl, new_ctl | I915_DSPACNTR_ENABLE);
        (void)i915_read(crtc.ctl);
    }

    klog(I915_LOG, "active plane updated: %ux%u pitch=%u bpp=%u surf=%08x",
         mode->width, mode->height, mode->pitch, mode->bpp, surf);
    return 1;
}

static int i915_ops_init(const struct graphics_mode *mode)
{
    if (!mode)
        return 0;

    g_i915.mode = *mode;
    g_i915.ready = 0;

    /*
     * Re-arming the plane is best-effort.  If the inherited GOP state cannot
     * be safely changed (unaligned pitch, pipe/plane on another index, etc.)
     * we leave the scanout untouched: firmware is already displaying the
     * framebuffer the software backend draws into, so the native backend can
     * still own the draw hooks without disrupting the screen.
     */
    if (!i915_hw_modeset(mode))
        klog(I915_LOG, "plane re-arm skipped; preserving GOP scanout");
    else
        klog(I915_LOG, "GOP scanout verified/re-armed");

    i915_debug_dump("post-handoff");
    g_i915.ready = 1;
    return 1;
}

static void i915_ops_deinit(void)
{
    g_i915.ready = 0;
}

static int i915_ops_ready(void)
{
    return (g_i915.ready && gfx_sw_ops.ready) ? gfx_sw_ops.ready() : 0;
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
        /* Subclass 0x00 is the VGA-compatible function; the second display
         * function on 915/945/GM45 is subclass 0x80 and has no pipes. */
        if (pdev->subclass != 0x00)
            continue;

        const struct i915_device_id *id = i915_lookup(pdev->device_id);
        if (id)
            return pdev;
        if (!fallback)
            fallback = pdev;
    }

    return fallback;
}

/* Decode a memory BAR (handles 64-bit BARs).  Returns 0 if unusable. */
static u64 i915_bar_addr(const struct pci_device *pdev, u32 idx)
{
    if (idx >= 6)
        return 0;

    u32 lo = pdev->bar[idx];
    if (lo == 0 || lo == 0xFFFFFFFFu || (lo & 0x1u))
        return 0;

    u64 addr = (u64)(lo & ~0xFu);
    if (((lo >> 1) & 0x3u) == 0x2u && idx + 1 < 6)
        addr |= ((u64)pdev->bar[idx + 1] << 32);
    return addr;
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

    /* Register BAR: BAR1 on gen2 (BAR0 is the aperture there), BAR0 on
     * everything newer.  Aperture (GMADR): BAR0 on gen2, BAR2 otherwise. */
    u32 mmio_bar_idx = (gen == I915_GEN2) ? 1u : 0u;
    u32 aper_bar_idx = (gen == I915_GEN2) ? 0u : 2u;

    u32 bar0 = pdev->bar[mmio_bar_idx];
    if (bar0 == 0 || bar0 == 0xFFFFFFFFu) {
        klog(I915_LOG, "MMIO BAR%u invalid on %02x:%02x.%u", mmio_bar_idx,
             pdev->bus, pdev->dev, pdev->func);
        return 0;
    }
    if (bar0 & 0x1) {
        klog(I915_LOG, "MMIO BAR%u is I/O space, expected MMIO", mmio_bar_idx);
        return 0;
    }

    u64 mmio_phys = i915_bar_addr(pdev, mmio_bar_idx);
    if (mmio_phys == 0) {
        klog(I915_LOG, "MMIO BAR%u physical address is zero", mmio_bar_idx);
        return 0;
    }

    i915_pci_enable_bus_master_mem(pdev);
    u32 cmd = pci_config_read(pdev->bus, pdev->dev, pdev->func, PCI_COMMAND);
    if (!(cmd & PCI_COMMAND_MEM_SPACE)) {
        klog(I915_LOG, "PCI memory decode not enabled (cmd=%04x)", cmd & 0xFFFF);
        return 0;
    }

    /* Gen2/3 register BAR is 512 KiB; gen6/7 BAR0 is 4 MiB (2 MiB regs +
     * 2 MiB GGTT at +2 MiB); later parts expose more. */
    u64 mmio_size = (gen < I915_GEN4) ? 0x80000ull :
                    ((gen == I915_GEN6 || gen == I915_GEN7) ? 0x400000ull
                                                            : 0x200000ull);
    volatile void *mmio = mmio_map_uc(mmio_phys, mmio_size);
    if (!mmio) {
        klog(I915_LOG, "failed to map MMIO at %p", (void *)(uptr)mmio_phys);
        return 0;
    }

    u32 pipeconf = mmio_read32(mmio, I915_PIPEACONF);
    u32 dspcntr = mmio_read32(mmio, I915_DSPACNTR);
    if (pipeconf == 0xFFFFFFFFu && dspcntr == 0xFFFFFFFFu) {
        klog(I915_LOG, "MMIO reads returned 0xFFFFFFFF; BAR mapping invalid");
        return 0;
    }

    g_i915.pdev = pdev;
    g_i915.id = id;
    g_i915.gen = gen;
    g_i915.device_id = pdev->device_id;
    g_i915.mmio = mmio;
    g_i915.mmio_phys = mmio_phys;
    g_i915.mmio_size = mmio_size;
    g_i915.aperture_phys = i915_bar_addr(pdev, aper_bar_idx);
    g_i915.ready = 0;

#if I915_DEBUG == 1
    klog(I915_LOG, "debug: PCI command=%04x MMIO BAR%u=%08x aperture=%p",
         cmd & 0xFFFFu, mmio_bar_idx, bar0, (void *)(uptr)g_i915.aperture_phys);
    i915_debug_dump("pre-handoff");
#endif

    klog(I915_LOG, "found Intel %s (%04x:%04x) gen=%u at %02x:%02x.%u MMIO=%p",
         id ? id->name : "unknown Intel display",
         pdev->vendor_id, pdev->device_id, (u32)gen,
         pdev->bus, pdev->dev, pdev->func, (void *)(uptr)mmio_phys);
    klog(I915_LOG, "GOP handoff mode: %ux%u pitch=%u bpp=%u addr=%p",
         mode->width, mode->height, mode->pitch, mode->bpp,
         (void *)(uptr)mode->address);

#if I915_EDID == 1
    /* Best-effort: a missing/buggy EDID keeps the GOP mode. */
    (void)i915_try_edid_mode();
#endif

    if (!graphics_attach_native(&i915_ops)) {
        klog(I915_LOG, "graphics layer rejected native backend; keeping software framebuffer");
        g_i915.ready = 0;
        g_i915.mmio = (volatile void *)0;
        return 0;
    }

    return 1;
}
