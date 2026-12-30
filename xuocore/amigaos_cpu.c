// SPDX-License-Identifier: AGPL-3.0-or-later

// Which build fits this CPU. The A1222's e500v2 has no classic FPU (every
// FPU instruction traps into the kernel's emulator), so it gets its own SPE
// build; the classic build runs everywhere, the A1222 included, but slower.
// No __USE_INLINE__ here: the interfaces are called explicitly.
#include <proto/exec.h>
#include <proto/intuition.h>
#include <exec/exectags.h>
#include <intuition/intuition.h>
#include <stdio.h>
#include <string.h>

static void xuo_amiga_requester(const char *text)
{
    struct Library *lib = IExec->OpenLibrary("intuition.library", 50);
    struct IntuitionIFace *intuition =
        lib ? (struct IntuitionIFace *)IExec->GetInterface(lib, "main", 1, NULL) : NULL;
    if (intuition != NULL)
    {
        struct EasyStruct es = { sizeof(struct EasyStruct), 0, "ReCrossUO", text, "OK", NULL, NULL };
        intuition->EasyRequestArgs(NULL, &es, NULL, NULL);
        IExec->DropInterface((struct Interface *)intuition);
    }
    if (lib != NULL)
    {
        IExec->CloseLibrary(lib);
    }
}

// 0: the build fits; 1: it can't run here (the caller exits); 2: it runs,
// but the A1222 build would be faster
int xuo_amiga_check_cpu(void)
{
    uint32 family = CPUFAMILY_UNKNOWN;
    IExec->GetCPUInfoTags(GCIT_Family, &family, TAG_DONE);
#if defined(__SPE__)
    if (family != CPUFAMILY_E500)
    {
        xuo_amiga_requester("This is the A1222 (SPE) build of ReCrossUO.\n"
                            "It only runs on the A1222's e500 processor.\n\n"
                            "Please install the classic build instead.");
        return 1;
    }
    // only one clib4.library can be resident: when a classic clib4 program
    // loaded the classic flavour first, this build gets it and every float
    // that passes through the C library comes out wrong
    char probe[16];
    snprintf(probe, sizeof(probe), "%.1f", 1.5);
    if (strcmp(probe, "1.5") != 0)
    {
        xuo_amiga_requester("ReCrossUO (A1222 build) is running on the classic\n"
                            "clib4.library, which another program loaded first.\n\n"
                            "Quit the programs that use clib4, then run\n"
                            "Avail FLUSH in a shell and start ReCrossUO again.");
        return 1;
    }
    return 0;
#else
    return family == CPUFAMILY_E500 ? 2 : 0;
#endif
}

// Started from Workbench (argc 0): argv is really the WBStartup message. The
// program icon's tooltypes become the command line, Amiga style:
// "CONFIG=PROGDIR:lab.cfg" -> --config PROGDIR:lab.cfg, "LOG-VERBOSE" ->
// --log-verbose; tooltypes starting with "(" or ";" are comments. The
// arrays live for the whole run.
#include <proto/icon.h>
#include <proto/dos.h>
#include <workbench/startup.h>
#include <workbench/workbench.h>
#include <ctype.h>
#include <stdlib.h>

int xuo_amiga_wb_args(void *wbmsg, int *out_argc, char ***out_argv)
{
    static char *args[64];
    int n = 0;
    args[n++] = (char *)"ReCrossUO";
    struct WBStartup *wb = (struct WBStartup *)wbmsg;
    struct Library *lib = IExec->OpenLibrary("icon.library", 50);
    struct IconIFace *icon = lib ? (struct IconIFace *)IExec->GetInterface(lib, "main", 1, NULL) : NULL;
    // the program's own icon first, then each project icon Workbench passed
    // along (a double-clicked shard file whose default tool is ReCrossUO):
    // that file becomes --config, and its tooltypes add to the program's
    for (LONG a = 0; wb != NULL && icon != NULL && a < wb->sm_NumArgs && n < 60; a++)
    {
        if (a > 0)
        {
            char path[512];
            if (IDOS->NameFromLock(wb->sm_ArgList[a].wa_Lock, (STRPTR)path, sizeof(path)) &&
                IDOS->AddPart((STRPTR)path, wb->sm_ArgList[a].wa_Name, sizeof(path)))
            {
                args[n++] = (char *)"--config";
                args[n++] = strdup(path);
            }
        }
        BPTR old = IDOS->SetCurrentDir(wb->sm_ArgList[a].wa_Lock);
        struct DiskObject *dobj = icon->GetDiskObject(wb->sm_ArgList[a].wa_Name);
        IDOS->SetCurrentDir(old);
        if (dobj != NULL)
        {
            for (STRPTR *tt = dobj->do_ToolTypes; tt != NULL && *tt != NULL && n < 62; tt++)
            {
                const char *t = (const char *)*tt;
                if (t[0] == 0 || t[0] == '(' || t[0] == ';')
                {
                    continue;
                }
                const char *eq = strchr(t, '=');
                const size_t klen = eq ? (size_t)(eq - t) : strlen(t);
                char *key = malloc(klen + 3);
                key[0] = '-';
                key[1] = '-';
                for (size_t i = 0; i < klen; i++)
                {
                    key[i + 2] = (char)tolower((unsigned char)t[i]);
                }
                key[klen + 2] = 0;
                args[n++] = key;
                if (eq != NULL)
                {
                    args[n++] = strdup(eq + 1);
                }
            }
            icon->FreeDiskObject(dobj);
        }
    }
    if (icon != NULL)
    {
        IExec->DropInterface((struct Interface *)icon);
    }
    if (lib != NULL)
    {
        IExec->CloseLibrary(lib);
    }
    args[n] = NULL;
    *out_argc = n;
    *out_argv = args;
    return n;
}
