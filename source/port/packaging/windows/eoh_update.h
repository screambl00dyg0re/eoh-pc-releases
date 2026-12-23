/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef EOH_UPDATE_H
#define EOH_UPDATE_H
#include <stddef.h>

/* 1 when version `a` is newer than `b`. Versions look like v0.1.0, v0.1.0-beta.2: numbers compare
 * as numbers, a release is newer than its own pre-releases (beta.N), pre-release parts compare
 * numerically when both are numbers, else as text. Anything else (e.g. "dev") is never newer and
 * nothing is newer than it, so a developer build does not nag. */
int eoh_version_newer(const char *a, const char *b);
/* A release: its tag, and the zip for players with the size and SHA-256 that GitHub lists for it. zip is "" when the
 * release has no such file (yet): then there is only its page to open. */
typedef struct {
    char tag[64], zip[128];
    unsigned size;
    unsigned char sha256[32];
} EohRelease;
/* The newest published release (pre-releases included) of owner/repo, from GitHub's public API (one HTTPS GET, 5 s
 * timeouts, nothing sent but the request). 1 on success. */
int eoh_latest_release(const wchar_t *owner_repo, EohRelease *release);
/* The release in GitHub's JSON reply (the first one, when it is a list); for tests too. */
int eoh_release_from_json(const char *json, EohRelease *release);
/* The tag in GitHub's JSON reply (the first "tag_name"); for tests. */
int eoh_release_tag_from_json(const char *json, char *tag, size_t size);
#endif
