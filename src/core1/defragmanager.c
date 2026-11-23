#include <ultra64.h>
#include <PRinternal/macros.h>
#include "core1/core1.h"
#include "functions.h"

static OSMesgQueue sDefragThreadResumeSyncQueue;
static OSMesg      sDefragThreadResumeSyncMesg;
static OSMesgQueue sDefragThreadPauseSyncQueue;
static OSMesg      sDefragThreadPauseSyncMesg;
static OSThread    sDefragThread;
STACK(sDefragThreadStack, 2048);

void defragthread_init(void) {
    osCreateMesgQueue(&sDefragThreadResumeSyncQueue, &sDefragThreadResumeSyncMesg, 1);
    osCreateMesgQueue(&sDefragThreadPauseSyncQueue, &sDefragThreadPauseSyncMesg, 1);
    osCreateThread(&sDefragThread, DEFRAGMANAGER_THREAD_ID, defragthread_entry, NULL, STACK_START(sDefragThreadStack), DEFRAGMANAGER_THREAD_PRI);
    osStartThread(&sDefragThread);
}

void defragthread_free(void) {
    osStopThread(&sDefragThread);
    osDestroyThread(&sDefragThread);
}

#ifdef TARGET_PS2
/* [port] PS2 STOPGAP: the defrag thread performs no work here (game_defrag()
 * is disabled below — see the comment in defragthread_entry), so the
 * resume/pause handshake carries no information. It also cannot be honoured:
 * a priority change on another thread leaves it READY but never scheduled
 * (see osSetThreadPri), so the defrag thread would never drain the pause
 * message and viMgr_func_8024BFD8 deadlocks on the second frame. Drop the
 * handshake instead of deadlocking; re-enable together with game_defrag()
 * and a heap lock. */
void defragthread_resume(void) {
}

void defragthread_pause(void) {
}

void defragthread_setPriority(OSPri pri) {
    (void) pri;
}
#else
void defragthread_resume(void) {
    if (func_8023E000() == 3) {
        osSendMesg(&sDefragThreadResumeSyncQueue, NULL, OS_MESG_BLOCK);
    }
}

void defragthread_pause(void) {
    if (func_8023E000() == 3) {
        osSendMesg(&sDefragThreadPauseSyncQueue, NULL, OS_MESG_BLOCK);
    }
}

void defragthread_setPriority(OSPri pri) {
    if (func_8023E000() == 3) {
        osSetThreadPri(&sDefragThread, pri);
    }
}
#endif

void defragthread_entry(void *arg) {
    s32 defrag_flag;

    do {
        osRecvMesg(&sDefragThreadResumeSyncQueue, NULL, OS_MESG_BLOCK);
        if (sDefragThreadPauseSyncQueue.validCount == 0) {
#ifdef TARGET_PS2
            /* [port] PS2: game_defrag() MOVES live allocations (per-subsystem
             * defrag). On N64 the frame-swap handshake parked mainThread in
             * the vsync drain, so this ran while nobody else touched the
             * heap; with our scheduler the window doesn't park anyone and
             * the defrag thread (raised to DEFRAGMANAGER_THREAD_PRI_HIGH)
             * ran concurrently with asset loads and audio synthesis,
             * truncating the heap free list -> NULL stores in
             * _heap_defragEmptyBlock/bk_malloc (pixels plan Task 4, boot
             * gate: zero TLB faults after [init] done). Disable until a
             * heap lock exists; heap compaction is deferred. */
            defrag_flag = 0;
            (void) defrag_flag;
#else
            do {
                defrag_flag = game_defrag();
            } while ((sDefragThreadPauseSyncQueue.validCount == 0) && defrag_flag);
#endif
        }
        osRecvMesg(&sDefragThreadPauseSyncQueue, NULL, OS_MESG_BLOCK);
    } while(TRUE);
}
