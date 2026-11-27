#ifndef LITTER_CONFIG_H
#define LITTER_CONFIG_H

/* Maximum number of boot arguments kept after tokenising the GRUB cmdline. */
#define MAX_ARG 128

/* Maximum raw Multiboot2 command line copied by litter_init(). */
#define LITTER_CMDLINE_MAX 512

/* Tags supplied by the bootloader (`multiboot2 /boot/kernel <args>`). */
#define SUPPORT_TAGS_FOR_BOOT 1

/* Tags supplied by the user at the boot prompt (-boot=<user>_<perms>). */
#define SUPPORT_TAGS_USER 1

#endif /* LITTER_CONFIG_H */
