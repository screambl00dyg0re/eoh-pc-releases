/* System services for an offline, single-user console:
 *   - one local user (id 1) who is logged in but not signed in to PSN;
 *   - network cable unplugged: NetCtl disconnected, sockets unavailable;
 *   - common dialogs complete immediately (no UI is drawn yet);
 *   - the whole package is installed (PlayGo reports every chunk local).
 * Every entry here is an explicit contract; unknown functions still stop. */
#define _GNU_SOURCE
#include "runtime.h"
#include "gpu/spartanportgpu.h"
#ifdef SPARTAN_ONLINE_BUILD
#include "gpu/spartanportnet.h"
#endif
#include "eoh_trophy_texts.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

#define USER_ID 1
#define USER_NAME "Player"
#define ORBIS_OK 0
#define USER_INVALID_ARGUMENT ((int32_t)0x80960005)
#define USER_NO_EVENT ((int32_t)0x80960007)
#define SYSTEM_NO_EVENT ((int32_t)0x80A10004)
#define SYSTEM_PARAMETER ((int32_t)0x80A10003)
#define NET_CTL_NOT_CONNECTED ((int32_t)0x80412108)
#define NET_CTL_INVALID_ADDR ((int32_t)0x80412107)
#define NP_SIGNED_OUT ((int32_t)0x80550006)
#define NP_INVALID_ARGUMENT ((int32_t)0x80550003)
#define NET_ENETUNREACH ((int32_t)0x80410133)
#define NET_EINVAL ((int32_t)0x80410116)
#define HTTP_NETWORK ((int32_t)0x80431063)
#define DIALOG_NOT_INITIALIZED ((int32_t)0x80B80003)
#define PLAYGO_BAD_HANDLE ((int32_t)0x80B20009)
#define PLAYGO_BAD_POINTER ((int32_t)0x80B2000A)
#define PLAYGO_BAD_SIZE ((int32_t)0x80B2000B)
#define PLAYGO_BAD_CHUNK ((int32_t)0x80B2000C)
#define AUDIO_IN_NOT_OPENED ((int32_t)0x80260109)
#define TROPHY_INVALID ((int32_t)0x80551604)

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static int next_id=1;
static int new_id(void) { pthread_mutex_lock(&lock); int id=next_id++; pthread_mutex_unlock(&lock); return id; }
static void note(const char *what) { printf("Runtime: %s\n",what); }

/* ---- UserService ---- */
static int login_event_pending=1;
static ABI int32_t user_initialize(const void *params) { (void)params; note("UserService initialized (user 1 logged in)"); return 0; }
static ABI int32_t user_terminate(void) { return 0; }
static ABI int32_t user_initial(int32_t *id) { if (!id) return USER_INVALID_ARGUMENT; *id=USER_ID; return 0; }
static ABI int32_t user_list(int32_t *ids) {
    if (!ids) return USER_INVALID_ARGUMENT;
    ids[0]=USER_ID; ids[1]=ids[2]=ids[3]=-1; return 0;
}
static ABI int32_t user_name(int32_t id,char *name,uint64_t size) {
    if (id!=USER_ID || !name) return USER_INVALID_ARGUMENT;
    if (sizeof USER_NAME>size) return (int32_t)0x8096000a; /* BUFFER_TOO_SHORT */
    strcpy(name,USER_NAME); return 0;
}
static ABI int32_t user_event(int32_t *event) {
    if (!event) return USER_INVALID_ARGUMENT;
    pthread_mutex_lock(&lock);
    int pending=login_event_pending; login_event_pending=0;
    pthread_mutex_unlock(&lock);
    if (!pending) return USER_NO_EVENT;
    event[0]=0; event[1]=USER_ID; /* LOGIN */
    return 0;
}

/* ---- SystemService ---- */
static int chosen_language=1;
void runtime_set_language(int id) { chosen_language=id; }
static int language(void) { const char *v=getenv("SPARTAN_LANGUAGE"); return v && *v ? atoi(v) : chosen_language; }
static int menu_confirm_is_swapped(const char *s) {
    if (!s) return 0;
    while (*s==' ' || *s=='\t') s++;
    if (!strcmp(s,"1")) return 1;
#ifdef _WIN32
    return !_stricmp(s,"circle") || !_stricmp(s,"swapped") || !_stricmp(s,"true") || !_stricmp(s,"yes") || !_stricmp(s,"on");
#else
    return !strcasecmp(s,"circle") || !strcasecmp(s,"swapped") || !strcasecmp(s,"true") || !strcasecmp(s,"yes") || !strcasecmp(s,"on");
#endif
}
static ABI int32_t system_param(int32_t id,int32_t *value) {
    if (!value) return SYSTEM_PARAMETER;
    switch (id) {
    case 1: *value=language(); break;           /* language (1 = English US, 8 = Russian) */
    case 2: *value=1; break;                    /* date format DD/MM/YYYY */
    case 3: *value=1; break;                    /* 24-hour clock */
#ifdef _WIN32
    case 4: *value=(int32_t)(compat_utc_offset(time(NULL))/60); break;
#else
    case 4: { time_t now=time(NULL); struct tm t; localtime_r(&now,&t); *value=(int32_t)(t.tm_gmtoff/60); break; }
#endif
    case 5: *value=0; break;                    /* summer time */
    case 7: *value=0; break;                    /* parental level off */
    case 1000: {
        const char *v=getenv("SPARTAN_MENU_CONFIRM_SWAP");
        if (!v || !*v) v=getenv("SPARTAN_MENU_CONFIRM");
        int swapped=0;
        if (v && *v) {
            swapped=menu_confirm_is_swapped(v);
        } else {
            swapped=spartanportgpu_menu_confirm_swap();
        }
        *value=swapped ? 0 : 1;                 /* enter button: 1 = cross, 0 = circle */
        break;
    }
    default: fprintf(stderr,"STOP: unsupported system parameter %d\n",id); exit(21);
    }
    return 0;
}
static ABI int32_t system_param_string(int32_t id,char *out,uint64_t size) {
    if (!out) return SYSTEM_PARAMETER;
    if (id!=6) { fprintf(stderr,"STOP: unsupported system string parameter %d\n",id); exit(21); }
    static const char name[]="PS4";                /* system name */
    if (size<sizeof name) return SYSTEM_PARAMETER;
    memcpy(out,name,sizeof name); return 0;
}
static ABI int32_t system_status(unsigned char *status) {
    if (!status) return SYSTEM_PARAMETER;
    memset(status,0,12); /* event_num=0, no overlay, foreground, normal CPU mode */
#ifdef SPARTAN_ONLINE_BUILD
    /* the game reads system events only when the status counts some (inv1: an accepted invitation sat unread) */
    if (spartanportnet_enabled()) { const int32_t n=spartanportnet_system_event_count(); memcpy(status,&n,4); }
#endif
    return 0;
}
/* Online: the events the online libraries post, e.g. an accepted invitation (SESSION_INVITATION), after which the
 * game joins the inviter's session by itself (spartanport_net_invite.cpp). */
static ABI int32_t system_event(void *event) {
#ifdef SPARTAN_ONLINE_BUILD
    if (event && spartanportnet_enabled() && spartanportnet_system_event(event)) {
        uint32_t type; memcpy(&type,event,4);
        printf("Runtime: system event 0x%08x for the game\n",type);
        fflush(stdout);
        return 0;
    }
#endif
    (void)event; return SYSTEM_NO_EVENT;
}
static ABI int32_t hide_splash(void) { note("SystemService: splash screen hidden"); return 0; }
static ABI int32_t safe_area(float *info) { if (!info) return SYSTEM_PARAMETER; *info=1.0f; return 0; } /* full screen */
static ABI int32_t disable_music_player(void) { return 0; }
static ABI int32_t launch_browser(void) { note("SystemService: web browser request ignored (offline)"); return 0; }

/* ---- NetCtl / Net / Http / Ssl: no network ---- */
static int32_t net_errno;
static ABI int32_t net_init(void) { return 0; }
static ABI int32_t net_term(void) { return 0; }
static ABI int32_t *net_errno_loc(void) { return &net_errno; }
static ABI int32_t net_pool_create(const char *name,int size,int flags) { (void)name; (void)size; (void)flags; return new_id(); }
static ABI int32_t net_pool_destroy(int id) { (void)id; return 0; }
static ABI int32_t net_unreachable(void) { net_errno=51; return NET_ENETUNREACH; }
static ABI int32_t net_epoll_create(const char *name,int flags) { (void)name; (void)flags; return new_id(); }
static ABI int32_t net_epoll_destroy(int id) { (void)id; return 0; }
static ABI int32_t net_resolver_create(const char *name,int pool,int flags) { (void)name; (void)pool; (void)flags; return new_id(); }
static ABI int32_t net_resolver_destroy(int id) { (void)id; return 0; }
static ABI uint16_t net_htons(uint16_t v) { return htons(v); }
static ABI uint16_t net_ntohs(uint16_t v) { return ntohs(v); }
static ABI uint32_t net_htonl(uint32_t v) { return htonl(v); }
static ABI uint32_t net_ntohl(uint32_t v) { return ntohl(v); }
static ABI int32_t net_pton(int af,const char *src,void *dst) {
    if (af!=2) { net_errno=47; return NET_EINVAL; }
    return inet_pton(AF_INET,src,dst);
}
static ABI const char *net_ntop(int af,const void *src,char *dst,uint32_t size) {
    if (af!=2) { net_errno=47; return NULL; }
    return inet_ntop(AF_INET,src,dst,size);
}
static ABI int32_t netctl_state(int32_t *state) { if (!state) return NET_CTL_INVALID_ADDR; *state=0; return 0; }
static ABI int32_t netctl_info(int code,void *info) { (void)code; (void)info; return NET_CTL_NOT_CONNECTED; }
static ABI int32_t netctl_register(void *cb,void *arg,int32_t *cid) { (void)cb; (void)arg; if (!cid) return NET_CTL_INVALID_ADDR; *cid=new_id(); return 0; }
static ABI int32_t netctl_check(void) { return 0; }
static ABI int32_t netctl_unregister(int cid) { (void)cid; return 0; }
static ABI int32_t netctl_nat(uint32_t *info) {
    if (!info) return NET_CTL_INVALID_ADDR;
    info[1]=0; info[2]=3; info[3]=0; /* stun failed, NAT type 3, no mapped address */
    return 0;
}
static ABI int32_t netctl_result(int32_t event,int32_t *error) {
    (void)event;
    if (!error) return NET_CTL_INVALID_ADDR;
    *error=0; return 0;
}
static ABI int32_t lib_init_id(void) { return new_id(); }
static ABI int32_t ok_void(void) { return 0; }
static ABI int32_t http_fail(void) { return HTTP_NETWORK; }
/* Percent-encodes everything but the RFC 3986 unreserved characters. */
static int uri_unreserved(unsigned char c) {
    return (c>='A' && c<='Z') || (c>='a' && c<='z') || (c>='0' && c<='9') || c=='-' || c=='_' || c=='.' || c=='~';
}
static ABI int32_t http_uri_escape(char *out,uint64_t *require,uint64_t prepare,const char *in) {
    if (!in) return (int32_t)0x80431077; /* HTTP INVALID_VALUE */
    static const char hex[]="0123456789ABCDEF";
    uint64_t needed=1;
    for (const unsigned char *s=(const unsigned char *)in;*s;++s) needed+=uri_unreserved(*s) ? 1 : 3;
    if (require) *require=needed;
    if (!out) return 0;
    if (prepare<needed) return (int32_t)0x80431022; /* HTTP OUT_OF_MEMORY */
    for (const unsigned char *s=(const unsigned char *)in;*s;++s) {
        if (uri_unreserved(*s)) *out++=(char)*s;
        else { *out++='%'; *out++=hex[*s>>4]; *out++=hex[*s&15]; }
    }
    *out=0; return 0;
}
/* Objects are created so setup code proceeds; any transfer fails as unplugged. */
static ABI int32_t http_object(void) { return new_id(); }
static ABI int32_t http_epoll(int32_t ctx,void **handle) {
    (void)ctx;
    if (!handle) return (int32_t)0x80431077; /* HTTP INVALID_VALUE */
    *handle=(void *)(uintptr_t)(0x100+new_id()); return 0;
}
static ABI int32_t http_wait(void *handle,void *events,int32_t max,int64_t timeout) {
    (void)handle; (void)events; (void)max;
#ifdef _WIN32
    if (timeout>0) compat_sleep_ns((uint64_t)timeout*1000);
#else
    if (timeout>0) { struct timespec t={timeout/1000000,(timeout%1000000)*1000}; nanosleep(&t,NULL); }
#endif
    return 0; /* no events: nothing is in flight */
}

/* ---- NP (PSN): signed out ---- */
static ABI int32_t np_state(int32_t user,int32_t *state) {
    if (!state) return NP_INVALID_ARGUMENT;
    (void)user; *state=1; /* SIGNED_OUT */
    return 0;
}
static ABI int32_t np_signed_out(void) { return NP_SIGNED_OUT; }
static ABI int32_t np_register(void *cb,void *arg) { (void)cb; (void)arg; return new_id(); }
static ABI void np_register_void(void *cb,void *arg) { (void)cb; (void)arg; }
static ABI int32_t np_request(const void *param) { (void)param; return new_id(); }
static ABI int32_t np_request_ctx(int32_t ctx,const void *param) { (void)ctx; (void)param; return new_id(); }
static ABI int32_t np_poll(int32_t request,int32_t *result) { (void)request; if (result) *result=NP_SIGNED_OUT; return 0; }
static ABI int32_t np_compare(const void *a,const void *b) {
    if (!a || !b) return NP_INVALID_ARGUMENT;
    return memcmp(a,b,16) ? (int32_t)0x80550609 : 0; /* NP_UTIL NOT_MATCH */
}

