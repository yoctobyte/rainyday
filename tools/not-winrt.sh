#!/usr/bin/env bash
# The VS 2015+ runtime for NOT (ticket 0100), into OUTDIR (NOT's system32 takes its DLLs):
#  - api-ms-win-crt-*-l1-1-0.dll: the Universal CRT's API sets, forwarders to ReactOS's ucrtbase (ReactOS's ntdll
#    maps them only for programs in a Windows 10 compatibility mode)
#  - Wine's vcruntime140(_1) and msvcp140(_1, _2, _atomic_wait, _codecvt_ids), as they are, over ReactOS's ucrtbase
#    and Rainyday's kernel32 (tools/ros-build.sh: its Vista and Windows 7 exports, not/reactos/0008); msvcp140_atomic_wait's
#    kernelbase import renamed kernel32 (WaitOnAddress, the thread pool: Rainyday's kernel32 has them)
#  - api-ms-win-core-path-l1-1-0.dll: Wine's PathCch* (kernelbase's path.c, that part as it is; WINE_SRC: its tree)
#   tools/not-winrt.sh OUTDIR
#   ROS_SYSTEM32=dir  ReactOS's system32 (ucrtbase)
#   WINRT_ARCH=i386   the 32-bit set (WoW64, 0200): i686-w64-mingw32-gcc, ROS_SYSTEM32 the i386 system32 (syswow64);
#                     Wine's i386 vcruntime140/msvcp140 with WINE32=dir (tools/wine-build.sh WINE_ARCH=i386; otvdm needs
#                     them, 0218), else none (a 32-bit program carries its own, as Python does)
#   WINE_PE=dir       Wine's 64-bit PE DLLs (default tools/wine-build.sh's: Wine at not/upstream.conf's WINE_TAG, built
#                     first if not yet; until 0145 the host's wine package's)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$1
s32=${ROS_SYSTEM32:?ROS_SYSTEM32: ReactOS system32}
wine=${WINE_PE:-/scratch/rainyday/us/wine/out}
i386=0; [[ ${WINRT_ARCH:-} == i386 ]] && i386=1
((i386)) || [[ -n ${WINE_PE:-} || -f $wine/vcruntime140.dll ]] || "$here/wine-build.sh" "$wine" >&2 || exit 1
CC=${MINGW_CC:-x86_64-w64-mingw32-gcc}
entry=DllMain kill=
((i386)) && CC=${MINGW_CC:-i686-w64-mingw32-gcc} entry=_DllMain@12 kill=-Wl,--kill-at   # (stdcall: undecorated exports)
pt="python3 -I $here/pe-tool.py"
b=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-winrt.XXXXXX")
trap 'rm -rf -- "$b"' EXIT
mkdir -p "$out"
ucrt=$s32/$(ls "$s32" | grep -ix ucrtbase.dll | head -1)
wrt="vcruntime140.dll vcruntime140_1.dll msvcp140.dll msvcp140_1.dll msvcp140_2.dll msvcp140_atomic_wait.dll
 msvcp140_codecvt_ids.dll vcomp140.dll ncrypt.dll"   # (vcomp140: VS 2015+'s OpenMP runtime, ImageMagick's; ncrypt: CNG key storage, which ReactOS lacks: FFmpeg's)
if ((i386)); then                       # (vcruntime140_1: x64's alone)
  wrt=; [[ -n ${WINE32:-} ]] && wine=$WINE32 wrt="vcruntime140.dll msvcp140.dll msvcp140_1.dll msvcp140_2.dll
 msvcp140_atomic_wait.dll msvcp140_codecvt_ids.dll vcomp140.dll ncrypt.dll"
fi
for f in $wrt; do
  [[ -f $wine/$f ]] || { echo "not-winrt: no $f in $wine" >&2; continue; }
  cp "$wine/$f" "$out/$f"
  if $pt imports "$out/$f" kernelbase.dll | grep -q .; then $pt rename-import "$out/$f" kernelbase.dll kernel32.dll; fi
