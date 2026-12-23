// SPDX-License-Identifier: GPL-2.0-or-later
/* The rollback undo log (src/runtime_undo.c): random writes over many frames, rewound by random amounts;
 * after each rewind the memory must equal the full copy taken at that frame. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#ifdef _WIN32
#include <windows.h>
#endif

enum { HEAP=8<<20, GLOBALS=10000, FRAMES=400 };     /* globals end inside a page */
static unsigned char *heap, *globals;
static unsigned char *copies[UNDO_SAVES+1];

static void write_some(void) {
    for (int i=rand()%300;i>0;--i) heap[(size_t)((rand()<<15)^rand())%HEAP]=(unsigned char)rand();
    globals[rand()%GLOBALS]=(unsigned char)rand();
    globals[GLOBALS-1]=(unsigned char)rand();
}
static void take(unsigned slot) { memcpy(copies[slot],heap,HEAP); memcpy(copies[slot]+HEAP,globals,GLOBALS); }
static int equal(unsigned slot) { return !memcmp(copies[slot],heap,HEAP) && !memcmp(copies[slot]+HEAP,globals,GLOBALS); }

int main(void) {
#ifdef _WIN32
    heap=VirtualAlloc(NULL,HEAP,MEM_RESERVE|MEM_COMMIT|MEM_WRITE_WATCH,PAGE_READWRITE);
    const int watched=1;
#else
    heap=calloc(1,HEAP);
    const int watched=0;
#endif
    globals=calloc(1,GLOBALS);
    for (int i=0;i<=UNDO_SAVES;++i) { copies[i]=malloc(HEAP+GLOBALS); assert(copies[i]); }
    assert(heap && globals);
    for (int i=0;i<500;++i) write_some();           /* written before the first save: must be in it */
    const UndoRange ranges[]={{heap,HEAP,watched,0},{globals,GLOBALS,0,0}};
    assert(runtime_undo_start(ranges,2));
    unsigned have=0;                                /* copies[have] is the latest save's */
    take(0);
    int rewinds=0, deepest=0;
    for (int f=0;f<FRAMES;++f) {
        write_some();
        if (rand()%5==0) {
            const unsigned back=(unsigned)rand()%(have+1);
            assert(runtime_undo_rewind(back)>=0);
            have-=back;
            assert(equal(have));
            ++rewinds; if ((int)back>deepest) deepest=(int)back;
        } else {
            assert(runtime_undo_save()>=0);
            if (have==UNDO_SAVES) { unsigned char *first=copies[0]; memmove(copies,copies+1,sizeof(copies)-sizeof(*copies)); copies[UNDO_SAVES]=first; }
            else ++have;
            take(have);
        }
    }
    assert(runtime_undo_rewind(UNDO_SAVES+1)==-1);  /* further than the logs reach */

    /* A page that changed while the game stood still is another thread's: never put back. */
    assert(runtime_undo_save()>=0);
    heap[5*4096]^=1;
    assert(runtime_undo_ignore_changes()==1);
    heap[5*4096]^=2; heap[6*4096]^=2;
    const unsigned char theirs=heap[5*4096], ours=heap[6*4096];
    assert(runtime_undo_rewind(0)==1 && heap[5*4096]==theirs && heap[6*4096]==(unsigned char)(ours^2));

    /* A second fight: what changed in between is picked up, other memory joins. */
    write_some();
    unsigned char *more=calloc(1,8192); more[5000]=7;
    const UndoRange second[]={{heap,HEAP,watched,0},{more,8192,0,0}};
    assert(runtime_undo_start(second,2));
    more[5000]=8; heap[9*4096]^=1;
    const unsigned char now=heap[9*4096];
    assert(runtime_undo_rewind(0)==2 && more[5000]==7 && heap[9*4096]==(unsigned char)(now^1));
#ifdef _WIN32
    /* Released and mapped again at the same address: the old contents must not come back. */
    heap[20*4096]=99;
    assert(runtime_undo_save()>=0);
    assert(VirtualFree(heap,0,MEM_RELEASE) && VirtualAlloc(heap,HEAP,MEM_RESERVE|MEM_COMMIT|MEM_WRITE_WATCH,PAGE_READWRITE)==heap);
    const UndoRange third[]={{heap,HEAP,watched,1}};
    assert(runtime_undo_start(third,1));
    heap[20*4096]=5;
    assert(runtime_undo_rewind(0)==1 && heap[20*4096]==0);
#endif
    printf("PASS: R2 undo log (%d rewinds over %d frames, up to %d saves back, all exact)\n",rewinds,FRAMES,deepest);
    return 0;
}
