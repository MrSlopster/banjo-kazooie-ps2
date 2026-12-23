/* PS2 shim: OSMesgQueue with N64 semantics.
 *
 * Layout comes from os_shim_layout.h (mirrors ultralib os_message.h exactly —
 * game code reads validCount directly). The two pointer fields the game never
 * touches (mtqueue/fullqueue) hold our recv/send semaphore handles.
 *
 * Semaphores: recv starts at 0 (messages available), send starts at msgCount
 * (free slots). Every osSendMesg signals recv, every osRecvMesg signals send,
 * which reproduces producer/consumer blocking without busy-waits.
 * A per-queue lock (held only across the multi-step array update, never while
 * blocking) serializes updates.
 *
 * HOST_TEST backend uses pthreads primitives with identical semantics.
 * NOTE: the host tests only exercise this host backend — see REVIEW.md S15.
 */
#include "os_shim_layout.h"

#ifdef HOST_TEST
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>

typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t  recv_cv;
    pthread_cond_t  send_cv;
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
        pthread_cond_wait(&s->send_cv, &s->lock);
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
        pthread_cond_wait(&s->recv_cv, &s->lock);
    }
    if (m != NULL) {
        *m = q->msg[q->first];
    }
    q->first = (q->first + 1) % q->msgCount;
    q->validCount--;
    pthread_cond_broadcast(&s->send_cv);
    pthread_mutex_unlock(&s->lock);
    return 0;
}

#else /* TARGET_PS2 build */
#include <stdio.h>
#include <kernel.h>

/* Semaphores stored in mtqueue (recv) / fullqueue (send); a global lock
   serializes the multi-step queue update. It is held only across the array
   mutation, never while blocking. */
static int g_qlock = -1;

static int new_sema(int init) {
    ee_sema_t p;
    p.count = init; p.max_count = 1 << 20; p.init_count = init;
    p.wait_threads = 0; p.attr = 0; p.option = 0;
    int id = CreateSema(&p);
    if (id < 0) { /* [port] REVIEW: fail-visible — kernel sema exhaustion */
        printf("[shim] FATAL: CreateSema failed (%d)\n", id);
    }
    return id;
}

static void qlock_init(void) {
    if (g_qlock >= 0) return;
    g_qlock = new_sema(1);
}

static void note_q(struct OSMesgQueue_s *q, int recv_sem, int send_sem); /* [triage] registry below */

void osCreateMesgQueue(struct OSMesgQueue_s *q, OSMesg *msgbuf, int count) {
    qlock_init();
    q->mtqueue = (void *) (long) new_sema(0);     /* recv: 0 messages */
    q->fullqueue = (void *) (long) new_sema(count); /* send: count free slots */
    q->validCount = 0;
    q->first = 0;
    q->msgCount = count;
    q->msg = msgbuf;
    note_q(q, (int) (long) q->mtqueue, (int) (long) q->fullqueue);
}

static struct OSMesgQueue_s *g_trace_reply_q;
void ps2_mesg_trace_reply_q(struct OSMesgQueue_s *q) { g_trace_reply_q = q; }
static struct OSMesgQueue_s *g_trace_frame_q;
void ps2_mesg_trace_frame_q(struct OSMesgQueue_s *q) { g_trace_frame_q = q; }

/* [triage] queue/sema registry — consumed by ps2_dump_queues() so the
 * thread-state dump can say WHICH queue a blocked thread is parked on. */
#define PS2_QTRACE_MAX 40
static struct { struct OSMesgQueue_s *q; int recv_sem, send_sem; } g_qtrace[PS2_QTRACE_MAX];
static int g_qtrace_count;

static void note_q(struct OSMesgQueue_s *q, int recv_sem, int send_sem) {
    if (g_qtrace_count >= PS2_QTRACE_MAX) return;
    g_qtrace[g_qtrace_count].q = q;
    g_qtrace[g_qtrace_count].recv_sem = recv_sem;
    g_qtrace[g_qtrace_count].send_sem = send_sem;
    g_qtrace_count++;
}

/* Shared scratch so one printf per line works; dump prints one tag at a time. */
const char *ps2_sema_tag(int id) {
    static char buf[48];
    if (id == g_qlock) return "qlock";
    for (int i = 0; i < g_qtrace_count; i++) {
        if (g_qtrace[i].recv_sem == id) { snprintf(buf, sizeof buf, "q=%p RECV side", (void *) g_qtrace[i].q); return buf; }
        if (g_qtrace[i].send_sem == id) { snprintf(buf, sizeof buf, "q=%p SEND side", (void *) g_qtrace[i].q); return buf; }
    }
    return NULL;
}

