/* ntdevs: NOT's device tree (0105) as a program sees it.
   cfgmgr32: the root, then the tree walked by child and sibling, each
   device's ID, status and depth. setupapi: every present device by class,
   with its description, as Device Manager lists them.

   ntdevs show: then Device Manager started, and left 10 s to draw (its picture).

   Build: x86_64-w64-mingw32-gcc -O1 -o ntdevs.exe ntdevs.c -lsetupapi */
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <stdio.h>
#include <string.h>

static int walked;

static void walk(DEVINST d, int depth)
{
    for (; walked < 400;) {
        WCHAR id[MAX_DEVICE_ID_LEN];
        ULONG st = 0, prob = 0, dep = 0;
        CONFIGRET r = CM_Get_Device_IDW(d, id, MAX_DEVICE_ID_LEN, 0);
        CONFIGRET r2 = CM_Get_DevNode_Status(&st, &prob, d, 0);
        CM_Get_Depth(&dep, d, 0);
        printf("%*s%ls (id %lu, status %lu: %08lx, problem %lu, depth %lu)\n", depth * 2, "",
               r == CR_SUCCESS ? id : L"?", (unsigned long)r, (unsigned long)r2, st, prob, dep);
        walked++;
        DEVINST ch;
        if (CM_Get_Child(&ch, d, 0) == CR_SUCCESS)
            walk(ch, depth + 1);
        if (!depth || CM_Get_Sibling(&d, d, 0) != CR_SUCCESS)
            return;
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    DEVINST root;
    CONFIGRET r;
    int waited = 0;                     /* (the PlugPlay service: started with the others, maybe after us) */
    while ((r = CM_Locate_DevNodeW(&root, NULL, CM_LOCATE_DEVNODE_NORMAL)) != CR_SUCCESS && waited < 120) {
        Sleep(1000);
        waited++;
    }
    printf("root: %lu (after %d s)\n", (unsigned long)r, waited);
    if (r == CR_SUCCESS)
        walk(root, 0);
    printf("tree: %d devices\n", walked);

    HDEVINFO set = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) {
        printf("SetupDiGetClassDevs: error %lu\n", GetLastError());
        return 1;
    }
    SP_DEVINFO_DATA dd = { sizeof dd };
    int n = 0;
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dd); i++) {
        WCHAR desc[256] = L"", cls[64] = L"";
        SetupDiGetDeviceRegistryPropertyW(set, &dd, SPDRP_DEVICEDESC, 0, (BYTE *)desc, sizeof desc, 0);
        SetupDiGetDeviceRegistryPropertyW(set, &dd, SPDRP_CLASS, 0, (BYTE *)cls, sizeof cls, 0);
        printf("device: %ls: %ls\n", cls, desc);
        n++;
    }
    SetupDiDestroyDeviceInfoList(set);
    printf("setupapi: %d devices\n", n);
    if (argc > 1 && !strcmp(argv[1], "show")) {
        STARTUPINFOW si = { sizeof si };
        PROCESS_INFORMATION pi;
        WCHAR cmd[] = L"devmgmt.exe";
        if (CreateProcessW(0, cmd, 0, 0, FALSE, 0, 0, 0, &si, &pi)) {
            printf("devmgmt started\n");
            Sleep(10000);
        } else
            printf("devmgmt: error %lu\n", GetLastError());
    }
    return 0;
}
