/* libSceAjm batch ids (runtime_ajm.c). Eyes of Heaven's voice player collects each decode batch
 * by polling its id, and when a voice stops it waits on that voice's last id once more, even if
 * the batch was already collected. That late wait must not collect another voice's batch.
 * Standalone: runtime_ajm.c with LibAtrac9 and MP3 stubs, so it runs on Windows too.
 * Running it with SPARTAN_AJM_REUSE_IDS=1 (the old ids) fails, which shows the test catches it. */
#define _GNU_SOURCE
#include "runtime.h"
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define ERR_INVALID_BATCH ((int32_t)0x80930004)
typedef int32_t (ABI *Initialize)(int64_t,uint32_t *);
typedef int32_t (ABI *Register)(uint32_t,uint32_t,int64_t);
typedef int32_t (ABI *Start)(uint32_t,unsigned char *,uint32_t,int,void *,uint32_t *);
typedef int32_t (ABI *Wait)(uint32_t,uint32_t,uint32_t,void *);

uintptr_t runtime_lookup(const RuntimeExport *table,size_t count,const char *name) {
    for (size_t i=0;i<count;++i) if (!strcmp(name,table[i].name)) return (uintptr_t)table[i].function;
    return 0;
}
int runtime_mp3_parse(const unsigned char *data,uint32_t size,int parse_ofl,int layer3_only,Mp3Frame *frame) {
    (void)data; (void)size; (void)parse_ofl; (void)layer3_only; (void)frame; return -1;
}
Mp3Decoder *runtime_mp3_open(void) { return NULL; }
void runtime_mp3_close(Mp3Decoder *decoder) { (void)decoder; }
void runtime_mp3_reset(Mp3Decoder *decoder) { (void)decoder; }
int runtime_mp3_decode(Mp3Decoder *decoder,const unsigned char *data,int size,float *pcm,int max_samples,int *channels) {
    (void)decoder; (void)data; (void)size; (void)pcm; (void)max_samples; (void)channels; return -1;
}
#define GET(t,n) ((t)runtime_ajm_resolve(n))

int main(void) {
    Initialize initialize=GET(Initialize,"sceAjmInitialize");
    Register module_register=GET(Register,"sceAjmModuleRegister");
    Start start=GET(Start,"sceAjmBatchStartBuffer");
    Wait wait=GET(Wait,"sceAjmBatchWait");
    assert(initialize && module_register && start && wait);
    uint32_t context=0;
    assert(initialize(0,&context)==0 && context);
    assert(module_register(context,1,0)==0);
    unsigned char empty[8]={0};

    /* Voice A starts a batch and its update collects it. */
    uint32_t a=0;
    assert(start(context,empty,0,0x28,NULL,&a)==0 && a);
    assert(wait(context,a,0,NULL)==0);
    /* Voice B starts a batch: it must not get A's id back... */
    uint32_t b=0;
    assert(start(context,empty,0,0x28,NULL,&b)==0 && b);
    assert(b!=a);
    /* ...so when A stops and waits on its old id again, nothing is collected... */
    assert(wait(context,a,0x10,NULL)==ERR_INVALID_BATCH);
    /* ...and B's update still finds its own batch. */
    assert(wait(context,b,0,NULL)==0);
    assert(wait(context,b,0,NULL)==ERR_INVALID_BATCH);

    /* Many voices over a match: an id is never handed out twice while it could be stale. */
    uint32_t seen[2000];
    for (int i=0;i<2000;++i) {
        assert(start(context,empty,0,0x28,NULL,&seen[i])==0);
        assert(wait(context,seen[i],0,NULL)==0);
        for (int j=0;j<i;++j) assert(seen[j]!=seen[i]);
    }
    puts("ajm tests passed");
    return 0;
}
