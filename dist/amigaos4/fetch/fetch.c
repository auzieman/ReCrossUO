// SPDX-License-Identifier: AGPL-3.0-or-later
// Fetch: copies a file or a whole folder from an HTTP server straight to the
// Amiga's disk. Folders are mirrored from nginx JSON directory listings
// (autoindex_format json). Files of the same size are skipped, an
// interrupted file resumes from its .part, Ctrl-C stops cleanly.
//
//   Fetch URL/A TO/A ONLY/K DRYRUN/S
//
//   Fetch http://192.168.1.80:8085/builds/ TO Work:Builds
//   Fetch http://192.168.1.80:8085/builds/crossuo TO Work:Games/ReCrossUO/ReCrossUO
//
// A URL ending in "/" is a folder (copied into TO, recursively); anything else
// is one file (TO is the file, or a drawer to put it in).
#include <proto/exec.h>
#include <proto/dos.h>
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char version[] __attribute__((used)) = "$VER: Fetch 1.0 (29.12.2026)";

static CURL *c;
static int dryrun;
static const char *only;
static int got, skipped, failed, stopped;
static double bytes_got;

struct buf
{
    char *data;
    size_t len;
};

static int stop_requested(void)
{
    return (IExec->SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C) != 0;
}

static size_t to_buf(void *p, size_t size, size_t n, void *user)
{
    struct buf *b = user;
    const size_t add = size * n;
    char *grown = realloc(b->data, b->len + add + 1);
    if (grown == NULL)
    {
        return 0;
    }
    b->data = grown;
    memcpy(b->data + b->len, p, add);
    b->len += add;
    b->data[b->len] = 0;
    return add;
}

static size_t to_file(void *p, size_t size, size_t n, void *user)
{
    return fwrite(p, size, n, (FILE *)user) * size;
}

struct progress
{
    curl_off_t base, total;
    int last;
    int stopped;
};

static int on_progress(void *user, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal,
                       curl_off_t ulnow)
{
    (void)dltotal;
    (void)ultotal;
    (void)ulnow;
    struct progress *pr = user;
    if (stop_requested())
    {
        pr->stopped = 1;
        return 1;
    }
    if (pr->total > 0)
    {
        const int pct = (int)((pr->base + dlnow) * 100 / pr->total);
        if (pct / 10 != pr->last / 10)
        {
            pr->last = pct;
            printf("\r   %3d%%", pct);
            fflush(stdout);
        }
    }
    return 0;
}

static long file_size(const char *path)
{
    BPTR lock = IDOS->Lock(path, SHARED_LOCK);
    if (!lock)
    {
        return -1;
    }
    struct ExamineData *ed = IDOS->ExamineObjectTags(EX_FileLockInput, lock, TAG_END);
    long size = ed && EXD_IS_FILE(ed) ? (long)ed->FileSize : -1;
    if (ed)
    {
        IDOS->FreeDosObject(DOS_EXAMINEDATA, ed);
    }
    IDOS->UnLock(lock);
    return size;
}

static int is_drawer(const char *path)
{
    BPTR lock = IDOS->Lock(path, SHARED_LOCK);
    if (!lock)
    {
        return 0;
    }
    struct ExamineData *ed = IDOS->ExamineObjectTags(EX_FileLockInput, lock, TAG_END);
    const int dir = ed && EXD_IS_DIRECTORY(ed);
    if (ed)
    {
        IDOS->FreeDosObject(DOS_EXAMINEDATA, ed);
    }
    IDOS->UnLock(lock);
    return dir;
}

static void make_drawer(const char *path)
{
    if (is_drawer(path))
    {
        return;
    }
    BPTR lock = IDOS->CreateDir(path);
    if (lock)
    {
        IDOS->UnLock(lock);
    }
}

static void join(char *out, size_t size, const char *dir, const char *name)
{
    strncpy(out, dir, size - 1);
    out[size - 1] = 0;
    IDOS->AddPart(out, name, size);
}

static curl_off_t remote_size(const char *url)
{
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_NOBODY, 1L);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 1L);
    curl_easy_setopt(c, CURLOPT_RESUME_FROM_LARGE, (curl_off_t)0);
    curl_off_t size = -1;
    long code = 0;
    if (curl_easy_perform(c) == CURLE_OK)
    {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
        if (code == 200)
        {
            curl_easy_getinfo(c, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &size);
        }
    }
    return size;
}

