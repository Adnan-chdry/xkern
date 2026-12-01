#include "graphics.h"
#include "fb.h"
#include "buffer.h"
#include "klog.h"

/*
 * Active backend.  Early boot always starts on the software Multiboot
 * framebuffer backend; a native driver (i915) may attach itself after PCI
 * enumeration and take ownership of the scanout hardware while continuing
 * to draw through this interface.
 */
static const struct graphics_ops *g_ops = &gfx_sw_ops;
static const struct graphics_ops *g_native;
static const char *g_backend = "software framebuffer";

static struct graphics_mode g_mode;
static int g_mode_valid;

int graphics_mode_from_mbi(const struct multiboot_info *mbi,
                           struct graphics_mode *mode)
{
    if (!mbi || !mode)
        return 0;

    if (!(mbi->flags & MULTIBOOT_FRAMEBUFFER) ||
        mbi->framebuffer_type == MULTIBOOT_FRAMEBUFFER_TYPE_EGA_TEXT ||
        !mbi->framebuffer_addr || !mbi->framebuffer_pitch ||
        !mbi->framebuffer_width || !mbi->framebuffer_height)
        return 0;

    mode->address = mbi->framebuffer_addr;
    mode->width = mbi->framebuffer_width;
    mode->height = mbi->framebuffer_height;
    mode->pitch = mbi->framebuffer_pitch;
    mode->bpp = mbi->framebuffer_bpp;
    mode->type = mbi->framebuffer_type;

    mode->red_mask_size = mbi->framebuffer_red_mask_size;
    mode->red_mask_shift = mbi->framebuffer_red_field_position;
    mode->green_mask_size = mbi->framebuffer_green_mask_size;
    mode->green_mask_shift = mbi->framebuffer_green_field_position;
    mode->blue_mask_size = mbi->framebuffer_blue_mask_size;
    mode->blue_mask_shift = mbi->framebuffer_blue_field_position;
    return 1;
}

int graphics_init_early(const struct multiboot_info *mbi)
{
    struct graphics_mode mode;

    if (!graphics_mode_from_mbi(mbi, &mode))
        return 0;

    g_mode = mode;
    g_mode_valid = 1;
    return g_ops->init(&mode);
}

int graphics_init_late(const struct multiboot_info *mbi)
{
    struct graphics_mode mode;

    if (!graphics_mode_from_mbi(mbi, &mode))
        return 0;

    g_mode = mode;
    g_mode_valid = 1;
    return g_ops->init(&mode);
}

/* Compatibility entry point used by the legacy loader path. */
void framebuffer_init(
    uint64_t address,
    uint32_t width,
    uint32_t height,
    uint32_t pitch,
    uint8_t bpp,
    uint8_t red_mask_size,
    uint8_t red_mask_shift,
    uint8_t green_mask_size,
    uint8_t green_mask_shift,
    uint8_t blue_mask_size,
    uint8_t blue_mask_shift)
{
    struct graphics_mode mode;

    mode.address = address;
    mode.width = width;
    mode.height = height;
    mode.pitch = pitch;
    mode.bpp = bpp;
    mode.type = 1;
    mode.red_mask_size = red_mask_size;
    mode.red_mask_shift = red_mask_shift;
    mode.green_mask_size = green_mask_size;
    mode.green_mask_shift = green_mask_shift;
    mode.blue_mask_size = blue_mask_size;
    mode.blue_mask_shift = blue_mask_shift;

    g_mode = mode;
    g_mode_valid = gfx_sw_ops.init(&mode);
}

int graphics_attach_native(const struct graphics_ops *ops)
{
    if (!ops || !ops->init || !ops->name)
        return 0;
    if (!g_mode_valid) {
        klog("kernel.GPU", "no handoff mode; keeping %s", g_backend);
        return 0;
    }

    if (!ops->init(&g_mode)) {
        klog("kernel.GPU", "%s rejected mode %ux%u",
             ops->name, g_mode.width, g_mode.height);
        return 0;
    }

    g_native = ops;
    g_ops = ops;
    g_backend = ops->name;
    klog("kernel.GPU", "native backend active: %s", ops->name);
    return 1;
}

