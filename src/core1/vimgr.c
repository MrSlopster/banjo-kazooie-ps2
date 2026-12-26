#include <ultra64.h>
#include <PRinternal/macros.h>
#include "core1/core1.h"
#include "functions.h"
#include "variables.h"
#include "version.h"

// Used in US 1.0 NTSC 
static OSViMode sViMode_US10_NTSC = {
    OS_VI_NTSC_LPN1,
    {
        VI_CTRL_TYPE_16 | VI_CTRL_GAMMA_DITHER_ON | VI_CTRL_GAMMA_ON | 0x3200,       /*ctrl*/
        292,          /* width*/
        0x3E52239,    /* burst*/
        0x20D,        /* vSync*/
        0xC15,        /* hSync*/
        0xC150C15,    /* leap */
        0x8C02D5,     /* hstart */
        0x200,        /* xScale */
        0x0,          /* vCurrent */
    },
    {
        {0x248, 0x400, 0x3D01E8, 0xE0204, 2},
        {0x248, 0x400, 0x3D01E8, 0xE0204, 2},
    }
};

// Used in US 1.0 MPAL (N64 SDK says: "mainly brazil")
static OSViMode sViMode_US10_MPAL = {
    OS_VI_MPAL_LPN1,
    {
        VI_CTRL_TYPE_16 | VI_CTRL_GAMMA_DITHER_ON | VI_CTRL_GAMMA_ON | 0x3200,       /*ctrl*/
        292,          /* width*/
        0x4651E39,    /* burst*/
        0x20D,        /* vSync*/
        0x40C11,      /* hSync*/
        0xC190C1A,    /* leap */
        0x8C02D5,     /* hstart */
        0x200,        /* xScale */
        0x0,          /* vCurrent */
    },
    {
        {0x248, 0x400, 0x3D01E8, 0xE0204, 2},
        {0x248, 0x400, 0x3D01E8, 0xE0204, 2},
    }
};

#if VERSION == VERSION_PAL
// Used in PAL
static OSViMode sViMode_PAL = {
    OS_VI_PAL_LPN1,
    {
        VI_CTRL_TYPE_16 | VI_CTRL_GAMMA_DITHER_ON | VI_CTRL_GAMMA_ON | VI_CTRL_DIVOT_ON | 0x3100,       /*ctrl*/
        292,          /* width*/
        0x404233A,    /* burst*/
        0x271,        /* vSync*/
        0x150C69,     /* hSync*/
        0xC6F0C6E,    /* leap */
        0x9802E1,     /* hstart */
        0x200,        /* xScale */
        0x0,          /* vCurrent */
    },
    {
        {0x248, 0x350, 0x48024C, 0x9026B, 2},
        {0x248, 0x350, 0x48024C, 0x9026B, 2},
    }
};
#endif

// 42200000 3FAD097B 41F00000 457A0000
// C3A68832 DDC3A724 00000000 00000000

static u32 sActiveFramebuffer;
u32 D_80280724;
u32 D_80280728;
struct1 D_80280730[8];
static OSMesgQueue sMesgQueue1;
static OSMesg sMesgBuffer1[10];
static OSMesgQueue sMesgQueue2;
static OSMesg sMesgBuffer2[1];
static OSMesgQueue sMesgQueue3;
static OSMesg sMesgBuffer3[FRAMERATE];
volatile s32 D_802808D8;
s32 D_802808DC;
static OSThread sViManagerThread;
STACK(sViManagerThreadStack, 1024);

u32 getOtherFramebuffer(void) {
    return NOT(sActiveFramebuffer);
}

s32 viMgr_func_8024BD94(void){
    return D_80280724;
}

s32 getActiveFramebuffer(void){
    return sActiveFramebuffer;
}

void viMgr_registerSignalMesg(OSMesgQueue *mq, OSMesg msg){
    s32 i;
    for(i = 0; i < 8; i++){
        if(D_80280730[i].messageQueue == NULL){
            D_80280730[i].messageQueue = mq;
            D_80280730[i].message = msg;
            return;
        }
    }

}

