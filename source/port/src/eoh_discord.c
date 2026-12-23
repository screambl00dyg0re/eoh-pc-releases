/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Discord status for Eyes of Heaven (see eoh_discord.h). Protocol (Discord's public RPC docs): frames
 * of op (u32 LE), length (u32 LE) and JSON. op 0 HANDSHAKE {"v":1,"client_id":ID} is answered by a
 * READY frame; op 1 FRAME carries commands (SET_ACTIVITY) and their replies; op 2 CLOSE; op 3 PING
 * must be answered with op 4 PONG and the same body. Discord accepts at most 5 activity updates per
 * 20 s, so updates are at least 4 s apart; the latest wanted status always wins. */
#include "eoh_discord.h"

#ifdef _WIN32
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* Big picture: the game's Iggy loading animation. Discord plays a GIF only from a web link (uploaded
 * art assets cannot move), so it is hosted in the public releases repo. */
#define EOH_DISCORD_IMAGE "https://raw.githubusercontent.com/screambl00dyg0re/eoh-pc-releases/main/discord/iggy-loading.gif"

static CRITICAL_SECTION lock;
static HANDLE wake, thread;
static volatile LONG stop_now, connected_now;
static const volatile unsigned char *switch_byte; /* the menu's on/off byte, read every second */
static char app[32], pipe_name[200];
static struct { int enabled; char details[128], state[128]; long long start; unsigned serial; } want;

static void json_text(char *out, size_t cap, const char *s) {
    size_t n=0;
    for (; *s && n+7<cap; ++s) {
        const unsigned char c=(unsigned char)*s;
        if (c=='"' || c=='\\') { out[n++]='\\'; out[n++]=(char)c; }
        else if (c<0x20) n+=(size_t)snprintf(out+n,cap-n,"\\u%04x",c);
        else out[n++]=(char)c;
    }
    out[n]=0;
}

static int pipe_write(HANDLE p, unsigned op, const char *json, size_t len) {
    unsigned char hdr[8];
    const unsigned l=(unsigned)len;
    memcpy(hdr,&op,4); memcpy(hdr+4,&l,4); /* x86: little endian */
    DWORD done=0;
    if (!WriteFile(p,hdr,8,&done,NULL) || done!=8) return 0;
    return !len || (WriteFile(p,json,(DWORD)len,&done,NULL) && done==len);
}

/* Reads one frame, waiting at most wait_ms for it to start. Returns the op, -1 on error or timeout. */
static int pipe_read(HANDLE p, char *body, size_t cap, unsigned *len, DWORD wait_ms) {
    DWORD avail=0;
    for (DWORD waited=0; ; waited+=20) {
        if (!PeekNamedPipe(p,NULL,0,NULL,&avail,NULL)) return -1;
        if (avail>=8) break;
        if (waited>=wait_ms || stop_now) return -1;
        Sleep(20);
    }
    unsigned char hdr[8]; DWORD got=0;
    if (!ReadFile(p,hdr,8,&got,NULL) || got!=8) return -1;
    unsigned op, n; memcpy(&op,hdr,4); memcpy(&n,hdr+4,4);
    if (n>=cap || n>65536) return -1;
    for (DWORD at=0; at<n; at+=got) if (!ReadFile(p,body+at,n-at,&got,NULL) || !got) return -1;
    body[n]=0; *len=n;
    return (int)op;
}

/* Waits for the reply carrying nonce (answers PINGs on the way). 1 = got it. */
static int await_reply(HANDLE p, const char *nonce) {
    char body[8192]; unsigned n=0;
    for (int frames=0; frames<8; ++frames) {
        const int op=pipe_read(p,body,sizeof(body),&n,3000);
        if (op<0 || op==2) return 0;
        if (op==3) { if (!pipe_write(p,4,body,n)) return 0; continue; }
        if (op==1 && (!nonce || strstr(body,nonce))) return !strstr(body,"\"evt\":\"ERROR\"");
    }
    return 0;
}

static HANDLE pipe_open(void) {
    for (int i=0;i<10;++i) {
        char name[220];
        snprintf(name,sizeof(name),"%s%d",pipe_name,i);
        /* identification level only: whatever answers on the pipe can't act as this user */
        HANDLE p=CreateFileA(name,GENERIC_READ|GENERIC_WRITE,0,NULL,OPEN_EXISTING,
                             SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION,NULL);
        if (p==INVALID_HANDLE_VALUE) continue;
        char hello[96];
        const int len=snprintf(hello,sizeof(hello),"{\"v\":1,\"client_id\":\"%s\"}",app);
        char body[8192]; unsigned n=0;
        if (pipe_write(p,0,hello,(size_t)len) && pipe_read(p,body,sizeof(body),&n,3000)==1 && strstr(body,"READY"))
            return p;
        CloseHandle(p);
    }
    return INVALID_HANDLE_VALUE;
}

