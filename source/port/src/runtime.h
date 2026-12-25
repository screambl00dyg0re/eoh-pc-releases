#ifndef SPARTAN_RUNTIME_H
#define SPARTAN_RUNTIME_H
#include <stdint.h>
#include <stddef.h>
#include "eoh_photo.h"
#include "eoh_buttons.h"
#ifdef _WIN32
#include "compat_win.h"
/* No signals on Windows: the exception handler resumes the thread in spartanport_longjmp
 * (gpu/shim/spartanport_toggles.h uses the same buffer type). */
typedef spartanport_jmp_buf sigjmp_buf;
#define sigsetjmp(buffer, save) spartanport_setjmp(buffer)
#else
#include <setjmp.h>
#endif
/* Recovery point for speculative guest memory reads on this thread (probe.c fault handler). */
extern __thread sigjmp_buf *runtime_fault_recover;
/* Restarts the game (in-game settings menu, render resolution change). */
void runtime_restart(void);
/* SPARTAN_SLOW_WAITS=<ms>: log guest blocking calls (locks, waits, reads) longer than that.
 * runtime_wait_begin() returns 0 when it is off; runtime_wait_end() then does nothing. */
uint64_t runtime_wait_begin(void);
void runtime_wait_end(const char *what,uint64_t start,const char *detail,long long arg);
/* The floating-point state a PS4 gives its threads (runtime_thread.c). */
void runtime_orbis_fpu(void);
#define ABI __attribute__((sysv_abi))
typedef void (ABI *GuestCallback)(void);
void runtime_start(uint64_t capabilities);
uintptr_t runtime_resolve(const char *name, int is_data);
void runtime_report(void);
/* Called at the end of runtime_report (the loader adds its own counters). */
void runtime_set_report_hook(void (*hook)(void));
void runtime_finalize(void *dso);
uintptr_t runtime_mutex_resolve(const char *name);
void runtime_mutex_report(void);
uintptr_t runtime_memory_resolve(const char *name);
void runtime_memory_report(void);
int runtime_memory_is_mapped(uintptr_t address, uint64_t size);
const char *runtime_import_name(const char *name);
uintptr_t runtime_rwlock_resolve(const char *name);
void runtime_rwlock_report(void);
void runtime_set_libc_tls(const void *data, uint64_t filesz, uint64_t memsz);
void runtime_set_module_tls(uint64_t module, const void *data, uint64_t filesz, uint64_t memsz);
void runtime_set_procparam(void *param);
void **runtime_application_heap_api(void);
uintptr_t runtime_thread_resolve(const char *name);
void runtime_thread_report(void);
/* Counts a guest sched_yield (zero_sleep 0) or a zero-length sleep (1) for the report (#209). */
void runtime_thread_count_yield(int zero_sleep);
void runtime_set_main_tls(const void *data, uint64_t filesz, uint64_t memsz, uint64_t align);
void runtime_thread_attach_main(void);
int32_t *runtime_errno(void);
uintptr_t runtime_sema_resolve(const char *name);
void runtime_sema_report(void);
unsigned runtime_sema_waiters(uint32_t id);
uintptr_t runtime_eventflag_resolve(const char *name);
/* SPARTAN_WATCH=<offset>[,<offset>...]: prints those 32-bit guest values (image offsets, hex)
 * every 5 seconds, for debugging game state such as a sound engine's counters. */
