/* A program that imports a name its DLL lacks (ticket 0135): the loader refuses it (hard error 0xc0000139,
   STATUS_ENTRYPOINT_NOT_FOUND) and the process ends with that status, without a fault on the way.
   Its import library comes from tools/ntmissing-check.sh (dlltool: kernel32.dll's RainydayNoSuchExport). */
#include <stdio.h>

__declspec(dllimport) int __stdcall RainydayNoSuchExport(void);

int main(void)
{
    printf("ntmissing: ran (should not)\n");
    return RainydayNoSuchExport();
}
