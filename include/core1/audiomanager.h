#ifndef BANJO_KAZOOIE_CORE1_AUDIOMANAGER_H
#define BANJO_KAZOOIE_CORE1_AUDIOMANAGER_H

#include <ultra64.h>

#define AUDIOMANAGER_THREAD_ID 4
#ifdef TARGET_PS2
/* [port] PS2: run audio synthesis above Thread 5 (pri 60, which runs
 * synchronous gfx_run()) and below VI_THREAD_PRI (80) so 30 Hz audio ticks
 * are never starved down to 20 Hz when gfx > 14 ms. */
#define AUDIOMANAGER_THREAD_PRI 65
#else
#define AUDIOMANAGER_THREAD_PRI 50
#endif

void audioManager_setupSeqp(ALSeqpConfig *config);
void audioManager_init(void);
ALHeap *audioManager_getALHeapInfo(void);
OSMesgQueue *audioManager_getDMANotifyMesgQueue(void);
OSIoMesg *audioManager_getExtraDMAMesg(void);
OSMesgQueue *audioManager_getFrameMesgQueue(void);

#endif
