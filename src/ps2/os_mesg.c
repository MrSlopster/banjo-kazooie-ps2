/* PS2 shim: OSMesgQueue with N64 semantics.
 *
 * Layout comes from os_shim_layout.h (mirrors ultralib os_message.h exactly —
 * game code reads validCount directly). The two pointer fields the game never
 * touches (mtqueue/fullqueue) hold our recv/send semaphore handles.
 *
 * Semaphores: recv starts at 0 (messages available), send starts at msgCount
 * (free slots). Every osSendMesg signals recv, every osRecvMesg signals send,
 * which reproduces producer/consumer blocking without busy-waits.
 * An internal lock serializes the multi-step queue update.
 *
 * HOST_TEST backend uses pthreads primitives with identical semantics.
 */
#include "os_shim_layout.h"

#ifdef HOST_TEST
#include <pthread.h>
#include <stdlib.h>

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t  recv_cv;
    pthread_cond_t  send_cv;
    int             send_waiters;
    int             recv_waiters;
} QState;

static QState *qstate(struct OSMesgQueue_s *q) {
    /* mtqueue holds the state pointer in HOST_TEST builds */
    if (q->mtqueue == NULL) {
        QState *s = calloc(1, sizeof(QState));
        pthread_mutex_init(&s->lock, NULL);
        pthread_cond_init(&s->recv_cv, NULL);
        pthread_cond_init(&s->send_cv, NULL);
        q->mtqueue = s;
    }
    return (QState *) q->mtqueue;
}

void osCreateMesgQueue(struct OSMesgQueue_s *q, OSMesg *msgbuf, int count) {
    q->mtqueue = NULL;
    q->fullqueue = NULL;
    q->validCount = 0;
    q->first = 0;
    q->msgCount = count;
    q->msg = msgbuf;
    (void) qstate(q); /* initialize state eagerly */
}

int osSendMesg(struct OSMesgQueue_s *q, OSMesg m, int flags) {
    QState *s = qstate(q);
    pthread_mutex_lock(&s->lock);
    while (q->validCount == q->msgCount) {
        if (flags == OS_MESG_NOBLOCK) {
            pthread_mutex_unlock(&s->lock);
            return -1;
        }
        s->send_waiters++;
        pthread_cond_wait(&s->send_cv, &s->lock);
        s->send_waiters--;
    }
    q->msg[(q->first + q->validCount) % q->msgCount] = m;
    q->validCount++;
    pthread_cond_broadcast(&s->recv_cv);
    pthread_mutex_unlock(&s->lock);
    return 0;
}

int osRecvMesg(struct OSMesgQueue_s *q, OSMesg *m, int flags) {
    QState *s = qstate(q);
    pthread_mutex_lock(&s->lock);
    while (q->validCount == 0) {
        if (flags == OS_MESG_NOBLOCK) {
            pthread_mutex_unlock(&s->lock);
            return -1;
        }
        s->recv_waiters++;
        pthread_cond_wait(&s->recv_cv, &s->lock);
        s->recv_waiters--;
    }
    *m = q->msg[q->first];
    q->first = (q->first + 1) % q->msgCount;
    q->validCount--;
    pthread_cond_broadcast(&s->send_cv);
    pthread_mutex_unlock(&s->lock);
    return 0;
}

#else /* TARGET_PS2 build */
#include <kernel.h>

/* Semaphores stored in mtqueue (recv) / fullqueue (send); a global lock
   serializes the multi-step queue update. */
static int g_qlock = -1;

static int new_sema(int init) {
    ee_sema_t p;
    p.count = init; p.max_count = 1 << 20; p.init_count = init;
    p.wait_threads = 0; p.attr = 0; p.option = 0;
    return CreateSema(&p);
}

static void qlock_init(void) {
    if (g_qlock >= 0) return;
    g_qlock = new_sema(1);
}

void osCreateMesgQueue(struct OSMesgQueue_s *q, OSMesg *msgbuf, int count) {
    qlock_init();
    q->mtqueue = (void *) (long) new_sema(0);     /* recv: 0 messages */
    q->fullqueue = (void *) (long) new_sema(count); /* send: count free slots */
    q->validCount = 0;
    q->first = 0;
    q->msgCount = count;
    q->msg = msgbuf;
}

int osSendMesg(struct OSMesgQueue_s *q, OSMesg m, int flags) {
    int recv_sem = (int) (long) q->mtqueue;
    int send_sem = (int) (long) q->fullqueue;
    if (PollSema(send_sem) < 0) {
        if (flags == OS_MESG_NOBLOCK) return -1;
        WaitSema(send_sem);
    }
    WaitSema(g_qlock);
    q->msg[(q->first + q->validCount) % q->msgCount] = m;
    q->validCount++;
    SignalSema(g_qlock);
    SignalSema(recv_sem);
    return 0;
}

int osRecvMesg(struct OSMesgQueue_s *q, OSMesg *m, int flags) {
    int recv_sem = (int) (long) q->mtqueue;
    int send_sem = (int) (long) q->fullqueue;
    if (PollSema(recv_sem) < 0) {
        if (flags == OS_MESG_NOBLOCK) return -1;
        WaitSema(recv_sem);
    }
    WaitSema(g_qlock);
    *m = q->msg[q->first];
    q->first = (q->first + 1) % q->msgCount;
    q->validCount--;
    SignalSema(g_qlock);
    SignalSema(send_sem);
    return 0;
}
#endif
