/* A mod the game has open can be switched off (renamed to .cpk.off), and this launch keeps reading it (Windows). */
#include "../src/runtime_file.c"
#undef NDEBUG
#include <assert.h>
static int32_t guest_errno;
int32_t *runtime_errno(void) { return &guest_errno; }
int32_t runtime_guest_errno(int e) { return e; }
uint64_t runtime_wait_begin(void) { return 0; }
void runtime_wait_note(const char *what,uintptr_t id) { (void)what; (void)id; }
const char *runtime_thread_current_name(void) { return "test"; }
void runtime_wait_end(const char *what,uint64_t start,const char *detail,long long arg) { (void)what; (void)start; (void)detail; (void)arg; }
uintptr_t runtime_lookup(const RuntimeExport *table,size_t n,const char *name) {
    for (size_t i=0;i<n;++i) if (!strcmp(table[i].name,name)) return (uintptr_t)table[i].function;
    return 0;
}
int main(int argc,char **argv) {
    assert(argc==2); /* an empty folder */
    char mod[600],off[600],game[600],user[600],plain[700];
    snprintf(mod,sizeof(mod),"%s/a.cpk",argv[1]);
    snprintf(off,sizeof(off),"%s/a.cpk.off",argv[1]);
    snprintf(game,sizeof(game),"%s/game",argv[1]);
    snprintf(user,sizeof(user),"%s/user",argv[1]);
    snprintf(plain,sizeof(plain),"%s/plain.bin",game);
    assert(!mkdir(game,0755));
    const char *names[]={mod,plain};
    for (int i=0;i<2;++i) { FILE *f=fopen(names[i],"wb"); assert(f && fputs("modded",f)>=0 && !fclose(f)); }
    runtime_file_configure(game,user);
    const char *slot="/app0/data/patch/1/data.cpk";
    assert(!runtime_file_mount(slot,mod));
    char text[8]={0};
    GuestStat info;
    const int fd=(int)do_open(slot,0,0);
    assert(fd>=3 && do_read(fd,text,3)==3 && !strcmp(text,"mod"));
    assert(do_open(slot,2,0)==-EROFS);
    assert(!rename(mod,off));                                       /* switched off while the game has it open */
    assert(do_read(fd,text,3)==3 && !strcmp(text,"ded"));           /* the open file reads on */
    assert(!do_stat(slot,&info) && info.size==6);
    const int again=(int)do_open(slot,0,0);                         /* and it can be opened once more */
    assert(again>=3 && do_read(again,text,6)==6 && !strcmp(text,"modded"));
    assert(!rename(off,mod));                                       /* on again, with both still open */
    assert(!do_close(fd) && !do_close(again));
    assert(!unlink(mod) && do_open(slot,0,0)==-ENOENT);             /* really gone: not found, as before */
    const int other=(int)do_open("/app0/plain.bin",0,0);            /* the game's own files open as before */
    assert(other>=3 && do_read(other,text,6)==6 && rename(plain,off) && !do_close(other));
    puts("PASS: a mod is switched off and on while the game has it open");
    return 0;
}
