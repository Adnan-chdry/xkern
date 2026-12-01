#ifndef IOGRAPHICS_EDID_H
#define IOGRAPHICS_EDID_H

#include "types.h"

#define EDID_BLOCK_SIZE 128

/*
 * A single preferred video mode extracted from a monitor's EDID base block.
 * Timings are expressed in the same (start/end - 1) form used by the i915
 * pipe registers so the caller can program HTOTAL/HSYNC/VTOTAL/VSYNC directly.
 */
struct edid_mode {
    u32 pixel_clock_khz;
    u32 width;
    u32 height;
    u32 htotal;
    u32 vtotal;
    u32 hsync_start;   /* inclusive pixel index */
    u32 hsync_end;     /* inclusive pixel index */
    u32 vsync_start;   /* inclusive line index  */
    u32 vsync_end;     /* inclusive line index  */
};

/* Returns 1 and fills `mode` from the first detailed timing descriptor, or
 * from the first valid standard timing descriptor when no DTD is present. */
int edid_parse_preferred(const u8 *edid, struct edid_mode *mode);

#endif /* IOGRAPHICS_EDID_H */
