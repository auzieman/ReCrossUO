// SPDX-License-Identifier: AGPL-3.0-or-later
// UOF-Setup: downloads UO Forever's client data on the Amiga itself, from the
// public directory its own launcher uses (tools/uof-fetch-data.py does the
// same on other systems), then points ReCrossUO at it. Re-running only fetches
// files that are missing or changed size; an interrupted file resumes.
//
//   UOF-Setup [DEST <drawer>] [NOCONFIG] [DRYRUN] [ONLY <part of a name>]
//
// DEST defaults to PROGDIR:UOF-Data. Unless NOCONFIG, the "UO Forever" shard
// file next to ReCrossUO is written (data path, login server, client
// version); its icon, from the Installer, plays UO Forever. Ctrl-C
// stops after the current block; run it again to continue.
#include <proto/exec.h>
#include <proto/dos.h>
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BASE "http://portal.uoforever.com/launcher/latest/"
#define UOF_LOGIN "play.uoforever.com,2599"
#define UOF_CLIENT "7.0.45.0"

static const char version[] __attribute__((used)) = "$VER: UOF-Setup 0.9.1 (30.12.2026)";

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
    const char *name;
    curl_off_t base;  // bytes already on disk (resume)
    curl_off_t total; // whole file
    int last_pct;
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
        if (pct / 10 != pr->last_pct / 10)
        {
            pr->last_pct = pct;
            printf("\r   %3d%%", pct);
            fflush(stdout);
        }
    }
    return 0;
}

// the directory listing: href=".NAME" entries, as the launcher reads them
static int list_files(CURL *c, char ***out)
{
    struct buf page = { NULL, 0 };
    curl_easy_setopt(c, CURLOPT_URL, BASE);
    curl_easy_setopt(c, CURLOPT_NOBODY, 0L);
    curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, to_buf);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &page);
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 1L);
    if (curl_easy_perform(c) != CURLE_OK || page.data == NULL)
    {
        free(page.data);
        return -1;
    }
    int n = 0, cap = 0;
    char **names = NULL;
    for (char *p = page.data; (p = strstr(p, "href=\".")) != NULL;)
    {
        p += 7;
        char *end = strchr(p, '"');
        if (end == NULL)
        {
            break;
        }
        const size_t len = (size_t)(end - p);
        if (len > 0 && p[0] != '/' && strstr(p, "..") != p && memchr(p, '\'', len) == NULL)
        {
            int dup = 0;
            for (int i = 0; i < n && !dup; i++)
            {
                dup = strlen(names[i]) == len && strncmp(names[i], p, len) == 0;
            }
            if (!dup)
            {
                if (n == cap)
                {
                    cap = cap ? cap * 2 : 256;
                    names = realloc(names, sizeof(char *) * (size_t)cap);
                }
                names[n] = malloc(len + 1);
                memcpy(names[n], p, len);
                names[n][len] = 0;
                // no ".." path components
                if (strstr(names[n], "/../") != NULL || strncmp(names[n], "../", 3) == 0)
                {
                    free(names[n]);
                }
                else
                {
                    n++;
                }
            }
        }
        p = end;
    }
    free(page.data);
    *out = names;
    return n;
}

static curl_off_t remote_size(CURL *c, const char *url)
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
            if (size < 0)
            {
                size = -2; // there, but no length (empty files): fetch it whole
            }
        }
    }
    return size;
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

// creates every drawer on the way to path's file
static void make_drawers(const char *path)
{
    char tmp[1024];
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = 0;
    for (char *p = tmp; *p; p++)
    {
        if (*p == '/')
        {
            *p = 0;
            BPTR lock = IDOS->Lock(tmp, SHARED_LOCK);
            if (lock)
            {
                IDOS->UnLock(lock);
            }
            else
            {
                lock = IDOS->CreateDir(tmp);
                if (lock)
                {
                    IDOS->UnLock(lock);
                }
            }
            *p = '/';
        }
    }
}

static int fetch(CURL *c, const char *url, const char *path, curl_off_t total, const char *name)
{
    char part[1100];
    snprintf(part, sizeof(part), "%s.part", path);
    long have = file_size(part);
    if (have < 0 || total < 0 || have > total)
    {
        have = 0;
    }
    FILE *f = fopen(part, have > 0 ? "ab" : "wb");
    if (f == NULL)
    {
        printf("   cannot write %s\n", part);
        return 0;
    }
    struct progress pr = { name, have, total, -1, 0 };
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
        printf("   %s\n", pr.stopped ? "stopped (Ctrl-C); run UOF-Setup again to continue"
                                     : curl_easy_strerror(rc));
        return pr.stopped ? -1 : 0;
    }
    if (total >= 0 && file_size(part) != (long)total)
    {
        printf("   incomplete download, will retry next time\n");
        return 0;
    }
    IDOS->Delete(path);
    if (!IDOS->Rename(part, path))
    {
        printf("   cannot rename %s\n", part);
        return 0;
    }
    return 1;
}