void viMgr_init(void) {
    s32 i;

    viMgr_clearFramebuffers();

    osCreateViManager(OS_PRIORITY_VIMGR);
#if VERSION == VERSION_USA_1_0
    if(osTvType != OS_TV_NTSC)
        osViSetMode(&sViMode_US10_MPAL);
    else
        osViSetMode(&sViMode_US10_NTSC);
#elif VERSION == VERSION_PAL
        osViSetMode(&sViMode_PAL);
#endif

    osViSetSpecialFeatures(OS_VI_DITHER_FILTER_ON);
    osViSetSpecialFeatures(OS_VI_GAMMA_OFF);
    osViSwapBuffer(&gFramebuffers[0]);
#ifdef TARGET_PS2
    osSyncPrintf("[vimgr] queues\n");
#endif
    osCreateMesgQueue(&sMesgQueue1, sMesgBuffer1, 10);
    osCreateMesgQueue(&sMesgQueue2, sMesgBuffer2, 1);
    osCreateMesgQueue(&sMesgQueue3, sMesgBuffer3, FRAMERATE);
    osViSetEvent(&sMesgQueue1, NULL, 1);
#ifdef TARGET_PS2
    osSyncPrintf("[vimgr] queues ok\n");
#endif

    sActiveFramebuffer = 0;
    D_80280724 = 1;
    D_80280728 = 0;

    for (i = 0; i < 8; i++) {
        D_80280730[i].messageQueue = NULL;
    }

    D_802808D8 = 0;
#if defined(TARGET_PS2) && defined(PS2_60FPS) && PS2_60FPS
    viMgr_func_8024BF94(1);
#else
    viMgr_func_8024BF94(2);
#endif

#ifdef TARGET_PS2
    osSyncPrintf("[vimgr] creating VI thread (pri %d)\n", (int)VI_THREAD_PRI);
#endif
    osCreateThread(&sViManagerThread, VI_THREAD_ID, viMgr_entry, NULL, STACK_START(sViManagerThreadStack), VI_THREAD_PRI);
    osStartThread(&sViManagerThread);
#ifdef TARGET_PS2
    osSyncPrintf("[vimgr] done\n");
#endif
}

void viMgr_func_8024BF94(s32 arg0){
    D_802808DC = arg0;
}

s32 viMgr_func_8024BFA0(void){
    return D_802808DC;
}

void viMgr_func_8024BFAC(void){
    osSendMesg(&sMesgQueue2, 0, OS_MESG_NOBLOCK);
}

