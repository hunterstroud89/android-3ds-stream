#include "app.h"

#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/*
 * GitHub Releases updater using libcurl + mbedTLS (NOT stock httpc).
 * Shares socInit from net.c — do not call socInit again here.
 */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} dynbuf_t;

typedef struct {
    FILE *fp;
    int *progress;
    curl_off_t total;
} dl_ctx_t;

static size_t write_dyn(char *ptr, size_t size, size_t nmemb, void *userdata) {
    dynbuf_t *b = (dynbuf_t *)userdata;
    size_t n = size * nmemb;
    if (b->len + n + 1 > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 4096;
        while (ncap < b->len + n + 1)
            ncap *= 2;
        char *p = (char *)realloc(b->data, ncap);
        if (!p)
            return 0;
        b->data = p;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, ptr, n);
    b->len += n;
    b->data[b->len] = 0;
    return n;
}

static size_t write_file(char *ptr, size_t size, size_t nmemb, void *userdata) {
    dl_ctx_t *ctx = (dl_ctx_t *)userdata;
    return fwrite(ptr, size, nmemb, ctx->fp);
}

static int xfer_progress(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                         curl_off_t ultotal, curl_off_t ulnow) {
    (void)ultotal;
    (void)ulnow;
    dl_ctx_t *ctx = (dl_ctx_t *)clientp;
    if (ctx->progress && dltotal > 0)
        *ctx->progress = (int)((dlnow * 100) / dltotal);
    return 0;
}

static const char *json_find_string(const char *json, const char *key, char *out, size_t out_sz) {
    char pattern[96];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(json, pattern);
    if (!p)
        return NULL;
    p = strchr(p + strlen(pattern), ':');
    if (!p)
        return NULL;
    p++;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p != '"')
        return NULL;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < out_sz) {
        if (*p == '\\' && p[1])
            p++;
        out[i++] = *p++;
    }
    out[i] = 0;
    return out;
}

/* Find browser_download_url for asset named android-3ds-stream.cia */
static int find_cia_url(const char *json, char *url_out, size_t url_sz) {
    const char *p = json;
    while ((p = strstr(p, "\"name\"")) != NULL) {
        char name[128];
        if (!json_find_string(p, "name", name, sizeof(name))) {
            p += 6;
            continue;
        }
        if (strcmp(name, GH_CIA_ASSET_NAME) == 0) {
            /* search forward for browser_download_url within this asset object */
            const char *next_name = strstr(p + 6, "\"name\"");
            const char *scope_end = next_name ? next_name : p + strlen(p);
            const char *q = p;
            while (q < scope_end) {
                const char *bd = strstr(q, "\"browser_download_url\"");
                if (!bd || bd >= scope_end)
                    break;
                if (json_find_string(bd, "browser_download_url", url_out, url_sz))
                    return 1;
                q = bd + 20;
            }
        }
        p += 6;
    }
    /* Fallback: constructed latest download URL */
    snprintf(url_out, url_sz,
             "https://github.com/%s/%s/releases/latest/download/%s",
             A3DS_GH_OWNER, A3DS_GH_REPO, GH_CIA_ASSET_NAME);
    return 0;
}

Result updater_check(update_info_t *out) {
    memset(out, 0, sizeof(*out));

    CURL *curl = curl_easy_init();
    if (!curl) {
        snprintf(out->error, sizeof(out->error), "curl init failed");
        return -1;
    }

    dynbuf_t buf = {0};
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "User-Agent: android-3ds-stream/" APP_VERSION "");
    headers = curl_slist_append(headers, "Accept: application/vnd.github+json");

    curl_easy_setopt(curl, CURLOPT_URL, GH_API_LATEST);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_dyn);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 12L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L); /* 3DS CA store limited */
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);

    CURLcode rc = curl_easy_perform(curl);
    long http = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK || http != 200 || !buf.data) {
        snprintf(out->error, sizeof(out->error), "check failed (%d/%ld)", (int)rc, http);
        free(buf.data);
        return -2;
    }

    if (!json_find_string(buf.data, "tag_name", out->tag, sizeof(out->tag))) {
        snprintf(out->error, sizeof(out->error), "no tag_name");
        free(buf.data);
        return -3;
    }

    find_cia_url(buf.data, out->cia_url, sizeof(out->cia_url));
    out->newer = a3ds_semver_cmp(out->tag, APP_VERSION) > 0;
    out->ok = true;
    free(buf.data);
    return 0;
}

Result updater_download_and_install(const char *cia_url, int *progress_out) {
    if (!cia_url || !cia_url[0])
        return -1;

    mkdir("/3ds", 0777);
    mkdir("/3ds/android-3ds-stream", 0777);
    const char *path = "/3ds/android-3ds-stream/update.cia";

    FILE *fp = fopen(path, "wb");
    if (!fp)
        return -2;

    if (progress_out)
        *progress_out = 0;

    CURL *curl = curl_easy_init();
    if (!curl) {
        fclose(fp);
        return -3;
    }

    dl_ctx_t ctx = {.fp = fp, .progress = progress_out, .total = 0};
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "User-Agent: android-3ds-stream/" APP_VERSION "");
    headers = curl_slist_append(headers, "Accept: application/octet-stream");

    curl_easy_setopt(curl, CURLOPT_URL, cia_url);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_file);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 300L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xfer_progress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

    CURLcode rc = curl_easy_perform(curl);
    long http = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    fclose(fp);

    if (rc != CURLE_OK || (http != 200 && http != 302)) {
        remove(path);
        return -4;
    }

    /* Install via AM CIA install APIs */
    Handle ciaHandle = 0;
    Result ret = AM_StartCiaInstall(MEDIATYPE_SD, &ciaHandle);
    if (R_FAILED(ret)) {
        remove(path);
        return ret;
    }

    fp = fopen(path, "rb");
    if (!fp) {
        AM_CancelCIAInstall(ciaHandle);
        return -5;
    }

    fseek(fp, 0, SEEK_END);
    long fsize = ftell(fp);
    fseek(fp, 0, SEEK_SET);

    u8 *buf = (u8 *)malloc(64 * 1024);
    if (!buf) {
        fclose(fp);
        AM_CancelCIAInstall(ciaHandle);
        return -6;
    }

    long left = fsize;
    while (left > 0) {
        size_t chunk = (left > 64 * 1024) ? 64 * 1024 : (size_t)left;
        size_t got = fread(buf, 1, chunk, fp);
        if (got == 0)
            break;
        ret = FSFILE_Write(ciaHandle, NULL, fsize - left, buf, got, 0);
        if (R_FAILED(ret)) {
            free(buf);
            fclose(fp);
            AM_CancelCIAInstall(ciaHandle);
            remove(path);
            return ret;
        }
        left -= (long)got;
        if (progress_out && fsize > 0)
            *progress_out = (int)(((fsize - left) * 100) / fsize);
    }
    free(buf);
    fclose(fp);

    ret = AM_FinishCiaInstall(ciaHandle);
    remove(path);
    if (progress_out)
        *progress_out = 100;
    return ret;
}
