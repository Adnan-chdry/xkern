#ifndef IOGRAPHICS_GRAPHICS_H
#define IOGRAPHICS_GRAPHICS_H

#include "types.h"
#include "multiboot.h"

/*
 * graphics.h - common graphics interface for XKERN.
 *
 * The software backend owns the drawable framebuffer (Multiboot 2 VBE/GOP
 * handoff).  A native display driver such as i915 owns the hardware scanout
 * and PLLs, but draws through this same interface so fonts, LVGL and games
 * do not need to know which backend is active.
 */

struct graphics_mode {
    u64  address;       /* physical scanout address handed off by GRUB/firmware */
    u32  width;
    u32  height;
    u32  pitch;
    u8   bpp;
    u8   type;

    u8   red_mask_size;
    u8   red_mask_shift;
    u8   green_mask_size;
    u8   green_mask_shift;
    u8   blue_mask_size;
    u8   blue_mask_shift;
};

struct graphics_ops {
    const char *name;

    int  (*init)(const struct graphics_mode *mode);
    void (*deinit)(void);

    int      (*ready)(void);
    u32      (*width)(void);
    u32      (*height)(void);

    void (*putpixel)(u32 x, u32 y, u32 color);
    void (*putpixels)(u32 x, u32 y, const u32 *pixels, u32 count);
    void (*fill_rect)(u32 x, u32 y, u32 w, u32 h, u32 color);
    void (*clear)(u32 color);
    void (*flush)(void);
    void (*scroll_up)(u32 lines);
    void (*rect)(u32 x, u32 y, u32 w, u32 h, u32 color);
};

/* Software Multiboot-framebuffer backend.  Native drivers may delegate
 * their draw hooks to this table while owning the scanout hardware. */
extern const struct graphics_ops gfx_sw_ops;
int  gfx_sw_init(const struct graphics_mode *mode);
void gfx_sw_release_buffers(void);

/* Boot integration.  early runs before PMM/paging are usable; late runs
 * after them and allocates the shadow buffer. */
int graphics_mode_from_mbi(const struct multiboot_info *mbi,
                           struct graphics_mode *mode);
int graphics_init_early(const struct multiboot_info *mbi);
int graphics_init_late(const struct multiboot_info *mbi);

/* Native drivers call this after pci_scan().  The mode argument passed to
 * ops->init() is the mode inherited from GOP/VBE, so a handoff never changes
 * geometry underneath LVGL. */
int graphics_attach_native(const struct graphics_ops *ops);
/* Switch the inherited handoff mode (used by EDID-driven i915 modeset). */
int graphics_set_mode(const struct graphics_mode *mode);
int graphics_native_active(void);
const char *graphics_backend(void);
const struct graphics_mode *graphics_mode(void);

void graphics_shutdown(void);
void graphics_release_buffers(void);

/* Dispatcher/compatibility API used by fb.h consumers. */
int graphics_ready(void);
u32 graphics_width(void);
u32 graphics_height(void);
void graphics_putpixel(u32 x, u32 y, u32 color);
void graphics_putpixels(u32 x, u32 y, const u32 *pixels, u32 count);
void graphics_fill_rect(u32 x, u32 y, u32 w, u32 h, u32 color);
void graphics_clear(u32 color);
void graphics_flush(void);
void graphics_scroll_up(u32 lines);
void graphics_rect(u32 x, u32 y, u32 w, u32 h, u32 color);

#endif
