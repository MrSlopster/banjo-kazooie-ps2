/* Shared layout mirror for the PS2 shim. Must match
 * lib/ultralib/include/PR/os_message.h's OSMesgQueue field order exactly:
 * game code reads validCount directly (defragmanager.c, joy.c).
 * Shim TUs must NOT include <ultra64.h> (type conflicts with ps2sdk). */
#ifndef PS2_OS_SHIM_LAYOUT_H
#define PS2_OS_SHIM_LAYOUT_H

struct OSMesgQueue_s {
    void *mtqueue;   /* recv semaphore handle (shim-managed; game never touches) */
    void *fullqueue; /* send semaphore handle (shim-managed; game never touches) */
    int   validCount;
    int   first;
    int   msgCount;
    void **msg;
};

typedef void *OSMesg;

int osSendMesg(struct OSMesgQueue_s *q, OSMesg m, int flags);
int osRecvMesg(struct OSMesgQueue_s *q, OSMesg *m, int flags);
void osCreateMesgQueue(struct OSMesgQueue_s *q, OSMesg *msgbuf, int count);

/* threads (see os_thread.c) */
void osCreateThread(void *t, int id, void (*entry)(void *), void *arg, void *sp, int pri);
void osStartThread(void *t);
void osStopThread(void *t);
void osDestroyThread(void *t);
void osSetThreadPri(void *t, int pri);
int  osGetThreadPri(void *t);

#define OS_MESG_NOBLOCK 1
#define OS_MESG_BLOCK   0

#endif