/* ---- Voice chat: ports exist, carry no audio ---- */
static ABI int32_t voice_port(void *param,uint32_t *port) { (void)param; if (!port) return (int32_t)0x8029000b; *port=(uint32_t)new_id(); return 0; }
static ABI int32_t voice_qos_local(int32_t *id) { if (!id) return (int32_t)0x80ac0005; *id=new_id(); return 0; }
static ABI int32_t voice_read(uint32_t port,void *data,uint32_t *size) { (void)port; (void)data; if (size) *size=0; return 0; }
static ABI int32_t voice_write(uint32_t port,const void *data,uint32_t *size) { (void)port; (void)data; (void)size; return 0; }
static ABI int32_t voice_info(uint32_t port,uint32_t *info) {
    (void)port;
    if (!info) return (int32_t)0x8029000b;
    memset(info,0,40); /* type, state=unconnected, no bytes available */
    return 0;
}

/* ---- Common dialogs: nothing is displayed; an opened dialog finishes. ---- */
typedef struct { const char *name; int initialized, status; uint32_t button; int32_t result; } Dialog;
static Dialog dialogs[]={{"CommonDialog",0,0,0,0},{"MsgDialog",0,0,0,0},{"SaveDataDialog",0,0,0,0},
                         {"NpProfileDialog",0,0,0,0},{"NpCommerceDialog",0,0,0,0},{"ImeDialog",0,0,0,0},
                         /* Eyes of Heaven: online dialogs, cancelled at once (offline) */
                         {"InvitationDialog",0,0,0,0},{"NpFriendListDialog",0,0,0,0},{"ErrorDialog",0,0,0,0},
                         {"GameCustomDataDialog",0,0,0,0},{"NpSnsFacebookDialog",0,0,0,0}};
#define DIALOG_RESULT_USER_CANCELED 1
#define DIALOG_RUNNING 2
#define DIALOG_FINISHED 3
#define DIALOG_NOT_FINISHED ((int32_t)0x80B80005)
#define DIALOG_PARAM_INVALID ((int32_t)0x80B8000A)
#define DIALOG_NOT_RUNNING ((int32_t)0x80B8000B)
#define DIALOG_ARG_NULL ((int32_t)0x80B8000D)
#define DIALOG_NOT_SUPPORTED ((int32_t)0x80B8000F)
static ABI int32_t common_init(void) { return 0; }
static int32_t dialog_init(int i) {
    if (dialogs[i].initialized) return (int32_t)0x80B80004;
    dialogs[i].initialized=1; dialogs[i].status=1; return 0;
}
static int32_t dialog_open(int i) {
    if (!dialogs[i].initialized) return DIALOG_NOT_INITIALIZED;
    printf("Runtime: %s opened; completed immediately (no dialog UI yet)\n",dialogs[i].name);
    dialogs[i].status=DIALOG_FINISHED; dialogs[i].button=1; dialogs[i].result=0; return 0; /* OK / YES */
}
/* A dialog that needs PSN (or the store) ends as if the player backed out of it. */
static int32_t dialog_open_cancelled(int i) {
    if (!dialogs[i].initialized) return DIALOG_NOT_INITIALIZED;
    printf("Runtime: %s opened; cancelled at once (offline)\n",dialogs[i].name);
    dialogs[i].status=DIALOG_FINISHED; dialogs[i].button=0; dialogs[i].result=DIALOG_RESULT_USER_CANCELED; return 0;
}
/* A progress bar shows the game's own work: it runs until the game closes it. */
static int32_t dialog_open_progress(int i) {
    if (!dialogs[i].initialized) return DIALOG_NOT_INITIALIZED;
    printf("Runtime: %s progress bar opened (runs until closed)\n",dialogs[i].name);
    dialogs[i].status=DIALOG_RUNNING; dialogs[i].button=0; dialogs[i].result=0; return 0;
}
static int32_t dialog_close(int i) {
    if (dialogs[i].status!=DIALOG_RUNNING) return DIALOG_NOT_RUNNING;
    dialogs[i].status=DIALOG_FINISHED; return 0;
}
static int32_t dialog_progress(int i, uint32_t target) {
    if (dialogs[i].status!=DIALOG_RUNNING) return DIALOG_NOT_RUNNING;
    return target ? DIALOG_PARAM_INVALID : 0;
}
/* Result: result (OK), button, reserved; SaveDataDialog's begins with the mode. */
static int32_t dialog_result(int i, unsigned char *out, size_t offset) {
    if (dialogs[i].status!=DIALOG_FINISHED) return DIALOG_NOT_FINISHED;
    if (!out) return DIALOG_ARG_NULL;
    uint32_t values[2]={(uint32_t)dialogs[i].result,dialogs[i].button};
    memcpy(out+offset,values,8);
    return 0;
}
static int32_t dialog_status(int i) { return dialogs[i].status; }
static int32_t dialog_term(int i) {
    if (!dialogs[i].initialized) return DIALOG_NOT_INITIALIZED;
    dialogs[i].initialized=0; dialogs[i].status=0; return 0;
}
#define DIALOG(tag,i) \
    static ABI int32_t tag##_init(void) { return dialog_init(i); } \
    static ABI int32_t tag##_open(const void *p) { (void)p; return dialog_open(i); } \
    static ABI int32_t tag##_status(void) { return dialog_status(i); } \
    static ABI int32_t tag##_term(void) { return dialog_term(i); }
DIALOG(profile,3)
/* Cancelled dialogs (Eyes of Heaven), the PlayStation Store too: no purchase is ever reported. */
#define DIALOG_CANCELLED(tag,i) \
    static ABI int32_t tag##_init(void) { return dialog_init(i); } \
    static ABI int32_t tag##_open(const void *p) { (void)p; return dialog_open_cancelled(i); } \
    static ABI int32_t tag##_status(void) { return dialog_status(i); } \
    static ABI int32_t tag##_term(void) { return dialog_term(i); } \
    static ABI __attribute__((unused)) int32_t tag##_close(void) { return dialog_close(i); } \
    static ABI __attribute__((unused)) int32_t tag##_result(unsigned char *out) { return dialog_result(i,out,0); }
DIALOG_CANCELLED(commerce,4) DIALOG_CANCELLED(friend_list,7)
DIALOG_CANCELLED(error_dialog,8) DIALOG_CANCELLED(custom_data,9) DIALOG_CANCELLED(facebook,10)
static ABI int32_t profile_close(void) { return dialog_close(3); }
/* InvitationDialog: the room menu's "Invite a Friend" (send mode, the game's session ID) and a received-invitations
 * list (receive mode). OrbisInvitationDialogParam: BaseParam (48), size, mode (52: 1 send, 2 receive), userId,
 * callbackArg (64), dataParam (72). Send data: userMessage (0), sessionId (8), addressType (16: 1 fixed list,
 * 2 player picks), then onlineIds (24) and count (32), or the most the player may pick (24). Result: callbackArg (0),
 * errorCode (8), result (12), sentOnlineIds (16: count, then 20-byte online IDs). Offline it is cancelled at once.
 * Online, send mode shows the port's invite list (spartanportgpu_choice_*): shadNet friends (online ones first), the
 * players met in rooms, and "Type a name" (keyboard, spartanportgpu_text_input_*); the dialog finishes once the server
 * has the invitation. SPARTAN_NET_TEST_INVITE_TO=NAME (tests without a person): the list answers itself after 4 s
 * (long enough for run.sh's screen picture, which comes 1-2 s after it is asked for),
 * with NAME when it is listed, else through "Type a name" with NAME as the typed text. */
enum { INVITE_NONE, INVITE_PICK, INVITE_TYPE, INVITE_SEND };
#define INVITE_PEOPLE 24
static struct {
    int step; char sent[17]; void *callback_arg;
    char session[46], message[160];
    int people; char names[INVITE_PEOPLE][17]; char notes[INVITE_PEOPLE][64];
    const char *test_to; long long test_ms;
} invite;
#ifdef SPARTAN_ONLINE_BUILD
static long long invite_ms(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t);
    return (long long)t.tv_sec*1000+t.tv_nsec/1000000;
}
/* A PSN online ID: 3 to 16 letters, digits, '-' or '_'. */
static int invite_name_ok(const char *s) {
    const size_t n=strlen(s);
    if (n<3 || n>16) return 0;
    for (;*s;++s) if (!((*s>='a' && *s<='z') || (*s>='A' && *s<='Z') || (*s>='0' && *s<='9') || *s=='-' || *s=='_')) return 0;
    return 1;
}
/* The list: each person as a card (name, then the note under it), "Type a name" last. */
static int invite_list(int focus) {
    static char text[INVITE_PEOPLE+1][96];
    const char *items[INVITE_PEOPLE+1];
    for (int i=0;i<invite.people;++i) {
        snprintf(text[i],sizeof text[i],"%s\n%s",invite.names[i],invite.notes[i]);
        items[i]=text[i];
    }
    snprintf(text[invite.people],sizeof text[invite.people],"%s",
             invite.people ? "Type a name\nWith the keyboard, the player's online name"
                           : "Type a name\nNo friends or recent players yet: type the player's online name with the keyboard");
    items[invite.people]=text[invite.people];
    if (!spartanportgpu_choice_begin("Invite a player",items,0,invite.people+1,focus)) return 0;
    invite.step=INVITE_PICK;
    if (invite.test_to) invite.test_ms=invite_ms()+4000;
    return 1;
}
static void invite_finish(int sent) {
    invite.step=INVITE_NONE; invite.test_to=0;
    dialogs[6].status=DIALOG_FINISHED; dialogs[6].button=0;
    dialogs[6].result=sent ? 0 : DIALOG_RESULT_USER_CANCELED;
    if (!sent) invite.sent[0]=0;
}
static void invite_send(const char *name) {
    const char *names[1]={name};
    if (!spartanportnet_invite_send_begin(invite.session,names,1,invite.message)) {
        printf("Runtime: InvitationDialog: the invitation to %s could not start (another one is still being sent)\n",name);
        fflush(stdout);
        invite_finish(0);
        return;
    }
    snprintf(invite.sent,sizeof invite.sent,"%.16s",name);
    invite.step=INVITE_SEND;
    printf("Runtime: InvitationDialog: sending the invitation to %s\n",name);
    fflush(stdout);
}
/* invitation_status: one step of the list, the typed name or the sending. */
static void invite_step(void) {
    if (invite.step==INVITE_PICK) {
        if (invite.test_to && invite.test_ms && invite_ms()>=invite.test_ms) {
            int pick=invite.people;   /* "Type a name" */
            for (int i=0;i<invite.people;++i) if (!strcmp(invite.names[i],invite.test_to)) pick=i;
            printf("Runtime: InvitationDialog: the list shows %d people; the test %s %s (SPARTAN_NET_TEST_INVITE_TO)\n",
                   invite.people,pick<invite.people ? "picks" : "types",invite.test_to);
            fflush(stdout);
            invite.test_ms=0;
            spartanportgpu_choice_answer(pick);
        }
        const int c=spartanportgpu_choice_poll();
        if (c==-1) return;
        if (c<0 || c>invite.people) {
            printf("Runtime: InvitationDialog: closed without an invitation\n");
            fflush(stdout);
            invite_finish(0);
        } else if (c<invite.people) invite_send(invite.names[c]);
        else if (invite.test_to) invite_send(invite.test_to);
        else if (spartanportgpu_text_input_begin("","Online name of the player to invite")) invite.step=INVITE_TYPE;
        else invite_finish(0);
        return;
    }
    if (invite.step==INVITE_TYPE) {
        char text[64]="";
        const int state=spartanportgpu_text_input_poll(text,sizeof text);
        if (!state) return;
        char *name=text;
        while (*name==' ') ++name;
        for (size_t n=strlen(name);n && name[n-1]==' ';--n) name[n-1]=0;
        if (state==1 && invite_name_ok(name)) { invite_send(name); return; }
        if (state==1 && *name)
            spartanportgpu_notice_for("ONLINE","That is not an online name",
                                      "Online names have 3 to 16 letters, numbers, - or _ and no spaces.",8);
        if (!invite_list(invite.people)) invite_finish(0);   /* back to the list, on "Type a name" */
        return;
    }
    if (invite.step==INVITE_SEND) {
        const int state=spartanportnet_invite_send_poll();
        if (state!=1 && state!=-1 && state!=-3) return;
        char detail[200];
        if (state==1) snprintf(detail,sizeof detail,"%s can now join this room.",invite.sent);
        else if (state==-3) snprintf(detail,sizeof detail,"There is no player called %s. Check the spelling. If they are new, "
                                     "they have to start Play Online once first.",invite.sent);
        else snprintf(detail,sizeof detail,"The online server did not answer as it should. Try again in a moment.");
        spartanportgpu_notice_for("ONLINE",state==1 ? "Invitation sent" : "Invitation not sent",detail,8);
        printf("Runtime: InvitationDialog: the invitation to %s %s\n",invite.sent,state==1 ? "was sent" : "could not be sent");
        fflush(stdout);
        invite_finish(state==1);
    }
}
#endif
static ABI int32_t invitation_init(void) { return dialog_init(6); }
static ABI int32_t invitation_open(const unsigned char *p) {
    if (!dialogs[6].initialized) return DIALOG_NOT_INITIALIZED;
    if (!p) return DIALOG_ARG_NULL;
    int32_t mode=0, address=0; uint32_t count=0; void *callback=0; const unsigned char *data=0;
    memcpy(&mode,p+52,4); memcpy(&callback,p+64,8); memcpy(&data,p+72,8);
    char session[46]="", message[160]="";
    if (mode==1 && data) {
        const char *msg=0, *sid=0;
        memcpy(&msg,data,8); memcpy(&sid,data+8,8); memcpy(&address,data+16,4); memcpy(&count,data+(address==1 ? 32 : 24),4);
        if (sid) snprintf(session,sizeof session,"%.45s",sid);
        if (msg) snprintf(message,sizeof message,"%s",msg);
    }
    invite.callback_arg=callback; invite.step=INVITE_NONE; invite.sent[0]=0; invite.test_to=0;
    printf("Runtime: InvitationDialog opened: mode %d (1 send, 2 received), address type %d (1 fixed list, 2 player picks), "
           "count %u, session '%s', message '%s'\n",mode,address,count,session,message);
#ifdef SPARTAN_ONLINE_BUILD
    if (mode==1 && session[0] && spartanportnet_enabled()) {
        snprintf(invite.session,sizeof invite.session,"%s",session);
        snprintf(invite.message,sizeof invite.message,"%s",message);
        invite.people=spartanportnet_invite_people(invite.names,invite.notes,INVITE_PEOPLE);
        const char *to=getenv("SPARTAN_NET_TEST_INVITE_TO");
        invite.test_to=to && *to ? to : 0;
        if (invite_list(0)) {
            dialogs[6].status=DIALOG_RUNNING; dialogs[6].button=0; dialogs[6].result=0;
            printf("Runtime: InvitationDialog: the invite list is open (%d friends and players met)\n",invite.people);
            for (int i=0;i<invite.people;++i) printf("Runtime: InvitationDialog: listed %s (%s)\n",invite.names[i],invite.notes[i]);
            fflush(stdout);
            return 0;
        }
    }
#endif
    return dialog_open_cancelled(6);
}
static ABI int32_t invitation_status(void) {
#ifdef SPARTAN_ONLINE_BUILD
    if (dialogs[6].status==DIALOG_RUNNING && invite.step!=INVITE_NONE) invite_step();
#endif
    return dialog_status(6);
}
/* The game ends the dialog itself (its room broke up while the list was open): the list goes too. */
static void invite_abort(void) {
#ifdef SPARTAN_ONLINE_BUILD
    if (invite.step==INVITE_PICK) spartanportgpu_choice_answer(-2);
#endif
    invite.step=INVITE_NONE; invite.test_to=0;
}
static ABI int32_t invitation_result(unsigned char *out) {
    if (dialogs[6].status!=DIALOG_FINISHED) return DIALOG_NOT_FINISHED;
    if (!out) return DIALOG_ARG_NULL;
    const int32_t error=0, result=dialogs[6].result;
    memcpy(out,&invite.callback_arg,8); memcpy(out+8,&error,4); memcpy(out+12,&result,4);
    unsigned char *list=0; memcpy(&list,out+16,8);
    if (list) {
        const uint32_t n=result==0 && invite.sent[0] ? 1 : 0;
        memcpy(list,&n,4);
        if (n) { memset(list+4,0,20); memcpy(list+4,invite.sent,strlen(invite.sent)); }
    }
    return 0;
}
static ABI int32_t invitation_term(void) { invite_abort(); return dialog_term(6); }
static ABI int32_t invitation_close(void) { invite_abort(); return dialog_close(6); }
/* OrbisMsgDialogParam: BaseParam (48 bytes), size, mode (2 = progress bar).
 * OrbisSaveDataDialogParam: BaseParam, int32 size, mode (5 = progress bar). */
