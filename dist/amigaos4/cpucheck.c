// SPDX-License-Identifier: AGPL-3.0-or-later
// CPUCheck: for Install-ReCrossUO. Prints the CPU family and returns 5 (WARN)
// on the A1222's e500, 0 elsewhere. Classic code, newlib: runs on any
// AmigaOS 4 machine.
#include <proto/exec.h>
#include <proto/dos.h>
#include <exec/exectags.h>

int main(void)
{
    uint32 family = CPUFAMILY_UNKNOWN;
    CONST_STRPTR name = NULL;
    IExec->GetCPUInfoTags(GCIT_Family, &family, GCIT_ModelString, &name, TAG_DONE);
    IDOS->Printf("%s\n", name != NULL ? name : (CONST_STRPTR) "unknown");
    return family == CPUFAMILY_E500 ? RETURN_WARN : RETURN_OK;
}
