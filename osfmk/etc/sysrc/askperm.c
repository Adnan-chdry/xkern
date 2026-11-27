/*
 * demonstration of asking permisson from system for xc apps
 */

#include <xkern/libkern/libkern/klibc.h>
#include "./osperm.table"

int ask_perm(const char *perm)
{
    char *opt;
    char *app_name = "demo";
    klibc.printf("Are you sure to give %s this app %s access ",app_name,perm);
    klibc.free(app_name);
    klibc.printf("[y/n]: \n");
    klibc.scanf("%s",&opt);
    if (opt=="y"){
        console_log("permisson granted");
        return CON_GRANT;
    } else if(opt=="n"){
        console_log("permisson denied");
        return CON_DENY;
    } else {
        console_log("Enter the value in ascii only y/n");
        return CON_FAIL;
    }
}
