#include <stage_3_log.h>
#include <klibc.h>

void user(const char *user_name){
    log("added '%s' to the wheel",user_name);
	klibc.printf("\n");
}
