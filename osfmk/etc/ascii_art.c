//run the header install recipie using make to able to compile this
#include <xkern/libkern/libkern/klibc.h>

void print_logo(void) {
    klibc.printf("\n");
    klibc.printf("      .-----.\n");
    klibc.printf("    .'  / \\  '.\n");
    klibc.printf("   /   /---\\   \\\n");
    klibc.printf("  |   /  X  \\   |\n");
    klibc.printf("   \\  \\---/  /\n");
    klibc.printf("    '.     .'\n");
    klibc.printf("      '---'\n");
    klibc.printf("xkern init stage\n");
    klibc.printf("\n");
}