/*
 * Replace the inherited GOP mode with a driver-selected one (EDID preferred
 * timing).  The software backend is reinitialised first because it owns the
 * visible framebuffer mapping and the shadow-buffer geometry; native ops are
 * then allowed to re-arm their scanout to the new mode.
 */
int graphics_set_mode(const struct graphics_mode *mode)
{
    if (!mode)
        return 0;

    gfx_sw_release_buffers();
    if (!gfx_sw_init(mode))
        return 0;

    g_mode = *mode;
    g_mode_valid = 1;

    if (g_native && g_native != &gfx_sw_ops && g_native->init)
        return g_native->init(&g_mode);

    return 1;
}

int graphics_native_active(void)
{
    return g_native != 0;
}

const char *graphics_backend(void)
{
    return g_backend;
}

const struct graphics_mode *graphics_mode(void)
{
    return g_mode_valid ? &g_mode : 0;
}

void graphics_release_buffers(void)
{
    gfx_sw_release_buffers();
}

void graphics_shutdown(void)
{
    if (g_ops && g_ops->deinit)
        g_ops->deinit();

    g_native = 0;
    g_ops = &gfx_sw_ops;
    g_backend = "software framebuffer";
    g_mode_valid = 0;
}

int graphics_ready(void)
{
    return g_ops->ready ? g_ops->ready() : 0;
}

u32 graphics_width(void)
{
    return g_ops->width ? g_ops->width() : 0;
}

u32 graphics_height(void)
{
    return g_ops->height ? g_ops->height() : 0;
}

void graphics_putpixel(u32 x, u32 y, u32 color)
{
    if (g_ops->putpixel)
        g_ops->putpixel(x, y, color);
}

void graphics_putpixels(u32 x, u32 y, const u32 *pixels, u32 count)
{
    if (g_ops->putpixels)
        g_ops->putpixels(x, y, pixels, count);
}

void graphics_fill_rect(u32 x, u32 y, u32 w, u32 h, u32 color)
{
    if (g_ops->fill_rect)
        g_ops->fill_rect(x, y, w, h, color);
}

void graphics_clear(u32 color)
{
    if (g_ops->clear)
        g_ops->clear(color);
}

void graphics_flush(void)
{
    if (g_ops->flush)
        g_ops->flush();
}

void graphics_scroll_up(u32 lines)
{
    if (g_ops->scroll_up)
        g_ops->scroll_up(lines);
}

void graphics_rect(u32 x, u32 y, u32 w, u32 h, u32 color)
{
    if (g_ops->rect)
        g_ops->rect(x, y, w, h, color);
}

/* fb.h compatibility wrappers.  Existing callers keep working unchanged,
 * but now follow whichever backend is active. */
void framebuffer_flush(void) { graphics_flush(); }
void framebuffer_putpixel(u32 x, u32 y, u32 color)
{
    graphics_putpixel(x, y, color);
}
void framebuffer_putpixels(u32 x, u32 y, const u32 *pixels, u32 count)
{
    graphics_putpixels(x, y, pixels, count);
}
void framebuffer_fill_rect(u32 x, u32 y, u32 w, u32 h, u32 color)
{
    graphics_fill_rect(x, y, w, h, color);
}
void framebuffer_clear(u32 color) { graphics_clear(color); }
void framebuffer_scroll_up(u32 lines) { graphics_scroll_up(lines); }
void framebuffer_rect(u32 x, u32 y, u32 w, u32 h, u32 color)
{
    graphics_rect(x, y, w, h, color);
}
int framebuffer_ready(void) { return graphics_ready(); }
u32 framebuffer_width(void) { return graphics_width(); }
u32 framebuffer_height(void) { return graphics_height(); }