void ps2_dump_queues(void) {
    for (int i = 0; i < g_qtrace_count; i++) {
        ee_sema_t rs, ss;
        int rc = ReferSemaStatus(g_qtrace[i].recv_sem, &rs);
        int sc = ReferSemaStatus(g_qtrace[i].send_sem, &ss);
        printf("[queues] q=%p valid=%d/%d recv(s%d){cnt=%d wait=%d} send(s%d){cnt=%d wait=%d}\n",
               (void *) g_qtrace[i].q, g_qtrace[i].q->validCount, g_qtrace[i].q->msgCount,
               g_qtrace[i].recv_sem, rc < 0 ? -1 : rs.count, rc < 0 ? -1 : rs.wait_threads,
               g_qtrace[i].send_sem, sc < 0 ? -1 : ss.count, sc < 0 ? -1 : ss.wait_threads);
    }
}

int osSendMesg(struct OSMesgQueue_s *q, OSMesg m, int flags) {
    if (q == NULL || q->msgCount <= 0 || q->msg == NULL) {
        static int bad_send;
        if (bad_send++ < 8) {
            printf("[mesg] WARN: osSendMesg on uninit q=%p msgCount=%d caller=%p\n",
                   (void *) q, q ? q->msgCount : -1, __builtin_return_address(0));
        }
        return -1;
    }
    int recv_sem = (int) (long) q->mtqueue;
    int send_sem = (int) (long) q->fullqueue;
#if PS2_TRACE /* gated */
    if (q == g_trace_frame_q) {
        static int fcnt;
        if (++fcnt % 500 == 1) {
            printf("[shim] frameQ send#%d m=%p caller=%p caller2=%p\n", fcnt, m,
                   __builtin_return_address(0), __builtin_return_address(1));
        }
    }
#endif
#if PS2_TRACE /* gated */
    if (q == g_trace_reply_q) {
        printf("[shim] replyQ send m=%p caller=%p\n", m, __builtin_return_address(0));
    }

#endif
#if PS2_TRACE /* gated */
    if (m == NULL) { /* [triage] NULL-message send audit */
        static unsigned long null_count;
        if (++null_count % 100000 == 1) {
            printf("[shim] NULL send #%lu q=%p caller=%p caller2=%p caller3=%p\n",
                   null_count, (void *) q, __builtin_return_address(0),
                   __builtin_return_address(1), __builtin_return_address(2));
        }
    }
#endif
    if (PollSema(send_sem) < 0) {
        if (flags == OS_MESG_NOBLOCK) return -1;
#if PS2_TRACE
        {   /* [triage] who is about to park on a full queue */
            static int stall_prints;
            if (stall_prints < 24) {
                stall_prints++;
                printf("[mesg] SEND stall q=%p valid=%d/%d caller=%p caller2=%p\n",
                       (void *) q, q->validCount, q->msgCount,
                       __builtin_return_address(0), __builtin_return_address(1));
            }
        }
#endif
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
    if (q == NULL || q->msgCount <= 0 || q->msg == NULL) {
        static int bad_recv;
        if (bad_recv++ < 8) {
            printf("[mesg] WARN: osRecvMesg on uninit q=%p msgCount=%d caller=%p\n",
                   (void *) q, q ? q->msgCount : -1, __builtin_return_address(0));
        }
        return -1;
    }
    int recv_sem = (int) (long) q->mtqueue;
    int send_sem = (int) (long) q->fullqueue;
    int trace_this = (q == g_trace_reply_q);
#if PS2_TRACE
    if (trace_this && m) printf("[shim] replyQ recv enter m_out=%p\n", (void *) m);
#endif
    if (PollSema(recv_sem) < 0) {
        if (flags == OS_MESG_NOBLOCK) return -1;
#if PS2_TRACE
        {   /* [triage] who is about to park on an empty queue */
            static int rstall;
            if (rstall < 24) {
                rstall++;
                printf("[mesg] RECV stall q=%p valid=%d caller=%p caller2=%p\n",
                       (void *) q, q->validCount,
                       __builtin_return_address(0), __builtin_return_address(1));
            }
        }
#endif
        WaitSema(recv_sem);
    }
    WaitSema(g_qlock);
    if (q->validCount == 0) {
        /* Token desync: the semaphore said a message was ready but the queue
         * is empty. Never paper over this — the queue state is corrupt
         * (usually memory overwritten by something else). Print the caller
         * and halt (REVIEW.md D). */
        printf("ps2mesg FATAL: token desync q=%p validCount=0 caller=%p caller2=%p\n",
               (void *) q, __builtin_return_address(0), __builtin_return_address(1));
        SignalSema(g_qlock);
        for (;;) { /* halt visibly */ }
    }
    if (m != NULL) {
        *m = q->msg[q->first];
#if PS2_TRACE
        if (trace_this) printf("[shim] replyQ recv got %p validCount->%d\n", (void *) *m, q->validCount);
#endif
    }
    q->first = (q->first + 1) % q->msgCount;
    q->validCount--;
    SignalSema(g_qlock);
    SignalSema(send_sem);
    return 0;
}
#endif