done
# the UCRT's API sets: each forwards ucrtbase's whole export list
echo 'int __stdcall DllMain(void *h, unsigned r, void *p) { (void)h, (void)r, (void)p; return 1; }' > "$b/fw.c"
$CC -O2 -c -o "$b/fw.o" "$b/fw.c"
$pt exports "$ucrt" | awk '{print $1 "=ucrtbase." $1}' > "$b/ucrt.exp"
for s in conio convert environment filesystem heap locale math multibyte private process runtime stdio string time utility; do
  n=api-ms-win-crt-$s-l1-1-0
  { echo "LIBRARY $n.dll"; echo EXPORTS; cat "$b/ucrt.exp"; } > "$b/$n.def"
  $CC -shared -nostdlib -Wl,--entry,$entry -o "$out/$n.dll" "$b/fw.o" "$b/$n.def"
done
# api-ms-win-core-path-l1-1-0.dll (Windows 8's PathCch*, PathAlloc*: Python 3.9+ imports it; ReactOS has none, 0161):
# Wine's own, the section of kernelbase's path.c that is that API set, as it is, built as the DLL of that name
wsrc=${WINE_SRC:-$(dirname "$wine")/wine-11.0}
if [[ -f $wsrc/dlls/kernelbase/path.c ]]; then
  { printf '%s\n' '#include <stdarg.h>' '#include <stdbool.h>' '#include <string.h>' '#include <wchar.h>' '#include <ctype.h>' \
      '#include <windows.h>' '#undef WINPATHCCHAPI' '#define WINPATHCCHAPI' '#include <pathcch.h>' '#include <shlwapi.h>' \
      '#define STRSAFE_E_INSUFFICIENT_BUFFER ((HRESULT)0x8007007AL)' '#define TRACE(...) ((void)0)' \
      '#define debugstr_w(s) ""' '#define wine_dbgstr_w(s) ""'
    awk '/^static bool is_slash\( char c \)/{f=1} f{print} f && /^HRESULT WINAPI PathCchStripToRoot/{g=1} g && /^}/{exit}' \
      "$wsrc/dlls/kernelbase/path.c"; } > "$b/pathcch.c"
  ((i386)) && sed -i 's/\bSIZE_T\b/size_t/g' "$b/pathcch.c"   # (i686: SIZE_T unsigned long, pathcch.h's size_t unsigned int)
  { echo "LIBRARY api-ms-win-core-path-l1-1-0.dll"; echo EXPORTS
    grep -o '^[A-Z]* WINAPI [A-Za-z]*' "$b/pathcch.c" | awk '{print $3}'; } > "$b/pathcch.def"
  $CC -O2 -w -shared $kill -o "$out/api-ms-win-core-path-l1-1-0.dll" "$b/pathcch.c" "$b/pathcch.def" -lshlwapi
else
  echo "not-winrt: no Wine source at $wsrc: no api-ms-win-core-path-l1-1-0.dll" >&2
fi
# api-ms-win-core-synch-l1-2-0.dll (Windows 8's synchronisation API set: Rust's std imports WaitOnAddress and
# WakeByAddress* from it; ReactOS has none, 0193): each of its names Rainyday's kernel32 exports, forwarded there
k32=$s32/$(ls "$s32" | grep -ix kernel32.dll | head -1)
$pt exports "$k32" | awk '{print $1}' | sort -u > "$b/k32.exp"
syn="AcquireSRWLockExclusive AcquireSRWLockShared CancelWaitableTimer CreateEventA CreateEventExA CreateEventExW CreateEventW
 CreateMutexA CreateMutexExA CreateMutexExW CreateMutexW CreateSemaphoreExW CreateWaitableTimerExW DeleteCriticalSection
 DeleteSynchronizationBarrier EnterCriticalSection EnterSynchronizationBarrier InitOnceBeginInitialize InitOnceComplete
 InitOnceExecuteOnce InitOnceInitialize InitializeConditionVariable InitializeCriticalSection
 InitializeCriticalSectionAndSpinCount InitializeCriticalSectionEx InitializeSRWLock InitializeSynchronizationBarrier
 LeaveCriticalSection OpenEventA OpenEventW OpenMutexW OpenSemaphoreW OpenWaitableTimerW ReleaseMutex ReleaseSRWLockExclusive
 ReleaseSRWLockShared ReleaseSemaphore ResetEvent SetCriticalSectionSpinCount SetEvent SetWaitableTimer SetWaitableTimerEx
 SignalObjectAndWait Sleep SleepConditionVariableCS SleepConditionVariableSRW SleepEx TryAcquireSRWLockExclusive
 TryAcquireSRWLockShared TryEnterCriticalSection WaitForMultipleObjectsEx WaitForSingleObject WaitForSingleObjectEx
 WaitOnAddress WakeAllConditionVariable WakeByAddressAll WakeByAddressSingle WakeConditionVariable"