void runtime_watch_start(unsigned char *image, uint64_t size);
void runtime_eventflag_report(void);
uintptr_t runtime_time_resolve(const char *name);
void runtime_content_configure(const uint32_t values[5]);
uintptr_t runtime_content_resolve(const char *name);
void runtime_content_report(void);
typedef struct { const char *name; void *function; } RuntimeExport;
#define RUNTIME_LOOKUP(table, nid) runtime_lookup(table, sizeof(table)/sizeof(*(table)), nid)
const char *runtime_symbol(const char *nid);
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid);
uintptr_t runtime_kernel_resolve(const char *name);
uintptr_t runtime_file_resolve(const char *name);
uintptr_t runtime_services_resolve(const char *name);
void runtime_file_report(void);
void runtime_file_configure(const char *app0, const char *user);
int runtime_file_mount(const char *guest, const char *host);
void runtime_file_unmount(const char *guest);
int runtime_file_translate(const char *guest, char *out, size_t size);
int64_t runtime_file_open(const char *path, int flags, int mode);
/* 1 while the last area WAD the game opened is a Cronos one (Crn*.WAD). */
int runtime_file_cronos(void);
int64_t runtime_file_close(int fd);
int64_t runtime_file_read(int fd, void *buffer, uint64_t size);
int64_t runtime_file_pread(int fd, void *buffer, uint64_t size, int64_t offset);
int64_t runtime_file_write(int fd, const void *buffer, uint64_t size);
int64_t runtime_file_lseek(int fd, int64_t offset, int whence);
int64_t runtime_file_stat(const char *path, void *guest_stat);
int64_t runtime_file_fstat(int fd, void *guest_stat);
int64_t runtime_file_getdents(int fd, char *buffer, uint64_t size, int64_t *base);
void runtime_thread_keys_cleanup(void);
/* Guest-visible errno values are FreeBSD's. */
int32_t runtime_guest_errno(int host_errno);
void *runtime_low_map(size_t size, int prot);
/* Zeroed, 64-byte aligned host records the guest sees by address, below 1 TiB (SPARTAN_LOW_HANDLES). */
void *runtime_low_alloc(size_t size);
void runtime_low_free(void *pointer);
/* Windows: reserves the PS4 user address range as a placeholder (no-op elsewhere). */
void runtime_memory_reserve(void);
uintptr_t runtime_ajm_resolve(const char *name);
void runtime_ajm_report(void);
/* AjmDecMp3ParseFrame (guest layout). */
typedef struct {
    uint64_t frame_size;
    uint32_t num_channels, samples_per_channel, bitrate, sample_rate, encoder_delay, num_frames, total_samples, ofl_type;
} Mp3Frame;
typedef struct Mp3Decoder Mp3Decoder;
int runtime_mp3_parse(const unsigned char *data, uint32_t size, int parse_ofl, int layer3_only, Mp3Frame *frame);
Mp3Decoder *runtime_mp3_open(void);
void runtime_mp3_close(Mp3Decoder *decoder);
void runtime_mp3_reset(Mp3Decoder *decoder);
int runtime_mp3_decode(Mp3Decoder *decoder, const unsigned char *data, int size, float *pcm, int max_samples, int *channels);
uintptr_t runtime_videodec_resolve(const char *name);
uintptr_t runtime_audio_resolve(const char *name);
void runtime_audio_report(void);
uintptr_t runtime_pad_resolve(const char *name);
/* The in-game autopilot (src/probe.c, SPARTAN_AUTOPILOT): a button's bit by its SPARTAN_PAD_FILE name (0 if unknown),
 * and the buttons / sticks (0..255, -1 untouched; NULL for none) held on every pad read until changed. The upper half
 * of the bits are the actions (skill_1 ...), pressed as if their key were. runtime_pad_mouse: the mouse moved, pixels. */
uint64_t runtime_pad_button(const char *name);
void runtime_pad_autopilot(uint64_t buttons, const int stick[4]);
void runtime_pad_mouse(int x, int y);
/* Photo Mode (src/probe.c eoh_photo_frame): what the sticks, keys and mouse ask of the free camera since the last call,
 * read past the neutral input the game gets meanwhile. fresh: forget the mouse's way so far. */
void runtime_pad_photo(EohPhotoInput *in, int fresh);
/* What the player held in the last read, for the button display (eoh_buttons.h): a look, nothing changes. */
void runtime_pad_held(EohHeld *held);
void runtime_pad_report(void);
/* The player's own free camera ran one update, turning this many degrees at full stick (src/probe.c). */
void runtime_pad_camera(float side, float up);
/* 60 FPS menus and cutscenes (probe.c, gated half-rate tasks): on the first pad read of each game
 * frame (the frame parity byte changed), *mode becomes 2 while *battle is set (everything runs every
 * frame), else it alternates 1 (menus and cutscenes run this frame) and 0 (they skip it). On 0
 * frames the buttons read the same as on the last frame, so a press or release always lands on a
 * frame the menus see; the sticks are not held. *menu_mode is the same for menus, except 1 on every
 * frame outside fights while *fast_menus is set (menus at twice their pace); *fast_now gets a copy
 * of *fast_menus each frame, for patched game code. */
void runtime_pad_set_frame_gate(volatile unsigned char *mode, volatile unsigned char *menu_mode,
                                volatile const unsigned char *parity, volatile const int *battle,
                                const volatile unsigned char *fast_menus, volatile unsigned char *fast_now);
/* Called on the game thread after every pad state read (once per game frame) with the buttons the
 * game gets (SPARTAN_EOH_TRACE). */
