// SPDX-License-Identifier: GPL-2.0-or-later
/* Write-watched game memory (SPARTAN_R2=2, src/runtime_memory.c): it must behave as the normal mappings
 * do, for the game and for the GPU's reads and writes, and fall back to one when it is split or aliased.
 * Windows only (build.sh --test). */
#include "../src/runtime_memory.c"

uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) { (void)table; (void)count; (void)nid; return 0; }
static __thread int32_t errno_slot;
int32_t *runtime_errno(void) { return &errno_slot; }

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#cond); exit(1); } } while (0)
static int watched(const void *p) { const size_t r=region_index((uintptr_t)p); return regions[r].mapped==WATCHED; }
static size_t written_pages(void *p, uint64_t size) {
    void *list[64]; ULONG_PTR n=64; DWORD grain;
    CHECK(!GetWriteWatch(WRITE_WATCH_FLAG_RESET,p,size,list,&n,&grain));
    return n;
}

int main(void) {
    _putenv_s("SPARTAN_R2","2");
    runtime_memory_reserve();
    int64_t phys=0, gpu_phys=0;
    void *heap=NULL, *gpu=NULL;
    CHECK(!direct_allocate(0,(int64_t)POOL_SIZE,64*PAGE,0,0,&phys));
    CHECK(!direct_map(&heap,64*PAGE,3,0,phys,0));
    CHECK(!direct_allocate(0,(int64_t)POOL_SIZE,4*PAGE,0,0,&gpu_phys));
    CHECK(!direct_map(&gpu,4*PAGE,0x33,0,gpu_phys,0));
    CHECK(watched(heap) && !watched(gpu));       /* what the GPU sees keeps its normal mapping */
    unsigned char *h=heap;
    CHECK(h[0]==0 && h[64*PAGE-1]==0);
    written_pages(h,64*PAGE);
    h[5]=1; h[3*4096]=2; h[3*4096+1]=3;
    CHECK(written_pages(h,64*PAGE)==2);
    CHECK(written_pages(h,64*PAGE)==0);

    /* The GPU's way in and out sees the same bytes. */
    unsigned char in[3]={7,8,9}, out[3]={0};
    CHECK(runtime_memory_write_backing((uintptr_t)h+100,in,3) && h[101]==8);
    runtime_memory_read_backing((uintptr_t)h+100,out,3);
    CHECK(!memcmp(in,out,3));
    RuntimeRange ranges[16]; uint64_t span;
    const size_t n=runtime_memory_ranges(ranges,16,&span);
    CHECK(n==2 && ranges[0].host==h && ranges[1].host!=(const unsigned char *)gpu);

    /* A changed protection, then part of it unmapped: the rest keeps contents and protection. */
    CHECK(!kernel_mprotect(h+32*PAGE,PAGE,1));
    h[40*PAGE]=44;
    const uint64_t before=runtime_memory_changes;
    CHECK(!direct_unmap(h+8*PAGE,8*PAGE));
    CHECK(runtime_memory_changes>before && !watched(h) && h[5]==1 && h[40*PAGE]==44);
    MEMORY_BASIC_INFORMATION m;
    CHECK(VirtualQuery(h+32*PAGE,&m,sizeof(m)) && m.Protect==PAGE_READONLY);
    runtime_memory_read_backing((uintptr_t)h+100,out,3);
    CHECK(!memcmp(in,out,3));

    /* C library memory: released and mapped again, it starts at zero and is watched again. */
    void *flex=NULL;
    CHECK(!map_flexible(&flex,8*PAGE,3,0) && watched(flex));
    memset(flex,0x55,8*PAGE);
    void *const old=flex;
    CHECK(!release_flexible(flex,8*PAGE));
    flex=NULL;
    CHECK(!map_flexible(&flex,8*PAGE,3,0) && watched(flex) && flex==old && ((unsigned char *)flex)[100]==0);
    puts("PASS: R2 watched memory (as normal memory for the game and the GPU; changed pages are reported)");
    fflush(stdout);
    _Exit(0);
}