static int send_activity(HANDLE p, int enabled, const char *details, const char *state, long long start, unsigned nonce_n) {
    char d[260], s[260], nonce[24], msg[1200];
    snprintf(nonce,sizeof(nonce),"eoh-%u",nonce_n);
    int len;
    if (!enabled) {
        len=snprintf(msg,sizeof(msg),"{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%lu},\"nonce\":\"%s\"}",
                     (unsigned long)GetCurrentProcessId(),nonce);
    } else {
        json_text(d,sizeof(d),details); json_text(s,sizeof(s),state);
        len=snprintf(msg,sizeof(msg),
                     "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%lu,\"activity\":{\"details\":\"%s\"%s%s%s,"
                     "\"timestamps\":{\"start\":%lld},\"assets\":{\"large_image\":\"" EOH_DISCORD_IMAGE "\","
                     "\"large_text\":\"JoJo's Bizarre Adventure: Eyes of Heaven, PC port\"}}},\"nonce\":\"%s\"}",
                     (unsigned long)GetCurrentProcessId(),d,*s ? ",\"state\":\"" : "",s,*s ? "\"" : "",start,nonce);
    }
    if (len<=0 || len>=(int)sizeof(msg)) return 0;
    return pipe_write(p,1,msg,(size_t)len) && await_reply(p,nonce);
}

static DWORD WINAPI discord_thread(void *arg) {
    (void)arg;
    HANDLE p=INVALID_HANDLE_VALUE;
    unsigned sent_serial=~0u, nonce=0;
    int sent_enabled=0;
    ULONGLONG last_send=0, last_try=0;
    for (;;) {
        WaitForSingleObject(wake,1000);
        const ULONGLONG now=GetTickCount64();
        int enabled; char details[128], state[128]; long long start; unsigned serial;
        EnterCriticalSection(&lock);
        enabled=want.enabled; serial=want.serial; start=want.start;
        memcpy(details,want.details,sizeof(details)); memcpy(state,want.state,sizeof(state));
        LeaveCriticalSection(&lock);
        if (switch_byte && !*switch_byte) enabled=0;
        if (stop_now) {
            if (p!=INVALID_HANDLE_VALUE) { if (sent_enabled) send_activity(p,0,"","",0,++nonce); CloseHandle(p); }
            InterlockedExchange(&connected_now,0);
            return 0;
        }
        if (p==INVALID_HANDLE_VALUE) {
            if (!enabled || (last_try && now-last_try<15000)) continue; /* Discord not running: retry every 15 s */
            last_try=now;
            p=pipe_open();
            if (p==INVALID_HANDLE_VALUE) continue;
            InterlockedExchange(&connected_now,1);
            sent_serial=~0u; sent_enabled=0;
        }
        /* Discord pings an idle connection; answer it (and notice a closed one). */
        DWORD avail=0;
        if (!PeekNamedPipe(p,NULL,0,NULL,&avail,NULL)) goto lost;
        if (avail>=8) {
            char body[8192]; unsigned n=0;
            const int op=pipe_read(p,body,sizeof(body),&n,0);
            if (op<0 || op==2 || (op==3 && !pipe_write(p,4,body,n))) goto lost;
        }
        if (serial==sent_serial && enabled==sent_enabled && now-last_send<60000) continue;
        if (!enabled && !sent_enabled) { sent_serial=serial; continue; }
        if (last_send && now-last_send<4000) continue; /* 5 updates per 20 s at most */
        if (!send_activity(p,enabled,details,state,start,++nonce)) goto lost;
        last_send=GetTickCount64(); sent_serial=serial; sent_enabled=enabled;
        if (!enabled) { CloseHandle(p); p=INVALID_HANDLE_VALUE; InterlockedExchange(&connected_now,0); last_try=0; }
        continue;
    lost:
        CloseHandle(p); p=INVALID_HANDLE_VALUE;
        InterlockedExchange(&connected_now,0);
        last_try=GetTickCount64();
    }
}

void eoh_discord_start(const char *app_id, const char *pipe_base) {
    if (thread || !app_id || !*app_id || strlen(app_id)>=sizeof(app)) return;
    for (const char *c=app_id; *c; ++c) if (*c<'0' || *c>'9') return;
    snprintf(app,sizeof(app),"%s",app_id);
    snprintf(pipe_name,sizeof(pipe_name),"%s",pipe_base && *pipe_base ? pipe_base : "\\\\.\\pipe\\discord-ipc-");
    InitializeCriticalSection(&lock);
    wake=CreateEventA(NULL,FALSE,FALSE,NULL);
    thread=CreateThread(NULL,64*1024,discord_thread,NULL,0,NULL);
}

void eoh_discord_set(int enabled, const char *details, const char *state) {
    if (!thread) return;
    if (!details) details="";
    if (!state) state="";
    EnterCriticalSection(&lock);
    const int changed=enabled!=want.enabled || strcmp(details,want.details) || strcmp(state,want.state);
    if (changed) {
        if (strcmp(details,want.details) || !want.start) want.start=(long long)time(NULL);
        want.enabled=enabled;
        snprintf(want.details,sizeof(want.details),"%s",details);
        snprintf(want.state,sizeof(want.state),"%s",state);
        ++want.serial;
    }
    LeaveCriticalSection(&lock);
    if (changed) SetEvent(wake);
}

void eoh_discord_stop(void) {
    if (!thread) return;
    InterlockedExchange(&stop_now,1);
    SetEvent(wake);
    WaitForSingleObject(thread,1500);
}

int eoh_discord_connected(void) { return thread && connected_now; }

void eoh_discord_switch(const volatile unsigned char *on) { switch_byte=on; }

#else
void eoh_discord_start(const char *app_id, const char *pipe_base) { (void)app_id; (void)pipe_base; }
void eoh_discord_set(int enabled, const char *details, const char *state) { (void)enabled; (void)details; (void)state; }
void eoh_discord_stop(void) {}
int eoh_discord_connected(void) { return 0; }
void eoh_discord_switch(const volatile unsigned char *on) { (void)on; }
#endif
