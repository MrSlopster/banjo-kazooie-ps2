/* Host unit tests for the timer shim (pthread backend via -DHOST_TEST).
   Build: cc -DHOST_TEST -I../../src/ps2 test_timer.c ../../src/ps2/os_time.c \
     ../../src/ps2/os_mesg.c -lpthread -o t */
#include <assert.h>
#include <stdio.h>
#include <pthread.h>
#include <unistd.h>
#include <string.h>
#include "os_shim_layout.h"

typedef unsigned long long OSTime_t;

/* shim API (matches ultralib os_time.h semantics) */
unsigned long long osGetTime(void);
unsigned long long osSetTimer(void *t, unsigned long long countdown,
                              unsigned long long interval, void *mq, void *msg);
int osStopTimer(void *t);
void os_time_host_init(void);

static struct OSMesgQueue_s q;
static OSMesg buf[8];

static void *recv_thread(void *arg) {
    (void) arg;
    OSMesg m = 0;
    int rc = osRecvMesg(&q, &m, OS_MESG_BLOCK);
    assert(rc == 0);
    return (void *) m;
}

int main(void) {
    osCreateMesgQueue(&q, buf, 8);
    os_time_host_init();

    /* countdown timer posts msg once */
    pthread_t t;
    pthread_create(&t, NULL, recv_thread, NULL);
    void *timer[4];
    unsigned long long started = osGetTime();
    osSetTimer(timer, 468750, /* 10 ms in N64 ticks (46875 ticks/ms) */
               0, &q, (OSMesg) 0x1234);
    void *m;
    pthread_join(t, (void **) &m);
    assert(m == (OSMesg) 0x1234);
    unsigned long long elapsed = osGetTime() - started;
    assert(elapsed >= 440000);   /* at least ~9.4 ms worth of ticks */
    assert(elapsed <= 2000000); /* and not absurdly long (~43 ms) */
    puts("ok: one-shot countdown fires with the right message");

    /* repeating timer fires multiple times */
    int hits = 0;
    void *timer2[4];
    osSetTimer(timer2, 46875, 46875, &q, (OSMesg) 0xBEEF); /* 1 ms interval */
    OSMesg got;
    for (int i = 0; i < 200 && hits < 3; i++) { /* poll ~200 ms max */
        if (osRecvMesg(&q, &got, OS_MESG_NOBLOCK) == 0 && got == (OSMesg) 0xBEEF) hits++;
        else usleep(1000);
    }
    assert(hits >= 3);
    assert(osStopTimer(timer2) >= 0); /* cancelled ≥1 armed instance */
    puts("ok: interval timer repeats and stops");

    puts("ALL TIMER TESTS PASS");
    return 0;
}
