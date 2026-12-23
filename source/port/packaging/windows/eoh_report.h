/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef EOH_REPORT_H
#define EOH_REPORT_H
#include <stdint.h>
#include <wchar.h>

/* "Report a problem": writes one zip to `out_zip` holding the user folder's run logs and settings
 * (last-run.txt, previous-run.txt, prepare-log.txt, check-log.txt, spartanport.ini, launcher.ini;
 * whichever exist) and pc-info.txt (`pc_info`, made by the caller). Logs over 8 MB keep their
 * last 8 MB. The Windows user name is replaced by <user> in every path inside the text
 * (`\Users\NAME`, `/Users/NAME`), and players' internet addresses by <ip1>, <ip2>, ... Returns 1 on success, else 0 with a reason in `why`. */
int eoh_make_report(const wchar_t *user_dir, const char *pc_info, const wchar_t *out_zip, wchar_t *why, size_t why_size);
/* The same replacement on a NUL-terminated buffer of `*size` bytes (it can only shrink or stay;
 * an exception: a name shorter than "<user>" grows it, so `capacity` must allow that). */
void eoh_report_hide_user(char *text, size_t *size, size_t capacity, const char *name);
/* Players' internet addresses, written with dots or (in the online libraries' lines) as one number, become <ip1>,
 * <ip2>, ...: `hidden` starts as zeroes and keeps the numbering the same across one report's files. Only shrinks. */
#define EOH_HIDDEN_MAX 99
typedef struct { uint32_t address[EOH_HIDDEN_MAX]; int count; } EohHidden;
void eoh_report_hide_addresses(char *text, size_t *size, EohHidden *hidden);
#endif
