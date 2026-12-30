// SPDX-License-Identifier: AGPL-3.0-or-later

#define __USE_INLINE__
#include <proto/dos.h>
#include <proto/exec.h>

// The shell reads this before the C runtime runs the global constructors.
__attribute__((used, section(".text"))) static const char amiga_stack_size[] = "$STACK:2097152";
__attribute__((used)) static const char amiga_version[] = "$VER: ReCrossUO 0.9.1 (30.12.2026)";

void xuo_amiga_disable_volume_requesters(void)
{
    SetProcWindow((APTR)-1);
}

int xuo_amiga_program_dir(char *path, int size)
{
    const BPTR lock = GetProgramDir();
    return lock && NameFromLock(lock, (STRPTR)path, size);
}

// Ctrl-C from the shell (Break): taken from the task's signals here, so the
// game loop quits through its normal shutdown instead of clib4 exiting from
// inside whatever call noticed the break (that left the client hung)
int xuo_amiga_break_pending(void)
{
    return (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C) != 0;
}
