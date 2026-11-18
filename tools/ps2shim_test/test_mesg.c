/* Host unit tests for the mesg-queue shim (pthread backend via -DHOST_TEST).
   Build: cc -DHOST_TEST -I../../src/ps2 test_mesg.c ../../src/ps2/os_mesg.c -lpthread -o t */
#include <assert.h>
#include <stdio.h>
#include <pthread.h>
#include <string.h>
#include "os_shim_layout.h"

static struct OSMesgQueue_s q;
static OSMesg buf[4];

static void test_empty_noblock(void) {
    OSMesg m = (OSMesg) 0x1;
    osCreateMesgQueue(&q, buf, 4);
    assert(osRecvMesg(&q, &m, OS_MESG_NOBLOCK) == -1);
    assert(m == (OSMesg) 0x1); /* recv must not touch *m on failure */
    puts("ok: empty NOBLOCK recv fails, *m untouched");
}

static void test_fifo_order(void) {
    OSMesg m;
    for (int i = 1; i <= 3; i++) assert(osSendMesg(&q, (OSMesg) (long) i, OS_MESG_NOBLOCK) == 0);
    for (int i = 1; i <= 3; i++) {
        assert(osRecvMesg(&q, &m, OS_MESG_NOBLOCK) == 0);
        assert(m == (OSMesg) (long) i);
    }
    puts("ok: FIFO order preserved");
}

static void test_full_noblock(void) {
    for (int i = 0; i < 4; i++) assert(osSendMesg(&q, (OSMesg) (long) i, OS_MESG_NOBLOCK) == 0);
    assert(osSendMesg(&q, (OSMesg) 0x99, OS_MESG_NOBLOCK) == -1);
    puts("ok: full NOBLOCK send fails");
    /* drain to leave queue empty for later tests */
    OSMesg m;
    for (int i = 0; i < 4; i++) osRecvMesg(&q, &m, OS_MESG_NOBLOCK);
}

static struct OSMesgQueue_s q2;
static OSMesg buf2[1];
static OSMesg recv_val;
static pthread_barrier_t barrier;

static void *blocked_recv_thread(void *arg) {
    (void) arg;
    pthread_barrier_wait(&barrier); /* ensure we are blocked before send */
    assert(osRecvMesg(&q2, &recv_val, OS_MESG_BLOCK) == 0);
    return NULL;
}

static void test_blocked_recv(void) {
    osCreateMesgQueue(&q2, buf2, 1);
    pthread_t t;
    pthread_barrier_init(&barrier, NULL, 2);
    pthread_create(&t, NULL, blocked_recv_thread, NULL);
    pthread_barrier_wait(&barrier);
    assert(osSendMesg(&q2, (OSMesg) 0xBEEF, OS_MESG_NOBLOCK) == 0);
    pthread_join(t, NULL);
    assert(recv_val == (OSMesg) 0xBEEF);
    pthread_barrier_destroy(&barrier);
    puts("ok: blocked recv woken by send");
}

static void *blocked_send_thread(void *arg) {
    (void) arg;
    pthread_barrier_wait(&barrier);
    assert(osSendMesg(&q2, (OSMesg) 0xCAFE, OS_MESG_BLOCK) == 0);
    return NULL;
}

static void test_blocked_send(void) {
    OSMesg m;
    osSendMesg(&q2, (OSMesg) 0x1111, OS_MESG_NOBLOCK); /* fill */
    pthread_t t;
    pthread_barrier_init(&barrier, NULL, 2);
    pthread_create(&t, NULL, blocked_send_thread, NULL);
    pthread_barrier_wait(&barrier);
    assert(osRecvMesg(&q2, &m, OS_MESG_BLOCK) == 0);
    assert(m == (OSMesg) 0x1111);
    pthread_join(t, NULL);
    pthread_barrier_destroy(&barrier);
    puts("ok: blocked send unblocked by recv");
}

int main(void) {
    test_empty_noblock();
    test_fifo_order();
    test_full_noblock();
    test_blocked_recv();
    test_blocked_send();
    /* NULL receive: legal in libultra — consume without storing */
    {
        OSMesg m = (OSMesg) 0x77;
        osSendMesg(&q, (OSMesg) 0x88, OS_MESG_NOBLOCK);
        assert(osRecvMesg(&q, NULL, OS_MESG_NOBLOCK) == 0);
        assert(osRecvMesg(&q, &m, OS_MESG_NOBLOCK) == -1); /* consumed */
        assert(m == (OSMesg) 0x77); /* NULL recv must not touch m */
        puts("ok: NULL recv consumes without storing");
    }
    puts("ALL MESG TESTS PASS");
    return 0;
}