static void write_config(const char *dest)
{
    char data[1024];
    BPTR lock = IDOS->Lock(dest, SHARED_LOCK);
    if (!lock || !IDOS->NameFromLock(lock, data, sizeof(data)))
    {
        strncpy(data, dest, sizeof(data) - 1);
        data[sizeof(data) - 1] = 0;
    }
    if (lock)
    {
        IDOS->UnLock(lock);
    }
    FILE *f = fopen("PROGDIR:UO Forever", "w");
    if (f == NULL)
    {
        printf("cannot write PROGDIR:UO Forever\n");
        return;
    }
    fprintf(f, "CustomPath=%s\nLoginServer=%s\nClientVersion=%s\nShardName=UO Forever\n"
               "AskUrlHandler=no\n",
            data, UOF_LOGIN, UOF_CLIENT);
    fclose(f);
    printf("Done. Double-click \"UO Forever\" in the ReCrossUO drawer to play (data in %s).\n", data);
}

int main(void)
{
    static const char tmpl[] = "DEST,NOCONFIG/S,DRYRUN/S,ONLY/K";
    int32 args[4] = { 0, 0, 0, 0 };
    struct RDArgs *rd = IDOS->ReadArgs(tmpl, args, NULL);
    if (rd == NULL)
    {
        IDOS->PrintFault(IDOS->IoErr(), "UOF-Setup");
        return RETURN_ERROR;
    }
    const char *dest = args[0] ? (const char *)args[0] : "PROGDIR:UOF-Data";
    const int noconfig = args[1] != 0, dryrun = args[2] != 0;
    const char *only = (const char *)args[3]; // only files whose name contains this

    printf("UO Forever data for ReCrossUO\nfrom %s\nto   %s\n\n", BASE, dest);
    curl_global_init(CURL_GLOBAL_DEFAULT);
    CURL *c = curl_easy_init();
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 60L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "ReCrossUO-UOF-Setup/0.9 (AmigaOS 4)");

    char **names = NULL;
    const int n = list_files(c, &names);
    if (n <= 0)
    {
        printf("Could not read the file list (no network, or the page changed).\n");
        curl_easy_cleanup(c);
        IDOS->FreeArgs(rd);
        return RETURN_ERROR;
    }
    printf("%d files listed.\n", n);

    int got = 0, skipped = 0, failed = 0, stopped = 0;
    for (int i = 0; i < n && !stopped; i++)
    {
        if (only != NULL && strstr(names[i], only) == NULL)
        {
            continue;
        }
        char *escaped = curl_easy_escape(c, names[i], 0);
        // keep the drawer separators
        char url[2048], path[1024];
        int u = snprintf(url, sizeof(url), "%s", BASE);
        for (const char *s = escaped; *s && u < (int)sizeof(url) - 1; s++)
        {
            if (strncmp(s, "%2F", 3) == 0)
            {
                url[u++] = '/';
                s += 2;
            }
            else
            {
                url[u++] = *s;
            }
        }
        url[u] = 0;
        curl_free(escaped);
        snprintf(path, sizeof(path), "%s%s%s", dest,
                 dest[strlen(dest) - 1] == ':' || dest[strlen(dest) - 1] == '/' ? "" : "/", names[i]);

        const curl_off_t size = remote_size(c, url);
        if ((size >= 0 && file_size(path) == (long)size) || (size == -2 && file_size(path) >= 0))
        {
            skipped++;
            continue;
        }
        printf("[%d/%d] %s (%.1f MB)\n", i + 1, n, names[i], size > 0 ? (double)size / 1048576.0 : 0.0);
        if (dryrun || size == -1)
        {
            if (size == -1)
            {
                printf("   no size from the server, skipped\n");
                failed++;
            }
            continue;
        }
        make_drawers(path);
        const int r = fetch(c, url, path, size, names[i]);
        if (r > 0)
        {
            got++;
        }
        else if (r < 0)
        {
            stopped = 1;
        }
        else
        {
            failed++;
        }
    }
    printf("\n%d downloaded, %d already up to date, %d failed.\n", got, skipped, failed);
    curl_easy_cleanup(c);
    curl_global_cleanup();
    for (int i = 0; i < n; i++)
    {
        free(names[i]);
    }
    free(names);

    if (!dryrun && !stopped && failed == 0 && !noconfig && only == NULL)
    {
        write_config(dest);
    }
    IDOS->FreeArgs(rd);
    return stopped || failed ? RETURN_WARN : RETURN_OK;
}