extern void (*runtime_pad_trace_hook)(uint32_t buttons);
/* Rollback step R0 (src/runtime_r0.c): sees, and may replace, the pad state of every game read. */
extern void (*runtime_pad_r0_hook)(uint32_t *buttons, uint8_t sticks[4], uint8_t *l2, uint8_t *r2);
/* SPARTAN_R0=<folder>: fight determinism test (record fight 1, replay it in rematches). Returns 1 if on. */
int runtime_r0_init(unsigned char *image);
/* One line per online fight frame: random generators and fighters (health, positions), read only. */
void runtime_r0_net_print(unsigned char *image, void *file, int frame);   /* file: a FILE * */
uint64_t runtime_r0_net_hash(unsigned char *image);   /* the same fingerprint as one number (live check) */
/* Called with each scene's name as it starts and ends (probe.c's scene hooks). */
void runtime_r0_scene_begin(const char *name);
void runtime_r0_scene_end(const char *name);
/* Rollback step R1 (src/runtime_r1.c): counts the memory pages each fight frame changes. R0 calls it. */
void runtime_r1_init(unsigned char *image, uint64_t size);
void runtime_r1_begin(const char *dir, int fight);
void runtime_r1_frame(int paused);
void runtime_r1_end(const char *dir, int fight);
int runtime_r1_fault(uintptr_t address, uintptr_t rip, uintptr_t rsp);
/* Rollback step R2 (src/runtime_r2.c): saves the fight, rewinds it and plays it again (SPARTAN_R2=1). */
int runtime_r2_init(unsigned char *image, const char *dir);
/* Online rollback (R4): the frame source and the network keeper are probe.c's; see runtime_r2.c. */
int runtime_r2_online_init(unsigned char *image, long long (*frame)(void), void (*keep)(int after, uint32_t frame));
void runtime_r2_keep(const char *name, void *p, size_t size); /* host memory that goes back with the fight (online) */
void runtime_r2_play_again(uint32_t frame);  /* a frame that ran had wrong buttons: replay from it at the next top */
int runtime_r2_ready(void);                  /* saving every frame and no replay running: guessing is allowed */
void runtime_r2_frame(void);            /* top of the game's main loop */
void runtime_r2_scene(void);            /* a scene started or ended */
void runtime_r2_prime(void);            /* online: make the rollback's first memory copy now (battle sync) */
long long runtime_r0_frame(void);
void runtime_r0_rewind(uint32_t from, uint32_t until, int learn);
/* The game gets the buttons of frame held-1 from now on (0: the real ones); the real ones are recorded. Returns in how
 * many frames since the last call they differed. */
int runtime_r0_guess(uint32_t held);
long long runtime_r0_rewind_result(void);
void *runtime_thread_tls(uint64_t *size);
int runtime_threads_save(int slot);     /* the game's sleeping threads: how many were saved, changed back */
int runtime_threads_restore(int slot, int *lost);
uint64_t runtime_threads_born(void);    /* guest threads created so far (a number that only goes up) */
int runtime_threads_wait_born(uint64_t since, int max_ms, char *names, size_t size); /* see runtime_thread.c */
/* Online rollback: threads the calling (game) thread starts while `on` wait before their first game instruction until
 * released (creation number <= upto), thrown away by a rewind (born after `since`), or max_ms passed. Off releases all. */
void runtime_threads_hold(int on, int max_ms);
int runtime_threads_release(uint64_t upto);
int runtime_threads_drop(uint64_t since, char *names, size_t size);
void runtime_threads_gate_counts(uint64_t out[4]);  /* held, released, thrown away, ran after the time limit */
/* probe.c: the newest fight frame that ran with every player's real buttons (no correction can undo it), -1 unknown. */
void runtime_r2_online_final(long long (*final)(void));
extern int runtime_threads_verbose;
int runtime_eventflag_sleepers(void);   /* threads asleep on the game's unnamed flags: its drawing threads */
void runtime_eventflag_compare(int save);
extern int (*runtime_r2_rings)(int slot, int restore); /* the GPU's read positions (spartanportgpu_rewind_rings), or NULL */
extern void (*runtime_r2_hide)(int on); /* spartanportgpu_hide_frames, or NULL */
extern int runtime_r2_vblanks;          /* screen refreshes per game frame when the game reads another number than its field (60 FPS: 1); 0 = the field */
void runtime_r2_draw(void);             /* the main loop's drawing half begins */
/* The game asks its sound code for something (`call`: guest function, `key`: what it asked for). Returns 1 when a
 * replayed frame asks again: *result is then what it got the first time, and nothing is to be called. */
