/* PS2 port: the game heap.
 *
 * On N64, gHeapBase (0x8002D500, size 0x210520) and D_8023DA00 (0x8023DA00)
 * overlap: D_8023DA00 IS gHeapBase's last 0x20 bytes (the heap-end sentinel
 * block, declared separately in the decomp as its own symbol). The heap free
 * list walks from &D_8023DA00 backwards (memory.c func_80254BD0), so the two
 * symbols MUST alias adjacent memory. One .bss blob guarantees it.
 */
    .section .bss.ps2heap, "aw", @nobits
    .align 4
    .global gHeapBase
    .hidden gHeapBase
gHeapBase:
    .space 0x210500
    .global D_8023DA00
    .hidden D_8023DA00
D_8023DA00:
    .space 0x20
