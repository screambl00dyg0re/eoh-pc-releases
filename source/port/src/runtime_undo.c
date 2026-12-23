// SPDX-License-Identifier: GPL-2.0-or-later
/* Rollback: saving and rewinding a fight's memory by changed pages only (used by src/runtime_r2.c).
 *
 * The shadow is a copy of the memory as it was at the latest save. A save finds the pages written since
 * then, keeps their old contents (from the shadow) in an undo log, and brings the shadow up to date.
 * Rewinding puts the logs back, newest first. A save so costs what the frame changed (about 8 MB), not
 * what the fight occupies (about 1.4 GB). The idea of the undo log comes from T5DR Online (no code of it).
 *
 * Watched ranges are private memory that Windows reports written pages of (MEM_WRITE_WATCH, see
 * src/runtime_memory.c); every page of an unwatched range is compared, so those must be small.
 * All calls come from the game thread, with the other threads that write these ranges asleep. */
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

enum { PAGE_BYTES=4096, MAX_RANGES=256 };
typedef struct { UndoRange r; unsigned char *shadow, *ignored; } Range;
typedef struct { uint32_t range, page; } Ref;
typedef struct { Ref *refs; unsigned char *old; size_t count, room; } Log;
static Range ranges[MAX_RANGES]; static int range_count;
static Log logs[UNDO_SAVES]; static unsigned newest, depth;      /* depth: logs that can be put back */
static Ref *dirty; static size_t dirty_count, dirty_room;
static void **written; static size_t written_room;
static int started;