typedef struct { uint64_t value; double number; } RuntimeSoundResult;      /* rax, xmm0 */
int runtime_sound_again(uint32_t call, uint64_t key, RuntimeSoundResult *result);
void runtime_sound_called(uint32_t call, uint64_t key, const RuntimeSoundResult *result);
int runtime_r2_hidden(void);            /* 1 in a replayed frame: no sound, no drawing */
int runtime_r2_undrawn(void);   /* and its picture is not prepared either */
extern void (*runtime_flag_woken_hook)(void);            /* tests: a thread woke from one of the game's flags; NULL: none */
extern int (*runtime_flag_wait_hook)(uint64_t id);      /* returning 1 skips the game's event flag wait; NULL: none */
int32_t runtime_eventflag_wait(uint64_t id, uint64_t bits, uint32_t mode);
extern int runtime_keep_locks;          /* destroyed mutexes and conditions stay usable */
/* File reads in progress, and 1 while R1 makes pages read-only (reads wait for that). */
extern int runtime_file_reading, runtime_file_hold;
/* Offset of a guest code address in the image, or 0 (runtime_thread.c). */
uint32_t runtime_guest_code_offset(uint64_t value);
int runtime_r2_asleep(void);            /* how many drawing threads sleep when a frame is done (tests) */
void *runtime_sound_alloc(size_t size); /* zeroed; outside everything a rewind puts back */
void runtime_sound_free(void *p);
/* The undo log behind R2's fast mode (src/runtime_undo.c). Counts are pages, -1: failed. */
enum { UNDO_SAVES=12 };
typedef struct { unsigned char *live; size_t size; int watched; uint64_t made; } UndoRange;
int runtime_undo_start(const UndoRange *ranges, int count);
long runtime_undo_changed(void);         /* only looks */
long runtime_undo_save(void);
long runtime_undo_rewind(unsigned saves);
/* Counts guest mappings made and removed: the undo log cannot rewind past one. */
extern uint64_t runtime_memory_changes;
/* The mapped guest ranges (up to max) and where their bytes are in the backing view, which stays
 * readable after the guest unmaps them; *span gets the view's size. made differs when memory was mapped anew. */
typedef struct { uintptr_t start; uint64_t size, offset; const unsigned char *host; int prot, flexible; uint64_t made; } RuntimeRange;
size_t runtime_memory_ranges(RuntimeRange *out, size_t max, uint64_t *span);
/* Kratos' object, stored by the player hook (src/player_hook.h); 0 until he first moves. */
extern uintptr_t runtime_player_object;
/* probe --gamepad: prints one "Gamepad:" line for the first pad found (returns 1) or none (0). */
int runtime_pad_describe(void);
uintptr_t runtime_rtc_resolve(const char *name);
/* libScePngDec/Enc, libSceJpegDec/Enc over FFmpeg (runtime_image.c). */
uintptr_t runtime_image_resolve(const char *name);
const char *runtime_file_user_dir(void);
void runtime_savedata_configure(const char *title);
/* The console language the game is told (1 English, 2 French, 3 Spanish, 5 Italian); SPARTAN_LANGUAGE goes before it. */
void runtime_set_language(int id);
uintptr_t runtime_savedata_resolve(const char *name);
void runtime_savedata_report(void);
/* OrbisSaveDataParam (1328 bytes) of a save directory of the current title. */
#define RUNTIME_SAVE_PARAM_SIZE 1328
int runtime_savedata_param(int32_t user, const char *dir, void *param);
int runtime_savedata_icon(int32_t user, const char *dir, char *out, size_t size);
int64_t runtime_savedata_mtime(int32_t user, const char *dir);
void runtime_savedata_preview_path(const char *path);
void runtime_thread_attach_host(const char *name);
/* Name of the calling guest thread ("host" for threads the guest did not create). */
const char *runtime_thread_current_name(void);
/* Thread reports (debugging hangs), off unless one of these is set:
 *   SPARTAN_HANG_REPORT=<seconds>: when a guest thread has been blocked in one call (lock, cond,
 *     event flag, semaphore, join, file read) for that long, print every guest thread's state and,
 *     on Windows, the guest code addresses on the stuck threads' stacks;
 *   SPARTAN_THREAD_REPORT_TRIGGER=<file>: print the full report (all live threads' stacks) when the
 *     file appears, then delete it (for hangs in polling loops, which block in no call).
 * Blocking calls name what they wait on with runtime_wait_note() after runtime_wait_begin(). */
void runtime_wait_note(const char *what, uintptr_t object);
void runtime_hang_monitor_start(void);
/* Before runtime_hang_monitor_start: the count of frames the game has shown. With it the monitor
 * prints the full report once when no new frame comes for SPARTAN_STALL_REPORT s (default 20, 0 off). */
void runtime_hang_monitor_frames(unsigned long long (*count)(void));
void runtime_set_guest_code(const unsigned char *image, uint64_t offset, uint64_t size);
const void *runtime_thread_current_handle(void);
/* Name of a guest thread record, or NULL; must not be called with the thread list locked. */
const char *runtime_thread_name_of(const void *handle);
int runtime_eventflag_describe(uint64_t id, char *out, size_t size);
int runtime_mutex_describe(uintptr_t mutex, char *out, size_t size);
#endif
