#ifndef IOGRAPHICS_I915_H
#define IOGRAPHICS_I915_H

/*
 * Intel integrated GPU display driver (i915).
 *
 * GOP handoff model
 * -----------------
 * GRUB, running under UEFI, calls the Graphics Output Protocol (GOP) and
 * selects a video mode.  The chosen linear framebuffer address, geometry and
 * pixel format are passed to XKERN through Multiboot 2 framebuffer tags.
 * graphics_init_early/late() records that handoff in struct graphics_mode and
 * brings up the software backend, which draws into that same memory.
 *
 * i915_init() is called after PCI enumeration and after the software
 * framebuffer is ready.  If a supported Intel display controller is present,
 * this driver maps BAR0 MMIO, enables PCI memory decode/bus mastering, and
 * programs the display pipe/plane to scan out the GOP framebuffer that GRUB
 * already handed us.  We intentionally preserve the inherited mode geometry
 * so LVGL, fonts and games do not see a mode switch underneath them.
 *
 * The driver owns scanout/PLL programming; drawing stays in the software
 * backend.  i915_ops draw hooks therefore delegate to gfx_sw_ops.
 */

int i915_init(void);

#endif