static int32_t dialog_open_mode(int i, const unsigned char *param, size_t mode_offset, uint32_t progress_mode) {
    if (!param) return DIALOG_ARG_NULL;
    uint32_t mode; memcpy(&mode,param+mode_offset,4);
    return mode==progress_mode ? dialog_open_progress(i) : dialog_open(i);
}
static ABI int32_t msg_init(void) { return dialog_init(1); }
static ABI int32_t msg_open(const unsigned char *p) { return dialog_open_mode(1,p,56,2); }
static ABI int32_t msg_status(void) { return dialog_status(1); }
static ABI int32_t msg_term(void) { return dialog_term(1); }
static ABI int32_t msg_close(void) { return dialog_close(1); }
static ABI int32_t msg_progress(uint32_t target, uint32_t value) { (void)value; return dialog_progress(1,target); }
static ABI int32_t msg_result(unsigned char *out) { return dialog_result(1,out,0); }
/* SaveDataDialog. OrbisSaveDataDialogParam: BaseParam (48), size, mode @52, dispType @56,
 * animParam @64, items @72, ..., userData @112. SaveDialogItems: userId @0, titleId @8,
 * dirName @16 (32-byte names), dirNameNum @24, newItem @32 (title @0, icon @8, size @16), focusPos @40.
 * A list (mode 1) is shown for the player to choose; every other mode answers for the
 * first listed save. The result names the chosen save ("" = the new item). */
#define SAVE_MODE_LIST 1
#define SAVE_RESULT_CANCELED 1
static struct {
    uint32_t mode, result, type;
    void *user_data;
    char dirs[32][32];
    int dir_count, has_new, choosing, selected;
    unsigned char *new_icon;
    uint64_t new_icon_size;
} save_dialog;
static char save_labels[33][2700], save_icons[33][720], save_question[2800];
static const char *save_preview_path;
void runtime_savedata_preview_path(const char *path) { save_preview_path=path; }
static const char *save_text(const char *english, const char *portuguese) {
    const char *ui=getenv("SPARTAN_UI_LANGUAGE");
    int pt=ui && *ui ? !strncmp(ui,"pt",2) : language()==7 || language()==17;
    if (pt) return portuguese;
    static const char *const texts[][4]={ /* English, French, Spanish, Italian */
        {"Difficulty / play time unavailable","Difficulté / temps de jeu indisponibles","Dificultad / tiempo de juego no disponibles","Difficoltà / tempo di gioco non disponibili"},
        {"Location unavailable","Lieu indisponible","Lugar no disponible","Luogo non disponibile"},
        {"Date unavailable","Date indisponible","Fecha no disponible","Data non disponibile"},
        {"New save","Nouvelle sauvegarde","Nueva partida guardada","Nuovo salvataggio"},
        {"Save game","Sauvegarder la partie","Guardar partida","Salva partita"},
        {"Load game","Charger une partie","Cargar partida","Carica partita"},
        {"Delete save","Supprimer la sauvegarde","Eliminar partida guardada","Elimina salvataggio"},
        {"Overwrite this save?","Écraser cette sauvegarde ?","¿Sobrescribir esta partida guardada?","Sovrascrivere questo salvataggio?"},
        {"Overwrite","Écraser","Sobrescribir","Sovrascrivi"},
        {"Cancel","Annuler","Cancelar","Annulla"},
        {"Preview unavailable","Aperçu indisponible","Vista previa no disponible","Anteprima non disponibile"},
    };
    const int id=language(), column=id==2 ? 1 : id==3 ? 2 : id==5 ? 3 : 0;
    for (size_t i=0;column && i<sizeof(texts)/sizeof(*texts);++i)
        if (!strcmp(texts[i][0],english)) return texts[i][column];
    return english;
}
/* Older saves contain single-byte accents; keep valid UTF-8 and convert legacy bytes. */
static void save_utf8(char *out, size_t size, const unsigned char *in, size_t limit) {
    size_t n=0;
    for (size_t i=0;i<limit && in[i] && n+4<size;) {
        uint32_t c=in[i];
        if (c>=0xC2 && c<=0xF4) {
            size_t want=c<0xE0 ? 2 : c<0xF0 ? 3 : 4;
            uint32_t value=c & (want==2 ? 31 : want==3 ? 15 : 7);
            size_t k=1;
            while (k<want && i+k<limit && (in[i+k]&0xC0)==0x80)
                value=(value<<6)|(in[i+k++]&63);
            if (k==want && value>=(want==2 ? 0x80u : want==3 ? 0x800u : 0x10000u) &&
                value<=0x10FFFF && !(value>=0xD800 && value<=0xDFFF)) {
                memcpy(out+n,in+i,want); n+=want; i+=want; continue;
            }
        }
        if ((c<32 && c!='\n') || (c>=0x7F && c<0xA0)) c='?';
        if (c<0x80) out[n++]=(char)c;
        else { out[n++]=(char)(0xC0|(c>>6)); out[n++]=(char)(0x80|(c&63)); }
        ++i;
    }
    out[n]=0;
}
/* Last-modified time (seconds) of a save; 0 when unavailable. */
static int64_t save_mtime(const char *dir) {
    if (!dir || !*dir) return 0;
    int64_t t=runtime_savedata_mtime(USER_ID,dir);
    if (t>0) return t;
    unsigned char param[RUNTIME_SAVE_PARAM_SIZE];
    if (runtime_savedata_param(USER_ID,dir,param)==0) {
        memcpy(&t,param+1288,8);
        if (t>0) return t;
    }
    return 0;
}
static void save_label(char *out, size_t size, const char *dir, int compact) {
    unsigned char param[RUNTIME_SAVE_PARAM_SIZE];
    const char *unknown=save_text("Difficulty / play time unavailable","Dificuldade / tempo de jogo indisponíveis");
    if (runtime_savedata_param(USER_ID,dir,param)) {
        snprintf(out,size,"%s\n%s",compact ? save_text("Location unavailable","Local indisponível") : dir,unknown); return;
    }
    int64_t mtime=save_mtime(dir);
    if (mtime<=0) memcpy(&mtime,param+1288,8);
    time_t t=(time_t)mtime; struct tm tm;
#ifdef _WIN32
    int dated=mtime>0 && localtime_s(&tm,&t)==0;
#else
    int dated=mtime>0 && localtime_r(&t,&tm)!=NULL;
#endif
    char when[32]="";
    if (dated && !strftime(when,sizeof(when),"%Y-%m-%d %H:%M",&tm)) when[0]=0;
    char title[257], subtitle[257], detail[2049];
    save_utf8(title,sizeof(title),param,128);
    save_utf8(subtitle,sizeof(subtitle),param+128,128);
    save_utf8(detail,sizeof(detail),param+256,1024);
    if (compact) {
        snprintf(out,size,"%s\n%s\n%s",subtitle[0] ? subtitle : save_text("Location unavailable","Local indisponível"),
                 when[0] ? when : save_text("Date unavailable","Data indisponível"),detail[0] ? detail : unknown);
    } else snprintf(out,size,"%s\n%s%s%s\n%s",title[0] ? title : dir,subtitle,subtitle[0] ? "\n" : "",
             when[0] ? when : save_text("Date unavailable","Data indisponível"),detail[0] ? detail : unknown);
}
static void save_show_list(int focus) {
    const char *labels[33], *icons[33]; int n=0;
    if (save_dialog.has_new) {
        snprintf(save_labels[n],sizeof(save_labels[n]),"%s",save_text("New save","Novo save"));
        labels[n]=save_labels[n]; icons[n]=NULL; ++n;
    }
    for (int i=0;i<save_dialog.dir_count;++i) {
        save_label(save_labels[n],sizeof(save_labels[n]),save_dialog.dirs[i],0); labels[n]=save_labels[n];
        icons[n]=runtime_savedata_icon(USER_ID,save_dialog.dirs[i],save_icons[n],sizeof(save_icons[n])) ? NULL : save_icons[n];
        ++n;
    }
    const char *title=save_dialog.type==1 ? save_text("Save game","Salvar jogo")
                      : save_dialog.type==2 ? save_text("Load game","Carregar jogo") : save_text("Delete save","Excluir save");
    save_dialog.choosing=n && spartanportgpu_choice_begin(title,labels,icons,n,focus) ? 1 : 0;
    if (!save_dialog.choosing) {
        save_dialog.result=SAVE_RESULT_CANCELED;
        dialogs[2].status=DIALOG_FINISHED; dialogs[2].button=0;
    } else dialogs[2].status=DIALOG_RUNNING;
}
static ABI int32_t save_init(void) { return dialog_init(2); }
static void save_read_preview(void) {
    static const char prefix[]="/app0/EXEC/ICONS/SAVEDATA/SAVEPT";
    const char *path=save_preview_path;
    const size_t head=sizeof(prefix)-1;
    if (!path || strnlen(path,128)!=head+6 || strncmp(path,prefix,head) ||
        path[head]<'0' || path[head]>'9' || path[head+1]<'0' || path[head+1]>'9' || strcmp(path+head+2,".PNG")) return;
    int64_t fd=runtime_file_open(path,0,0);
    if (fd<0) return;
    const size_t limit=4u*1024u*1024u;
    unsigned char *png=malloc(limit+1);
    int64_t size=png ? runtime_file_read((int)fd,png,limit+1) : -1;
    runtime_file_close((int)fd);
    if (size>0 && (uint64_t)size<=limit) {
        save_dialog.new_icon=png; save_dialog.new_icon_size=(uint64_t)size;
    } else free(png);
}
typedef struct { char name[32]; int64_t mtime; } SaveSortEntry;
/* Newest first; deterministic tie-breaking by name for equal timestamps.
 * Missing and invalid timestamps (mtime <= 0) form a single category at the bottom. */
