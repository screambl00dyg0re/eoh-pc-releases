/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The launcher's update check (packaging/windows/eoh_update.c): version order and reading the tag
 * from GitHub's reply. No network: eoh_latest_release itself is not called. */
#include <stdio.h>
#include <string.h>
#include "eoh_update.h"

static int failures;
static void newer(const char *a, const char *b, int want) {
    const int got = eoh_version_newer(a, b);
    printf("%s: %s %s %s\n", got == want ? "PASS" : "FAIL", a, want ? "newer than" : "not newer than", b);
    failures += got != want;
}
static void tag(const char *json, const char *want) {
    char out[64] = "";
    const int ok = eoh_release_tag_from_json(json, out, sizeof out);
    const int pass = want ? ok && !strcmp(out, want) : !ok;
    printf("%s: tag %s\n", pass ? "PASS" : "FAIL", want ? want : "(rejected)");
    failures += !pass;
}

/* The zip for players, as the real reply lists it beside the source zips. */
static void file(const char *json, const char *zip, unsigned size) {
    EohRelease r;
    const int pass = eoh_release_from_json(json, &r) && !strcmp(r.zip, zip) && r.size == size && (!size || (r.sha256[0] == 0x44 && r.sha256[31] == 0xab));
    printf("%s: zip %s\n", pass ? "PASS" : "FAIL", *zip ? zip : "(none)");
    failures += !pass;
}
#define ASSET(name, digest, size) "{\"url\":\"u\",\"name\":\"" name "\",\"label\":\"\",\"uploader\":{\"login\":\"x\",\"id\":7},\"state\":\"uploaded\",\"size\":" size \
    ",\"digest\":" digest ",\"download_count\":3,\"browser_download_url\":\"https://evil.example/" name "\"}"
#define SUM "\"sha256:44e7809450ccd42eb0dbe751757b409261dc865056f10bd8879ea2f86df14aab\""
#define OTHER "\"sha256:578732c73ffdf05d1ecab38e70992fb17f7aaa5749161a6420732efcb200526b\""
#define RELEASE(tag, assets) "{\"tag_name\":\"" tag "\",\"name\":\"Beta\",\"assets\":[" assets "],\"body\":\"\\\"name\\\":1\"}"

int main(void) {
    newer("v0.1.0-beta.2", "v0.1.0-beta.1", 1);
    newer("v0.1.0-beta.10", "v0.1.0-beta.9", 1);
    newer("v0.1.0", "v0.1.0-beta.9", 1);
    newer("v0.1.0-beta.9", "v0.1.0", 0);
    newer("v0.2.0-beta.1", "v0.1.5", 1);
    newer("v1.0.0", "v0.99.99", 1);
    newer("v0.1.0", "v0.1.0", 0);
    newer("0.1.1", "v0.1.0", 1);
    newer("v0.1.0-rc.1", "v0.1.0-beta.3", 1);
    newer("v0.1.0-beta.1", "dev", 0);
    newer("dev", "v0.1.0", 0);
    newer("v0.1", "v0.0.1", 0);
    tag("[{\"url\":\"x\",\"tag_name\": \"v0.1.0-beta.2\",\"name\":\"Beta 2\"},{\"tag_name\":\"v0.1.0-beta.1\"}]", "v0.1.0-beta.2");
    tag("[]", NULL);
    tag("{\"message\":\"Not Found\"}", NULL);
    tag("[{\"tag_name\":\"v1<script>\"}]", NULL);
    file("[" RELEASE("v0.1.0-beta.5", ASSET("EyesOfHeaven-PC-v0.1.0-beta.5-source.zip", OTHER, "7100513") "," ASSET("EyesOfHeaven-PC-v0.1.0-beta.5.zip", SUM, "100515813")) "]",
         "EyesOfHeaven-PC-v0.1.0-beta.5.zip", 100515813);
    file("[" RELEASE("v0.1.0-beta.6", ASSET("EyesOfHeaven-PC-v0.1.0-beta.6-Windows-x64.zip", SUM, "5")) "]", "EyesOfHeaven-PC-v0.1.0-beta.6-Windows-x64.zip", 5);
    /* "releases/latest" answers with the release itself, not a list. */
    file(RELEASE("v0.1.0-beta.6", ASSET("EyesOfHeaven-PC-v0.1.0-beta.6-Windows-x64.zip", SUM, "5")), "EyesOfHeaven-PC-v0.1.0-beta.6-Windows-x64.zip", 5);
    /* Not uploaded yet, no digest, a cut-off digest, and the file of the release before: none of these is taken. */
    file("[" RELEASE("v0.1.0-beta.6", "") "," RELEASE("v0.1.0-beta.5", ASSET("EyesOfHeaven-PC-v0.1.0-beta.6.zip", SUM, "5")) "]", "", 0);
    file("[" RELEASE("v0.1.0-beta.6", ASSET("EyesOfHeaven-PC-v0.1.0-beta.6.zip", "null", "5")) "]", "", 0);
    file("[" RELEASE("v0.1.0-beta.6", ASSET("EyesOfHeaven-PC-v0.1.0-beta.6.zip", "\"sha256:44e7\"", "5")) "]", "", 0);
    return failures ? 1 : 0;
}
