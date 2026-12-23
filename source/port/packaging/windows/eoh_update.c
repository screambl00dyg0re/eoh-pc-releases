/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's update check: asks GitHub for the latest release of the public releases
 * repository (never a pre-release: tools/publish_release.sh marks -test versions as one) and compares its tag with this build's version. Installing it is eoh_install.c's. */
#define WIN32_LEAN_AND_MEAN
#include "eoh_update.h"
#include <windows.h>
#include <winhttp.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { unsigned long n[3]; const char *pre; size_t pre_length; } Version;

static int parse(const char *s, Version *v) {
    memset(v, 0, sizeof *v);
    if (*s == 'v' || *s == 'V') ++s;
    for (int i = 0; i < 3; ++i) {
        if (!isdigit((unsigned char)*s)) return 0;
        char *end;
        v->n[i] = strtoul(s, &end, 10);
        s = end;
        if (i < 2) {
            if (*s != '.') return 0;
            ++s;
        }
    }
    if (*s == '-') {
        v->pre = s + 1;
        v->pre_length = strlen(s + 1);
        return v->pre_length > 0;
    }
    return *s == 0;
}
/* Compares dot-separated pre-release parts: -1, 0, 1. */
static int compare_pre(const char *a, size_t an, const char *b, size_t bn) {
    size_t i = 0, j = 0;
    while (i < an && j < bn) {
        size_t ie = i, je = j;
        while (ie < an && a[ie] != '.') ++ie;
        while (je < bn && b[je] != '.') ++je;
        int a_num = ie > i, b_num = je > j;
        for (size_t k = i; k < ie; ++k) a_num = a_num && isdigit((unsigned char)a[k]);
        for (size_t k = j; k < je; ++k) b_num = b_num && isdigit((unsigned char)b[k]);
        int c;
        if (a_num && b_num) {
            const unsigned long x = strtoul(a + i, NULL, 10), y = strtoul(b + j, NULL, 10);
            c = x < y ? -1 : x > y;
        } else if (a_num != b_num) {
            c = a_num ? -1 : 1;  /* numbers sort before words (SemVer) */
        } else {
            const size_t len = ie - i < je - j ? ie - i : je - j;
            c = strncmp(a + i, b + j, len);
            if (!c) c = (ie - i) < (je - j) ? -1 : (ie - i) > (je - j);
        }
        if (c) return c < 0 ? -1 : 1;
        i = ie + (ie < an);
        j = je + (je < bn);
    }
    if (i < an) return 1;   /* more parts: newer */
    if (j < bn) return -1;
    return 0;
}
int eoh_version_newer(const char *a, const char *b) {
    Version x, y;
    if (!parse(a, &x) || !parse(b, &y)) return 0;
    for (int i = 0; i < 3; ++i)
        if (x.n[i] != y.n[i]) return x.n[i] > y.n[i];
    if (!x.pre && !y.pre) return 0;
    if (!x.pre) return 1;
    if (!y.pre) return 0;
    return compare_pre(x.pre, x.pre_length, y.pre, y.pre_length) > 0;
}

int eoh_release_tag_from_json(const char *json, char *tag, size_t size) {
    const char *key = strstr(json, "\"tag_name\"");
    if (!key || !size) return 0;
    const char *p = key + 10;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p++ != ':') return 0;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p++ != '"') return 0;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < size) {
        const char c = *p++;
        if (!(isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_' || c == '+')) return 0;
        tag[n++] = c;
    }
    tag[n] = 0;
    return *p == '"' && n > 0;
}

/* What follows "key": between json and end, or NULL. */
static const char *value(const char *json, const char *end, const char *key) {
    char quoted[40];
    const int n = snprintf(quoted, sizeof quoted, "\"%s\"", key);
    for (const char *p = json; p && p < end && (p = strstr(p, quoted)) != NULL && p < end;) {
        p += n;
        while (isspace((unsigned char)*p)) ++p;
        if (*p != ':') continue;
        do ++p;
        while (isspace((unsigned char)*p));
        return p < end ? p : NULL;
    }
    return NULL;
}
static int hex_digit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
int eoh_release_from_json(const char *json, EohRelease *release) {
    static const char *const names[] = {"EyesOfHeaven-PC-%s-Windows-x64.zip", "EyesOfHeaven-PC-%s.zip"};
    memset(release, 0, sizeof *release);
    if (!eoh_release_tag_from_json(json, release->tag, sizeof release->tag)) return 0;
    /* Only the first release: up to the next one's tag. */
    const char *const own = strstr(json, "\"tag_name\"") + 10, *const next = strstr(own, "\"tag_name\""), *const end = next ? next : json + strlen(json);
    const char *const assets = value(own, end, "assets");
    for (int i = 0; assets && i < 2; ++i) {
        char want[130];
        snprintf(want, sizeof want, names[i], release->tag);
        const size_t length = strlen(want);
        for (const char *p = assets; (p = value(p, end, "name")) != NULL;) {
            if (*p != '"' || strncmp(p + 1, want, length) || p[1 + length] != '"') continue;
            const char *stop = value(p, end, "browser_download_url"), *digest;
            if (!stop) return 1;
            const char *const size = value(p, stop, "size");
            digest = value(p, stop, "digest");
            if (!size || !digest || strncmp(digest, "\"sha256:", 8)) return 1;
            const unsigned long long bytes = strtoull(size, NULL, 10);
            for (int b = 0; b < 32; ++b) {
                const int high = hex_digit(digest[8 + b * 2]), low = high < 0 ? -1 : hex_digit(digest[9 + b * 2]);
                if (low < 0) return 1;
                release->sha256[b] = (unsigned char)(high << 4 | low);
            }
            if (digest[72] != '"' || !bytes || bytes > 0x7fffffff) return 1;
            release->size = (unsigned)bytes;
            snprintf(release->zip, sizeof release->zip, "%s", want);
            return 1;
        }
    }
    return 1;
}

int eoh_latest_release(const wchar_t *owner_repo, EohRelease *release) {
    int ok = 0;
    wchar_t path[512];
    swprintf(path, 512, L"/repos/%ls/releases/latest", owner_repo);
    HINTERNET session = WinHttpOpen(L"EyesOfHeavenLauncher", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return 0;
    WinHttpSetTimeouts(session, 5000, 5000, 5000, 5000);
    HINTERNET connection = WinHttpConnect(session, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                                        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                                   : NULL;
    if (request && WinHttpSendRequest(request, L"Accept: application/vnd.github+json\r\n", (DWORD)-1L,
                                      WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(request, NULL)) {
        DWORD status = 0, status_size = sizeof status;
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &status_size, WINHTTP_NO_HEADER_INDEX);
        /* Its text and files take about 15 KB. */
        static char body[262144];
        DWORD used = 0, got = 0;
        while (status == 200 && used + 1 < sizeof body &&
               WinHttpReadData(request, body + used, (DWORD)(sizeof body - 1 - used), &got) && got)
            used += got;
        body[used] = 0;
        ok = status == 200 && eoh_release_from_json(body, release);
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return ok;
}