static int save_sort_compare(const void *a, const void *b) {
    const SaveSortEntry *x=(const SaveSortEntry *)a;
    const SaveSortEntry *y=(const SaveSortEntry *)b;
    int x_valid=x->mtime>0, y_valid=y->mtime>0;
    if (x_valid!=y_valid) return x_valid ? -1 : 1;
    if (!x_valid) return strcmp(x->name,y->name);
    if (x->mtime!=y->mtime) return x->mtime>y->mtime ? -1 : 1;
    return strcmp(x->name,y->name);
}
static void save_sort_dirs(void) {
    if (save_dialog.dir_count<=1) return;
    SaveSortEntry entries[32];
    for (int i=0;i<save_dialog.dir_count;++i) {
        memcpy(entries[i].name,save_dialog.dirs[i],32);
        entries[i].name[31]=0;
        entries[i].mtime=save_mtime(entries[i].name);
    }
    qsort(entries,(size_t)save_dialog.dir_count,sizeof(SaveSortEntry),save_sort_compare);
    for (int i=0;i<save_dialog.dir_count;++i) memcpy(save_dialog.dirs[i],entries[i].name,32);
}
static ABI int32_t save_open(const unsigned char *p) {
    if (!p) return DIALOG_ARG_NULL;
    if (!dialogs[2].initialized) return DIALOG_NOT_INITIALIZED;
    free(save_dialog.new_icon);
    memset(&save_dialog,0,sizeof(save_dialog));
    memcpy(&save_dialog.mode,p+52,4);
    memcpy(&save_dialog.type,p+56,4);
    memcpy(&save_dialog.user_data,p+112,8);
    const unsigned char *items; memcpy(&items,p+72,8);
    if (items) {
        const char *dirs; uint32_t count; const void *new_item;
        memcpy(&dirs,items+16,8); memcpy(&count,items+24,4); memcpy(&new_item,items+32,8);
        for (uint32_t i=0;dirs && i<count && save_dialog.dir_count<32;++i)
            if (dirs[i*32]) memcpy(save_dialog.dirs[save_dialog.dir_count++],dirs+i*32,31);
        save_dialog.has_new=new_item!=NULL;
        if (new_item && save_dialog.mode==SAVE_MODE_LIST && save_dialog.type==1) {
            const unsigned char *icon; uint64_t size;
            memcpy(&icon,(const unsigned char *)new_item+8,8);
            memcpy(&size,(const unsigned char *)new_item+16,8);
            if (icon && size && size<=4u*1024u*1024u) {
                save_dialog.new_icon=malloc((size_t)size);
                if (save_dialog.new_icon) {
                    memcpy(save_dialog.new_icon,icon,(size_t)size);
                    save_dialog.new_icon_size=size;
                }
            }
        }
    }
    if (save_dialog.mode!=SAVE_MODE_LIST) return dialog_open_mode(2,p,52,5);
    if (save_dialog.type==1 && !save_dialog.new_icon) save_read_preview();
    save_sort_dirs();
    save_show_list(0);
    return 0;
}
static ABI int32_t save_status(void) {
    if (save_dialog.choosing) {
        int choice=spartanportgpu_choice_poll();
        if (choice!=-1) {
            if (save_dialog.choosing==2) {
                if (choice!=0) { save_show_list(save_dialog.selected); return dialog_status(2); }
                choice=save_dialog.selected;
            } else if (choice>=save_dialog.has_new && choice<save_dialog.dir_count+save_dialog.has_new && save_dialog.type==1) {
                save_dialog.selected=choice;
                int dir=choice-save_dialog.has_new;
                char metadata[2700];
                save_label(metadata,sizeof(metadata),save_dialog.dirs[dir],1);
                snprintf(save_question,sizeof(save_question),"%s\n\n%s",
                         save_text("Overwrite this save?","Sobrescrever este save?"),
                         metadata);
                const char *options[]={save_text("Overwrite","Sobrescrever"),save_text("Cancel","Cancelar")};
                if (spartanportgpu_choice_confirm(save_question,options,2,1,save_dialog.new_icon,save_dialog.new_icon_size,
                                                 save_text("New save","Novo save"),save_text("Preview unavailable","Prévia indisponível"))) {
                    save_dialog.choosing=2; return dialog_status(2);
                }
                choice=-2;
            }
            if (choice>=save_dialog.dir_count+save_dialog.has_new) choice=-2;
            save_dialog.choosing=0;
            dialogs[2].status=DIALOG_FINISHED;
            if (choice<0) { save_dialog.result=SAVE_RESULT_CANCELED; dialogs[2].button=0; }
            else {
                int dir=choice-save_dialog.has_new;
                /* The chosen save goes first; the new item has no name. */
                if (dir>=0) memcpy(save_dialog.dirs[0],save_dialog.dirs[dir],32);
                else save_dialog.dirs[0][0]=0;
                save_dialog.dir_count=dir>=0 || save_dialog.dir_count ? 1 : 0;
                dialogs[2].button=1;
            }
            printf("Runtime: SaveDataDialog list: %s%s\n",choice<0 ? "cancelled" : "chose ",
                   choice<0 ? "" : save_dialog.dirs[0][0] ? save_dialog.dirs[0] : "new save");
        }
    }
    return dialog_status(2);
}
static void save_release_icon(void) {
    free(save_dialog.new_icon); save_dialog.new_icon=NULL; save_dialog.new_icon_size=0;
}
static ABI int32_t save_term(void) { save_release_icon(); save_dialog.choosing=0; return dialog_term(2); }
static ABI int32_t save_close(void) { save_release_icon(); save_dialog.choosing=0; return dialog_close(2); }
static ABI int32_t save_progress(uint32_t target, uint32_t rate) { (void)rate; return dialog_progress(2,target); }
/* OrbisSaveDataDialogResult: mode, result, buttonId, dirName* @16, param* @24, userData @32. */
static ABI int32_t save_result(unsigned char *out) {
    int32_t r=dialog_result(2,out,4);
    if (r) return r;
    memcpy(out,&save_dialog.mode,4);
    memcpy(out+4,&save_dialog.result,4);
    char *dir; unsigned char *param;
    memcpy(&dir,out+16,8); memcpy(&param,out+24,8);
    const char *name=save_dialog.dir_count && !save_dialog.result ? save_dialog.dirs[0] : "";
    if (dir) { memset(dir,0,32); memcpy(dir,name,strnlen(name,31)); }
    if (param && name[0]) runtime_savedata_param(USER_ID,name,param);
    memcpy(out+32,&save_dialog.user_data,8);
    return 0;
}
static ABI int32_t save_ready(void) { return 1; }
static ABI int32_t profile_result(void *result) { if (result) memset(result,0,4); return 0; }
/* ImeDialog: text typed on the keyboard into the game window (title bar shows it).
 * OrbisImeDialogParam: user, type, languages(8), enter label, method, filter,
 * option, max length, char16 buffer, position, alignment, placeholder, title. */
typedef struct {
    int32_t user; uint32_t type; uint64_t languages; uint32_t enter_label, input_method;
    void *filter; uint32_t option, max_length; uint16_t *buffer;
    float x, y; uint32_t halign, valign; const uint16_t *placeholder, *title; int8_t reserved[16];
} ImeParam;
static struct { int running, finished, end_status; uint16_t *buffer; uint32_t max_length; } ime;
static size_t utf16_to_utf8(const uint16_t *in, size_t limit, char *out, size_t size) {
    size_t n=0;
    for (size_t i=0; in && i<limit && in[i] && n+4<size; ++i) {
        uint32_t c=in[i];
        if (c>=0xD800 && c<0xDC00 && i+1<limit && in[i+1]>=0xDC00 && in[i+1]<0xE000) { c=0x10000+((c-0xD800)<<10)+(in[i+1]-0xDC00); ++i; }
        if (c<0x80) out[n++]=(char)c;
        else if (c<0x800) { out[n++]=(char)(0xC0|c>>6); out[n++]=(char)(0x80|(c&63)); }
        else if (c<0x10000) { out[n++]=(char)(0xE0|c>>12); out[n++]=(char)(0x80|((c>>6)&63)); out[n++]=(char)(0x80|(c&63)); }
        else { out[n++]=(char)(0xF0|c>>18); out[n++]=(char)(0x80|((c>>12)&63)); out[n++]=(char)(0x80|((c>>6)&63)); out[n++]=(char)(0x80|(c&63)); }
    }
    out[n]=0; return n;
}
static void utf8_to_utf16(const char *in, uint16_t *out, uint32_t max) {
    uint32_t n=0;
    for (const unsigned char *p=(const unsigned char *)in; *p && n<max;) {
        uint32_t c; int extra;
        if (*p<0x80) { c=*p; extra=0; } else if ((*p&0xE0)==0xC0) { c=*p&31; extra=1; }
        else if ((*p&0xF0)==0xE0) { c=*p&15; extra=2; } else { c=*p&7; extra=3; }
        ++p;
        for (int k=0;k<extra && (*p&0xC0)==0x80;++k) c=(c<<6)|(*p++&63);
        if (c>=0x10000) { if (n+2>max) break; c-=0x10000; out[n++]=(uint16_t)(0xD800+(c>>10)); out[n++]=(uint16_t)(0xDC00+(c&1023)); }
        else out[n++]=(uint16_t)c;
    }
    out[n<max ? n : max]=0;
}
static void ime_complete(int end_status, const char *text) {
    if (!end_status && ime.buffer && ime.max_length) utf8_to_utf16(text,ime.buffer,ime.max_length);
    ime.end_status=end_status; ime.finished=1; ime.running=0;
    printf("Runtime: ImeDialog %s%s%s\n",end_status ? "cancelled" : "text: ",end_status ? "" : text,"");
}
static ABI int32_t ime_init(const ImeParam *param, const void *extended) {
    (void)extended;
    if (!param || !param->buffer || !param->max_length) return (int32_t)0x80BC0004; /* IME INVALID_ADDRESS */
    if (ime.running) return (int32_t)0x80BC0003;                                  /* BUSY */
    memset(&ime,0,sizeof(ime));
    ime.buffer=param->buffer; ime.max_length=param->max_length; ime.running=1;
    char initial[512], prompt[256];
    utf16_to_utf8(param->buffer,param->max_length,initial,sizeof(initial));
    utf16_to_utf8(param->title,128,prompt,sizeof(prompt));
    const char *preset=getenv("SPARTAN_IME_TEXT");
    if (preset) { ime_complete(0,preset); return 0; }
    /* An empty field starts with the user name: a controller alone can accept it (the port
     * has no on-screen keyboard). */
    const char *start=initial[0] ? initial : USER_NAME;
    if (!spartanportgpu_text_input_begin(start,prompt[0] ? prompt : "Text")) ime_complete(0,start);
    else printf("Runtime: ImeDialog opened: shown on screen; keyboard Enter or Cross accepts, Esc or Circle cancels\n");
    return 0;
}
static ABI int32_t ime_status(void) {
    if (ime.running) {
        char text[512];
        int state=spartanportgpu_text_input_poll(text,sizeof(text));
        if (state) ime_complete(state==1 ? 0 : 1,text);
    }
    return ime.running ? 1 : ime.finished ? 2 : 0; /* Running / Finished / None */
}
static ABI int32_t ime_result(uint32_t *result) {
    if (!ime.finished) return (int32_t)0x80BC0101; /* DIALOG NOT_FINISHED */
    if (result) *result=(uint32_t)ime.end_status;
    return 0;
}
static ABI int32_t ime_term(void) { memset(&ime,0,sizeof(ime)); return 0; }
/* libSceIme (Eyes of Heaven opens the USB keyboard at boot). The keyboard opens and never sends
 * an event: keys reach the game as controller input (runtime_pad.c). The on-screen IME panel
 * (sceImeOpen) is the port's text box (ime_open below). */
#define IME_BUSY ((int32_t)0x80BC0001)
#define IME_NOT_OPENED ((int32_t)0x80BC0002)
#define IME_INVALID_USER_ID ((int32_t)0x80BC0010)
#define IME_INVALID_TYPE ((int32_t)0x80BC0011)
#define IME_INVALID_HANDLER ((int32_t)0x80BC0022)
#define IME_INVALID_ADDRESS ((int32_t)0x80BC0031)
static int ime_keyboard_open;
/* OrbisImeKeyboardParam: option, reserved[4], arg, handler, reserved[8]. */
static ABI int32_t ime_kb_open(int32_t user,const unsigned char *param) {
    if (!param) return IME_INVALID_ADDRESS;
    void *handler; memcpy(&handler,param+16,8);
    if (!handler) return IME_INVALID_HANDLER;
    if (user==-1) return IME_INVALID_USER_ID;
    pthread_mutex_lock(&lock);
    int busy=ime_keyboard_open; ime_keyboard_open=1;
    pthread_mutex_unlock(&lock);
    if (busy) return IME_BUSY;
    note("Ime: USB keyboard opened (no keyboard events; keys arrive as controller input)");
    return 0;
}
static ABI int32_t ime_kb_close(int32_t user) {
    if (user==-1) return IME_INVALID_USER_ID;
    pthread_mutex_lock(&lock);
    int was=ime_keyboard_open; ime_keyboard_open=0;
    pthread_mutex_unlock(&lock);
    return was ? 0 : IME_NOT_OPENED;
}
/* The IME panel (sceImeOpen): the port's text box over the game. OrbisImeParam: maxTextLength at
 * 0x24, inputTextBuffer at 0x28, arg at 0x48, handler at 0x50. sceImeUpdate sends the events to the
 * game's handler: Open, then on OK UpdateText and PressEnter, on cancel PressClose. Eyes of Heaven
 * runs a trap instruction when sceImeOpen fails, so it never fails. */