static void *big_alloc(size_t size) {        /* zeroed; untouched parts cost no memory */
#ifdef _WIN32
    return VirtualAlloc(NULL,size,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
#else
    return calloc(1,size);
#endif
}
static void big_free(void *p) {
#ifdef _WIN32
    if (p) VirtualFree(p,0,MEM_RELEASE);
#else
    free(p);
#endif
}
static void *grown(void *p, size_t size) {
    void *n=realloc(p,size);
    if (!n) { fputs("STOP: out of memory (undo log)\n",stderr); exit(21); }
    return n;
}
static void add_dirty(uint32_t range, uint32_t page) {
    if (dirty_count==dirty_room) { dirty_room=dirty_room ? dirty_room*2 : 8192; dirty=grown(dirty,dirty_room*sizeof(*dirty)); }
    dirty[dirty_count++]=(Ref){range,page};
}
static unsigned char *live_page(Ref d) { return ranges[d.range].r.live+(size_t)d.page*PAGE_BYTES; }
static unsigned char *shadow_page(Ref d) { return ranges[d.range].shadow+(size_t)d.page*PAGE_BYTES; }
/* The last page of a range may be short (the random generator's index is 4 bytes). */
static size_t page_size(Ref d) {
    const size_t at=(size_t)d.page*PAGE_BYTES, left=ranges[d.range].r.size-at;
    return left<PAGE_BYTES ? left : PAGE_BYTES;
}
/* The pages written since the last call that really differ from the shadow. Returns 0 on failure. */
static int find_dirty(void) {
    dirty_count=0;
    for (int i=0;i<range_count;++i) {
        const Range *g=&ranges[i];
        const size_t pages=(g->r.size+PAGE_BYTES-1)/PAGE_BYTES;
#ifdef _WIN32
        if (g->r.watched) {
            if (written_room<pages) { written_room=pages; written=grown(written,pages*sizeof(*written)); }
            ULONG_PTR n=written_room; DWORD grain;
            if (GetWriteWatch(WRITE_WATCH_FLAG_RESET,g->r.live,g->r.size,written,&n,&grain)) return 0;
            for (ULONG_PTR k=0;k<n;++k) add_dirty((uint32_t)i,(uint32_t)(((unsigned char *)written[k]-g->r.live)/PAGE_BYTES));
            continue;
        }
#endif
        for (size_t p=0;p<pages;++p) add_dirty((uint32_t)i,(uint32_t)p);
    }
    size_t kept=0;
    for (size_t k=0;k<dirty_count;++k) {
        const Ref d=dirty[k];
        if (ranges[d.range].ignored[d.page] || !memcmp(live_page(d),shadow_page(d),page_size(d))) continue;
        dirty[kept++]=d;
    }
    dirty_count=kept;
    return 1;
}
static int same_range(const UndoRange *a, const UndoRange *b) {
    return a->live==b->live && a->size==b->size && a->watched==b->watched && a->made==b->made;
}
int runtime_undo_start(const UndoRange *wanted, int count) {
    static Range next[MAX_RANGES];
    depth=0;
    if (count>MAX_RANGES) return 0;
    for (int i=0;i<count;++i) {
        next[i]=(Range){wanted[i],NULL,NULL};
        /* A range known from before keeps its shadow: the write watch covers all that happened since. */
        for (int k=0;k<range_count && !next[i].shadow;++k)
            if (ranges[k].shadow && same_range(&ranges[k].r,&wanted[i])) { next[i]=ranges[k]; ranges[k].shadow=ranges[k].ignored=NULL; }
        if (next[i].shadow) continue;
        next[i].shadow=big_alloc(wanted[i].size);
        next[i].ignored=big_alloc(wanted[i].size/PAGE_BYTES+1);
        if (!next[i].shadow || !next[i].ignored) return 0;
        /* The first time, the write watch knows every page written since the memory was made. */
        if (started || !wanted[i].watched) memcpy(next[i].shadow,wanted[i].live,wanted[i].size);
    }
    for (int k=0;k<range_count;++k) { big_free(ranges[k].shadow); big_free(ranges[k].ignored); }
    memcpy(ranges,next,(size_t)count*sizeof(*next)); range_count=count;
    started=1;
    if (!find_dirty()) return 0;
    for (size_t k=0;k<dirty_count;++k) memcpy(shadow_page(dirty[k]),live_page(dirty[k]),page_size(dirty[k]));
    return 1;
}
/* Pages that change while the game stands still belong to sound threads: from now on they are left alone. */
long runtime_undo_ignore_changes(void) {
    if (!find_dirty()) return -1;
    static int shown;
    for (size_t k=0;k<dirty_count;++k) {
        ranges[dirty[k].range].ignored[dirty[k].page]=1;
        const unsigned char *now=live_page(dirty[k]), *was=shadow_page(dirty[k]);
        for (size_t i=0;i<page_size(dirty[k]) && shown<60;i+=4) if (memcmp(now+i,was+i,4)) {
            printf("R2 fast: left alone: page %p, changed at +0x%x\n",(const void *)now,(unsigned)i); ++shown;
        }
    }
    return (long)dirty_count;
}
long runtime_undo_save(void) {
    if (!find_dirty()) return -1;
    newest=(newest+1)%UNDO_SAVES;
    if (depth<UNDO_SAVES) ++depth;
    Log *l=&logs[newest];
    if (l->room<dirty_count) {
        l->room=dirty_count+dirty_count/2+1024;
        l->refs=grown(l->refs,l->room*sizeof(*l->refs)); l->old=grown(l->old,l->room*PAGE_BYTES);
    }
    l->count=dirty_count;
    if (dirty_count) memcpy(l->refs,dirty,dirty_count*sizeof(*dirty));
    for (size_t k=0;k<dirty_count;++k) {
        const size_t n=page_size(dirty[k]);
        memcpy(l->old+k*PAGE_BYTES,shadow_page(dirty[k]),n);
        memcpy(shadow_page(dirty[k]),live_page(dirty[k]),n);
    }
    return (long)dirty_count;
}
/* Back to the save made `saves` saves before the latest one (0: the latest). Returns the pages put back. */
long runtime_undo_rewind(unsigned saves) {
    if (saves>depth || !find_dirty()) return -1;
    long pages=0;
    for (size_t k=0;k<dirty_count;++k,++pages) memcpy(live_page(dirty[k]),shadow_page(dirty[k]),page_size(dirty[k]));
    for (;saves;--saves,--depth,newest=(newest+UNDO_SAVES-1)%UNDO_SAVES) {
        const Log *l=&logs[newest];
        for (size_t k=0;k<l->count;++k,++pages) {
            const size_t n=page_size(l->refs[k]);
            memcpy(live_page(l->refs[k]),l->old+k*PAGE_BYTES,n);
            memcpy(shadow_page(l->refs[k]),l->old+k*PAGE_BYTES,n);
        }
    }
    /* Our own writes count as written: forget them. */
#ifdef _WIN32
    for (int i=0;i<range_count;++i) if (ranges[i].r.watched) ResetWriteWatch(ranges[i].r.live,ranges[i].r.size);
#endif
    return pages;
}