void viMgr_func_8024BFD8(s32 arg0){
    static s32 D_80280E90;
    
    osSetThreadPri(NULL, 0x7f);
    defragthread_setPriority(DEFRAGMANAGER_THREAD_PRI_HIGH);
    defragthread_resume();
#ifdef TARGET_PS2
    osSyncPrintf("[vp] wait2 pre q2cnt=%d d8=%d target=%d\n", (int) sMesgQueue2.validCount, (int) D_802808D8, (int) (viMgr_func_8024BFA0() - D_80280E90));
#endif
    if(arg0){
        osRecvMesg(&sMesgQueue2, NULL, OS_MESG_BLOCK);
    }
#ifdef TARGET_PS2
    osSyncPrintf("[vp] wait3 pre d8=%d target=%d\n", (int) D_802808D8, (int) (viMgr_func_8024BFA0() - D_80280E90));
#endif

    while(D_802808D8 < viMgr_func_8024BFA0() - D_80280E90){
        osRecvMesg(&sMesgQueue3, NULL, OS_MESG_BLOCK);
    }
#ifdef TARGET_PS2
    osSyncPrintf("[vp] wait3 post d8=%d\n", (int) D_802808D8);
#endif

    while(sMesgQueue3.validCount){
        osRecvMesg(&sMesgQueue3, NULL, OS_MESG_NOBLOCK);
    }
    
    osViSwapBuffer(gFramebuffers[sActiveFramebuffer = getOtherFramebuffer()]);
    D_80280E90 = 0;
#ifdef TARGET_PS2
    osSyncPrintf("[vp] dpwait pre dpst=%08x cur=%p next=%p\n", (unsigned) osDpGetStatus(), osViGetCurrentFramebuffer(), osViGetNextFramebuffer());
#endif
    while(!(osDpGetStatus() & 2) && osViGetCurrentFramebuffer() != osViGetNextFramebuffer()){
        osRecvMesg(&sMesgQueue3, NULL, OS_MESG_BLOCK);
        D_80280E90++;
    }//L8024C178
#ifdef TARGET_PS2
    osSyncPrintf("[vp] dpwait post n=%d\n", (int) D_80280E90);
#endif
    D_80280724 = D_802808D8;
    D_802808D8 = 0;
#ifdef TARGET_PS2
    osSyncPrintf("[vp] pause pre\n");
#endif
    defragthread_pause();
#ifdef TARGET_PS2
    osSyncPrintf("[vp] pause post\n");
#endif
    osSetThreadPri(NULL, 0x14);
#ifdef TARGET_PS2
    osSyncPrintf("[vp] pri post\n");
#endif
    defragthread_setPriority(DEFRAGMANAGER_THREAD_PRI);
#ifdef TARGET_PS2
    osSyncPrintf("[vp] done\n");
#endif
}

void viMgr_func_8024C1B4(void){
    viMgr_func_8024BFD8(0);
    core1_1D590_func_8025AFB8();
}

void viMgr_func_8024C1DC(void){
    viMgr_func_8024BFD8(1);
}

void viMgr_unregisterSignalMesg(OSMesgQueue *mq, OSMesg msg) {
    s32 i;

    for (i = 0; i < 8; i++) {
        if (D_80280730[i].messageQueue == mq && D_80280730[i].message == msg) {
            D_80280730[i].messageQueue = NULL;
            return;
        }
    }
}

void viMgr_setActiveFramebuffer(s32 fb_idx) {
    sActiveFramebuffer = fb_idx;
    osViSwapBuffer(gFramebuffers[sActiveFramebuffer]);
}

void viMgr_entry(void *arg){
    s32 i;
    OSMesg sp48;
#ifdef TARGET_PS2
    osSyncPrintf("[vimgr] VI thread running\n");
#endif
    do{
        osRecvMesg(&sMesgQueue1, &sp48, OS_MESG_BLOCK);
        thread5_checkAndExecutePreNMI();
        D_802808D8++;
        if(D_802808D8 == 420){
#if VERSION == VERSION_USA_1_0
            gcdebugtext_isThreadLocked();
#endif
        }
        osSendMesg(&sMesgQueue3, NULL, OS_MESG_NOBLOCK);

        for(i = 0; i < 8; i++){
            if(D_80280730[i].messageQueue != NULL){
#ifdef TARGET_PS2
                if (D_802808D8 % 60 == 1) {
                    osSyncPrintf("[vimgr] fwd msg=%d\n", (s32) (long) D_80280730[i].message);
                }
#endif
                osSendMesg(D_80280730[i].messageQueue, D_80280730[i].message, OS_MESG_NOBLOCK);
            }
        }
    }while(1);
}

void viMgr_setScreenBlack(s32 active) {
    osViBlack(active);
}

void viMgr_clearFramebuffers(void) {
    bkmemset64(&gFramebuffers, 0, (s32) ((f32)gFramebufferWidth*2*gFramebufferHeight*2));
    osWritebackDCache(&gFramebuffers, (s32) ((f32)gFramebufferWidth*2*gFramebufferHeight*2));
}

s32 viMgr_func_8024C4E8(void) {
    return D_802808D8;
}

void viMgr_func_8024C4F8(s32 arg0) {
    D_802808D8 = arg0;
}