typedef void (ABI *ImeHandler)(void *arg, const void *event);
enum { IME_EVENT_OPEN=0, IME_EVENT_UPDATE_TEXT=1, IME_EVENT_PRESS_CLOSE=4, IME_EVENT_PRESS_ENTER=5 };
static struct { int open, sent_open, done; uint16_t *buffer; uint32_t max_length; void *arg; ImeHandler handler; char text[1024]; } panel;
static void ime_send(int id, uint32_t caret) {
    /* OrbisImeEvent: id, then the parameter union at 8 (64 bytes). UpdateText: str, caret_index,
     * area_num 0. */
    unsigned char event[72]; memset(event,0,sizeof(event));
    uint32_t value=(uint32_t)id; memcpy(event,&value,4);
    if (id==IME_EVENT_UPDATE_TEXT) { memcpy(event+8,&panel.buffer,8); memcpy(event+16,&caret,4); }
    panel.handler(panel.arg,event);
}
static ABI int32_t ime_open(const unsigned char *param, const void *extended) {
    (void)extended;
    if (!param) return IME_INVALID_ADDRESS;
    ImeHandler handler; void *arg, *buffer; uint32_t max_length;
    memcpy(&max_length,param+0x24,4); memcpy(&buffer,param+0x28,8);
    memcpy(&arg,param+0x48,8); memcpy(&handler,param+0x50,8);
    if (!handler) return IME_INVALID_HANDLER;
    if (!buffer || !max_length) return IME_INVALID_ADDRESS;
    memset(&panel,0,sizeof(panel));
    panel.buffer=buffer; panel.max_length=max_length; panel.arg=arg; panel.handler=handler;
    char initial[1024];
    utf16_to_utf8(panel.buffer,max_length,initial,sizeof(initial));
    const char *preset=getenv("SPARTAN_IME_TEXT");
    if (preset) { snprintf(panel.text,sizeof(panel.text),"%s",preset); panel.done=1; }
    else if (!spartanportgpu_text_input_begin(initial,"Text")) { snprintf(panel.text,sizeof(panel.text),"%s",initial); panel.done=1; }
    panel.open=1;
    printf("Runtime: Ime panel opened%s\n",panel.done ? " (no window: the text is kept)" : ": shown on screen");
    return 0;
}
static ABI int32_t ime_update(void *handler) {
    (void)handler;
    pthread_mutex_lock(&lock);
    int open=ime_keyboard_open;
    pthread_mutex_unlock(&lock);
    if (!panel.open) return open ? 0 : IME_NOT_OPENED;
    if (!panel.sent_open) { panel.sent_open=1; ime_send(IME_EVENT_OPEN,0); return 0; }
    if (panel.done==0) {
        char text[1024];
        const int state=spartanportgpu_text_input_poll(text,sizeof(text));
        if (state==1) { snprintf(panel.text,sizeof(panel.text),"%s",text); panel.done=1; }
        else if (state==2) panel.done=2;
    }
    if (panel.done==1) {
        panel.done=3;
        utf8_to_utf16(panel.text,panel.buffer,panel.max_length);
        uint32_t length=0; while (length<panel.max_length && panel.buffer[length]) ++length;
        printf("Runtime: Ime panel text: %s\n",panel.text);
        ime_send(IME_EVENT_UPDATE_TEXT,length);
        if (panel.open) ime_send(IME_EVENT_PRESS_ENTER,0);
    } else if (panel.done==2) {
        panel.done=3;
        printf("Runtime: Ime panel cancelled\n");
        ime_send(IME_EVENT_PRESS_CLOSE,0);
    }
    return 0;
}
static ABI int32_t ime_close(void) {
    if (!panel.open) return IME_NOT_OPENED;
    panel.open=0;
    return 0;
}
/* sceImeSetText(text, length): the game's own text for the open panel. */
static ABI int32_t ime_set_text(const uint16_t *text, uint32_t length) {
    if (!panel.open) return IME_NOT_OPENED;
    if (!text) return IME_INVALID_ADDRESS;
    uint32_t n=length<panel.max_length ? length : panel.max_length;
    if (text!=panel.buffer) { memmove(panel.buffer,text,(size_t)n*2); panel.buffer[n]=0; }
    return 0;
}
static ABI int32_t ime_set_caret(const void *caret) {
    if (!panel.open) return IME_NOT_OPENED;
    return caret ? 0 : IME_INVALID_ADDRESS;
}
/* OrbisImeParam is 96 bytes; the user starts invalid. */
static ABI void ime_param_init(unsigned char *param) {
    if (!param) return;
    memset(param,0,96);
    int32_t invalid=-1; memcpy(param,&invalid,4);
}
/* Panel sizes as shadPS4 measured them (SDK above 1.70): number pad, Latin, others. */
static ABI int32_t ime_panel_size(const unsigned char *param,uint32_t *width,uint32_t *height) {
    if (!param || !width || !height) return IME_INVALID_ADDRESS;
    uint32_t type,option; memcpy(&type,param+4,4); memcpy(&option,param+32,4);
    if (type>3) return IME_INVALID_TYPE;
    if (type==3) { *width=0x172; *height=0x192; }
    else { *width=0x319; *height=0x198; }
    if (option&0x4000) { *width<<=1; *height<<=1; } /* USE_OVER_2K_COORDINATES */
    return 0;
}

/* ---- Trophies: unlocks are kept on disk and reported back to the game ----
 * The count of trophies and their icons (TROP000.PNG, TROP001.PNG...) come from the game's
 * own sce_sys/trophy/trophy00.trp. The unlocked set is saved in <user dir>/trophies.dat
 * (user dir: SPARTAN_USER_DIR, or "user"). The texts come from <user dir>/trophy_texts.txt (written by the
 * launcher in its language) or, without it, from a hand-made trophy_names.txt; what these lack comes from
 * eoh_trophy_texts.h (English). */
#define TROPHY_MAX 128
#define TROPHY_ALREADY_UNLOCKED ((int32_t)0x80551609)
static uint32_t trophy_flags[4];
static uint32_t trophy_total;
static int trophy_ready;

static const char *trophy_dir(void) {
    const char *dir=getenv("SPARTAN_USER_DIR");
    if (dir && dir[0]) return dir;
    const char *rf=runtime_file_user_dir();
    if (rf && rf[0]) return rf;
    return "user";
}
static const char *trophy_state_path(void) {
    static char path[512];
    snprintf(path,sizeof(path),"%s/trophies.dat",trophy_dir());
    return path;
}
static uint32_t trp_be32(const unsigned char *p) { return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3]; }
static void trophy_save(void) {
    FILE *f=fopen(trophy_state_path(),"wb");
    if (!f) { printf("Runtime: trophies: cannot write %s\n",trophy_state_path()); return; }
    fwrite(trophy_flags,sizeof(trophy_flags),1,f); fclose(f);
}
/* The whole trophy00.trp stays in memory (about 3 MB): trophy_icon() hands the overlay the PNG of
 * the trophy that was just unlocked. */
static int trophy_ids[TROPHY_MAX]; /* ids of the icons in the TRP, ascending */
static uint32_t trophy_id_count;
static unsigned char *trp_data;
static uint64_t trp_size;
static uint32_t trp_files, trp_elem;

static uint64_t trp_be64(const unsigned char *p) { return (uint64_t)trp_be32(p)<<32 | trp_be32(p+4); }
/* The file `want` (ICON0.PNG, GR000.PNG, TROP000.PNG...) inside the TRP, or 0. */
static int trp_file(const char *want,const unsigned char **png,uint64_t *size) {
    for (uint32_t i=0;trp_data && i<trp_files;i++) {
        uint64_t entry=0x60+(uint64_t)i*trp_elem;
        if (entry+0x30>trp_size) break;
        const unsigned char *e=trp_data+entry;
        if (strncmp((const char *)e,want,32)) continue;
        uint64_t off=trp_be64(e+0x20), len=trp_be64(e+0x28);
        if (off>trp_size || len>trp_size-off || !len) return 0;
        *png=trp_data+off; *size=len;
        return 1;
    }
    return 0;
}
/* The PNG of trophy `id` (TROP000.PNG, TROP001.PNG...) inside the TRP, or 0. */
static int trophy_icon(int32_t id,const unsigned char **png,uint64_t *size) {
    char want[16];
    snprintf(want,sizeof(want),"TROP%03d.PNG",id);
    return trp_file(want,png,size);
}
/* Texts: <user dir>/trophy_texts.txt (the launcher writes it in its language on every start) or, when
 * there is none, <user dir>/trophy_names.txt. One "ID=Name | Description" per line (the description is
 * optional), "@label=text" for the labels of the notice and of the trophy list, # starts a comment. */
#define TROPHY_LABELS 20
static const char *const trophy_label_keys[TROPHY_LABELS]={"heading","notice","unlocked","locked","all","only_unlocked","only_locked","counter","hint",
    "notifications","order_list","order_common","order_rare","rarity","common","rare","very_rare","ultra_rare","hint_order","hint_notifications"};
