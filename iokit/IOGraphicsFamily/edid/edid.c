#include "IOGraphicsFamily/edid/edid.h"

/*
 * Minimal EDID 1.x decoder.  We only need the preferred timing: the kernel
 * uses it to build a graphics mode for the i915 scanout, so there is no need
 * to carry the full CEA/extension-block model list.
 */

static u16 edid_le16(const u8 *p)
{
    return (u16)((u16)p[0] | ((u16)p[1] << 8));
}

static int edid_header_ok(const u8 *edid)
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

static int edid_from_dtd(const u8 *d, struct edid_mode *m)
{
    u32 pixel_clock = (u32)edid_le16(d) * 10u; /* 10 kHz units -> kHz */
    u32 h_active = (u32)d[2] | (((u32)d[4] & 0xF0u) << 4);
    u32 h_blank  = (u32)d[3] | (((u32)d[4] & 0x0Fu) << 8);
    u32 v_active = (u32)d[5] | (((u32)d[7] & 0xF0u) << 4);
    u32 v_blank  = (u32)d[6] | (((u32)d[7] & 0x0Fu) << 8);
    u32 h_front  = (u32)d[8]  | (((u32)d[11] & 0xC0u) << 2);
    u32 h_sync   = (u32)d[9]  | (((u32)d[11] & 0x30u) << 4);
    u32 v_front  = (u32)(d[10] >> 4) | (((u32)d[11] & 0x0Cu) << 2);
    u32 v_sync   = (u32)(d[10] & 0x0Fu) | (((u32)d[11] & 0x03u) << 4);

    if (!pixel_clock || !h_active || !v_active || !h_blank || !v_blank)
        return 0;
    if (h_active > 8192 || v_active > 8192)
        return 0;

    if (d[14] & 0x80u) { /* interlaced: DTD describes one field */
        v_active *= 2;
        v_blank  *= 2;
        v_front  *= 2;
        v_sync   *= 2;
    }

    m->pixel_clock_khz = pixel_clock;
    m->width           = h_active;
    m->height          = v_active;
    m->htotal          = h_active + h_blank;
    m->vtotal          = v_active + v_blank;
    m->hsync_start     = h_active + h_front;
    m->hsync_end       = m->hsync_start + h_sync;
    m->vsync_start     = v_active + v_front;
    m->vsync_end       = m->vsync_start + v_sync;
    return 1;
}

static int edid_from_standard(const u8 *s, struct edid_mode *m)
{
    u16 id = edid_le16(s);

    if (id == 0x0101u) /* unused descriptor */
        return 0;

    u32 width = ((u32)(id >> 8) + 1u) * 8u;
    u32 ratio = (u32)(id & 0xFFu) >> 6;
    u32 refresh = ((u32)(id & 0x3Fu) + 60u);
    u32 height;

    switch (ratio) {
    case 0: height = (width * 10u) / 16u; break; /* 16:10 */
    case 1: height = (width * 3u) / 4u;  break; /* 4:3   */
    case 2: height = (width * 4u) / 5u;  break; /* 5:4   */
    default: height = (width * 9u) / 16u; break; /* 16:9 */
    }

    if (width < 640 || height < 400 || width > 8192 || height > 8192)
        return 0;

    u32 h_blank = (width * 20u) / 100u;
    u32 v_blank = (height * 5u) / 100u;
    if (h_blank < 64)  h_blank = 64;
    if (v_blank < 20)  v_blank = 20;

    m->pixel_clock_khz = (width + h_blank) * (height + v_blank) * refresh / 1000u;
    m->width           = width;
    m->height          = height;
    m->htotal          = width + h_blank;
    m->vtotal          = height + v_blank;
    m->hsync_start     = width + 16;
    m->hsync_end       = m->hsync_start + 32;
    m->vsync_start     = height + 3;
    m->vsync_end       = m->vsync_start + 3;
    return 1;
}

int edid_parse_preferred(const u8 *edid, struct edid_mode *mode)
{
    if (!edid || !mode)
        return 0;
    if (!edid_header_ok(edid))
        return 0;

    /* First detailed timing descriptor is the monitor's preferred mode. */
    if (edid[0x36] || edid[0x37]) {
        if (edid_from_dtd(edid + 0x36, mode))
            return 1;
    }

    /* EDID 1.3 standard timing descriptors start at 0x26. */
    for (u32 i = 0; i < 8; i++) {
        if (edid_from_standard(edid + 0x26 + i * 2, mode))
            return 1;
    }

    return 0;
}
