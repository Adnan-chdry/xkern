#include <klibc.h>

void log(const char *text){
    klibc.printf("{log}: ");
    klibc.printf("%s\n",text);
}