static char trophy_label[TROPHY_LABELS][200];
static char trophy_names[TROPHY_MAX][96];
static char trophy_details[TROPHY_MAX][160];
static FILE *trophy_open_text(char *path,size_t size) {
    const char *dir=trophy_dir();
    static const char *const files[2]={"trophy_texts.txt","trophy_names.txt"};
    for (int i=0;i<2;i++) {
        snprintf(path,size,"%s/%s",dir,files[i]);
        FILE *f=fopen(path,"rb");
        if (f) return f;
    }
    return 0;
}
static void trophy_load_names(void) {
    char path[512];
    FILE *f=trophy_open_text(path,sizeof(path));
    if (!f) return;
    char line[512];
    unsigned loaded=0;
    while (fgets(line,sizeof(line),f)) {
        char *p=line;
        if ((unsigned char)p[0]==0xEF && (unsigned char)p[1]==0xBB && (unsigned char)p[2]==0xBF) p+=3; /* UTF-8 BOM */
        if (*p=='#') continue;
        char *eq=strchr(p,'=');
        if (!eq) continue;
        char *value=eq+1;
        size_t n=strlen(value);
        while (n && (value[n-1]=='\n' || value[n-1]=='\r' || value[n-1]==' ')) value[--n]=0;
        while (*value==' ') value++;
        if (*p=='@') {
            *eq=0;
            for (int k=0;k<TROPHY_LABELS;k++) if (!strcmp(p+1,trophy_label_keys[k])) snprintf(trophy_label[k],sizeof(trophy_label[k]),"%s",value);
            continue;
        }
        char *end; long id=strtol(p,&end,10);
        if (end==p || id<0 || id>=TROPHY_MAX) continue;
        char *detail="";
        char *bar=strchr(value,'|');
        if (bar) {
            *bar=0; detail=bar+1;
            while (*detail==' ') detail++;
            size_t d=strlen(detail);
            while (d && detail[d-1]==' ') detail[--d]=0;
            size_t m=strlen(value);
            while (m && value[m-1]==' ') value[--m]=0;
        }
        if (!*value) continue;
        snprintf(trophy_names[id],sizeof(trophy_names[id]),"%s",value);
        snprintf(trophy_details[id],sizeof(trophy_details[id]),"%s",detail);
        loaded++;
    }
    fclose(f);
    printf("Runtime: trophies: %u texts read from %s\n",loaded,path);
}
/* The game's own list is the one with 46 trophies; another package keeps its numbers. */
static void trophy_fill_names(uint32_t count) {
    if (count!=EOH_TROPHIES) return;
    for (int id=0;id<EOH_TROPHIES;id++) {
        if (trophy_names[id][0]) continue;
        snprintf(trophy_names[id],sizeof(trophy_names[id]),"%s",eoh_trophy_texts[id][0]);
        snprintf(trophy_details[id],sizeof(trophy_details[id]),"%s",eoh_trophy_texts[id][1]);
    }
}
static void trophy_load_once(void) {
    if (trophy_ready) return;
    trophy_ready=1;
    FILE *f=fopen(trophy_state_path(),"rb");
    if (f) { if (fread(trophy_flags,sizeof(trophy_flags),1,f)!=1) memset(trophy_flags,0,sizeof(trophy_flags)); fclose(f); }
    trophy_load_names();
    int fd=(int)runtime_file_open("/app0/sce_sys/trophy/trophy00.trp",0,0);
    if (fd<0) { note("trophies: trophy00.trp not found, trophy count unknown"); return; }
    const uint64_t limit=32u<<20;
    uint64_t cap=4u<<20, got=0;
    unsigned char *buf=malloc(cap);
    while (buf) {
        if (got==cap) {
            if (cap>=limit) break;
            unsigned char *bigger=realloc(buf,cap*2);
            if (!bigger) break;
            buf=bigger; cap*=2;
        }
        int64_t n=(int64_t)runtime_file_read(fd,buf+got,cap-got);
        if (n<=0) break;
        got+=(uint64_t)n;
    }
    runtime_file_close(fd);
    /* TRP header (big endian): magic DC A2 4D 00, files_count at 0x10, element_size at 0x14;
     * the entries start at 0x60 and each is a 32-byte file name, offset (u64), size (u64). */
    if (!buf || got<0x60 || buf[0]!=0xDC || buf[1]!=0xA2 || buf[2]!=0x4D || buf[3]!=0x00) { note("trophies: unexpected trophy00.trp header"); free(buf); return; }
    uint32_t files=trp_be32(buf+0x10), elem=trp_be32(buf+0x14);
    if (elem<0x30 || elem>0x100) { note("trophies: unexpected trophy00.trp entry size"); free(buf); return; }
    trp_data=buf; trp_size=got; trp_files=files; trp_elem=elem;
    uint32_t total=0;
    for (uint32_t i=0;i<files;i++) {
        uint64_t off=0x60+(uint64_t)i*elem;
        if (off+32>got) break;
        const char *name=(const char *)buf+off;
        if (!strncmp(name,"TROP",4) && name[4]>='0' && name[4]<='9' && name[5]>='0' && name[5]<='9' && name[6]>='0' && name[6]<='9' && !strncmp(name+7,".PNG",5)) {
            int id=(name[4]-'0')*100+(name[5]-'0')*10+(name[6]-'0');
            if (id<TROPHY_MAX && total<TROPHY_MAX) trophy_ids[total++]=id;
        }
    }
    trophy_total=total;
    trophy_id_count=total;
    trophy_fill_names(total);
    printf("Runtime: trophies: %u in trophy00.trp, %u already unlocked\n",total,
        (unsigned)(__builtin_popcount(trophy_flags[0])+__builtin_popcount(trophy_flags[1])+__builtin_popcount(trophy_flags[2])+__builtin_popcount(trophy_flags[3])));
    /* The in-game list (F8 / R3+R2) and the notice labels: the texts above, the icons from the TRP. */
    static SpartanGpuTrophyInfo infos[TROPHY_MAX];
    for (uint32_t i=0;i<total;i++) {
        int id=trophy_ids[i];
        if (!trophy_names[id][0]) snprintf(trophy_names[id],sizeof(trophy_names[id]),"Trophy ID %d",id);
        const unsigned char *png=0; uint64_t png_size=0;
        if (!trophy_icon(id,&png,&png_size)) { png=0; png_size=0; }
        infos[i].id=id; infos[i].name=trophy_names[id]; infos[i].detail=trophy_details[id];
        infos[i].png=png; infos[i].png_size=png_size;
    }
    /* SpartanGpuTrophyLabels: one pointer per key, in the order of trophy_label_keys (0: English). */
    const char *label_texts[TROPHY_LABELS];
    for (int k=0;k<TROPHY_LABELS;k++) label_texts[k]=trophy_label[k][0] ? trophy_label[k] : 0;
    SpartanGpuTrophyLabels labels;
    _Static_assert(sizeof(labels)==sizeof(label_texts),"one label pointer per key");
    memcpy(&labels,label_texts,sizeof(labels));
    spartanportgpu_trophy_setup(&labels,infos,(int)total,(const volatile uint32_t *)trophy_flags);
}
static ABI int32_t trophy_context(int32_t *ctx,int32_t user,uint32_t label,uint64_t options) {
    (void)user; (void)label; (void)options;
    if (!ctx) return TROPHY_INVALID;
    *ctx=new_id(); return 0;
}
static ABI int32_t trophy_handle(int32_t *handle) { if (!handle) return TROPHY_INVALID; *handle=new_id(); return 0; }
static ABI int32_t trophy_register(int32_t ctx,int32_t handle,uint64_t options) {
    (void)ctx; (void)handle; (void)options;
    pthread_mutex_lock(&lock); trophy_load_once(); pthread_mutex_unlock(&lock);
    return 0;
}
/* The notice of an unlocked trophy: its name, description and icon (lock not held). */
static void trophy_notify(int32_t id) {
    char notice[sizeof(trophy_names[0])], detail[sizeof(trophy_details[0])];
    const unsigned char *png=0; uint64_t png_size=0;
    pthread_mutex_lock(&lock);
    if (trophy_names[id][0]) snprintf(notice,sizeof(notice),"%s",trophy_names[id]);
    else snprintf(notice,sizeof(notice),"Trophy ID %d",id);
    snprintf(detail,sizeof(detail),"%s",trophy_details[id]);
    int has_icon=trophy_icon(id,&png,&png_size);
    pthread_mutex_unlock(&lock);
    spartanportgpu_toast_trophy(id,notice,detail,has_icon ? png : 0,has_icon ? png_size : 0);
}
/* On a PlayStation the system grants the platinum (id 0) with the last trophy: 1 when every other
 * trophy of the package is unlocked and this call just unlocked the platinum. Lock held. */
static int trophy_grant_platinum(void) {
    int has_platinum=0;
    if (trophy_flags[0]&1u) return 0;
    for (uint32_t i=0;i<trophy_id_count;i++) {
        int t=trophy_ids[i];
        if (t==0) { has_platinum=1; continue; }
        if (!(trophy_flags[t/32]>>(t%32)&1u)) return 0;
    }
    if (!has_platinum) return 0;
    trophy_flags[0]|=1u;
    trophy_save();
    return 1;
}
static ABI int32_t trophy_unlock(int32_t ctx,int32_t handle,int32_t id,int32_t *platinum) {
    (void)ctx; (void)handle;
    /* SPARTAN_TEST_TROPHY_DELAY=<ms> (tests only): each unlock takes that long, as a slow PSN would, so the game's
     * TrophyUnlockThread is still running when an online rewind puts the game's memory back. */
    static long test_delay=-1;
    if (test_delay<0) { const char *e=getenv("SPARTAN_TEST_TROPHY_DELAY"); test_delay=e && atol(e)>0 ? atol(e) : 0; }
    if (test_delay) {
        printf("Runtime: TEST: trophy %d unlock waits %ld ms (SPARTAN_TEST_TROPHY_DELAY)\n",id,test_delay);
        fflush(stdout);
        struct timespec pause={test_delay/1000,(test_delay%1000)*1000000};
        nanosleep(&pause,NULL);
    }
    if (platinum) *platinum=-1;
    if (id<0 || id>=TROPHY_MAX) return TROPHY_INVALID;
    pthread_mutex_lock(&lock);
    trophy_load_once();
    uint32_t bit=1u<<(id%32);
    int already=(trophy_flags[id/32]&bit)!=0;
    int platinum_now=0;
    if (!already) {
        trophy_flags[id/32]|=bit;
        trophy_save();
        platinum_now=id!=0 && trophy_grant_platinum();
    }
    pthread_mutex_unlock(&lock);
    if (already) return TROPHY_ALREADY_UNLOCKED;
    printf("Runtime: trophy %d unlocked\n",id);
    trophy_notify(id);
    if (platinum_now) {
        if (platinum) *platinum=0;
        printf("Runtime: trophy 0 (platinum) unlocked\n");
        trophy_notify(0);
    }
    return 0;
}
static ABI int32_t trophy_game_info(int32_t ctx,int32_t handle,void *details,void *data) {
    (void)ctx; (void)handle;
    if (details) { uint64_t size; memcpy(&size,details,8); memset((char *)details+8,0,size>8 && size<4096 ? size-8 : 0); }
    if (data) { uint64_t size; memcpy(&size,data,8); memset((char *)data+8,0,size>8 && size<4096 ? size-8 : 0); }
    return 0;
}
static ABI int32_t trophy_info(int32_t ctx,int32_t handle,int32_t id,void *details,void *data) {
    (void)id; return trophy_game_info(ctx,handle,details,data);
}
static ABI int32_t trophy_unlock_state(int32_t ctx,int32_t handle,uint32_t *flags,uint32_t *count) {
    if (!flags || !count) return TROPHY_INVALID;
    if (ctx<=0 || handle<=0) return TROPHY_INVALID;
    pthread_mutex_lock(&lock);
    trophy_load_once();
    memcpy(flags,trophy_flags,16); *count=trophy_total;
    pthread_mutex_unlock(&lock);
    return 0;
}
static ABI int32_t trophy_release(int32_t id) { return id>0 ? 0 : TROPHY_INVALID; }
/* Icons from trophy00.trp: buffer NULL asks for the size; otherwise up to *size bytes are copied
 * and *size becomes the icon's size. */
#define TROPHY_INVALID_TROPHY_ID ((int32_t)0x8055160A)
#define TROPHY_INVALID_GROUP_ID ((int32_t)0x8055160B)
#define TROPHY_ICON_NOT_FOUND ((int32_t)0x80551614)
static int32_t trophy_copy_icon(const char *name,void *buffer,uint64_t *size) {
    if (!size) return TROPHY_INVALID;
    const unsigned char *png=0; uint64_t length=0;
    pthread_mutex_lock(&lock);
    trophy_load_once();
    const int found=trp_file(name,&png,&length);
    pthread_mutex_unlock(&lock);
    if (!found) return TROPHY_ICON_NOT_FOUND;
    if (buffer) memcpy(buffer,png,*size<length ? *size : length);
    *size=length;
    return 0;
}
static ABI int32_t trophy_game_icon(int32_t ctx,int32_t handle,void *buffer,uint64_t *size) {
    if (ctx<=0 || handle<=0) return TROPHY_INVALID;
    return trophy_copy_icon("ICON0.PNG",buffer,size);
}
static ABI int32_t trophy_trophy_icon(int32_t ctx,int32_t handle,int32_t id,void *buffer,uint64_t *size) {
    if (ctx<=0 || handle<=0) return TROPHY_INVALID;
    if (id<0 || id>=TROPHY_MAX) return TROPHY_INVALID_TROPHY_ID;
    char name[16];
    snprintf(name,sizeof(name),"TROP%03d.PNG",id);
    return trophy_copy_icon(name,buffer,size);
}
/* Group -1 is the base game (its icon is ICON0.PNG); others are GR000.PNG... when the TRP has them. */
static int trophy_group_name(int32_t group,char *name,size_t size) {
    if (group==-1) { snprintf(name,size,"ICON0.PNG"); return 1; }
    if (group<0 || group>999) return 0;
    snprintf(name,size,"GR%03d.PNG",group);
    const unsigned char *png; uint64_t length;
    pthread_mutex_lock(&lock);
    trophy_load_once();
    const int found=trp_file(name,&png,&length);
    pthread_mutex_unlock(&lock);
    return found;
}
static ABI int32_t trophy_group_icon(int32_t ctx,int32_t handle,int32_t group,void *buffer,uint64_t *size) {
    if (ctx<=0 || handle<=0) return TROPHY_INVALID;
    char name[16];
    if (!trophy_group_name(group,name,sizeof(name))) return TROPHY_INVALID_GROUP_ID;
    return trophy_copy_icon(name,buffer,size);
}
/* Like sceNpTrophyGetGameInfo: the structures (size first) come back zeroed. */
static ABI int32_t trophy_group_info(int32_t ctx,int32_t handle,int32_t group,void *details,void *data) {
    if (ctx<=0 || handle<=0) return TROPHY_INVALID;
    char name[16];
    if (!trophy_group_name(group,name,sizeof(name))) return TROPHY_INVALID_GROUP_ID;
    return trophy_game_info(ctx,handle,details,data);
}

/* ---- PlayGo: fully installed package ---- */
static int playgo_handle, playgo_chunks=-1;
static ABI int32_t playgo_init(const void *params) {
    (void)params;
    int fd=(int)runtime_file_open("/app0/sce_sys/playgo-chunk.dat",0,0);
    unsigned char header[12];
    playgo_chunks=1;
    if (fd>=0) {
        if (runtime_file_read(fd,header,sizeof(header))==sizeof(header)) playgo_chunks=header[10]|header[11]<<8;
        runtime_file_close(fd);
    }
    printf("Runtime: PlayGo initialized; %d chunks, all installed locally\n",playgo_chunks);
    return 0;
}
static ABI int32_t playgo_open(int32_t *handle,const void *param) {
    (void)param;
    if (!handle) return PLAYGO_BAD_POINTER;
    playgo_handle=1; *handle=1; return 0;
}
static ABI int32_t playgo_chunk_ids(int32_t handle,uint16_t *ids,uint32_t count,uint32_t *out) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!out) return PLAYGO_BAD_POINTER;
    if (ids && !count) return PLAYGO_BAD_SIZE;
    if (!ids) { *out=(uint32_t)playgo_chunks; return 0; }
    uint32_t n=count<(uint32_t)playgo_chunks ? count : (uint32_t)playgo_chunks;
    for (uint32_t i=0;i<n;++i) ids[i]=(uint16_t)i;
    *out=n; return 0;
}
static ABI int32_t playgo_locus(int32_t handle,const uint16_t *ids,uint32_t count,int8_t *loci) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!ids || !loci) return PLAYGO_BAD_POINTER;
    if (!count) return PLAYGO_BAD_SIZE;
    for (uint32_t i=0;i<count;++i) {
        if (ids[i]>=playgo_chunks) return PLAYGO_BAD_CHUNK;
        loci[i]=3; /* LocalFast */
    }
    return 0;
}
static ABI int32_t playgo_speed(int32_t handle,int32_t speed) { (void)speed; return handle==playgo_handle && handle ? 0 : PLAYGO_BAD_HANDLE; }
static ABI int32_t playgo_get_speed(int32_t handle,int32_t *speed) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!speed) return PLAYGO_BAD_POINTER;
    *speed=2; return 0; /* Full: nothing left to install */
}
/* Progress of installed chunks: done (1 of 1, never a zero total to divide by). */
static ABI int32_t playgo_progress(int32_t handle,const uint16_t *ids,uint32_t count,uint64_t *out) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!ids || !out) return PLAYGO_BAD_POINTER;
    if (!count) return PLAYGO_BAD_SIZE;
    for (uint32_t i=0;i<count;++i) if (ids[i]>=playgo_chunks) return PLAYGO_BAD_CHUNK;
    out[0]=out[1]=1; return 0;
}
static ABI int32_t playgo_todo(int32_t handle,const void *list,uint32_t count) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    if (!list) return PLAYGO_BAD_POINTER;
    return count ? 0 : PLAYGO_BAD_SIZE; /* everything is installed: nothing to schedule */
}
static ABI int32_t playgo_close(int32_t handle) {
    if (handle!=playgo_handle || !handle) return PLAYGO_BAD_HANDLE;
    playgo_handle=0; return 0;
}
static ABI int32_t playgo_terminate(void) { playgo_handle=0; return 0; }

