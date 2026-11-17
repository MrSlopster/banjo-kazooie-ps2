#include <stdio.h>
#include <kernel.h>

int main(void) {
    printf("BK-PS2 boot\n");
    SleepThread();
    return 0;
}
