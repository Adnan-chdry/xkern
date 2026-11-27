; litter/main.S - boot-option getty notes
;
; The real entry path is:
;
;   GRUB  ->  pexpert/x86_64/boot.asm  ->  boot_run()   [BootScreen/boot.c]
;                                          |
;                                          +-> multiboot2_parse(mbi_phys, &mbi)
;                                          +-> litter_init(mbi.cmdline)
;
; GRUB supplies the arguments on the multiboot2 line:
;
;   multiboot2 /boot/kernel -nostdio -nousb -minimal
;
; The parser itself is C (args.c/api.c/support.c); this file only keeps the
; original design notes:
;
;   -nostdio      no serial send signal 0xF0 to disable serial
;
; Implemented options:
;   -boot=<user>_<permission e.g. 600,129>
;   -nostdio
;   -nousb
;   -minimal
;   -clear_nvram
;   -clear_cache
;   -nofs="<fs>,<fs>"