/* ---- DiscMap: the game is fully installed, no disc bitmap exists ---- */
#define DISC_MAP_NO_BITMAP ((int32_t)0x81100004)
static ABI int32_t discmap_on_hdd(const char *path,int64_t offset,int64_t size,int32_t *result) {
    (void)path; (void)offset; (void)size; (void)result; return DISC_MAP_NO_BITMAP;
}
static ABI int32_t discmap_8a82(const char *path,int64_t offset,int64_t size,int32_t *flags,int32_t *r1,int32_t *r2) {
    (void)path; (void)offset; (void)size; (void)flags; (void)r1; (void)r2; return DISC_MAP_NO_BITMAP;
}

/* ---- Devices that are absent: mouse, microphone, voice chat ---- */
/* A mouse port opens but never reports a connected device. */
static ABI int32_t mouse_open(int32_t user,int32_t type,int32_t index,const void *param) { (void)user; (void)type; (void)index; (void)param; return new_id(); }
static ABI int32_t mouse_read(int32_t handle,unsigned char *data,int32_t count) {
    (void)handle;
    if (!data || count<1) return (int32_t)0x80DF0001;
    memset(data,0,40); return 1; /* timestamp 0, connected=false */
}
static ABI int32_t mouse_close(int32_t handle) { (void)handle; return 0; }
static ABI int32_t audio_in_open(void) { return AUDIO_IN_NOT_OPENED; }


