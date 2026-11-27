#include <kernel.config>
#include <klog.h>
#include <klibc.h>
#include <xkern/libkern/libkern/klibc.h>
#include "types.h"

void print_build_config(){
    if (SERIAL_LOGGING==1){
        klibc.printf("      uart0 <true>\n");
    }else if(SERIAL_LOGGING==0){
        klibc.printf("      uart0 <false>\n");
    }
    if (PS2_HW==1){
        klibc.printf("      ps/2 <true>\n");
    }else if(PS2_HW==0){
        klibc.printf("      ps/2 <false>\n");
    }
    if (USB_HW==1){
        klibc.printf("      usb <true>\n");
        klibc.printf("      |_dma_page(%d)\n",USB_DMA_PAGE_SIZE);
        klibc.printf("      |_dma_page_max(%d)\n",USB_DMA_MAX_PAGES);
    }else if(USB_HW==0){
        klibc.printf("      usb <false>\n");
    }
    if (USB_DEBUG==1){
        klibc.printf("      usb_debug <true>\n");
    }else if(USB_DEBUG==0){
        klibc.printf("      usb_debug <false>\n");
    }
}

void print_config(){
    klog("build","native_ver(%s)",XKOS_NATIVE_VER);
    klibc.printf("kernel config: <include/kernel.config>: \n");
    print_build_config();
}
