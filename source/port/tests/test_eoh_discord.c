/* SPDX-License-Identifier: GPL-2.0-or-later */
/* src/eoh_discord.c against a fake Discord on a test pipe: handshake, the SET_ACTIVITY it sends (text,
 * escaping, clock, picture), a PING in between, clearing when switched off, and nothing at all
 * without an application ID. Never touches the real Discord. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "eoh_discord.h"

static void put(HANDLE p, unsigned op, const char *s) {
    unsigned n=(unsigned)strlen(s); unsigned char h[8]; DWORD d;
    memcpy(h,&op,4); memcpy(h+4,&n,4);
    assert(WriteFile(p,h,8,&d,NULL) && d==8);
    assert(!n || (WriteFile(p,s,n,&d,NULL) && d==n));
}
static unsigned get(HANDLE p, char *body, size_t cap) {
    unsigned char h[8]; DWORD d;
    assert(ReadFile(p,h,8,&d,NULL) && d==8);
    unsigned op, n; memcpy(&op,h,4); memcpy(&n,h+4,4);
    assert(n<cap);
    for (DWORD at=0; at<n; at+=d) assert(ReadFile(p,body+at,n-at,&d,NULL) && d);
    body[n]=0;
    return op;
}
static void reply_to(HANDLE p, const char *body) {
    const char *k=strstr(body,"\"nonce\":\"");
    assert(k);
    char nonce[32]={0}; k+=9;
    for (int i=0; i<31 && k[i]!='"'; ++i) nonce[i]=k[i];
    char msg[128];
    snprintf(msg,sizeof(msg),"{\"cmd\":\"SET_ACTIVITY\",\"data\":{},\"evt\":null,\"nonce\":\"%s\"}",nonce);
    put(p,1,msg);
}

int main(void) {
    char base[96], name[100], body[4096];
    snprintf(base,sizeof(base),"\\\\.\\pipe\\eoh-discord-test-%lu-",(unsigned long)GetCurrentProcessId());
    snprintf(name,sizeof(name),"%s0",base);
    HANDLE srv=CreateNamedPipeA(name,PIPE_ACCESS_DUPLEX,PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT,1,8192,8192,0,NULL);
    assert(srv!=INVALID_HANDLE_VALUE);

    /* No application ID, or one that is not digits: inert. */
    eoh_discord_start("",base);
    eoh_discord_start("12ab",base);
    eoh_discord_set(1,"x","y");
    assert(!eoh_discord_connected());

    eoh_discord_start("123456789012345678",base);
    eoh_discord_set(1,"Story Mode","Says \"ORA\" \\ twice");
    assert(ConnectNamedPipe(srv,NULL) || GetLastError()==ERROR_PIPE_CONNECTED);
    assert(get(srv,body,sizeof(body))==0);
    assert(strstr(body,"\"v\":1") && strstr(body,"\"client_id\":\"123456789012345678\""));
    put(srv,1,"{\"cmd\":\"DISPATCH\",\"data\":{\"v\":1},\"evt\":\"READY\",\"nonce\":null}");

    assert(get(srv,body,sizeof(body))==1);
    printf("activity: %s\n",body);
    assert(strstr(body,"\"cmd\":\"SET_ACTIVITY\""));
    assert(strstr(body,"\"details\":\"Story Mode\""));
    assert(strstr(body,"\"state\":\"Says \\\"ORA\\\" \\\\ twice\""));
    assert(strstr(body,"\"timestamps\":{\"start\":"));
    assert(strstr(body,"\"large_image\":\"https://raw.githubusercontent.com/screambl00dyg0re/eoh-pc-releases/main/discord/iggy-loading.gif\""));
    char pid[32]; snprintf(pid,sizeof(pid),"\"pid\":%lu",(unsigned long)GetCurrentProcessId());
    assert(strstr(body,pid));
    put(srv,3,"{\"ping\":1}");            /* a PING before the reply is answered with a PONG */
    assert(get(srv,body,sizeof(body))==4 && !strcmp(body,"{\"ping\":1}"));
    snprintf(body,sizeof(body),"%s","{\"nonce\":\"eoh-1\"}");
    reply_to(srv,body);
    for (int i=0; i<50 && !eoh_discord_connected(); ++i) Sleep(20);
    assert(eoh_discord_connected());

    /* Same text again: nothing is sent. A new line: sent, at least 4 s after the last one. */
    eoh_discord_set(1,"Story Mode","Says \"ORA\" \\ twice");
    const ULONGLONG t0=GetTickCount64();
    eoh_discord_set(1,"Free Battle","Fighting");
    assert(get(srv,body,sizeof(body))==1);
    assert(GetTickCount64()-t0>=3000);
    assert(strstr(body,"\"details\":\"Free Battle\"") && strstr(body,"\"state\":\"Fighting\""));
    reply_to(srv,body);

    /* Switched off: one SET_ACTIVITY without an activity clears the profile. */
    eoh_discord_set(0,"","");
    assert(get(srv,body,sizeof(body))==1);
    assert(strstr(body,"SET_ACTIVITY") && !strstr(body,"activity\":"));
    reply_to(srv,body);

    eoh_discord_stop();
    CloseHandle(srv);
    puts("eoh-discord-test: PASS");
    return 0;
}