static const RuntimeExport exports[]={
    {"sceUserServiceInitialize",user_initialize}, {"sceUserServiceTerminate",user_terminate},
    {"sceUserServiceGetInitialUser",user_initial}, {"sceUserServiceGetLoginUserIdList",user_list},
    {"sceUserServiceGetUserName",user_name}, {"sceUserServiceGetEvent",user_event},
    {"sceSystemServiceParamGetInt",system_param}, {"sceSystemServiceGetStatus",system_status},
    {"sceSystemServiceReceiveEvent",system_event}, {"sceSystemServiceHideSplashScreen",hide_splash},
    {"sceSystemServiceLaunchWebBrowser",launch_browser}, {"sceSystemServiceParamGetString",system_param_string},
    {"sceSystemServiceGetDisplaySafeAreaInfo",safe_area}, {"sceSystemServiceDisableMusicPlayer",disable_music_player},
    {"sceNetInit",net_init}, {"sceNetTerm",net_term}, {"sceNetErrnoLoc",net_errno_loc},
    {"sceNetPoolCreate",net_pool_create}, {"sceNetPoolDestroy",net_pool_destroy},
    {"sceNetEpollCreate",net_epoll_create}, {"sceNetEpollDestroy",net_epoll_destroy},
    {"sceNetResolverCreate",net_resolver_create}, {"sceNetResolverDestroy",net_resolver_destroy},
    {"sceNetHtons",net_htons}, {"sceNetNtohs",net_ntohs}, {"sceNetHtonl",net_htonl}, {"sceNetNtohl",net_ntohl},
    {"sceNetInetPton",net_pton}, {"sceNetInetNtop",net_ntop},
    {"sceNetSocket",net_unreachable}, {"sceNetConnect",net_unreachable}, {"sceNetBind",net_unreachable},
    {"sceNetListen",net_unreachable}, {"sceNetAccept",net_unreachable}, {"sceNetSend",net_unreachable},
    {"sceNetSendto",net_unreachable}, {"sceNetRecv",net_unreachable}, {"sceNetRecvfrom",net_unreachable},
    {"sceNetSetsockopt",net_unreachable}, {"sceNetGetsockopt",net_unreachable},
    {"sceNetGetsockname",net_unreachable}, {"sceNetShutdown",net_unreachable},
    {"sceNetSocketClose",net_unreachable}, {"sceNetSocketAbort",net_unreachable},
    {"sceNetEpollControl",net_unreachable}, {"sceNetEpollWait",net_unreachable}, {"sceNetEpollAbort",net_unreachable},
    {"sceNetResolverStartNtoa",net_unreachable}, {"sceNetResolverStartAton",net_unreachable},
    {"sceNetCtlGetState",netctl_state}, {"sceNetCtlGetInfo",netctl_info},
    {"sceNetCtlRegisterCallback",netctl_register}, {"sceNetCtlCheckCallback",netctl_check},
    {"sceNetCtlUnregisterCallback",netctl_unregister}, {"sceNetCtlGetNatInfo",netctl_nat},
    {"sceNetCtlInit",ok_void}, {"sceNetCtlTerm",ok_void}, {"sceNetCtlGetResult",netctl_result},
    {"sceNetGetpeername",net_unreachable}, {"sceHttpUriEscape",http_uri_escape},
    {"sceSslInit",lib_init_id}, {"sceSslTerm",ok_void},
    {"sceHttpInit",lib_init_id}, {"sceHttpTerm",ok_void},
    {"sceHttpCreateTemplate",http_object}, {"sceHttpDeleteTemplate",ok_void},
    {"sceHttpCreateConnectionWithURL",http_object}, {"sceHttpCreateRequestWithURL",http_object},
    {"sceHttpSendRequest",http_fail}, {"sceHttpCreateEpoll",http_epoll},
    {"sceHttpSetNonblock",ok_void}, {"sceHttpSetConnectTimeOut",ok_void},
    {"sceHttpsEnableOption",ok_void}, {"sceHttpsDisableOption",ok_void},
    {"sceHttpAddRequestHeader",ok_void}, {"sceHttpSetRequestContentLength",ok_void},
    {"sceHttpDeleteConnection",ok_void}, {"sceHttpDeleteRequest",ok_void},
    {"sceHttpAbortWaitRequest",ok_void}, {"sceHttpDestroyEpoll",ok_void},
    {"sceHttpSetEpoll",ok_void}, {"sceHttpUnsetEpoll",ok_void}, {"sceHttpWaitRequest",http_wait},
    {"sceHttpGetStatusCode",http_fail}, {"sceHttpGetResponseContentLength",http_fail},
    {"sceHttpReadData",http_fail},
    {"sceNpGetState",np_state}, {"sceNpGetOnlineId",np_signed_out}, {"sceNpGetNpId",np_signed_out},
    {"sceNpRegisterStateCallback",np_register}, {"sceNpUnregisterStateCallback",ok_void},
    {"sceNpRegisterGamePresenceCallback",np_register_void}, {"sceNpRegisterPlusEventCallback",np_register},
    {"sceNpUnregisterPlusEventCallback",ok_void}, {"sceNpCheckCallback",ok_void},
    {"sceNpSetNpTitleId",ok_void}, {"sceNpNotifyPlusFeature",ok_void}, {"sceNpSetContentRestriction",ok_void},
    {"sceNpCreateAsyncRequest",np_request}, {"sceNpDeleteRequest",ok_void}, {"sceNpAbortRequest",ok_void},
    {"sceNpPollAsync",np_poll}, {"sceNpCheckNpAvailability",np_signed_out},
    {"sceNpGetParentalControlInfo",np_signed_out}, {"sceNpCheckPlus",np_signed_out},
    {"sceNpGetGamePresenceStatus",np_signed_out},
    {"sceNpCmpNpId",np_compare}, {"sceNpCmpOnlineId",np_compare},
    {"sceNpAuthCreateAsyncRequest",np_request}, {"sceNpAuthDeleteRequest",ok_void},
    {"sceNpAuthPollAsync",np_poll}, {"sceNpAuthGetAuthorizationCode",np_signed_out},
    {"sceNpLookupCreateTitleCtx",np_request}, {"sceNpLookupDeleteTitleCtx",ok_void},
    {"sceNpLookupCreateAsyncRequest",np_request_ctx}, {"sceNpLookupDeleteRequest",ok_void},
    {"sceNpLookupAbortRequest",ok_void}, {"sceNpLookupPollAsync",np_poll}, {"sceNpLookupNpId",np_signed_out},
    {"sceNpScoreCreateNpTitleCtx",np_request_ctx}, {"sceNpScoreDeleteNpTitleCtx",ok_void},
    {"sceNpScoreCreateRequest",np_request}, {"sceNpScoreDeleteRequest",ok_void}, {"sceNpScoreAbortRequest",ok_void},
    {"sceNpWebApiInitialize",lib_init_id}, {"sceNpWebApiTerminate",ok_void},
    {"sceNpWebApiCreateContext",np_signed_out},
    {"sceNpWebApiCreateRequest",np_signed_out}, {"sceNpWebApiSendRequest",np_signed_out},
    {"sceNpWebApiDeleteRequest",ok_void}, {"sceNpWebApiAbortRequest",ok_void},
    {"sceNpWebApiDeleteContext",ok_void}, {"sceNpWebApiReadData",np_signed_out},
    {"sceNpWebApiGetHttpStatusCode",np_signed_out}, {"sceNpWebApiGetHttpResponseHeaderValue",np_signed_out},
    {"sceNpWebApiGetHttpResponseHeaderValueLength",np_signed_out},
    {"sceNpWebApiCreatePushEventFilter",np_signed_out}, {"sceNpWebApiDeletePushEventFilter",ok_void},
    {"sceNpWebApiRegisterPushEventCallback",np_signed_out}, {"sceNpWebApiUnregisterPushEventCallback",ok_void},
    {"sceNpWebApiUtilityParseNpId",np_signed_out},
    {"sceNpMatching2ContextStart",np_signed_out}, {"sceNpMatching2ContextStop",ok_void},
    {"sceNpMatching2DestroyContext",ok_void},
    {"sceNpMatching2RegisterContextCallback",ok_void}, {"sceNpMatching2RegisterLobbyEventCallback",ok_void},
    {"sceNpMatching2RegisterRoomEventCallback",ok_void}, {"sceNpMatching2RegisterSignalingCallback",ok_void},
    {"sceNpMatching2SetDefaultRequestOptParam",ok_void},
    {"sceNpMatching2CreateJoinRoom",np_signed_out}, {"sceNpMatching2JoinRoom",np_signed_out},
    {"sceNpMatching2LeaveRoom",np_signed_out}, {"sceNpMatching2SearchRoom",np_signed_out},
    {"sceNpMatching2GetServerId",np_signed_out}, {"sceNpMatching2GetWorldInfoList",np_signed_out},
    {"sceNpMatching2GetLobbyInfoList",np_signed_out}, {"sceNpMatching2JoinLobby",np_signed_out},
    {"sceNpMatching2LeaveLobby",np_signed_out}, {"sceNpMatching2GrantRoomOwner",np_signed_out},
    {"sceNpMatching2KickoutRoomMember",np_signed_out}, {"sceNpMatching2SetRoomDataExternal",np_signed_out},
    {"sceNpMatching2SetRoomDataInternal",np_signed_out}, {"sceNpMatching2SetRoomMemberDataInternal",np_signed_out},
    {"sceNpMatching2SignalingGetConnectionStatus",np_signed_out}, {"sceNpMatching2SignalingGetPingInfo",np_signed_out},
    {"sceNpSignalingDeleteContext",ok_void}, {"sceNpSignalingActivateConnection",np_signed_out},
    {"sceNpSignalingDeactivateConnection",ok_void}, {"sceNpSignalingGetConnectionStatus",np_signed_out},
    {"sceNpScoreCensorComment",np_signed_out}, {"sceNpScoreSanitizeComment",np_signed_out},
    {"sceNpScoreGetBoardInfo",np_signed_out}, {"sceNpScoreGetGameData",np_signed_out},
    {"sceNpScoreGetRankingByNpIdPcId",np_signed_out}, {"sceNpScoreGetRankingByRange",np_signed_out},
    {"sceNpScoreRecordGameData",np_signed_out}, {"sceNpScoreRecordScore",np_signed_out},
    {"sceNpScoreSetPlayerCharacterId",ok_void},
    /* Eyes of Heaven: more of PSN, all signed out. Objects are made so setup code goes on. */
    {"sceNpScorePollAsync",np_poll}, {"sceNpScoreGetFriendsRanking",np_signed_out},
    {"sceNpScoreGetFriendsRankingAsync",np_signed_out}, {"sceNpScoreGetGameDataAsync",np_signed_out},
    {"sceNpScoreGetRankingByNpId",np_signed_out}, {"sceNpScoreGetRankingByNpIdAsync",np_signed_out},
    {"sceNpScoreGetRankingByRangeAsync",np_signed_out}, {"sceNpScoreRecordGameDataAsync",np_signed_out},
    {"sceNpScoreRecordScoreAsync",np_signed_out},
    {"sceNpTusCreateNpTitleCtx",np_request_ctx}, {"sceNpTssCreateNpTitleCtx",np_request_ctx},
    {"sceNpTusDeleteNpTitleCtx",ok_void}, {"sceNpTusCreateRequest",np_request}, {"sceNpTusDeleteRequest",ok_void},
    {"sceNpTusPollAsync",np_poll},
    {"sceNpTssGetData",np_signed_out}, {"sceNpTssGetDataAsync",np_signed_out},
    {"sceNpTusAddAndGetVariable",np_signed_out}, {"sceNpTusAddAndGetVariableVUser",np_signed_out},
    {"sceNpTusDeleteMultiSlotData",np_signed_out}, {"sceNpTusDeleteMultiSlotDataAsync",np_signed_out},
    {"sceNpTusDeleteMultiSlotDataVUser",np_signed_out}, {"sceNpTusGetData",np_signed_out},
    {"sceNpTusGetDataAsync",np_signed_out}, {"sceNpTusGetDataVUser",np_signed_out},
    {"sceNpTusGetMultiSlotVariable",np_signed_out}, {"sceNpTusGetMultiSlotVariableVUser",np_signed_out},
    {"sceNpTusSetData",np_signed_out}, {"sceNpTusSetDataAsync",np_signed_out}, {"sceNpTusSetDataVUser",np_signed_out},
    {"sceNpTusSetMultiSlotVariable",np_signed_out}, {"sceNpTusSetMultiSlotVariableVUser",np_signed_out},
    {"sceNpBandwidthTestInitStart",np_signed_out}, {"sceNpBandwidthTestGetStatus",np_signed_out},
    {"sceNpBandwidthTestShutdown",ok_void}, {"sceNpLookupCreateRequest",np_request_ctx},
    {"sceNpWordFilterCreateTitleCtx",np_request}, {"sceNpWordFilterDeleteTitleCtx",ok_void},
    {"sceNpWordFilterCreateRequest",np_request_ctx}, {"sceNpWordFilterCreateAsyncRequest",np_request_ctx},
    {"sceNpWordFilterDeleteRequest",ok_void}, {"sceNpWordFilterAbortRequest",ok_void},
    {"sceNpWordFilterPollAsync",np_poll}, {"sceNpWordFilterCensorComment",np_signed_out},
    {"sceNpWordFilterSanitizeComment",np_signed_out},
    {"sceNpMatching2RegisterRoomMessageCallback",ok_void},
    {"sceNpMatching2GetRoomDataExternalList",np_signed_out}, {"sceNpMatching2GetRoomDataInternal",np_signed_out},
    {"sceNpMatching2GetRoomMemberDataExternalList",np_signed_out}, {"sceNpMatching2GetRoomMemberDataInternal",np_signed_out},
    {"sceNpMatching2GetUserInfoList",np_signed_out}, {"sceNpMatching2SendRoomChatMessage",np_signed_out},
    {"sceNpMatching2SendRoomMessage",np_signed_out}, {"sceNpMatching2SetUserInfo",np_signed_out},
    {"sceNpMatching2SignalingGetConnectionInfo",np_signed_out},
    {"sceNpCreateRequest",np_request}, {"sceNpAuthCreateRequest",np_request},
    {"sceNpGetUserIdByOnlineId",np_signed_out},
    {"sceNpInGameMessageInitialize",lib_init_id}, {"sceNpInGameMessageTerminate",ok_void},
    {"sceNpInGameMessageCreateHandle",lib_init_id}, {"sceNpInGameMessageDeleteHandle",ok_void},
    {"sceNpInGameMessagePrepare",np_signed_out}, {"sceNpInGameMessageSendData",np_signed_out},
    {"sceNpWebApiCreateHandle",lib_init_id}, {"sceNpWebApiDeleteHandle",ok_void},
    {"sceNpWebApiCreateServicePushEventFilter",np_signed_out}, {"sceNpWebApiDeleteServicePushEventFilter",ok_void},
    {"sceNpWebApiRegisterServicePushEventCallback",np_signed_out},
    {"sceNpWebApiUnregisterServicePushEventCallback",ok_void}, {"sceNpWebApiSendRequest2",np_signed_out},
    {"sceNpSnsFacebookCreateRequest",np_request}, {"sceNpSnsFacebookDeleteRequest",ok_void},
    {"sceNpSnsFacebookGetAccessToken",np_signed_out},
    /* Voice chat between players: a local endpoint exists, nobody ever connects. */
    {"sceVoiceQoSInit",ok_void}, {"sceVoiceQoSEnd",ok_void},
    {"sceVoiceQoSCreateLocalEndpoint",voice_qos_local}, {"sceVoiceQoSDeleteLocalEndpoint",ok_void},
    {"sceVoiceQoSSetLocalEndpointAttribute",ok_void}, {"sceVoiceQoSGetLocalEndpointAttribute",np_signed_out},
    {"sceVoiceQoSCreateRemoteEndpoint",np_signed_out}, {"sceVoiceQoSDeleteRemoteEndpoint",ok_void},
    {"sceVoiceQoSConnect",np_signed_out}, {"sceVoiceQoSDisconnect",ok_void},
    {"sceVoiceQoSGetStatus",np_signed_out}, {"sceVoiceQoSReadPacket",np_signed_out},
    {"sceVoiceQoSWritePacket",np_signed_out},
    /* System features with nothing to do on a PC: accepted. */
    {"sceRemoteplayInitialize",ok_void}, {"sceRemoteplayTerminate",ok_void},
    {"sceRemoteplayApprove",ok_void}, {"sceRemoteplayProhibit",ok_void},
    {"sceScreenShotEnable",ok_void}, {"sceScreenShotDisable",ok_void},
    {"sceScreenShotSetParam",ok_void}, {"sceScreenShotSetOverlayImage",ok_void},
    {"sceGameLiveStreamingInitialize",ok_void}, {"sceGameLiveStreamingTerminate",ok_void},
    {"sceGameLiveStreamingEnableLiveStreaming",ok_void},
    {"sceSharePlayInitialize",ok_void}, {"sceSharePlayTerminate",ok_void}, {"sceSharePlaySetProhibition",ok_void},
    {"sceVideoRecordingSetInfo",ok_void},
    {"sceVoiceCreatePort",voice_port}, {"sceVoiceDeletePort",ok_void},
    {"sceVoiceConnectIPortToOPort",ok_void}, {"sceVoiceDisconnectIPortFromOPort",ok_void},
    {"sceVoiceStart",ok_void}, {"sceVoiceStop",ok_void}, {"sceVoiceGetPortInfo",voice_info},
    {"sceVoiceReadFromOPort",voice_read}, {"sceVoiceWriteToIPort",voice_write},
    {"sceAudioInInput",audio_in_open}, {"sceAudioInClose",audio_in_open},
    {"sceNpMatching2Initialize",ok_void}, {"sceNpMatching2Terminate",ok_void},
    {"sceNpMatching2CreateContext",np_signed_out},
    {"sceNpSignalingInitialize",ok_void}, {"sceNpSignalingTerminate",ok_void},
    {"sceNpSignalingCreateContext",np_signed_out},
    {"sceCommonDialogInitialize",common_init},
    {"sceMsgDialogInitialize",msg_init}, {"sceMsgDialogOpen",msg_open},
    {"sceMsgDialogUpdateStatus",msg_status}, {"sceMsgDialogTerminate",msg_term},
    {"sceMsgDialogClose",msg_close}, {"sceMsgDialogProgressBarSetValue",msg_progress},
    {"sceMsgDialogGetResult",msg_result}, {"sceMsgDialogGetStatus",msg_status},
    {"sceSaveDataDialogInitialize",save_init}, {"sceSaveDataDialogOpen",save_open},
    {"sceSaveDataDialogUpdateStatus",save_status}, {"sceSaveDataDialogTerminate",save_term},
    {"sceSaveDataDialogGetStatus",save_status}, {"sceSaveDataDialogClose",save_close},
    {"sceSaveDataDialogProgressBarSetValue",save_progress}, {"sceSaveDataDialogGetResult",save_result},
    {"sceSaveDataDialogIsReadyToDisplay",save_ready},
    {"sceNpProfileDialogInitialize",profile_init}, {"sceNpProfileDialogOpen",profile_open},
    {"sceNpProfileDialogUpdateStatus",profile_status}, {"sceNpProfileDialogTerminate",profile_term},
    {"sceNpProfileDialogGetResult",profile_result},
    {"sceNpCommerceDialogInitialize",commerce_init}, {"sceNpCommerceDialogOpen",commerce_open},
    {"sceNpCommerceDialogUpdateStatus",commerce_status}, {"sceNpCommerceDialogTerminate",commerce_term},
    {"sceNpCommerceDialogClose",commerce_close}, {"sceNpCommerceDialogGetResult",commerce_result},
    {"sceNpProfileDialogClose",profile_close},
    {"sceInvitationDialogInitialize",invitation_init}, {"sceInvitationDialogOpen",invitation_open},
    {"sceInvitationDialogUpdateStatus",invitation_status}, {"sceInvitationDialogTerminate",invitation_term},
    {"sceInvitationDialogClose",invitation_close}, {"sceInvitationDialogGetResult",invitation_result},
    {"sceNpFriendListDialogInitialize",friend_list_init}, {"sceNpFriendListDialogOpen",friend_list_open},
    {"sceNpFriendListDialogUpdateStatus",friend_list_status}, {"sceNpFriendListDialogTerminate",friend_list_term},
    {"sceNpFriendListDialogClose",friend_list_close},
    {"sceErrorDialogInitialize",error_dialog_init}, {"sceErrorDialogOpen",error_dialog_open},
    {"sceErrorDialogUpdateStatus",error_dialog_status}, {"sceErrorDialogGetStatus",error_dialog_status},
    {"sceErrorDialogTerminate",error_dialog_term},
    {"sceGameCustomDataDialogInitialize",custom_data_init}, {"sceGameCustomDataDialogOpen",custom_data_open},
    {"sceGameCustomDataDialogUpdateStatus",custom_data_status}, {"sceGameCustomDataDialogTerminate",custom_data_term},
    {"sceGameCustomDataDialogGetResult",custom_data_result},
    {"sceNpSnsFacebookDialogInitialize",facebook_init}, {"sceNpSnsFacebookDialogOpen",facebook_open},
    {"sceNpSnsFacebookDialogUpdateStatus",facebook_status}, {"sceNpSnsFacebookDialogTerminate",facebook_term},
    {"sceNpSnsFacebookDialogGetResult",facebook_result},
    {"sceImeDialogInit",ime_init}, {"sceImeDialogGetStatus",ime_status}, {"sceImeDialogGetResult",ime_result},
    {"sceImeDialogTerm",ime_term}, {"sceImeDialogAbort",ime_term},
    {"sceImeKeyboardOpen",ime_kb_open}, {"sceImeKeyboardClose",ime_kb_close}, {"sceImeUpdate",ime_update},
    {"sceImeParamInit",ime_param_init}, {"sceImeGetPanelSize",ime_panel_size},
    {"sceImeOpen",ime_open}, {"sceImeClose",ime_close}, {"sceImeSetText",ime_set_text}, {"sceImeSetCaret",ime_set_caret},
    {"sceNpTrophyCreateContext",trophy_context}, {"sceNpTrophyCreateHandle",trophy_handle},
    {"sceNpTrophyRegisterContext",trophy_register}, {"sceNpTrophyUnlockTrophy",trophy_unlock},
    {"sceNpTrophyGetGameInfo",trophy_game_info}, {"sceNpTrophyGetTrophyInfo",trophy_info},
    {"sceNpTrophyGetTrophyUnlockState",trophy_unlock_state}, {"sceNpTrophyAbortHandle",trophy_release},
    {"sceNpTrophyDestroyHandle",trophy_release}, {"sceNpTrophyDestroyContext",trophy_release},
    {"sceNpTrophyGetGameIcon",trophy_game_icon}, {"sceNpTrophyGetTrophyIcon",trophy_trophy_icon},
    {"sceNpTrophyGetGroupIcon",trophy_group_icon}, {"sceNpTrophyGetGroupInfo",trophy_group_info},
    {"scePlayGoInitialize",playgo_init}, {"scePlayGoOpen",playgo_open}, {"scePlayGoGetChunkId",playgo_chunk_ids},
    {"scePlayGoGetLocus",playgo_locus}, {"scePlayGoSetInstallSpeed",playgo_speed},
    {"scePlayGoGetInstallSpeed",playgo_get_speed}, {"scePlayGoGetProgress",playgo_progress},
    {"scePlayGoSetToDoList",playgo_todo}, {"scePlayGoClose",playgo_close}, {"scePlayGoTerminate",playgo_terminate},
    {"sceMouseInit",ok_void}, {"sceMouseOpen",mouse_open}, {"sceMouseRead",mouse_read}, {"sceMouseClose",mouse_close},
    {"sceAudioInOpen",audio_in_open},
    {"sceDiscMapIsRequestOnHDD",discmap_on_hdd}, {"sceDiscMap_8A828CAEE7EDD5E9",discmap_8a82},
    {"sceVoiceInit",ok_void}, {"sceVoiceEnd",ok_void},
};
uintptr_t runtime_services_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