// one file: skip when the same size is there, resume a .part, rename at the end
static void fetch_file(const char *url, const char *path, const char *label)
{
    const curl_off_t total = remote_size(url);
    if (total < 0)
    {
        printf("%s: not found on the server\n", label);
        failed++;
        return;
    }
    if (file_size(path) == (long)total)
    {
        skipped++;
        return;
    }
    printf("%s (%.1f MB)\n", label, (double)total / 1048576.0);
    if (dryrun)
    {
        return;
    }
    char part[1100];
    snprintf(part, sizeof(part), "%s.part", path);
    long have = file_size(part);
    if (have < 0 || have > total)
    {
        have = 0;
    }
    FILE *f = fopen(part, have > 0 ? "ab" : "wb");
    if (f == NULL)
    {
        printf("   cannot write %s\n", part);
        failed++;
        return;
    }
    struct progress pr = { have, total, -1, 0 };
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_NOBODY, 0L);
    curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(c, CURLOPT_RESUME_FROM_LARGE, (curl_off_t)have);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, to_file);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, &pr);
    const CURLcode rc = curl_easy_perform(c);
    fclose(f);
    printf("\r");
    if (rc != CURLE_OK)
    {
        printf("   %s\n", pr.stopped ? "stopped (Ctrl-C); run Fetch again to continue"
                                     : curl_easy_strerror(rc));
        if (pr.stopped)
        {
            stopped = 1;
        }
        else
        {
            failed++;
        }
        return;
    }
    if (file_size(part) != (long)total)
    {
        printf("   incomplete, will resume next time\n");
        failed++;
        return;
    }
    IDOS->Delete(path);
    if (!IDOS->Rename(part, path))
    {
        printf("   cannot rename %s\n", part);
        failed++;
        return;
    }
    // the server's files are programs as often as data
    IDOS->SetProtection(path, 0);
    got++;
    bytes_got += (double)total;
}

// the value of "key":"..." in one JSON object (nginx autoindex), unescaped
static int json_str(const char *obj, const char *end, const char *key, char *out, size_t size)
{
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(obj, pat);
    if (p == NULL || p > end)
    {
        return 0;
    }
    p += strlen(pat);
    size_t n = 0;
    for (; p < end && *p != '"' && n + 1 < size; p++)
    {
        if (*p == '\\' && p + 1 < end)
        {
            p++;
        }
        out[n++] = *p;
    }
    out[n] = 0;
    return 1;
}

// a folder: its JSON listing, files fetched, sub-folders recursed
static void fetch_dir(const char *url, const char *dir, const char *label)
{
    struct buf page = { NULL, 0 };
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_NOBODY, 0L);
    curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(c, CURLOPT_RESUME_FROM_LARGE, (curl_off_t)0);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, to_buf);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &page);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 1L);
    long code = 0;
    if (curl_easy_perform(c) != CURLE_OK || page.data == NULL ||
        (curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code), code != 200) || page.data[0] != '[')
    {
        printf("%s: no folder listing at %s\n", label, url);
        free(page.data);
        failed++;
        return;
    }
    if (!dryrun)
    {
        make_drawer(dir);
    }
    for (char *p = page.data; !stopped && (p = strchr(p, '{')) != NULL;)
    {
        char *end = strchr(p, '}');
        if (end == NULL)
        {
            break;
        }
        char name[256], type[32];
        if (json_str(p, end, "name", name, sizeof(name)) && json_str(p, end, "type", type, sizeof(type)) &&
            strcmp(name, ".") != 0 && strcmp(name, "..") != 0 && strchr(name, '/') == NULL &&
            strchr(name, ':') == NULL)
        {
            char *esc = curl_easy_escape(c, name, 0);
            char sub_url[2048], sub_path[1024], sub_label[1024];
            snprintf(sub_url, sizeof(sub_url), "%s%s%s", url, esc, strcmp(type, "directory") == 0 ? "/" : "");
            curl_free(esc);
            join(sub_path, sizeof(sub_path), dir, name);
            snprintf(sub_label, sizeof(sub_label), "%s%s%s", label, label[0] ? "/" : "", name);
            if (strcmp(type, "directory") == 0)
            {
                fetch_dir(sub_url, sub_path, sub_label);
            }
            else if (only == NULL || strstr(sub_label, only) != NULL)
            {
                fetch_file(sub_url, sub_path, sub_label);
            }
        }
        p = end + 1;
    }
    free(page.data);
}

int main(void)
{
    static const char tmpl[] = "URL/A,TO/A,ONLY/K,DRYRUN/S";
    int32 args[4] = { 0, 0, 0, 0 };
    struct RDArgs *rd = IDOS->ReadArgs(tmpl, args, NULL);
    if (rd == NULL)
    {
        IDOS->PrintFault(IDOS->IoErr(), "Fetch");
        return RETURN_ERROR;
    }
    const char *url = (const char *)args[0];
    const char *to = (const char *)args[1];
    only = (const char *)args[2];
    dryrun = args[3] != 0;

    curl_global_init(CURL_GLOBAL_DEFAULT);
    c = curl_easy_init();
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 60L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "Fetch/1.0 (AmigaOS 4)");

    const size_t ul = strlen(url);
    if (ul > 0 && url[ul - 1] == '/')
    {
        fetch_dir(url, to, "");
    }
    else
    {
        char path[1024];
        if (is_drawer(to))
        {
            const char *slash = strrchr(url, '/');
            char *name = curl_easy_unescape(c, slash ? slash + 1 : url, 0, NULL);
            join(path, sizeof(path), to, name);
            curl_free(name);
        }
        else
        {
            strncpy(path, to, sizeof(path) - 1);
            path[sizeof(path) - 1] = 0;
        }
        fetch_file(url, path, path);
    }
    printf("%d fetched (%.1f MB), %d already up to date, %d failed%s.\n", got, bytes_got / 1048576.0,
           skipped, failed, stopped ? ", stopped" : "");
    curl_easy_cleanup(c);
    curl_global_cleanup();
    IDOS->FreeArgs(rd);
    return failed || stopped ? RETURN_WARN : RETURN_OK;
}