n=api-ms-win-core-synch-l1-2-0
{ echo "LIBRARY $n.dll"; echo EXPORTS
  for f in $syn; do grep -qx "$f" "$b/k32.exp" && echo "$f=kernel32.$f"; done; } > "$b/$n.def"
$CC -shared -nostdlib -Wl,--entry,$entry -o "$out/$n.dll" "$b/fw.o" "$b/$n.def"
# bcryptprimitives.dll (Windows 8's ProcessPrng: Rust's std takes its random numbers there; 0193): over bcrypt's system
# RNG (BCryptGenRandom, as CPython's os.urandom here), RtlGenRandom (advapi32's SystemFunction036) if that fails
cat > "$b/bcp.c" <<'C'
#include <windows.h>
#include <bcrypt.h>
BOOLEAN WINAPI SystemFunction036(PVOID, ULONG);
BOOL WINAPI ProcessPrng(PBYTE p, SIZE_T n)
{
    while (n) {
        ULONG k = n > 0x40000000 ? 0x40000000 : (ULONG)n;
        if (BCryptGenRandom(0, p, k, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0 && !SystemFunction036(p, k))
            return FALSE;
        p += k, n -= k;
    }
    return TRUE;
}
C
printf 'LIBRARY bcryptprimitives.dll\nEXPORTS\nProcessPrng\n' > "$b/bcp.def"
$CC -O2 -shared $kill -o "$out/bcryptprimitives.dll" "$b/bcp.c" "$b/bcp.def" -lbcrypt -ladvapi32
# the WinRT API sets as files (Firefox's xul.dll delay-loads api-ms-win-core-winrt-string-l1-1-0 and
# api-ms-win-core-winrt-l1-1-0, which ReactOS's loader left unmapped there: 0xc06d007e, 0232): each of the set's
# names combase.dll exports, forwarded there (amd64's: the i386 tree has no combase)
cb=$(ls "$s32" | grep -ix combase.dll | head -1)
if [[ -n $cb ]]; then
  $pt exports "$s32/$cb" | awk '{print $1}' | sort -u > "$b/cb.exp"
  for set in "winrt-l1-1-0:^Ro(ActivateInstance|GetActivationFactory|GetApartmentIdentifier|Initialize|RegisterActivationFactories|RegisterForApartmentShutdown|RevokeActivationFactories|Uninitialize|UnregisterForApartmentShutdown)$" \
             "winrt-string-l1-1-0:^Windows[A-Z]" "winrt-string-l1-1-1:^Windows[A-Z]" \
             "winrt-error-l1-1-0:^(GetRestrictedErrorInfo|SetRestrictedErrorInfo|RoGetErrorReportingFlags|RoSetErrorReportingFlags|RoOriginateError|RoOriginateErrorW|RoResolveRestrictedErrorInfoReference|RoTransformError|RoTransformErrorW|RoFailFastWithErrorContext|RoCaptureErrorContext)$" \
             "winrt-error-l1-1-1:^(GetRestrictedErrorInfo|SetRestrictedErrorInfo|RoGetErrorReportingFlags|RoSetErrorReportingFlags|RoOriginateError|RoOriginateErrorW|RoResolveRestrictedErrorInfoReference|RoTransformError|RoTransformErrorW|RoFailFastWithErrorContext|RoCaptureErrorContext|RoOriginateLanguageException|RoClearError|RoReportUnhandledError|RoInspectCapturedStackBackTrace|RoGetMatchingRestrictedErrorInfo|RoReportFailedDelegate|IsErrorPropagationEnabled)$"; do
    n=api-ms-win-core-${set%%:*}
    { echo "LIBRARY $n.dll"; echo EXPORTS; grep -E "${set#*:}" "$b/cb.exp" | sed "s/.*/&=combase.&/"; } > "$b/$n.def"
    $CC -shared -nostdlib -Wl,--entry,$entry -o "$out/$n.dll" "$b/fw.o" "$b/$n.def"
  done
fi
# icuuc.dll (Windows 10's system ICU, 1703's: Qt 6's Qt6Core.dll imports its converters, ucnv_*): no converters
# (ucnv_open fails, U_FILE_ACCESS_ERROR; none available), so Qt keeps to its own UTF-8, UTF-16 and Latin-1 (KeePassXC)
cat > "$b/icuuc.c" <<'C'
#include <stddef.h>
typedef int UErr;
#define SETERR(e, v) do { if ((e) && *(e) <= 0) *(e) = (v); } while (0)
void *ucnv_open(const char *n, UErr *e) { (void)n; SETERR(e, 4); return 0; }   /* U_FILE_ACCESS_ERROR */
void ucnv_close(void *c) { (void)c; }
int ucnv_countAvailable(void) { return 0; }
const char *ucnv_getAvailableName(int n) { (void)n; return 0; }
const char *ucnv_getStandardName(const char *n, const char *s, UErr *e) { (void)n; (void)s; SETERR(e, 1); return 0; }
const char *ucnv_getName(const void *c, UErr *e) { (void)c; SETERR(e, 1); return 0; }
signed char ucnv_getMaxCharSize(const void *c) { (void)c; return 1; }
void ucnv_reset(void *c) { (void)c; }
void ucnv_fromUnicode(void *c, char **t, const char *tl, const unsigned short **s, const unsigned short *sl, int *o, signed char f, UErr *e)
{ (void)c; (void)t; (void)tl; (void)s; (void)sl; (void)o; (void)f; SETERR(e, 1); }
void ucnv_toUnicode(void *c, unsigned short **t, const unsigned short *tl, const char **s, const char *sl, int *o, signed char f, UErr *e)
{ (void)c; (void)t; (void)tl; (void)s; (void)sl; (void)o; (void)f; SETERR(e, 1); }
void ucnv_setFromUCallBack(void *c, void *cb, const void *x, void **ocb, const void **ox, UErr *e)
{ (void)c; (void)cb; (void)x; if (ocb) *ocb = 0; if (ox) *ox = 0; SETERR(e, 1); }
void ucnv_setToUCallBack(void *c, void *cb, const void *x, void **ocb, const void **ox, UErr *e)
{ (void)c; (void)cb; (void)x; if (ocb) *ocb = 0; if (ox) *ox = 0; SETERR(e, 1); }
void ucnv_getFromUCallBack(const void *c, void **cb, const void **x) { (void)c; if (cb) *cb = 0; if (x) *x = 0; }
void ucnv_getToUCallBack(const void *c, void **cb, const void **x) { (void)c; if (cb) *cb = 0; if (x) *x = 0; }
int ucnv_fromUCountPending(const void *c, UErr *e) { (void)c; SETERR(e, 1); return 0; }
int ucnv_toUCountPending(const void *c, UErr *e) { (void)c; SETERR(e, 1); return 0; }
void ucnv_cbFromUWriteUChars(void *a, const unsigned short **s, const unsigned short *sl, int i, UErr *e)
{ (void)a; (void)s; (void)sl; (void)i; SETERR(e, 1); }
void ucnv_cbToUWriteUChars(void *a, const unsigned short *s, int n, int i, UErr *e) { (void)a; (void)s; (void)n; (void)i; SETERR(e, 1); }
void UCNV_FROM_U_CALLBACK_SUBSTITUTE(const void *x, void *a, const unsigned short *u, int n, int cp, int r, UErr *e)
{ (void)x; (void)a; (void)u; (void)n; (void)cp; (void)r; SETERR(e, 1); }
void UCNV_TO_U_CALLBACK_SUBSTITUTE(const void *x, void *a, const char *u, int n, int r, UErr *e)
{ (void)x; (void)a; (void)u; (void)n; (void)r; SETERR(e, 1); }
C
{ echo "LIBRARY icuuc.dll"; echo EXPORTS; grep -oE '^[a-z]+[^(]* \**(ucnv_[A-Za-z]+|UCNV_[A-Z_]+)\(' "$b/icuuc.c" | grep -oE '(ucnv_[A-Za-z]+|UCNV_[A-Z_]+)'; } > "$b/icuuc.def"
$CC -O2 -shared $kill -o "$out/icuuc.dll" "$b/icuuc.c" "$b/icuuc.def"
# icu.dll, the same (Windows 10 1903's ICU, one DLL: the icuuc.dll some programs bring along, Windows' own, forwards
# each function there: Audacity 4's)
sed 's/^LIBRARY icuuc.dll/LIBRARY icu.dll/' "$b/icuuc.def" > "$b/icu.def"
$CC -O2 -shared $kill -o "$out/icu.dll" "$b/icuuc.c" "$b/icu.def"
# cryptbase.dll (RtlGenRandom's own DLL since Windows 7: Firefox imports SystemFunction036 from it): forwarded to
# advapi32's
printf 'LIBRARY cryptbase.dll\nEXPORTS\nSystemFunction036=advapi32.SystemFunction036\n' > "$b/cryptbase.def"
$CC -shared -nostdlib -Wl,--entry,$entry -o "$out/cryptbase.dll" "$b/fw.o" "$b/cryptbase.def"
# ktmw32.dll (the Kernel Transaction Manager's calls: Firefox's updater imports CreateTransaction and
# CommitTransaction): no transaction manager, so they fail as Windows' do without one (ERROR_CALL_NOT_IMPLEMENTED)
cat > "$b/ktm.c" <<'C'
#include <windows.h>
HANDLE WINAPI CreateTransaction(LPSECURITY_ATTRIBUTES a, LPGUID u, DWORD o, DWORD l, DWORD f, DWORD t, LPWSTR d)
{ (void)a; (void)u; (void)o; (void)l; (void)f; (void)t; (void)d; SetLastError(ERROR_CALL_NOT_IMPLEMENTED); return INVALID_HANDLE_VALUE; }
BOOL WINAPI CommitTransaction(HANDLE h) { (void)h; SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
BOOL WINAPI RollbackTransaction(HANDLE h) { (void)h; SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
C
printf 'LIBRARY ktmw32.dll\nEXPORTS\nCreateTransaction\nCommitTransaction\nRollbackTransaction\n' > "$b/ktm.def"
$CC -O2 -shared $kill -o "$out/ktmw32.dll" "$b/ktm.c" "$b/ktm.def"
# dbgcore.dll (Windows 8's minidump half of dbghelp: the DbgHelp.dll programs ship, Neovim's, forwards
# MiniDumpWriteDump and MiniDumpReadDumpStream there): no minidumps, both fail
cat > "$b/dbgcore.c" <<'C'
#include <windows.h>
BOOL WINAPI MiniDumpWriteDump(HANDLE p, DWORD id, HANDLE f, DWORD t, PVOID e, PVOID u, PVOID c)
{ (void)p; (void)id; (void)f; (void)t; (void)e; (void)u; (void)c; SetLastError(ERROR_CALL_NOT_IMPLEMENTED); return FALSE; }
BOOL WINAPI MiniDumpReadDumpStream(PVOID b, ULONG n, PVOID *d, PVOID *p, ULONG *s)
{ (void)b; (void)n; if (d) *d = 0; if (p) *p = 0; if (s) *s = 0; return FALSE; }
C
printf 'LIBRARY dbgcore.dll\nEXPORTS\nMiniDumpWriteDump\nMiniDumpReadDumpStream\n' > "$b/dbgcore.def"
$CC -O2 -shared $kill -o "$out/dbgcore.dll" "$b/dbgcore.c" "$b/dbgcore.def"
echo "not-winrt: $out: $(ls "$out" | wc -l) DLLs"
