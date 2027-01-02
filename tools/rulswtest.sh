#!/usr/bin/env bash
# RULSW M0 (ticket 0083): NOT (not/not.c) holds /dev/rulsw; user/rulswtest
# enters NT mode and makes raw NT system calls (ReactOS's numbers):
# NtWriteFile delegated to write() on its own buffer, a bad handle, an
# unimplemented call, a bad buffer, NtTerminateProcess with 42. Also: no
# NOT, no entering (ENXIO). M1: a PE (user/ntraw.c, mingw, no imports)
# run directly (exec sees MZ and runs not/peload) and through peload:
# its TEB (gs), PEB (rcx, gs:0x60), image base, exit status 7. M2:
# user/nthello.c, importing only kernel32, with ReactOS's own ntdll and
# kernel32 (unmodified, from its x64 ISO): ntdll's loader, kernel32's
# init (CSR connects to NOT), GetStdHandle, WriteFile, ExitProcess(3).
# ReactOS's files: ROS_SYSTEM32 (a directory), else ROS_ISO (7z
# extracts them); without either M2 is skipped (said so). M3 (with
# them): user/ntm3.c: exceptions caught by a vectored handler and
# continued, threads (wait, exit code, a stack grown far), APCs (to
# itself, to an alertable sleeper), another thread suspended, its context
# read and set, terminated (spinning, waiting), ExitProcess with one still
# spinning, mutexes, semaphores, timers, named objects, the time page
# moving; "crash": unhandled, exit 0xC0000005.
#   tools/rulswtest.sh KERNEL.elf BUSYBOX
#   NOTPXX=pxx's compiler: NOT, peload and not-ppm built by pxx
#   SHOT=FILE.ppm: nttext's window (its frame and text) as a picture
#   APP="PROG.EXE [ARGS]": instead of the tests, ReactOS's PROG.EXE (from its
#     system32, with the DLLs it needs) for APPSECS (default 8) seconds; (APPEXTRA=N: the VM N s longer, for slow APPPRE steps; VMMON=path: a qemu monitor socket there)
#     APPPRE="shell commands": run in the VM first (a server for the
#     program, say: "busybox telnetd -p 2323 -l /bin/sh");
#     APPIN=FILE: not-ppm input lines given it after 3 seconds (a line
#     "sleep N" waits; APPINDELAY=µs between lines, default 300000); its
#     windows' pictures to APPSHOT=DIR, the calls NOT lacks and NOT's log said
#     APPFILES="NAME=HOSTFILE ...": files put in /tmp for it to open
#     APPBIN="NAME=HOSTFILE ...": commands put in /bin (executable host files: stand-ins for lp, say)
#   PATCHED_NTDLL=0: the ISO's ntdll, not Rainyday's patched one (ROS_PATCHED; 0128, static TLS of DLLs loaded
#     later; nttls checked with it); NOT_TLS_INFO=0: NOT without ProcessTlsInformation (that ntdll's fallback)
#   WINE_OUT=dir: Wine's DLLs taken whole (tools/wine-build.sh; default /scratch/rainyday/us/wine/out; empty: none):
#     APP's DLLs from there in place of ReactOS's of the name, as the image has them (d3d9's, ddraw's: 0145)
#   WOW32=dir: NOT's own DLLs built i386 (tools/wow32-build.sh: notext.dll, the sound drivers, winrt/ for APPWINRT),
#     syswow64's; else built when i686-w64-mingw32-gcc is
#   APPWINRT=1: the VS 2015+ runtime (tools/not-winrt.sh, ucrtbase) and Rainyday's patched kernel32 (its Vista and
#     Windows 7 exports: ROS_PATCHED, tools/ros-build.sh) in system32
#   APPAUDIO=BACKEND: not-audio's (default file:/tmp/audio: the samples kept, its log printed)
#   APPDUMP=1: 3 s before the program's kill, if it still runs, NOT's SIGUSR2 dump (each thread's place, the calls waiting): a hang's where
#   VMMEM=SIZE: the VM's memory (QEMU's -m; default 512M)
#   APPENV="A=1 B=2": exported for NOT and so the programs (apps-check: an entry's appenv=, or APPENV for a run)
#   APPSTART=1: NOT runs not-start, as an install does: ReactOS's service manager and lsass (instead of APPBG)
#   APPREG=1: ReactOS's COM DLLs registered first (not/not-register: syssetup.inf's list)
#   APPBG="A.EXE B.EXE": started first, in the background, 2 s apart (services.exe's lsass.exe)
#     (programs that open the service manager, msconfig say, need APPBG="services.exe lsass.exe": it waits for both)
set -uo pipefail
for v in $(compgen -e | grep '^NNT'); do n=NOT${v#NNT}; [[ -n ${!n+x} ]] || export "$n=${!v}"; done   # (the names before 2026-12-08)
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
pfeat=$ROS_PATCHED; [[ -z $pfeat && -n $ROS_SYSTEM32 && -f $ROS_SYSTEM32/../COMMIT ]] && pfeat=$ROS_SYSTEM32   # (where the patched DLLs are, for what the checks expect of them)
kernel=$1 bb=$2
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-rulsw.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
CC=${RULSWCC:-gcc -O2 -Wall -static}
if [[ -n ${NOTPXX:-} ]]; then           # (NOT and its helpers built by pxx: NOTPXX=the compiler; each file an object, then linked)
  mkdir -p "$work/o"
  for f in "$here"/../not/not.c "$here"/../not/nt_*.c; do
    o=${f##*/}; "$NOTPXX" --threadsafe --emit-obj -I"$here/../include/uapi" "$f" "$work/o/${o%.c}.o" > "$work/o/${o%.c}.log" 2>&1 ||
      { tail -5 "$work/o/${o%.c}.log"; echo "rulswtest: pxx: $o did not compile"; exit 1; }
  done
  "$NOTPXX" --link -o "$work/not" "$work"/o/*.o > "$work/o/link.log" 2>&1 || { tail -5 "$work/o/link.log"; exit 1; }
  "$NOTPXX" --threadsafe -I"$here/../include/uapi" "$here/../not/peload.c" "$work/peload" > "$work/o/peload.log" 2>&1 || exit 1
  "$NOTPXX" --threadsafe "$here/../not/not-ppm.c" "$work/not-ppm" > "$work/o/ppm.log" 2>&1 || exit 1
  echo "rulswtest: NOT, peload and not-ppm built by pxx"
else
  if [[ -n ${NOTBIN:-} ]]; then cp "$NOTBIN" "$work/not"; else   # (NOTBIN=a NOT built elsewhere: one version against another)
    $CC -I"$here/../include/uapi" -o "$work/not" "$here"/../not/not.c "$here"/../not/nt_*.c -lm || exit 1
  fi
  ${CC/-static/-static-pie} -I"$here/../include/uapi" -o "$work/peload" "$here/../not/peload.c" || exit 1
  $CC -o "$work/not-ppm" "$here/../not/not-ppm.c" || exit 1   # (a display backend helper: windows as PPM files)
fi
$CC -I"$here/../include/uapi" -o "$work/rulswtest" "$here/../user/rulswtest.c" || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -fno-builtin -fno-tree-loop-distribute-patterns -nostdlib -e ntmain \
  -Wl,--subsystem,console -o "$work/ntraw.exe" "$here/../user/ntraw.c" || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -nostdlib -e start -o "$work/nthello.exe" "$here/../user/nthello.c" -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -fno-tree-loop-distribute-patterns -nostdlib -e start \
  -o "$work/ntm3.exe" "$here/../user/ntm3.c" -lkernel32 -ladvapi32 -lgcc || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -nostdlib -e start -o "$work/ntreg.exe" "$here/../user/ntreg.c" -lntdll -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -nostdlib -e start -o "$work/ntfind.exe" "$here/../user/ntfind.c" -lkernel32 -luser32 || exit 1
for z in d: z:-Wl,--image-base,0x140000000; do   # (ntlate's DLL: at its own base, and linked at the exe's: relocated, 0234)
  ${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -nostdlib -shared -e DllMainCRTStartup ${z#*:} -o "$work/ntlate${z%%:*}.dll" "$here/../user/ntlated.c" -luser32 || exit 1
done
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -nostdlib -e start -o "$work/ntlate.exe" "$here/../user/ntlate.c" -lkernel32 -luser32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -nostdlib -e start -o "$work/ntunwind.exe" "$here/../user/ntunwind.c" -lntdll -lkernel32 -luser32 || exit 1   # (0086: chained unwind info)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntwinrt.exe" "$here/../user/ntwinrt.c" || exit 1   # (0234: WinRT UISettings, notext.dll's)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntsandbox.exe" "$here/../user/ntsandbox.c" || exit 1   # (0232: a sandbox launcher's token and job)
${PEWINDRES:-x86_64-w64-mingw32-windres} -I "$here/../user" "$here/../user/ntactctx.rc" -O coff -o "$work/ntactctx.res" || exit 1   # (its manifest, resource 1)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntactctx.exe" "$here/../user/ntactctx.c" "$work/ntactctx.res" || exit 1   # (0232: an activation context's PE file, an image view)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntsection.exe" "$here/../user/ntsection.c" || exit 1   # (0232: a pagefile section's views share)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntsuspend.exe" "$here/../user/ntsuspend.c" || exit 1   # (0237: a suspended child's memory)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntfastfail.exe" "$here/../user/ntfastfail.c" || exit 1   # (0232: __fastfail ends the process)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntdwrite.exe" "$here/../user/ntdwrite.c" -ldwrite || exit 1   # (0236: DirectWrite as Qt 6 uses it)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntaddr.exe" "$here/../user/ntaddr.c" -lsynchronization || exit 1   # (0088: WaitOnAddress)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntlayer.exe" "$here/../user/ntlayer.c" -lgdi32 -luser32 || exit 1   # (0234: UpdateLayeredWindow)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -nostdlib -e start -o "$work/ntcb.exe" "$here/../user/ntcb.c" -lntdll -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntmenutext.exe" "$here/../user/ntmenutext.c" || exit 1   # (0154: menu text set, read back)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntclip.exe" "$here/../user/ntclip.c" || exit 1   # (0152: the cursor's clip kept)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntdirwatch.exe" "$here/../user/ntdirwatch.c" || exit 1   # (directory changes: nt_dirwatch.c)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntjob.exe" "$here/../user/ntjob.c" || exit 1   # (job objects, KILL_ON_JOB_CLOSE: 0195)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntwow64.exe" "$here/../user/ntwow64.c" || exit 1   # (Wine's WoW64 DLLs load: 0200)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -shared -o "$work/wow64win.dll" "$here/../not/drv/wow64win.c" || exit 1   # (0200: wow64's win32k table)
wow32=0   # (0200 M1: a 32-bit program, nthello32, with ROS_SYSWOW64=ReactOS's i386 system32 (tools/ros-system32.sh, ROS_ARCH=i386))
if [[ -n ${ROS_SYSWOW64:-} && -f $ROS_SYSWOW64/ntdll.dll ]]; then
  llb=$(ls -d /usr/lib/llvm-2[0-9]/bin 2>/dev/null | sort -V | tail -1)
  printf 'LIBRARY kernel32.dll\nEXPORTS\n LoadLibraryA@4\n GetProcAddress@8\n GetStdHandle@4\n WriteFile@20\n ExitProcess@4\n CreateThread@24\n WaitForSingleObject@8\n GetExitCodeThread@8\n RaiseException@16\n RtlUnwind@16\n VirtualAlloc@16\n GetLogicalDrives@0\n' > "$work/k32.def"
  "$llb/llvm-dlltool" -m i386 -k -d "$work/k32.def" -l "$work/k32.lib" &&
  "$llb/clang-cl" --target=i686-pc-windows-msvc /c /O1 /GS- /Fo:"$work/h32.obj" "$here/../user/nthello32.c" >/dev/null &&
  "$llb/lld-link" /machine:x86 /entry:start /subsystem:console /nodefaultlib /safeseh:no /largeaddressaware /out:"$work/nthello32.exe" "$work/h32.obj" "$work/k32.lib" >/dev/null &&
  wow32=1 || { echo "rulswtest: nthello32 did not build"; exit 1; }
  printf 'LIBRARY user32.dll\nEXPORTS\n RegisterClassW@4\n CreateWindowExW@48\n SendMessageW@16\n DefWindowProcW@16\n SetWindowLongW@12\n GetWindowLongW@8\n GetWindowTextW@12\n DestroyWindow@4\n PostMessageW@16\n GetMessageW@16\n DispatchMessageW@4\n TranslateMessage@4\n FillRect@12\n MessageBoxW@16\n FindWindowW@8\n BeginPaint@8\n EndPaint@8\n ShowWindow@8\n UpdateWindow@4\n GetClientRect@8\n GetWindowRect@8\n SetWindowsHookExW@16\n UnhookWindowsHookEx@4\n CallNextHookEx@16\n PeekMessageW@20\n SendMessageCallbackW@24\n GetGUIThreadInfo@8\n GetCursorInfo@4\n GetKeyboardLayoutList@8\n SetPropW@12\n GetPropW@8\n EnumPropsExW@12\n' > "$work/u32.def"
  printf ' GetModuleHandleW@4\n Sleep@4\n GetCurrentThreadId@0\n GetTickCount@0\n GetProcessHeap@0\n HeapValidate@12\n' >> "$work/k32.def"   # (0203: ntwin32, a 32-bit window program)
  "$llb/llvm-dlltool" -m i386 -k -d "$work/k32.def" -l "$work/k32.lib" &&
  "$llb/llvm-dlltool" -m i386 -k -d "$work/u32.def" -l "$work/u32.lib" &&
  printf 'LIBRARY gdi32.dll\nEXPORTS\n CreateCompatibleDC@4\n CreateBitmap@20\n SelectObject@8\n CreateSolidBrush@4\n GetPixel@12\n SetTextColor@8\n GetTextColor@4\n DeleteObject@4\n DeleteDC@4\n' > "$work/g32.def" &&
  "$llb/llvm-dlltool" -m i386 -k -d "$work/g32.def" -l "$work/g32.lib" &&
  "$llb/clang-cl" --target=i686-pc-windows-msvc /c /O1 /GS- /Fo:"$work/w32.obj" "$here/../user/ntwin32.c" >/dev/null &&
  "$llb/lld-link" /machine:x86 /entry:start /subsystem:console /nodefaultlib /out:"$work/ntwin32.exe" "$work/w32.obj" "$work/k32.lib" "$work/u32.lib" "$work/g32.lib" >/dev/null ||
  { echo "rulswtest: ntwin32 did not build"; exit 1; }
  printf 'LIBRARY ws2_32.dll\nEXPORTS\n WSAStartup@8\n socket@12\n bind@12\n listen@8\n getsockname@12\n connect@12\n accept@12\n WSASend@28\n WSARecv@28\n WSAGetOverlappedResult@20\n select@20\n send@16\n sendto@24\n recvfrom@24\n WSAGetLastError@0\n closesocket@4\n' > "$work/ws32.def" &&
  printf ' CreateEventW@16\n' >> "$work/k32.def" &&   # (0200 child 5: a 32-bit program's sockets, AFD's i386 structures)
  "$llb/llvm-dlltool" -m i386 -k -d "$work/k32.def" -l "$work/k32.lib" &&
  "$llb/llvm-dlltool" -m i386 -k -d "$work/ws32.def" -l "$work/ws32.lib" &&
  "$llb/clang-cl" --target=i686-pc-windows-msvc /c /O1 /GS- /Fo:"$work/s32.obj" "$here/../user/ntsock32.c" >/dev/null &&
  "$llb/lld-link" /machine:x86 /entry:start /subsystem:console /nodefaultlib /out:"$work/ntsock32.exe" "$work/s32.obj" "$work/k32.lib" "$work/ws32.lib" >/dev/null ||
  { echo "rulswtest: ntsock32 did not build"; exit 1; }
fi
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/nttoolbar.exe" "$here/../user/nttoolbar.c" -lcomctl32 || exit 1   # (0154: toolbar labels)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntwin.exe" "$here/../user/ntwin.c" -luser32 -lgdi32 -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntpaint.exe" "$here/../user/ntpaint.c" -luser32 -lgdi32 -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntxproc.exe" "$here/../user/ntxproc.c" -luser32 -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntpipe.exe" "$here/../user/ntpipe.c" -ladvapi32 -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntsock.exe" "$here/../user/ntsock.c" -lws2_32 -luser32 -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntcon.exe" "$here/../user/ntcon.c" -lkernel32 || exit 1
$CC -o "$work/ptyrun" "$here/ptyrun.c" || exit 1          # (a terminal for the console's tests)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/nttext.exe" "$here/../user/nttext.c" -luser32 -lgdi32 -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntpath.exe" "$here/../user/ntpath.c" -luser32 -lgdi32 -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/nthost.exe" "$here/../user/nthost.c" -luser32 -lgdi32 -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntinput.exe" "$here/../user/ntinput.c" -luser32 -lgdi32 -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntmenu.exe" "$here/../user/ntmenu.c" -luser32 -lgdi32 -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntdlg.exe" "$here/../user/ntdlg.c" -lkernel32 || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntaudio.exe" "$here/../user/ntaudio.c" -lwinmm -ldsound -ldxguid || exit 1   # (0101: sound)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntwasapi.exe" "$here/../user/ntwasapi.c" -lole32 -luuid || exit 1   # (0124: WASAPI)
tlstest=0                               # (0128: a DLL's static TLS, loaded later: clang makes the MSVC model, gcc emutls)
if command -v clang > /dev/null && clang --target=x86_64-w64-windows-gnu --sysroot=/usr/x86_64-w64-mingw32 -O2 -c \
     -o "$work/nttlsdll.o" "$here/../user/nttlsdll.c" 2> /dev/null; then
  ${PECC:-x86_64-w64-mingw32-gcc} -shared -s -o "$work/nttlsdll.dll" "$work/nttlsdll.o" || exit 1
  ${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/nttls.exe" "$here/../user/nttls.c" || exit 1
  tlstest=1
else
  echo "rulswtest: no clang for x86_64-w64-windows-gnu: nttls (0128) not run"
fi
"$here/not-audio-build.sh" "$work" || exit 1    # (NOT's winmm driver, notaud.drv, and its helper, not-audio)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -shared -o "$work/notext.dll" "$here/../not/drv/notext.c" "$here/../not/drv/notext.def" -lntdll || exit 1   # (0119: Windows functions ReactOS lacks)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -shared -o "$work/vulkan-1.dll" "$here/../not/drv/notvk.c" "$here/../not/drv/notvk.def" || exit 1   # (Vulkan's loader, no driver: round 3)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/nthttps.exe" "$here/../user/nthttps.c" -lwininet -lwinhttp || exit 1   # (0102: HTTPS)
https=1                                   # (its server: static OpenSSL; certificates made new for each run)
gcc -O2 -Wall -static -o "$work/https-srv" "$here/../user/https-srv.c" -lssl -lcrypto -lz -lzstd -pthread 2> "$work/https-srv.log" &&
  "$here/https-test-certs.sh" "$work/https" || { https=0; echo "rulswtest: no static OpenSSL: no HTTPS server ($work/https-srv.log)"; }   # (tools/nthttps-check.sh's)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntwaitbench.exe" "$here/../user/ntwaitbench.c" -lkernel32 || exit 1   # (0085: waits timed)
$CC -I"$here/../include/uapi" -o "$work/ntsyncbench" "$here/../user/ntsyncbench.c" -lpthread || exit 1      # (and /dev/ntsync's alone)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntfonts.exe" "$here/../user/ntfonts.c" -lgdi32 || exit 1   # (0103: fonts a program adds)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntgl.exe" "$here/../user/ntgl.c" -lopengl32 -lgdi32 || exit 1   # (0104: OpenGL in a window)
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$work/ntgpu.exe" "$here/../user/ntgpu.c" || exit 1   # (0120: \\.\NotGpu)
$CC -o "$work/notgpu-stub" "$here/../user/notgpu-stub.c" || exit 1   # (not-gpu's stand-in here: no GL in this VM)
ros_fonts=(tahoma.ttf tahomabd.ttf arial.ttf arialbd.ttf cour.ttf Marlett.ttf      # (ReactOS's: what the text test draws with;
           SourceSansPro-Regular.ttf)                                              #  and ntfonts' own, staged apart too)
ros_files=(ntdll.dll kernel32.dll c_1252.nls c_437.nls l_intl.nls c_20127.nls msvcrt.dll ntdll_vista.dll kernel32_vista.dll
           hostname.exe sort.exe find.exe tree.com attrib.exe where.exe     # (ReactOS's own console programs)
           user32.dll user32_vista.dll gdi32.dll advapi32.dll advapi32_vista.dll rpcrt4.dll ws2_32.dll ws2help.dll shlwapi.dll usp10.dll
           fc.exe xcopy.exe reg.exe cmd.exe                                  # (and those that need user32: its start in NOT's win32k)
           lsass.exe lsasrv.dll samsrv.dll msv1_0.dll netapi32.dll iphlpapi.dll secur32.dll dhcpcsvc.dll psapi.dll whoami.exe
           msafd.dll mswsock.dll wshtcpip.dll dnsapi.dll rasadhlp.dll                     # (Winsock's provider, ws2_32 loads it by name)
           ping.exe ftp.exe telnet.exe ipconfig.exe route.exe netstat.exe arp.exe
           winmm.dll userenv.dll msacm32.dll msacm32.drv dsound.dll ole32.dll combase.dll coml2.dll oleaut32.dll   # (COM: NOT's mmdevapi, 0124)
           comctl32.dll imm32.dll uxtheme.dll                                 # (common controls: nttoolbar, 0154)
           opengl32.dll)                                                      # (its software GL 1.1: ntgl)                    # (sound: winmm, its wave mapper; NOT's driver beside)                                      # (and programs over it)
                                                                          # (lsass: its SAM made on first start, whoami's user found there)
if [[ -n ${APP:-} ]]; then              # (APP: the program and every DLL it imports, as ReactOS's system32 has them)
  appdir=${ROS_SYSTEM32:-}
  [[ -n $appdir ]] || { echo "rulswtest: APP needs ROS_SYSTEM32"; exit 1; }
  appinf=
  if [[ ${APPREG:-0} == 1 ]]; then      # (APPREG=1: ReactOS's COM DLLs registered first, not-register: syssetup.inf's list)
    appinf=$ROS_SYSTEM32/../inf/syssetup.inf
    if [[ ! -f $appinf ]]; then
      appinf=$work/inf/syssetup.inf
      7z e -y -o"$work/inf" "${ROS_ISO:-$(ls /data/vm/reactos/reactos-livecd-*-x64-*.iso | head -1)}" reactos/inf/syssetup.inf >/dev/null || { echo "rulswtest: APPREG: no syssetup.inf"; exit 1; }
    fi
    APPDLLS="${APPDLLS:-} regsvr32.exe atl100.dll stdole2.tlb stdole32.tlb mshtml.tlb $(tr -d '\r' < "$appinf" | sed -n '/^\[OleControlDlls\]/,/^\[/s/^11,,\([^,]*\),.*/\1/p')"
  fi
  [[ ${APPWINRT:-0} == 1 ]] && APPDLLS="${APPDLLS:-} ucrtbase.dll"
  APPDLLS="${APPDLLS:-} winmm.dll msacm32.dll msacm32.drv"      # (sound: winmm, its wave mapper; NOT's driver: 0101)
  APPDLLS="${APPDLLS:-} ntdll_vista.dll kernel32_vista.dll advapi32_vista.dll user32_vista.dll gdi32_vista.dll shcore.dll combase.dll wintypes.dll dwmapi.dll uxtheme.dll powrprof.dll imm32.dll wtsapi32.dll dbghelp.dll"   # (where
                                        #  impfix.h sends what a DLL lacks: imported by nothing, so not found above without
                                        #  this: user32_vista's GetDpiForWindow, Qt 6's qwindows.dll, 0234; ntlate)
  [[ " ${APPBG:-} " == *" services.exe "* || ${APPSTART:-0} == 1 ]] && APPDLLS="${APPDLLS:-} $("$here/not-service-files.sh")"   # (its services' files: 0099)
  todo=("${APP%% *}" ${APPBG:-} lpk.dll comctl32.dll riched20.dll ntmarta.dll ${APPDLLS:-}) seen=" "   # (loaded by name, not imported: lpk by user32
                                        #  and gdi32, comctl32 by user32's versioned classes, riched20 by rich edits; APPDLLS more)
  peimports() {                         # (its imports, delay-loaded ones, and its exports' forwarders' DLLs)
    x86_64-w64-mingw32-objdump -p "$1" | sed -n 's/.*DLL Name: //p; s/.*Forwarder RVA -- \([^.]*\)\..*/\1.dll/p'
    "$here/pe-delay-imports.py" "$1"
  }
  for f in "$appdir"/../winsxs/*_*/*.dll; do      # (the side-by-side assemblies' DLLs need theirs too)
    [[ -f $f ]] && for d in $(peimports "$f" | sort -u); do todo+=("$d"); done
  done
  wineout=${WINE_OUT-/scratch/rainyday/us/wine/out}   # (Wine's DLLs taken whole, tools/wine-build.sh: as the image has
  wineown() {                           #  them, not-bundle; in ReactOS's ones' place, d3d9's say; the runtime: APPWINRT's)
    [[ -n $wineout ]] || return 1
    case ${1,,} in vcruntime140*|msvcp140*) return 1;; esac
    ls "$wineout" 2>/dev/null | grep -ix -- "$1" | head -1
  }
  wine_files=()
  while ((${#todo[@]})); do
    f=${todo[0]}; todo=("${todo[@]:1}")
    if wf=$(wineown "$f") && [[ -n $wf ]]; then
      [[ " ${wine_files[*]} " == *" $wf "* ]] && continue
      wine_files+=("$wf")
      for d in $(peimports "$wineout/$wf" | sort -u); do todo+=("$d"); done
      continue
    fi
    lf=$(ls "$appdir" | grep -ix -- "$f" | head -1)
    [[ -z $lf || $seen == *" $lf "* ]] && continue
    seen+="$lf "
    for d in $(peimports "$appdir/$lf" | sort -u); do todo+=("$d"); done
  done
  for f in $seen; do [[ " ${ros_files[*]} " == *" $f "* ]] || ros_files+=("$f"); done
fi
appsxs=()                               # (APP: the side-by-side assemblies too, comctl32 v6: m2 below)
if [[ -n ${APP:-} ]]; then
  for f in "$appdir"/../winsxs/*_*/*; do
    [[ -f $f ]] || continue
    p=$ROS_PATCHED/${f##*/}  # (a patched one: comctl32, 0010)
    [[ $f == *.dll && -f $p ]] || p=$f
    appsxs+=("usr/lib/not/c/ReactOS/winsxs/$(basename "$(dirname "$f")")/${f##*/}=$p")
  done
fi
ros=${ROS_SYSTEM32:-}
if [[ -n $ros && -z ${APP:-} ]]; then   # (the suite's comctl32 from ROS_SYSTEM32's winsxs too, as from the ISO below)
  for f in "$ros"/../winsxs/amd64_microsoft.windows.common-controls_*/*; do
    [[ -f $f ]] || continue
    p=$ROS_PATCHED/${f##*/}
    [[ $f == *.dll && -f $p ]] || p=$f
    appsxs+=("usr/lib/not/c/ReactOS/winsxs/$(basename "$(dirname "$f")")/${f##*/}=$p")
  done
fi
iso=${ROS_ISO:-$(ls /data/vm/reactos/reactos-livecd-*-x64-*.iso 2>/dev/null | head -1)}
sxs=${ROS_SYSTEM32:+$ROS_SYSTEM32/../winsxs/manifests}
if [[ -z $ros && -n $iso && -f $iso ]] && command -v 7z >/dev/null; then
  ros=$work/ros sxs=$work/sxs
  7z e -y -o"$ros" "$iso" "${ros_files[@]/#/reactos/system32/}" >/dev/null || ros=
  7z e -y -o"$sxs" "$iso" 'reactos/winsxs/manifests/*' >/dev/null || sxs=
  if [[ -z ${APP:-} ]] && 7z x -y -o"$work/sxsa" "$iso" 'reactos/winsxs/amd64_microsoft.windows.common-controls_*' >/dev/null; then
    for f in "$work"/sxsa/reactos/winsxs/*_*/*; do   # (the suite's comctl32, nttoolbar: the default context's 5.82 and 6.0)
      [[ -f $f ]] || continue
      p=$ROS_PATCHED/${f##*/}
      [[ $f == *.dll && -f $p ]] || p=$f
      appsxs+=("usr/lib/not/c/ReactOS/winsxs/$(basename "$(dirname "$f")")/${f##*/}=$p")
    done
  fi
  7z e -y -o"$work/fonts" "$iso" "${ros_fonts[@]/#/reactos/Fonts/}" >/dev/null || true
fi
fonts=${ROS_FONTS:-$work/fonts}
[[ -z ${ROS_FONTS:-} && -n ${ROS_SYSTEM32:-} && -d $ROS_SYSTEM32/../Fonts ]] && fonts=$ROS_SYSTEM32/../Fonts   # (beside it, as not-bundle.sh)
m2=()
etc=                                    # (Winsock's hosts, services, protocol, networks: system32\drivers\etc)
if [[ -n ${ROS_SYSTEM32:-} && -d $ROS_SYSTEM32/drivers/etc ]]; then etc=$ROS_SYSTEM32/drivers/etc
elif [[ -n $iso && -f $iso ]] && command -v 7z >/dev/null; then
  7z e -y -o"$work/etc" "$iso" reactos/system32/drivers/etc/{hosts,networks,protocol,services} >/dev/null && etc=$work/etc
fi
for f in hosts networks protocol services; do
  [[ -n $etc && -f $etc/$f ]] && m2+=("usr/lib/not/c/ReactOS/system32/drivers/etc/$f=$etc/$f")
done
if [[ -n $ros ]]; then
  for f in shcore.dll kernelbase_ros.dll; do   # (a later ReactOS's shlwapi imports them: fc.exe, 0149)
    [[ -f $ros/$f && ! -f $ROS_PATCHED/$f ]] && m2+=("usr/lib/not/c/ReactOS/system32/$f=$ros/$f")
  done
  for f in locale.nls normnfc.nls normnfd.nls normnfkc.nls normnfkd.nls normidna.nls; do   # (a later ReactOS's NLS files,
    [[ -f $ros/$f ]] && m2+=("usr/lib/not/c/ReactOS/system32/$f=$ros/$f")                   #  NtGetNlsSectionPtr's: 0149)
  done
  [[ -f $ros/../Globalization/Sorting/sortdefault.nls ]] &&
    m2+=("usr/lib/not/c/ReactOS/Globalization/Sorting/sortdefault.nls=$ros/../Globalization/Sorting/sortdefault.nls")
  for f in "${ros_files[@]}"; do
    [[ -f $ros/$f ]] || { echo "rulswtest: $ros/$f missing"; exit 1; }
    src=$ros/$f
    p=$ROS_PATCHED/$f       # (Rainyday's patched DLLs but kernel32, tried apart below)
    [[ $f != kernel32.dll && -f $p ]] && src=$p
    [[ $f == ntdll.dll && ${PATCHED_NTDLL:-1} == 0 ]] && src=$ros/$f   # (PATCHED_NTDLL=0: the ISO's ntdll, not 0128's;
                                        #  that one is built from the system32's own commit, 0129)
    [[ " shell32.dll shlwapi.dll " == *" $f "* && ${APPWINRT:-0} != 1 ]] && src=$ros/$f   # (the patched ones import the
                                        #  patched kernel32's condition variables: taken only with it, APPWINRT)
    case $f in *.exe|*.com) mkdir -p "$work/x"; cp "$src" "$work/x/$f"; chmod 755 "$work/x/$f"; src=$work/x/$f;; esac   # (runnable)
    m2+=("usr/lib/not/c/ReactOS/system32/$f=$src")
  done
  for p in ${ROS_PATCHED:+"$ROS_PATCHED"/*.dll}; do   # (patched DLLs the ISO lacks: dwmapi, 0014)
    [[ -f $p && -z $(find "$ros" -maxdepth 1 -iname "${p##*/}" -print -quit) ]] && m2+=("usr/lib/not/c/ReactOS/system32/${p##*/}=$p")
  done
  for f in ${wine_files[@]+"${wine_files[@]}"}; do   # (Wine's, as the image's: 0145; a ReactOS one of the name not taken)
    m2+=("usr/lib/not/c/ReactOS/system32/$f=$wineout/$f")
  done
  m2+=("usr/lib/not/c/ReactOS/system32/notext.dll=$work/notext.dll")   # (0119: what impfix.h points missing imports at)
  dwft=${WINE_OUT-/scratch/rainyday/us/wine/out}/notdwft.dll   # (dwrite's Unix side, FreeType's glyphs: tools/notdwft-build.sh, 0236)
  [[ -f $dwft ]] && m2+=("usr/lib/not/c/ReactOS/system32/notdwft.dll=$dwft")
  if [[ -z ${APP:-} && -f $dwft && -f ${dwft%/*}/dwrite.dll && -f $ros/ucrtbase.dll ]]; then   # (ntdwrite: Wine's dwrite and
    m2+=("usr/lib/not/c/ReactOS/system32/dwrite.dll=${dwft%/*}/dwrite.dll" "usr/lib/not/c/ReactOS/system32/ucrtbase.dll=$ros/ucrtbase.dll")   #  its runtime; an APP's by its imports)
    dwcheck=1
  fi
  wowdir=${WINE_OUT:-/scratch/rainyday/us/wine/out}
  for f in wow64.dll wow64cpu.dll; do   # (Wine 11's WoW64 half, tools/wine-build.sh: 0200's ntwow64 case)
    [[ -f $wowdir/$f ]] && m2+=("usr/lib/not/c/ReactOS/system32/$f=$wowdir/$f")
  done
  m2+=("usr/lib/not/c/ReactOS/system32/wow64win.dll=$work/wow64win.dll")
  if [[ $wow32 == 1 ]]; then   # (the 32-bit side: ReactOS i386's, in syswow64)
    for f in ntdll.dll ntdll_vista.dll kernel32.dll kernel32_vista.dll \
             cmd.exe msvcrt.dll advapi32.dll advapi32_vista.dll rpcrt4.dll ws2_32.dll ws2help.dll user32.dll gdi32.dll; do   # (and cmd.exe's
      # closure: M2's 32-bit cmd /c, information for now)
      [[ -f $ROS_SYSWOW64/$f ]] && m2+=("usr/lib/not/c/ReactOS/syswow64/$f=$ROS_SYSWOW64/$f")
    done
    m2+=("bin/nthello32.exe=$work/nthello32.exe" "bin/ntwin32.exe=$work/ntwin32.exe" "bin/ntsock32.exe=$work/ntsock32.exe")
    w32dir=${WOW32:-}                    # (NOT's own DLLs i386, tools/wow32-build.sh's: notext.dll (impfix's for a 32-bit
    if [[ -z $w32dir ]] && command -v i686-w64-mingw32-gcc > /dev/null; then   #  image), the sound drivers; WOW32=dir,
      w32dir=$work/wow32                #  or built here; 0200)
      ROS_SYSWOW64=$ROS_SYSWOW64 "$here/wow32-build.sh" "$w32dir" > /dev/null || exit 1
    fi
    [[ -n $w32dir ]] || echo "rulswtest: no WOW32 (nor i686-w64-mingw32-gcc): 32-bit programs without notext.dll and NOT's sound"
    for f in ${w32dir:+"$w32dir"/*.dll "$w32dir"/*.drv}; do [[ -f $f ]] && m2+=("usr/lib/not/c/ReactOS/syswow64/${f##*/}=$f"); done
    x86="" x86dlls=""                   # (the suite's programs built i386, WOW32's x86/: run as their 64-bit ones, checked
    for f in ${w32dir:+"$w32dir"/x86/*.exe}; do   #  the same, their lines 'rulsw: x86 ...'; 0200)
      [[ -f $f ]] || continue
      n=${f##*/}; x86+=" ${n%.exe}"; m2+=("bin/x86/$n=$f")
      x86dlls+=" $("$llb/llvm-readobj" --coff-imports "$f" 2>/dev/null | sed -n 's/^ *Name: \(.*\.[A-Za-z]*\)$/\1/p' | tr '\n' ' ')"
    done
    if [[ -f $ROS_SYSWOW64/notepad.exe || -n ${APP32DLLS:-}$x86dlls ]]; then   # (0203: ReactOS's 32-bit notepad and calc, a 32-bit
      todo="notepad.exe calc.exe lpk.dll comctl32.dll rsaenh.dll ntmarta.dll ws2_32.dll msafd.dll mswsock.dll wshtcpip.dll ucrtbase.dll ${APP32DLLS:-} $x86dlls" seen=" "   # (ucrtbase: nthello32's log probe)
      [[ ${APPWINRT:-0} == 1 && -n ${APP32DLLS:-} ]] && todo+=" ucrtbase.dll"   # (the 32-bit UCRT's base: WINRT32's API sets over it)   #  APP's DLLs (apps-check): by their imports; lpk: user32 loads it, rsaenh CryptAcquireContext
      while [[ -n $todo ]]; do
        set -- $todo; f=${1,,}; shift; todo="$*"
        [[ $seen == *" $f "* || ! -f $ROS_SYSWOW64/$f ]] && continue
        seen+="$f "
        todo+=" $("$llb/llvm-readobj" --coff-imports "$ROS_SYSWOW64/$f" 2>/dev/null | sed -n 's/^ *Name: \(.*\.[A-Za-z]*\)$/\1/p' | tr '\n' ' ')"
      done
      for f in $seen; do [[ " ${m2[*]} " == *"/syswow64/$f="* ]] || m2+=("usr/lib/not/c/ReactOS/syswow64/$f=$ROS_SYSWOW64/$f"); done
    fi
    for f in "$ROS_SYSWOW64"/../winsxs/manifests/x86_*.manifest "$ROS_SYSWOW64"/../winsxs/x86_*/*; do   # (its side-by-side
      [[ -f $f ]] || continue   # assemblies: the x86_ ones, in the one winsxs)
      r=${f#"$ROS_SYSWOW64"/../winsxs/}
      m2+=("usr/lib/not/c/ReactOS/winsxs/$r=$f")
    done
  fi
  m2+=("usr/lib/not/c/ReactOS/system32/vulkan-1.dll=$work/vulkan-1.dll")   # (not/drv/notvk.c: a program importing Vulkan loads; no driver)
  m2+=("bin/nthello.exe=$work/nthello.exe" "bin/ntwasapi.exe=$work/ntwasapi.exe" "bin/ntm3.exe=$work/ntm3.exe" "bin/ntreg.exe=$work/ntreg.exe" "bin/ntfind.exe=$work/ntfind.exe" "bin/ntlate.exe=$work/ntlate.exe" "bin/ntlated.dll=$work/ntlated.dll" "bin/ntlatez.dll=$work/ntlatez.dll" "bin/ntunwind.exe=$work/ntunwind.exe" "bin/ntwinrt.exe=$work/ntwinrt.exe" "bin/ntdwrite.exe=$work/ntdwrite.exe" "bin/ntsection.exe=$work/ntsection.exe" "bin/ntsuspend.exe=$work/ntsuspend.exe" "bin/ntfastfail.exe=$work/ntfastfail.exe" "bin/ntsandbox.exe=$work/ntsandbox.exe" "bin/ntactctx.exe=$work/ntactctx.exe" "bin/ntaddr.exe=$work/ntaddr.exe" "bin/ntlayer.exe=$work/ntlayer.exe" "bin/ntcb.exe=$work/ntcb.exe" "bin/ntmenutext.exe=$work/ntmenutext.exe" "bin/ntclip.exe=$work/ntclip.exe" "bin/ntdirwatch.exe=$work/ntdirwatch.exe" "bin/ntjob.exe=$work/ntjob.exe" "bin/ntwow64.exe=$work/ntwow64.exe" "bin/nttoolbar.exe=$work/nttoolbar.exe" "bin/ntwin.exe=$work/ntwin.exe" "bin/ntpaint.exe=$work/ntpaint.exe" "bin/nttext.exe=$work/nttext.exe" "bin/ntpath.exe=$work/ntpath.exe" "bin/nthost.exe=$work/nthost.exe" "bin/ntinput.exe=$work/ntinput.exe" "bin/ntmenu.exe=$work/ntmenu.exe" "bin/ntdlg.exe=$work/ntdlg.exe" "bin/ntxproc.exe=$work/ntxproc.exe" "bin/ntpipe.exe=$work/ntpipe.exe" "bin/ntsock.exe=$work/ntsock.exe" "bin/ntcon.exe=$work/ntcon.exe" "bin/ptyrun=$work/ptyrun" "bin/ntwaitbench.exe=$work/ntwaitbench.exe" "bin/ntsyncbench=$work/ntsyncbench" "bin/ntaudio.exe=$work/ntaudio.exe" "bin/ntfonts.exe=$work/ntfonts.exe" "bin/ntgl.exe=$work/ntgl.exe" "bin/ntgpu.exe=$work/ntgpu.exe" "usr/lib/not/not-gpu=$work/notgpu-stub" "usr/lib/not/c/ReactOS/system32/notaud.drv=$work/notaud.drv" "usr/lib/not/c/ReactOS/system32/mmdevapi.dll=$work/mmdevapi.dll" "usr/lib/not/not-audio=$work/not-audio")
  [[ $tlstest == 1 ]] && m2+=("bin/nttls.exe=$work/nttls.exe" "bin/nttlsdll.dll=$work/nttlsdll.dll")   # (0128)
  [[ $https == 1 ]] && m2+=("usr/lib/not/c/ReactOS/system32/nthttps.exe=$work/nthttps.exe" "bin/https-srv=$work/https-srv" "etc/rainyday-https/ca.pem=$work/https/ca.pem"
    "etc/rainyday-https/srv.pem=$work/https/srv.pem" "etc/rainyday-https/srv.key=$work/https/srv.key"
    "etc/rainyday-https/rogue.pem=$work/https/rogue.pem" "etc/rainyday-https/rogue.key=$work/https/rogue.key")
  [[ -f ${fonts:-}/SourceSansPro-Regular.ttf ]] && m2+=("etc/rainyday-fonts/priv.ttf=$fonts/SourceSansPro-Regular.ttf")   # (ntfonts': outside Fonts)
  [[ -n ${BBTELNETD:-} ]] && m2+=("usr/lib/bbtel/busybox=$BBTELNETD")    # (BBTELNETD=a busybox with devpts' telnetd: ReactOS's telnet to it)
  if [[ -n ${APP:-} && -d ${fonts:-} ]]; then   # (a program alone: all of ReactOS's faces, as not-bundle.sh gives)
    for f in "$fonts"/*.ttf; do [[ -f $f ]] && m2+=("usr/lib/not/c/ReactOS/Fonts/${f##*/}=$f"); done
  else
    for f in "${ros_fonts[@]}"; do [[ -f $fonts/$f ]] && m2+=("usr/lib/not/c/ReactOS/Fonts/$f=$fonts/$f"); done
  fi
  for f in "${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}"/fonts/OpenDyslexic-*.otf; do      # (NOT's own face: tools/fetch-fonts.sh)
    [[ -f $f ]] && m2+=("usr/lib/not/c/ReactOS/Fonts/${f##*/}=$f")
  done
  m2+=("var/lib/not/machine.reg=$here/../not/registry/machine.reg" "var/lib/not/user.reg=$here/../not/registry/user.reg")
  # Rainyday's patched kernel32 (tools/ros-build.sh), if built: ntm3 again
  # from a directory with it beside (the loader takes the program's own first)
  patched=$pfeat
  if [[ -n $patched && -f $patched/kernel32.dll ]]; then
    m2+=("bin/p/ntm3.exe=$work/ntm3.exe" "bin/p/kernel32.dll=$patched/kernel32.dll")
  fi
  m2+=("${appsxs[@]}")
  if [[ -n $sxs && -d $sxs ]]; then     # (the implicit activation context: systemcompatible.manifest and its assemblies)
    for f in "$sxs"/*.manifest; do m2+=("usr/lib/not/c/ReactOS/winsxs/manifests/${f##*/}=$f"); done
  fi
else
  echo "rulswtest: M2 skipped: no ReactOS system32 (ROS_SYSTEM32 or ROS_ISO)"
fi
cat > "$work/run.sh" <<'EOS'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /tmp
mount -t proc proc /proc
mkdir -p /sys; mount -t sysfs sysfs /sys       # (NOT reads the machine's identity there: SMBIOS, HARDWARE's BIOS key)
rulswtest 2>&1 | sed 's/^/rulsw: without not: /'
mkdir -p /tmp/disp /usr/lib/not/c/ReactOS/system32/config     # (config: the event logs')
ifconfig lo 127.0.0.1 up 2>/dev/null || echo "rulsw: no loopback"   # (Winsock's test, ntsock, talks over it)
[ -x /bin/https-srv ] && cd /etc/rainyday-https && https-srv 8443 srv.pem srv.key 8444 rogue.pem rogue.key > /tmp/https.out 2>&1 & cd /   # (0102: HTTPS on 8443, a rogue CA's on 8444)
TZ='CET-1CEST,M3.5.0,M10.5.0/3' LC_TIME=nl_NL.UTF-8 NOT_CA_FILE=/etc/rainyday-https/ca.pem NOT_START=0 NOT_TEST=1 NOT_DISPLAY=ppm:/tmp/disp NOT_PPM_WORKAREA="0 0 1024 728" NOT_PPM_CHOOSER=@CHOOSER@ not > /tmp/not.log 2>&1 &    # (NOT_TEST: its test routines, for ntcb; windows' pixels to /tmp/disp)
i=0; while ! grep -q ready /tmp/not.log && [ $i -lt 50 ]; do usleep 100000; i=$((i+1)); done
notpid=$!
true # APP
rulswtest; echo "rulsw: exit $?"
echo "rulsw: dmi: $(cat /sys/class/dmi/id/bios_vendor) / $(cat /sys/class/dmi/id/sys_vendor) / $(head -c 5 /sys/firmware/dmi/tables/smbios_entry_point | tr -cd '_A-Z0-9') / $(wc -c < /sys/firmware/dmi/tables/DMI)"   # (SMBIOS: QEMU's SeaBIOS has it)
ntraw.exe | sed "s/^/rulsw: /"
ntraw.exe; echo "rulsw: ntraw.exe direct exit $?"
/usr/lib/not/peload /bin/ntraw.exe > /tmp/pe.out; echo "rulsw: peload exit $?"; sed 's/^/rulsw: via peload: /' /tmp/pe.out
PELOAD_RELOCATE=1 ntraw.exe > /tmp/pe2.out; echo "rulsw: relocated exit $?"; sed 's/^/rulsw: relocated: /' /tmp/pe2.out
if [ -e /bin/nthello.exe ]; then
  timeout 30 nthello.exe | sed "s/^/rulsw: /"
  nthello.exe >/dev/null; echo "rulsw: nthello status $?"
  timeout 60 ntm3.exe > /tmp/m3.out; echo "rulsw: ntm3 status $?"; sed "s/^/rulsw: /" /tmp/m3.out
  timeout 30 ntm3.exe crash > /tmp/m3c.out; echo "rulsw: ntm3 crash status $?"; sed "s/^/rulsw: /" /tmp/m3c.out
  # ReactOS's console programs (its own binaries, MSVC-built)
  mkdir -p /tmp/w/sub/deeper; printf 'pear\r\napple\r\nbanana\r\n' > /tmp/w/t.txt; printf 'pear\r\napricot\r\nbanana\r\n' > /tmp/w/u.txt; echo x > /tmp/w/sub/a.txt; echo y > /tmp/w/sub/deeper/b.txt
  S=/usr/lib/not/c/ReactOS/system32
  (cd /tmp/w; for a in "hostname.exe" "sort.exe < t.txt" "find.exe an t.txt" "tree.com /f" "attrib.exe t.txt" "where.exe sort.exe" "xcopy.exe t.txt sub" "reg.exe query HKLM\\\\Software" "fc.exe t.txt u.txt"; do
     sh -c "timeout 20 $S/$a" > /tmp/app.out 2>&1 < /dev/null; echo "rulsw: app $a: status $?"; sed "s|^|rulsw: app ${a%% *}> |" /tmp/app.out; done
   timeout 20 $S/cmd.exe /c "copy t.txt w.txt & ren w.txt x.txt & dir /b & type x.txt & del x.txt & dir /b" > /tmp/app.out 2>&1 < /dev/null
   echo "rulsw: app cmd.exe: status $?"; sed "s|^|rulsw: app cmd.exe> |" /tmp/app.out
   timeout 20 $S/cmd.exe /c "type t.txt | sort | find /n \"a\" & sort /R < t.txt > s.txt & find /n \"e\" s.txt & hostname > h.txt & type h.txt & start /wait hostname.exe && echo started & for /f %i in ('hostname') do @echo got %i" > /tmp/app.out 2>&1 < /dev/null
   echo "rulsw: app cmd.exe programs: status $?"; sed "s|^|rulsw: app cmd programs> |" /tmp/app.out
   timeout 20 $S/tree.com < /dev/null   # (to the terminal: drawn as UTF-8)
   timeout -s KILL 15 $S/lsass.exe > /tmp/lsass.out 2>&1 & sleep 4   # (its SAM set up, the account domain the machine's; gone by itself)
   timeout 20 $S/whoami.exe /user > /tmp/app.out 2>&1 < /dev/null; echo "rulsw: app whoami.exe: status $?"; sed "s|^|rulsw: app whoami> |" /tmp/app.out
   timeout 20 $S/ping.exe -n 1 127.0.0.1 > /tmp/app.out 2>&1 < /dev/null; echo "rulsw: app ping.exe: status $?"; sed "s|^|rulsw: app ping> |" /tmp/app.out
   ping -c 1 -W 2 10.0.2.2 > /dev/null 2>&1          # (QEMU's restricted net: its gateway in the ARP table)
   tcpsvd 0 7777 true > /dev/null 2>&1 & ncl=$!       # (a listener for netstat)
   for a in "ipconfig.exe /all" "route.exe print" "netstat.exe -an" "arp.exe -a"; do   # (iphlpapi's TDI queries: \\Device\\Tcp)
     sh -c "timeout 20 $S/$a" > /tmp/app.out 2>&1 < /dev/null; echo "rulsw: app $a: status $?"; sed "s|^|rulsw: app ${a%% *}> |" /tmp/app.out; done
   kill $ncl 2>/dev/null
   { cat /proc/net/arp; ip neigh; } 2>&1 | sed "s|^|rulsw: neigh> |"   # (the kernel's ARP cache, as arp.exe saw it)
   timeout 20 $S/ping.exe -n 1 10.0.2.77 > /tmp/app.out 2>&1 < /dev/null; sed "s|^|rulsw: app ping no-arp> |" /tmp/app.out   # (nobody: no ARP answer, 0093)
   ip route del default 2>/dev/null
   timeout 20 $S/ping.exe -n 1 10.9.9.9 > /tmp/app.out 2>&1 < /dev/null; sed "s|^|rulsw: app ping unreachable> |" /tmp/app.out   # (no route)
   mkdir -p /tmp/ftproot; echo hello-from-ftpd > /tmp/ftproot/hello.txt   # (ReactOS's ftp: busybox's ftpd, a listing and a file)
   busybox tcpsvd 127.0.0.1 21 busybox ftpd /tmp/ftproot > /dev/null 2>&1 & fp=$!; sleep 1
   printf 'user anonymous x\nls\nget hello.txt got.txt\nquit\n' > ftp.in
   timeout 20 $S/ftp.exe -n 127.0.0.1 < ftp.in > /tmp/app.out 2>&1; echo "rulsw: app ftp.exe: status $?"; sed "s|^|rulsw: app ftp> |" /tmp/app.out
   sed "s|^|rulsw: app ftp got> |" got.txt; kill $fp
   # NOT's console on a terminal (ptyrun's): the screen buffer, keys, a line read; then ReactOS's telnet in it
   printf 'wait ready for keys\nsend x\nsend \\e[A\nsend \\eOP\nwait line: \nsend abd\\x7fc\\r\nwait ctrl-c now\nsleep 200\nsend \\x03\nwait done\nsleep 300\nsend \\x03\n' > con.in
   (sleep 35; kill -USR2 $(pidof not) 2>/dev/null) & dw=$!   # (ntcon still not done by then: NOT's waiting calls dumped, 0127)
   PTYRUN_WAIT_MS=25000 timeout 60 ptyrun /tmp/con.raw con.in 45 ntcon.exe ntcon.out 2> /tmp/pty.err; echo "rulsw: app ntcon: status $?"; sed "s|^|rulsw: app |" ntcon.out
   kill $dw 2>/dev/null
   sed "s|^|rulsw: app ntcon ptyrun> |" /tmp/pty.err   # (a wait it gave up on: 0118, a loaded host took over 10 s to "ready for keys")
   tr -d '\033' < /tmp/con.raw | sed "s|^|rulsw: app ntcon screen> |" | tail -8; echo
   grep -aq second-buf /tmp/con.raw && echo "rulsw: app ntcon screen> second-buf drawn"   # (the second buffer shown)
   printf 'wait waiting for close\nsleep 300\nhangup\n' > close.in   # (the terminal closed: CTRL_CLOSE_EVENT, 0091)
   PTYRUN_WAIT_MS=25000 timeout 60 ptyrun /tmp/close.raw close.in 45 ntcon.exe ntclose.out close 2> /tmp/pty.err; echo "rulsw: app ntcon close: status $?"; sed "s|^|rulsw: app |" ntclose.out
   sed "s|^|rulsw: app ntcon close ptyrun> |" /tmp/pty.err
   busybox tcpsvd 127.0.0.1 2323 sh -c 'tr -d "\\000" | tr "\\r" "\\n" | sh -i 2>&1' 2> /tmp/td.err & tp=$!; sleep 1
                                        # (a shell over the socket; telnet's Enter, CR NUL, as a newline)
   printf 'sleep 3000\nsend \\r\nsleep 500\nsend echo hi-$((6*7))\\r\nwait hi-42\nsleep 300\nkill\n' > tel.in
   timeout 40 ptyrun /tmp/tel.raw tel.in 30 $S/telnet.exe 127.0.0.1 2323; echo "rulsw: app telnet: status $?"
   tr -d '\033\000' < /tmp/tel.raw | sed "s|^|rulsw: app telnet> |" | tail -30; echo; kill $tp; sed "s|^|rulsw: app telnetd: |" /tmp/td.err
   if [ -x /usr/lib/bbtel/busybox ]; then          # (a real telnet server: options negotiated, a shell on a pty)
     /usr/lib/bbtel/busybox telnetd -F -p 2324 -l /bin/sh 2> /tmp/td2.err & tp=$!; sleep 1
     printf 'sleep 3000\nsend \\r\nsleep 500\nsend echo td-$((6*7))\\r\nwait td-42\nsleep 300\nkill\n' > tel2.in
                                        # (the first Enter: busybox telnetd lets a NAWS sent in pieces, as this
                                        #  telnet does, through to the shell (its own 'BUG: incomplete'): a junk line)
     timeout 40 ptyrun /tmp/tel2.raw tel2.in 30 $S/telnet.exe 127.0.0.1 2324; echo "rulsw: app telnetd: status $?"
     tr -d '\033\000' < /tmp/tel2.raw | sed "s|^|rulsw: app telnetd> |" | tail -12; echo; kill $tp; sed "s|^|rulsw: app telnetd err: |" /tmp/td2.err
   fi
   )
  timeout 30 ntcb.exe > /tmp/cb.out; echo "rulsw: ntcb status $?"; sed "s/^/rulsw: /" /tmp/cb.out
  timeout 30 ntmenutext.exe > /tmp/mt.out; echo "rulsw: ntmenutext status $?"; sed "s/^/rulsw: /" /tmp/mt.out
  timeout 30 ntclip.exe > /tmp/clip.out; echo "rulsw: ntclip status $?"; sed "s/^/rulsw: /" /tmp/clip.out
  timeout 30 ntdirwatch.exe > /tmp/dirwatch.out; echo "rulsw: ntdirwatch status $?"; sed "s/^/rulsw: /" /tmp/dirwatch.out
  timeout 30 ntjob.exe > /tmp/job.out; echo "rulsw: ntjob status $?"; sed "s/^/rulsw: /" /tmp/job.out
  timeout 30 ntwow64.exe > /tmp/wow64.out; echo "rulsw: ntwow64 status $?"; sed "s/^/rulsw: /" /tmp/wow64.out
  if [ -f /bin/nthello32.exe ]; then   # (0200 M1: wow64 opens C:\windows\system32: the image's windows is ReactOS)
    ln -s ReactOS /usr/lib/not/c/windows
    [ -n "@WOWTRACE@" ] && kill -USR1 $notpid && sleep 1   # (WOWTRACE=1: NOT's calls logged while it runs)
    timeout -k 5 30 nthello32.exe > /tmp/h32.out 2>&1; echo "rulsw: nthello32 status $?"; sed "s/^/rulsw: /" /tmp/h32.out
    [ -n "@WOWTRACE@" ] && sleep 1 && kill -USR1 $notpid
    if [ -f /usr/lib/not/c/ReactOS/syswow64/cmd.exe ]; then   # (0200 M2, 0203: ReactOS's 32-bit cmd, a check when ROS_SYSWOW64 has it)
      [ -n "@WOWCMDTRACE@" ] && kill -USR1 $notpid && sleep 1
      timeout -k 5 30 /usr/lib/not/c/ReactOS/syswow64/cmd.exe /c echo cmd from 32-bit > /tmp/c32.out 2>&1
      echo "rulsw: cmd32 status $?"; sed "s/^/rulsw: cmd32: /" /tmp/c32.out | head -20
      # (a 32-bit program started by a 64-bit one, and by a 32-bit one: CreateProcess's image section, its status back)
      timeout -k 5 30 /usr/lib/not/c/ReactOS/system32/cmd.exe /c "C:\ReactOS\syswow64\cmd.exe /c exit 7" > /tmp/c64.out 2>&1
      echo "rulsw: cmd64to32 status $?"; sed "s/^/rulsw: cmd64to32: /" /tmp/c64.out | head -5
      timeout -k 5 30 /usr/lib/not/c/ReactOS/syswow64/cmd.exe /c "C:\ReactOS\syswow64\cmd.exe /c exit 6" > /tmp/c3232.out 2>&1
      echo "rulsw: cmd32to32 status $?"; sed "s/^/rulsw: cmd32to32: /" /tmp/c3232.out | head -5
      [ -n "@WOWCMDTRACE@" ] && sleep 1 && kill -USR1 $notpid
      timeout -k 5 30 ntsock32.exe > /tmp/s32.out 2>&1; echo "rulsw: ntsock32 status $?"; sed "s/^/rulsw: /" /tmp/s32.out   # (0200: 32-bit sockets)
      [ -n "@WOWWINTRACE@" ] && kill -USR1 $notpid && sleep 1   # (0203: a 32-bit window program)
      timeout -k 5 30 ntwin32.exe > /tmp/w32.out 2>&1 & w32=$!   # (its MessageBox is the host's (not-ppm's): OK pressed there)
      i=0; while [ $i -lt 100 ] && ! grep -q 'ntwin32: asking' /tmp/w32.out; do usleep 100000; i=$((i+1)); done
      usleep 300000; echo 'choose 1' >> /tmp/disp/input
      wait $w32; echo "rulsw: ntwin32 status $?"; sed "s/^/rulsw: /" /tmp/w32.out
      # (its window in the host's picture: 200x100, the client area at 4,22, red at client 20,20)
      ls /tmp/disp | tr "\n" " " | sed "s/^/rulsw: ntwin32 disp: /"; echo; echo "rulsw: ntwin32 ppm $(sed -n 2p /tmp/disp/hello32.ppm) red $(od -An -tx1 -j $((15 + 3 * (42 * 200 + 24))) -N 3 /tmp/disp/hello32.ppm | tr -d ' ')"
      echo "rulsw: x86: $(ls /bin/x86 2>&1 | tr '\n' ' ')"
      for t in "ntmenutext 30" "ntclip 30" "ntdirwatch 30" "ntjob 30" "nttoolbar 30 0" "ntwin 30" "ntpaint 30" "ntpipe 30 --opt-a C:/apps/x.mp3" \
               "ntfonts 60 Z:/etc/rainyday-fonts/priv.ttf" "ntgl 60" "ntsock 60" "nttext 60" "ntpath 30"; do   # (0200: the suite's
        set -- $t; p=$1 s=$2; shift 2   #  programs built i386, WOW32's x86/, run as their 64-bit ones: 'rulsw: x86 ' lines)
        [ -f /bin/x86/$p.exe ] || { echo "rulsw: x86 $p not in /bin/x86"; continue; }
        [ "$p" = "@X86TRACE@" ] && kill -USR1 $notpid   # (X86TRACE=NAME: NOT verbose around that one)
        rm -f "/tmp/disp/Retitled in NOT.ppm"   # (ntwin's retitled window: its own picture, each run's)
        timeout -s KILL $s /bin/x86/$p.exe "$@" > /tmp/x86.out 2>&1; echo "rulsw: x86 $p status $?"; sed "s/^/rulsw: x86 /" /tmp/x86.out
        [ "$p" = ntwin ] && [ -f "/tmp/disp/Retitled in NOT.ppm" ] && echo "rulsw: x86 ntwin: the host's title followed SetWindowText"
        rm -f "/tmp/disp/Retitled in NOT.ppm"
        [ "$p" = "@X86TRACE@" ] && kill -USR1 $notpid && sleep 1
      done
      if [ -f /bin/x86/ntcon.exe ]; then   # (0225: NOT's console for a 32-bit program, on a terminal: its requests
        #  in i386's layout; Ctrl+C: kernel32's i386 control routine on a WoW64 thread)
        printf 'wait ready for keys\nsend x\nsend \\e[A\nsend \\eOP\nwait line: \nsend abd\\x7fc\\r\nwait ctrl-c now\nsleep 200\nsend \\x03\nwait done\nsleep 300\nsend \\x03\n' > /tmp/con32.in   # (the 64-bit run's)
        (sleep 20; kill -USR2 $notpid 2>/dev/null) & dw=$!   # (still not done by then: NOT's waiting calls and consoles dumped, 0127)
        [ ntcon = "@X86TRACE@" ] && kill -USR1 $notpid   # (X86TRACE=ntcon: NOT verbose around it)
        PTYRUN_WAIT_MS=25000 timeout 60 ptyrun /tmp/con32.raw /tmp/con32.in 45 /bin/x86/ntcon.exe /tmp/ntcon32.out 2> /tmp/pty32.err
        st=$?; kill $dw 2>/dev/null
        [ ntcon = "@X86TRACE@" ] && kill -USR1 $notpid && sleep 1
        echo "rulsw: x86 app ntcon: status $st"; sed "s|^|rulsw: x86 app |" /tmp/ntcon32.out; sed "s|^|rulsw: x86 app ntcon ptyrun> |" /tmp/pty32.err
      fi
      prev='^$'   # (the app before's window: its last picture comes at its destruction, maybe after the clean-up below)
      for app in notepad calc; do   # (ReactOS's own 32-bit programs: their windows, logged; 0203)
        for p in /tmp/disp/*; do case "$p" in *input|*ntmenutext.ppm|*hello32.ppm) ;; *) rm -f "$p";; esac; done   # (a window's last picture comes at its destruction: the one before's too)
        /usr/lib/not/c/ReactOS/syswow64/$app.exe > /tmp/$app.out 2>&1 & ap=$!
        i=0; while [ $i -lt 300 ] && [ -z "$(ls /tmp/disp | grep -iv 'input\|ntmenutext\|hello32' | grep -v "$prev")" ]; do usleep 100000; i=$((i+1)); done
        usleep 1000000
        echo "rulsw: ${app}32 pid $ap alive $(kill -0 $ap 2>/dev/null && echo yes || echo no)"
        echo "rulsw: ${app}32 disp: $(ls /tmp/disp | grep -iv 'input\|ntmenutext\|hello32' | grep -v "$prev" | tr '\n' ' ')"
        kill -9 $ap 2>/dev/null; wait $ap 2>/dev/null; usleep 500000
        for p in /tmp/disp/*; do case "$p" in *input|*ntmenutext.ppm|*hello32.ppm) ;; *.new) rm -f "$p";; *) echo "${p#/tmp/disp/}" | grep -q "$prev" && { rm -f "$p"; continue; }
                echo "rulsw: ${app}32 picture ${p#/tmp/disp/}: $(sed -n 2p "$p")"; prevs="${prevs:-}${prevs:+\\|}${p#/tmp/disp/}"
                [ -n "@APPSHOTS@" ] && { echo "rulsw: shot-begin ${p#/tmp/disp/}"; gzip -c "$p" | base64 | sed 's/^/rulsw: shot /'; echo "rulsw: shot-end"; }
                rm -f "$p";; esac; done
        sed "s/^/rulsw: ${app}32 out: /" /tmp/$app.out | head -5
        prev="^\\(${prevs:-}\\)\$"; prevs=
      done
      [ -n "@WOWWINTRACE@" ] && sleep 1 && kill -USR1 $notpid
    fi
  fi
  timeout 30 nttoolbar.exe 0 > /tmp/tb.out; echo "rulsw: nttoolbar status $?"; sed "s/^/rulsw: /" /tmp/tb.out
  timeout 30 ntwin.exe > /tmp/win.out 2>&1; echo "rulsw: ntwin status $?"; sed "s/^/rulsw: /" /tmp/win.out
  [ -f "/tmp/disp/Retitled in NOT.ppm" ] && echo "rulsw: ntwin: the host's title followed SetWindowText"
  timeout 30 ntpaint.exe > /tmp/paint.out 2>&1; echo "rulsw: ntpaint status $?"; sed "s/^/rulsw: /" /tmp/paint.out
  # two processes: the client's sends to the server's window (lParam's contents copied between them)
  ntxproc.exe server > /tmp/xps.out 2>&1 &
  xps=$!; i=0; while ! grep -q 'ntxproc: server [0-9a-f]' /tmp/xps.out && [ $i -lt 100 ]; do usleep 100000; i=$((i+1)); done
  timeout 30 ntxproc.exe client "$(sed -n 's/^ntxproc: server \([0-9a-f]*\).*/\1/p' /tmp/xps.out)" > /tmp/xpc.out 2>&1; echo "rulsw: ntxproc client status $?"
  i=0; while kill -0 $xps 2>/dev/null && [ $i -lt 50 ]; do usleep 100000; i=$((i+1)); done
  sed "s/^/rulsw: /" /tmp/xps.out /tmp/xpc.out
  timeout 30 ntpipe.exe --opt-a C:/apps/x.mp3 > /tmp/pipe.out 2>&1; echo "rulsw: ntpipe status $?"; sed "s/^/rulsw: /" /tmp/pipe.out
  timeout 60 ntwaitbench.exe > /tmp/wb.out 2>&1; sed "s/^/rulsw: /" /tmp/wb.out; timeout 30 ntsyncbench 2>&1 | sed "s/^/rulsw: /"   # (0085: waits timed)
  NOT_AUDIO=file:/tmp/audio /usr/lib/not/not-audio > /tmp/na.out 2>&1 & sleep 1   # (0101: sound, kept by the helper)
  timeout -s KILL 60 ntaudio.exe $ds > /tmp/au.out 2>&1; echo "rulsw: ntaudio status $?"; for i in 1 2 3 4 5; do [ "$(grep -c "^close" /tmp/audio/audio.log 2>/dev/null)" -ge 2 ] && break; sleep 1; done; sed "s/^/rulsw: /" /tmp/au.out; sed "s/^/rulsw: audio: /" /tmp/audio/audio.log /tmp/na.out
  [ -f /bin/nttls.exe ] && { timeout -s KILL 30 nttls.exe > /tmp/tls.out 2>&1; echo "rulsw: nttls status $?"; sed "s/^/rulsw: /" /tmp/tls.out; }   # (0128)
  timeout -s KILL 60 ntwasapi.exe > /tmp/wa.out 2>&1; echo "rulsw: ntwasapi status $?"; sed "s/^/rulsw: /" /tmp/wa.out   # (0124: WASAPI, NOT's mmdevapi)
  timeout -s KILL 60 ntfonts.exe Z:/etc/rainyday-fonts/priv.ttf > /tmp/fonts.out 2>&1; echo "rulsw: ntfonts status $?"; sed "s/^/rulsw: /" /tmp/fonts.out
  timeout -s KILL 60 ntgl.exe > /tmp/gl.out 2>&1; echo "rulsw: ntgl status $?"; sed "s/^/rulsw: /" /tmp/gl.out
  timeout -s KILL 30 ntgpu.exe > /tmp/gpu.out 2>&1; echo "rulsw: ntgpu status $?"; sed "s/^/rulsw: /" /tmp/gpu.out   # (0120: the GPU's device, against the stub)
  timeout 60 ntsock.exe > /tmp/sock.out 2>&1; echo "rulsw: ntsock status $?"; sed "s/^/rulsw: /" /tmp/sock.out
  # (the ppm backend's picture, through NOT's helper path: socket, memfd, fd passing: 200x150, the client area at 4,22: white at client 5,5, red at 20,20)
  echo "rulsw: ppm $(sed -n 1,3p /tmp/disp/paint.ppm | tr '\n' ' ')"
  echo "rulsw: ppm white $(od -An -tx1 -j $((15 + 3 * (27 * 200 + 9))) -N 3 /tmp/disp/paint.ppm | tr -d ' ')"
  echo "rulsw: ppm red $(od -An -tx1 -j $((15 + 3 * (42 * 200 + 24))) -N 3 /tmp/disp/paint.ppm | tr -d ' ')"
  timeout 60 nttext.exe > /tmp/text.out 2>&1; echo "rulsw: nttext status $?"; sed "s/^/rulsw: /" /tmp/text.out
  timeout 30 ntpath.exe > /tmp/path.out 2>&1; echo "rulsw: ntpath status $?"; sed "s/^/rulsw: /" /tmp/path.out   # (GDI paths: 0115)
  echo 'settings scheme=dark accent=3584E4 dpi=120' >> /tmp/disp/input; usleep 500000   # (the host's look: 0117)
  timeout 40 nthost.exe > /tmp/host.out 2>&1 &
  hp=$!
  i=0; while [ $i -lt 150 ] && ! grep -q 'waiting for a change' /tmp/host.out; do usleep 100000; i=$((i+1)); done
  echo 'settings scheme=light accent=E01B24 dpi=96' >> /tmp/disp/input
  wait $hp; echo "rulsw: nthost status $?"; sed "s/^/rulsw: /" /tmp/host.out   # (the host's settings: 0117)
  echo 'settings scheme=light accent=none dpi=96' >> /tmp/disp/input; usleep 300000   # (back to the classic colours)
  # (its frame, drawn by NOT (WM_NCPAINT): 320x160, the classic scheme; px X Y: the pixel, rrggbb)
  T="/tmp/disp/Text in NOT.ppm"
  px() { od -An -tx1 -j $((15 + 3 * ($2 * 320 + $1))) -N 3 "$T" | tr -d ' '; }
  echo "rulsw: frame: edge $(px 0 0) $(px 1 1) $(px 319 159); caption $(px 5 5); close button $(px 300 6) $(px 302 8)"
  n=$(od -An -v -tx1 -w3 -j $((15 + 3 * (12 * 320 + 7))) -N $((3 * 100)) "$T" | grep -c ' ff ff ff$')   # (one pixel a line; not awk: busybox-pxx's n++ is broken)
  echo "rulsw: frame: title pixels $([ "$n" -gt 5 ] && echo white || echo "none ($n)")"
  if [ -n "$SHOT" ]; then echo "rulsw-shot-begin"; base64 "$T"; echo "rulsw-shot-end"; fi
  # input (not-ppm's input file, as a display helper's events): a click, a key, a drag on the caption, the close button
  ntinput.exe > /tmp/input.out 2>&1 &
  ip=$!
  waitfor() { i=0; while [ $i -lt 100 ] && [ "$(grep -c "$1" /tmp/input.out)" -lt "${2:-1}" ]; do usleep 100000; i=$((i+1)); done; }
  waitfor 'ntinput: ready'; waitfor 'ntinput: low-level hooks set'; usleep 500000
  W="Input in NOT"
  printf 'click 1 50 60 %s\nkey 65 97 %s\n' "$W" "$W" >> /tmp/disp/input
  waitfor 'ntinput: char'
  printf 'key 90 122 %s\nkey 66 98 %s\n' "$W" "$W" >> /tmp/disp/input; waitfor 'ntinput: char b'   # (Z: the keyboard hook's)
  printf 'key 81 113 %s\nkey 67 99 %s\n' "$W" "$W" >> /tmp/disp/input; waitfor 'ntinput: char c'   # (Q: the low-level hook's)
  printf 'down 1 100 10 %s\nmove 150 40 %s\nup 1 150 40 %s\n' "$W" "$W" "$W" >> /tmp/disp/input
  waitfor 'ntinput: moved 54 52'
  # its own hit testing: a click on its HTTRANSPARENT child is its own; a drag on the band it calls HTCAPTION
  printf 'click 1 150 100 %s\n' "$W" >> /tmp/disp/input; waitfor 'ntinput: down through the glass'
  printf 'down 1 240 30 %s\nmove 260 40 %s\nup 1 260 40 %s\n' "$W" "$W" "$W" >> /tmp/disp/input
  waitfor 'ntinput: moved 74 62'
  # maximized by its button, restored by the host, sized by its corner, minimized by its button, restored by the host
  printf 'click 1 271 12 %s\n' "$W" >> /tmp/disp/input; waitfor 'ntinput: size 2 '
  printf 'state 0 %s\n' "$W" >> /tmp/disp/input; waitfor 'ntinput: size 0 292 174' 2
  printf 'down 1 298 198 %s\nmove 308 208 %s\nmove 318 218 %s\nup 1 318 218 %s\n' "$W" "$W" "$W" "$W" >> /tmp/disp/input
  waitfor 'ntinput: size 0 312 194'
  printf 'click 1 277 12 %s\n' "$W" >> /tmp/disp/input; waitfor 'ntinput: size 1 '
  printf 'state 0 %s\n' "$W" >> /tmp/disp/input; waitfor 'ntinput: size 0 312 194' 2
  # moved and sized by the host's window manager (as not-x11 tells a ConfigureNotify)
  printf 'place 100 120 300 180 %s\n' "$W" >> /tmp/disp/input; waitfor 'ntinput: size 0 292 154'
  # the wheel, a double click in the client (CS_DBLCLKS), double clicks on the caption: maximized, restored
  printf 'wheel 120 50 60 %s\nclick 1 50 60 %s\nclick 1 50 60 %s\n' "$W" "$W" "$W" >> /tmp/disp/input; waitfor 'ntinput: dblclk'
  printf 'click 1 100 10 %s\nclick 1 100 10 %s\n' "$W" "$W" >> /tmp/disp/input; waitfor 'ntinput: size 2 ' 2
  printf 'click 1 100 10 %s\nclick 1 100 10 %s\n' "$W" "$W" >> /tmp/disp/input; waitfor 'ntinput: size 0 292 154' 2
  # the host's focus away (another program's window) and back: deactivated, the focus lost; activated, the focus back
  printf 'focus 0 %s\n' "$W" >> /tmp/disp/input; waitfor 'ntinput: killfocus'
  printf 'focus 1 %s\n' "$W" >> /tmp/disp/input; waitfor 'ntinput: setfocus' 2
  # a popup answering MA_NOACTIVATE clicked: not activated; what it posted on the move before the press; its TME_LEAVE
  printf 'click 1 20 20 NoAct\n' >> /tmp/disp/input; waitfor 'ntinput: noact down'
  printf 'move 60 60 %s\n' "$W" >> /tmp/disp/input; waitfor 'ntinput: noact left'
  # the host's keyboard layouts (as not-x11 tells XKB's): switched to the second, German: the language told
  # (German's keys as the host tells them, BKM_KEYMAP: Z and Y swapped, u-umlaut on [, AltGr+Q @)
  printf 'keymap 15:5a:7a,5a 2c:59:79,59 1a:ba:fc,dc 10:51:71,51,40,0 03:32:32,22,b2,0\n' >> /tmp/disp/input
  printf 'layout 1 us,de;,nodeadkeys\n' >> /tmp/disp/input; waitfor 'ntinput: keymap'
  printf 'keymap\n' >> /tmp/disp/input
  printf 'layout 0 us\n' >> /tmp/disp/input; waitfor 'ntinput: input language 4090409'   # (back: the tests after expect US English)
  printf 'click 1 287 12 %s\n' "$W" >> /tmp/disp/input   # (its close button, 300 wide now)
  i=0; while [ $i -lt 100 ] && kill -0 $ip 2>/dev/null; do usleep 100000; i=$((i+1)); done
  if kill -0 $ip 2>/dev/null; then
    echo "rulsw: ntinput still running"; kill -9 $ip
    grep -a 'not-ppm\|display\|not implemented' /tmp/not.log | tail -n 20 | sed 's/^/rulsw: not.log: /'
    ls -la /tmp/disp | sed 's/^/rulsw: disp: /'
  else
    wait $ip; echo "rulsw: ntinput status $?"
  fi
  sed "s/^/rulsw: /" /tmp/input.out
  # menus: the bar's File (a click on its first item), Edit (keys: down, down, right into Sub, return on Deep),
  # File and its mnemonic x, Edit and escape twice, a right click's context menu (down, return), then closed
  ntmenu.exe > /tmp/menu.out 2>&1 &
  mp=$!
  mw() { i=0; while [ $i -lt 100 ] && [ "$(grep -c "$1" /tmp/menu.out)" -lt "${2:-1}" ]; do usleep 100000; i=$((i+1)); done; usleep 300000; }
  mw 'ntmenu: ready'
  set -- $(sed -n 's/^ntmenu: items //p' /tmp/menu.out); FX=${1:-30} FY=${2:-40} EX=${3:-70} DX=${4:-110}
  W="Menu in NOT"; I=/tmp/disp/input
  printf 'click 1 %s %s %s\n' $FX $FY "$W" >> $I; mw 'ntmenu: initpopup 4'
  grep -q 'ntmenu: initpopup 4' /tmp/menu.out || { printf 'click 1 %s %s %s\n' $FX $FY "$W" >> $I; mw 'ntmenu: initpopup 4'; }   # (a loaded host: the first click can come before the display has the window)
  if [ -n "$SHOT" ]; then for f in "/tmp/disp/$W.ppm" "/tmp/disp/#32768.ppm"; do echo "rulsw-mshot-begin"; base64 "$f"; echo "rulsw-mshot-end"; done; fi
  printf 'click 1 20 8 #32768\n' >> $I; mw 'ntmenu: command 101'
  printf 'click 1 %s %s %s\n' $EX $FY "$W" >> $I; mw 'ntmenu: initpopup 2'
  printf 'key 40 0 %s\nkey 40 0 %s\nkey 39 0 %s\n' "$W" "$W" "$W" >> $I; mw 'ntmenu: initpopup 1'
  printf 'key 13 0 %s\n' "$W" >> $I; mw 'ntmenu: command 301'
  printf 'click 1 %s %s %s\n' $FX $FY "$W" >> $I; mw 'ntmenu: initpopup 4' 2
  printf 'key 88 120 %s\n' "$W" >> $I; mw 'ntmenu: command 102'
  printf 'click 1 %s %s %s\n' $EX $FY "$W" >> $I; mw 'ntmenu: initpopup 2' 2
  printf 'key 27 0 %s\nkey 27 0 %s\n' "$W" "$W" >> $I; usleep 500000
  printf 'click 2 150 120 %s\n' "$W" >> $I; mw 'ntmenu: initpopup 2' 3
  printf 'key 40 0 %s\nkey 13 0 %s\n' "$W" "$W" >> $I; mw 'ntmenu: tracked'
  # Draw (0094): owner-drawn (green), hbmpItem (red), MFT_BITMAP (blue), HBMMENU_CALLBACK (magenta): in the popup's
  # picture; down selects the owner-drawn item (drawn again, selected); escape twice
  printf 'click 1 %s %s %s\n' $DX $FY "$W" >> $I; mw 'ntmenu: drawitem 604'; mw 'ntmenu: enteridle'
  if [ -n "$SHOT" ]; then echo "rulsw-mshot-begin"; base64 "/tmp/disp/#32768.ppm"; echo "rulsw-mshot-end"; fi
  hx=$(od -An -tx1 -v "/tmp/disp/#32768.ppm" 2>/dev/null | tr -d ' \n')
  for cl in green:00ff00 red:ff0000 blue:0000ff magenta:ff00ff; do
    case "$hx" in *${cl#*:}${cl#*:}${cl#*:}${cl#*:}*) echo "rulsw: menu picture ${cl%:*} seen";; *) echo "rulsw: menu picture ${cl%:*} missing";; esac
  done
  printf 'key 40 0 %s\n' "$W" >> $I; mw 'ntmenu: drawitem 601 state 1 '
  printf 'key 27 0 %s\nkey 27 0 %s\n' "$W" "$W" >> $I; usleep 500000
  # Alt alone: the bar's first item (File), down opens it, escape twice; F10: the same, escape (0091)
  printf 'keydown 18 0 %s\nkeyup 18 0 %s\n' "$W" "$W" >> $I; mw 'ntmenu: enterloop 0' 5
  printf 'key 40 0 %s\n' "$W" >> $I; mw 'ntmenu: initpopup 4' 3
  printf 'key 27 0 %s\nkey 27 0 %s\n' "$W" "$W" >> $I; mw 'ntmenu: exitloop 0' 5
  printf 'key 121 0 %s\n' "$W" >> $I; mw 'ntmenu: enterloop 0' 6
  printf 'key 27 0 %s\n' "$W" >> $I; mw 'ntmenu: exitloop 0' 6
  # the system menu: Alt+Space, Move (m) and a step right, Enter; a right click on the caption, Escape
  printf 'keydown 18 0 %s\nkey 32 32 %s\nkeyup 18 0 %s\n' "$W" "$W" "$W" >> $I; mw 'ntmenu: sysinitpopup'
  printf 'key 77 109 #32768\n' >> $I; mw 'ntmenu: syscommand f010'
  printf 'key 39 0 %s\nkey 13 0 %s\n' "$W" "$W" >> $I; mw 'ntmenu: moved'
  printf 'click 2 150 8 %s\n' "$W" >> $I; mw 'ntmenu: sysinitpopup' 2
  printf 'key 27 0 #32768\n' >> $I; usleep 500000
  printf 'click 1 287 12 %s\n' "$W" >> $I
  i=0; while [ $i -lt 50 ] && kill -0 $mp 2>/dev/null; do usleep 100000; i=$((i+1)); done
  if kill -0 $mp 2>/dev/null; then
    echo "rulsw: ntmenu still running"; kill -9 $mp
    grep -a 'not-ppm\|display\|not implemented' /tmp/not.log | tail -n 20 | sed 's/^/rulsw: not.log: /'
  else
    wait $mp; echo "rulsw: ntmenu status $?"
  fi
  sed "s/^/rulsw: /" /tmp/menu.out
  # the host's file chooser (\\.\\NotHost): a Linux file; cancelled; two (one in NOT's root); none on the host
  ntdlg.exe > /tmp/dlg.out 2>&1 &
  dp=$!
  dw() { i=0; while [ $i -lt 100 ] && ! grep -q "$1" /tmp/dlg.out; do usleep 100000; i=$((i+1)); done; usleep 300000; }
  dw 'ntdlg: asking 1'; echo 'choose /var/lib/not/machine.reg' >> /tmp/disp/input
  dw 'ntdlg: asking 2'; echo 'choose-cancel' >> /tmp/disp/input
  dw 'ntdlg: asking 3'; echo 'choose /var/lib/not/machine.reg /usr/lib/not/c/ReactOS/system32/ntdll.dll' >> /tmp/disp/input
  dw 'ntdlg: asking 4'; echo 'choose-none' >> /tmp/disp/input
  i=0; while [ $i -lt 50 ] && kill -0 $dp 2>/dev/null; do usleep 100000; i=$((i+1)); done
  if kill -0 $dp 2>/dev/null; then echo "rulsw: ntdlg still running"; kill -9 $dp; else wait $dp; echo "rulsw: ntdlg status $?"; fi
  sed "s/^/rulsw: /" /tmp/dlg.out
  timeout 30 ntreg.exe > /tmp/reg.out; echo "rulsw: ntreg status $?"; sed "s/^/rulsw: /" /tmp/reg.out
  timeout 30 ntfind.exe > /tmp/find.out; echo "rulsw: ntfind status $?"; sed "s/^/rulsw: /" /tmp/find.out   # (a folder listed as Qt 6 lists one)
  timeout 30 ntlate.exe > /tmp/late.out; echo "rulsw: ntlate status $?"; sed "s/^/rulsw: /" /tmp/late.out   # (a DLL loaded late, its import from user32_vista; relocated too)
  timeout 30 ntunwind.exe > /tmp/unw.out; echo "rulsw: ntunwind status $?"; sed "s/^/rulsw: /" /tmp/unw.out   # (a handler through chained unwind info, 0086)
  timeout 60 ntaddr.exe > /tmp/addr.out; echo "rulsw: ntaddr status $?"; sed "s/^/rulsw: /" /tmp/addr.out   # (WaitOnAddress, keyed: 0088)
  timeout 30 ntlayer.exe > /tmp/layer.out; echo "rulsw: ntlayer status $?"; sed "s/^/rulsw: /" /tmp/layer.out   # (UpdateLayeredWindow, 0234)
  timeout 30 ntwinrt.exe > /tmp/winrt.out; echo "rulsw: ntwinrt status $?"; sed "s/^/rulsw: /" /tmp/winrt.out   # (WinRT UISettings: Qt 6's theme, 0234)
  timeout 30 ntsection.exe > /tmp/sect.out; echo "rulsw: ntsection status $?"; sed "s/^/rulsw: /" /tmp/sect.out   # (a pagefile section's views share, 0232)
  timeout 40 ntsuspend.exe > /tmp/susp.out; echo "rulsw: ntsuspend status $?"; sed "s/^/rulsw: /" /tmp/susp.out   # (a suspended child's memory, 0237)
  timeout 30 ntfastfail.exe > /tmp/ff.out; echo "rulsw: ntfastfail status $?"; sed "s/^/rulsw: /" /tmp/ff.out   # (__fastfail, 0232)
  timeout 30 ntsandbox.exe > /tmp/sbx.out; echo "rulsw: ntsandbox status $?"; sed "s/^/rulsw: /" /tmp/sbx.out   # (a restricted token, a job's limits, 0232)
  timeout 30 ntactctx.exe > /tmp/actx.out; echo "rulsw: ntactctx status $?"; sed "s/^/rulsw: /" /tmp/actx.out   # (an activation context from a PE file, 0232)
  if [ -f /usr/lib/not/c/ReactOS/system32/dwrite.dll ]; then timeout 30 ntdwrite.exe > /tmp/dw.out; echo "rulsw: ntdwrite status $?"; sed "s/^/rulsw: /" /tmp/dw.out; fi   # (DirectWrite's fonts and glyphs, 0236)
  echo "rulsw: saved: kept $(grep -c 'RainydayKept' /var/lib/not/machine.reg) volatile $(grep -c 'RainydayVolatile' /var/lib/not/machine.reg) deleted $(grep -c 'RainydayTest' /var/lib/not/machine.reg)"
  grep -F '"Note"=' /var/lib/not/machine.reg | sed 's/^/rulsw: saved: /'
  if [ -f /bin/p/kernel32.dll ]; then
    timeout 60 /bin/p/ntm3.exe > /tmp/m3p.out; echo "rulsw: patched ntm3 status $?"; sed "s/^/rulsw: patched /" /tmp/m3p.out
  fi
  # last: the system's shutdown (NOT's SIGTERM): a console program told (CTRL_SHUTDOWN_EVENT), NOT gone after it (0091)
  printf 'wait waiting for close\nsleep 20000\n' > /tmp/shut.in
  ptyrun /tmp/shut.raw /tmp/shut.in 40 ntcon.exe /tmp/shut.out close > /dev/null 2>&1 &
  sp=$!
  i=0; while [ $i -lt 100 ] && ! grep -q 'waiting for close' /tmp/shut.raw 2>/dev/null; do usleep 100000; i=$((i+1)); done
  usleep 300000
  kill -TERM $notpid
  i=0; while [ $i -lt 300 ] && kill -0 $notpid 2>/dev/null; do usleep 100000; i=$((i+1)); done
  if kill -0 $notpid 2>/dev/null; then echo "rulsw: not still running after TERM"; else echo "rulsw: not gone after TERM ($((i / 10)) s)"; fi
  wait $sp; echo "rulsw: shutdown's ntcon status $?"; sed "s/^/rulsw: shut /" /tmp/shut.out
fi
sed 's/^/rulsw: log: /' /tmp/not.log
echo RULSW-DONE
poweroff -f
EOS
[[ -n ${SHOT:-} ]] && sed -i '2i SHOT=1' "$work/run.sh"
[[ -f $pfeat/winmm.dll ]] && sed -i '2i ds=ds' "$work/run.sh"   # (ntaudio's DirectSound: 0009's winmm)     # (SHOT=FILE.ppm: nttext's window kept there)
if [[ -n ${APP:-} ]]; then              # (APP: the program alone, then its pictures and NOT's log)
  [[ -n ${APPIN:-} ]] && m2+=("tmp/appin=$APPIN")
  [[ -n $appinf ]] && m2+=("usr/lib/not/c/ReactOS/inf/syssetup.inf=$appinf" "usr/lib/not/not-register=$here/../not/not-register")
  [[ ${APPSTART:-0} == 1 ]] && m2+=("usr/lib/not/not-start=$here/../not/not-start")
  [[ ${APPSTART:-0} == 1 ]] && m2+=("usr/lib/not/not-print=$here/../not/not-print")   # (the host's printers' FIFOs to lp: 0137)
  wpp=$ros/winprint.dll; [[ -f $wpp ]] || wpp=$ros/spool/prtprocs/x64/winprint.dll   # (the one-commit tree has it there, 0149)
  [[ ${APPSTART:-0} == 1 && -f $wpp ]] && m2+=("usr/lib/not/c/ReactOS/system32/spool/prtprocs/x64/winprint.dll=$wpp")   # (the spooler's print processor, where setup puts it: 0111)
  m2+=("usr/lib/not/c/ReactOS/system32/notaud.drv=$work/notaud.drv" "usr/lib/not/c/ReactOS/system32/mmdevapi.dll=$work/mmdevapi.dll" "usr/lib/not/not-audio=$work/not-audio")   # (sound: 0101)
  if [[ ${APPWINRT:-0} == 1 ]]; then
    ROS_SYSTEM32=$ROS_SYSTEM32 "$here/not-winrt.sh" "$work/winrt" >/dev/null || exit 1
    for f in "$work"/winrt/*.dll; do m2+=("usr/lib/not/c/ReactOS/system32/${f##*/}=$f"); done
    if [[ -n ${APP32DLLS:-} ]]; then    # (a 32-bit program: the i386 set in syswow64, WOW32's winrt/, 0200)
      [[ -d ${w32dir:-}/winrt ]] || echo "rulswtest: APPWINRT: no WOW32 winrt/: a 32-bit program's api-ms-win-crt-* missing"
      for f in ${w32dir:+"$w32dir"/winrt/*.dll}; do [[ -f $f ]] && m2+=("usr/lib/not/c/ReactOS/syswow64/${f##*/}=$f"); done
    fi
    if [[ -n ${ROS_PATCHED-x} ]]; then  # (ROS_PATCHED= empty: a system32 patched throughout, ros-system32's: its own kernel32)
      pk=$ROS_PATCHED/kernel32.dll
      [[ -f $pk ]] || { echo "rulswtest: APPWINRT: no patched kernel32 ($pk: tools/ros-build.sh)"; exit 1; }
      m2+=("usr/lib/not/c/ReactOS/system32/kernel32.dll=$pk")
    fi
  fi
  for af in ${APPFILES:-}; do m2+=("tmp/${af%%=*}=${af#*=}"); done   # (APPFILES="NAME=HOSTFILE ...": in /tmp)
  for ab in ${APPBIN:-}; do m2+=("bin/${ab%%=*}=${ab#*=}"); done   # (APPBIN="NAME=HOSTFILE ...": commands in /bin, stand-ins: lp, lpstat)
  cat > "$work/app.sh" <<EOA
cd /usr/lib/not/c/ReactOS/system32
[ -d /usr/lib/not/c/ReactOS/syswow64 ] && [ ! -e /usr/lib/not/c/windows ] && ln -s ReactOS /usr/lib/not/c/windows   # (wow64 opens C:\\windows\\system32: 0203)
NOT_AUDIO=${APPAUDIO:-file:/tmp/audio} /usr/lib/not/not-audio > /tmp/na.out 2>&1 &   # (the program's sound kept: APPAUDIO= another backend)
if [ -x /usr/lib/not/not-register ]; then /usr/lib/not/not-register | sed 's/^/rulsw: app> registered: /'; fi
${APPPRE:-}
for b in ${APPBG:-}; do timeout -s KILL \$((${APPSECS:-8} + 4)) ./\$b > /tmp/bg-\$b.out 2>&1 & sleep 2; done
timeout -s KILL ${APPSECS:-8} ./$APP > /tmp/app.out 2>&1 &
ap=\$!
[ "${APPDUMP:-0}" = 1 ] && (sleep \$((${APPSECS:-8} - 3)); kill -0 \$ap 2>/dev/null && kill -USR2 \$(pidof not) 2>/dev/null) &   # (APPDUMP=1: a hung program's threads and waiting calls, NOT's SIGUSR2 dump (0127), just before its kill)
sleep 3
if [ -f /tmp/appin ]; then   # (its input once a window is there: a loaded host starts programs slowly)
  i=0; while [ \$i -lt 200 ] && ! ls /tmp/disp/*.ppm > /dev/null 2>&1; do usleep 100000; i=\$((i+1)); done; sleep 1
fi
if [ -f /tmp/appin ]; then while read -r l; do case "\$l" in sleep*) \$l;; *) echo "\$l" >> /tmp/disp/input; usleep ${APPINDELAY:-300000};; esac; done < /tmp/appin; fi
wait \$ap; echo "rulsw: app status \$?"
{ ${APPPOST:-true}; } > /tmp/bg-post.out 2>&1   # (APPPOST: commands after the program, their output as bg-post.out's)
sed 's/^/rulsw: app> /' /tmp/app.out
for f in /tmp/bg-*.out; do [ -f "\$f" ] && sed "s|^|rulsw: \${f#/tmp/}> |" "\$f"; done
[ -f /tmp/audio/audio.log ] && sed 's/^/rulsw: app audio: /' /tmp/audio/audio.log
[ -f /tmp/https.out ] && sed 's/^/rulsw: app https-srv: /' /tmp/https.out
ls -la /tmp/disp | sed 's/^/rulsw: app disp: /'
sed 's/^/rulsw: log: /' /tmp/not.log
for f in /tmp/disp/*.ppm; do [ -f "\$f" ] || continue; echo "rulsw-app-shot \${f##*/}"; gzip -c "\$f" | base64; echo "rulsw-app-shot-end"; done
echo RULSW-DONE
poweroff -f
EOA
  sed -i "/^true # APP\$/r $work/app.sh" "$work/run.sh"
fi
[[ -n ${NOT_VERBOSE_AT:-} ]] && sed -i "s| not > /tmp/not.log| NOT_VERBOSE_AT=$NOT_VERBOSE_AT not > /tmp/not.log|" "$work/run.sh"   # (verbose from the Nth button press on)
[[ ${APPSTART:-0} == 1 ]] && sed -i "s|NOT_START=0 NOT_TEST=1|NOT_REGISTER=0 NOT_TEST=1|" "$work/run.sh"   # (APPSTART=1: NOT runs not-start: the services)
[[ -n ${NOT_TLS_INFO:-} ]] && sed -i "s| not > /tmp/not.log| NOT_TLS_INFO=$NOT_TLS_INFO not > /tmp/not.log|" "$work/run.sh"   # (0128's fallback)
[[ -n ${NOT_TRACE:-} ]] && sed -i "s| not > /tmp/not.log| NOT_TRACE=$NOT_TRACE not > /tmp/not.log|" "$work/run.sh"   # (NOT_TRACE=prefixes: those calls logged, not.c)
[[ -n ${NOT_WINVER:-} ]] && sed -i "2i export NOT_WINVER=$NOT_WINVER" "$work/run.sh"
[[ -n ${APPENV:-} ]] && sed -i "2i export $APPENV" "$work/run.sh"   # (APPENV="A=1 B=2": the program's environment too (apps-check's appenv=, or its APPENV for one run): QT_QPA_PLATFORM, say)   # (the Windows version told: kusd.h; manifest: peload.c; every process, the programs' peload too)
[[ -n ${NOT_WATCH:-} ]] && sed -i "s| not > /tmp/not.log| NOT_WATCH=$NOT_WATCH not > /tmp/not.log|" "$work/run.sh"   # (NOT_WATCH=hex: NOT's writes there logged)
[[ -n ${NOT_DEBUG:-} ]] && sed -i "s| not > /tmp/not.log| NOT_DEBUG=$NOT_DEBUG not > /tmp/not.log|" "$work/run.sh"   # (NOT_DEBUG=all: every DbgPrint of ReactOS's DLLs)
[[ -n ${NOT_V:-} ]] && sed -i "s| not > /tmp/not.log| not -v > /tmp/not.log|" "$work/run.sh"   # (NOT_V=1: NOT verbose, every call logged)
[[ -n ${NOT_STATS:-} ]] && sed -i "s| not > /tmp/not.log| NOT_STATS=1 not > /tmp/not.log|" "$work/run.sh"   # (NOT_STATS=1: where its time goes, in its log)
[[ -n ${NOT_PROF:-} ]] && sed -i "s| not > /tmp/not.log| NOT_PROF=$NOT_PROF not > /tmp/not.log|" "$work/run.sh"   # (NOT_PROF=1: per-call times, dumped at the program's "not-prof-dump", 0155)
[[ ${NOT_VERBOSE:-} == [12] ]] && sed -i "s| not > /tmp/not.log| not -$( ((NOT_VERBOSE == 2)) && echo vv || echo v) > /tmp/not.log|" "$work/run.sh"   # (debugging: every call logged; 2: NOT's own drawing too)
sed -i "s|@APPSHOTS@|${APPSHOTS-}|" "$work/run.sh"   # (APPSHOTS=1: the 32-bit apps' pictures in the log, gzip+base64)
sed -i "s|@CHOOSER@|${APPCHOOSER-wait}|" "$work/run.sh"   # (the file chooser answered by "choose" lines; APPCHOOSER= : none, at once)
sed -i "s|@WOWCMDTRACE@|${WOWCMDTRACE:-}|g" "$work/run.sh"   # (WOWCMDTRACE=1: around the 32-bit cmd)
sed -i "s|@WOWTRACE@|${WOWTRACE:-}|g; s|@WOWWINTRACE@|${WOWWINTRACE:-}|g; s|@X86TRACE@|${X86TRACE:--}|g" "$work/run.sh"   # (WOWTRACE=1: NOT verbose around nthello32, 0200)
chmod 755 "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/not=$work/not" "bin/rulswtest=$work/rulswtest" "bin/ntraw.exe=$work/ntraw.exe" "usr/lib/not/peload=$work/peload" "usr/lib/not/not-ppm=$work/not-ppm" "${m2[@]}" >/dev/null
timeout $((180 + ${APPSECS:-0} + ${APPREG:-0} * 900 + ${APPEXTRA:-0})) qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -smp 2 -m ${VMMEM:-512M} -kernel "$kernel" \
  -initrd "$work/root.cpio" -append "ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off" -serial "file:$work/console" -display none -no-reboot -nic user,model=virtio-net-pci,restrict=on ${VMMON:+-monitor unix:$VMMON,server=on,wait=off} \
  </dev/null >/dev/null 2>&1
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
if [[ -n ${APP:-} ]]; then
  if [[ -n ${APPSHOT:-} ]]; then
    mkdir -p "$APPSHOT"
    awk -v d="$APPSHOT" '/^rulsw-app-shot /{f=d "/" substr($0, 16) ".b64"; next} /^rulsw-app-shot-end/{f=""} f{print > f}' "$c"
    for f in "$APPSHOT"/*.b64; do [[ -f $f ]] && base64 -d < "$f" | gunzip > "${f%.b64}" && rm -f -- "$f"; done   # (gzipped in the VM: a whole desktop's picture fits the time)
  fi
  grep -a '^rulsw: \(app\|bg-\)' "$c"     # (its output, and APPBG's and APPPRE's /tmp/bg-*.out)
  grep -a '^rulsw: log: ' "$c" | grep -aiE 'ros:|exception|hard error|fail|denied' | tail -n 30
  [[ -n ${APPLOG:-} ]] && grep -a '^rulsw: log: ' "$c" | sed 's/^rulsw: log: //' > "$APPLOG"   # (APPLOG=FILE: NOT's whole log kept)
  echo "rulswtest: calls NOT lacks:"; grep -a 'not implemented\|declined' "$c" | sed 's/^rulsw: log: //' | sort | uniq -c | sort -rn | head -40
  exit 0
fi
[[ -n ${SHOT:-} ]] && sed -n '/^rulsw-shot-begin$/,/^rulsw-shot-end$/p' "$c" | sed '1d;$d' | base64 -d > "$SHOT"
if [[ -n ${SHOT:-} ]]; then   # (the menu: its window, its File popup open, its Draw popup)
  awk -v o="${SHOT%.ppm}" '/^rulsw-mshot-begin/{n++; f=o (n==1 ? ".menu" : n==2 ? ".popup" : ".draw") ".b64"; next} /^rulsw-mshot-end/{f=""} f{print > f}' "$c"
  for k in menu popup draw; do [[ -f ${SHOT%.ppm}.$k.b64 ]] && base64 -d < "${SHOT%.ppm}.$k.b64" > "${SHOT%.ppm}.$k.ppm"; rm -f -- "${SHOT%.ppm}.$k.b64"; done
fi
grep -a '^rulsw:' "$c"
ok=1
needs=()   # (every pattern: the i386 programs' lines are checked against their 64-bit ones', 0200)
need() { needs+=("$1"); grep -aq "$1" "$c" || { echo "rulswtest: missing: $1"; ok=0; }; }
need '^rulsw: without not: rulsw: PR_RULSW_ENTER: No such device or address$'
need '^rulsw: hello from an NT process$'
need '^rulsw: NtWriteFile status 0, iosb 0 32$'
need '^rulsw: NtClose of a bad handle 0xc0000008$'
grep -aq '^rulsw: log: not: views full' "$c" && { echo "rulswtest: NOT's view table filled (views not let go)"; ok=0; }
need '^rulsw: NtAddBootEntry 0xc0000002$'
need '^rulsw: NtWriteFile of a bad buffer 0xc0000005$'
need '^rulsw: exit 42$'
need '^rulsw: log: not: not implemented: NtAddBootEntry (9)$'
need '^rulsw: ntraw: hello from a PE$'
need '^rulsw: ntraw: TEB ok$'
need '^rulsw: ntraw: PEB in rcx and gs:0x60 ok$'
need '^rulsw: ntraw: image base ok$'
need '^rulsw: ntraw.exe direct exit 7$'
need '^rulsw: peload exit 7$'
need '^rulsw: via peload: ntraw: TEB ok$'
need '^rulsw: relocated exit 7$'
need '^rulsw: relocated: ntraw: image base ok$'
if [[ ${#m2[@]} -gt 0 ]]; then
  need '^rulsw: nthello: hello from kernel32$'
  need '^rulsw: nthello status 3$'
  for m in 'access violation caught, registers kept' 'breakpoint caught' 'RaiseException caught' \
           'thread exit 10' 'deep stack thread exit 0' 'apc to itself ran' 'alertable sleeper exit 11' \
           'apc to a sleeping thread ran' 'suspended thread stays still' 'its context read (rip in its loop)' \
           'context set, resumed, exit 77' 'spinning thread terminated, exit 88' \
           'waiting thread terminated, exit 89' "waiting thread's context read" 'its wait ended, exit 90' \
           'mutex taken again by its owner' 'mutex made again: already exists' \
           'another thread cannot have it, exit 60' 'mutex released twice, a third time not owned' \
           'its owner exited: abandoned' 'semaphore counts, its limit kept' 'wait-all took both' \
           "periodic timer's APCs ran" 'timer signaled when due, stays so' 'signal and wait answered' \
           'pulse released the waiter, left it reset' 'duplicated handle, same event' 'tagged handle bits ignored' \
           'named event opened by name' 'tick count and system time move' \
           'counter mapping agrees with the clock, finer than 1 ms' 'counter mapping moves with the clock' \
           'drives C: and Z:, an NTFS volume, no job' "a file's owner is the token's user" "process times and the clock's adjustment" 'memory status, system times, the process list' 'shutdown parameters kept' "a file's view after its handles closed" 'mapped files the same, or not' 'file information by handle, its index' 'temp file names unique' 'byte-range locks right' 'a lock waits till the range is let go' 'files and sections duplicated' 'done'; do
    need "^rulsw: ntm3: $m\$"
    [[ -n $patched && -f $patched/kernel32.dll ]] && need "^rulsw: patched ntm3: $m\$"
  done
  if [[ $pfeat == "${ROS_SYSTEM32:-}" && -n $pfeat ]]; then need '^rulsw: ntm3: system time in \(ticks\|steps under 1 ms\)$'   # (the one-commit tree's kernel32 is Rainyday's: its patched run checks the steps)
  else need '^rulsw: ntm3: system time in ticks$'; fi     # (ReactOS's own kernel32: the page's ticks)
  for m in 'key made' 'made again: opened, any case' 'values read back (sz, dword, binary, multi, default)' \
           'short buffer: overflow, size told' 'missing value: not found' 'five values enumerated' \
           'key information counts' "found among SOFTWARE's subkeys" 'CurrentControlSet is ControlSet001' "ReactOS's hive: code page 437 in c_437.nls" 'HARDWARE: the system, processor 0' \
           'value deleted' 'key with a subkey: cannot delete' 'key deleted' 'kept key flushed' 'done'; do
    need "^rulsw: ntreg: $m\$"
  done
  need '^rulsw: ntreg status 0$'
  need '^rulsw: ntfind: basic: right$'; need '^rulsw: ntfind: standard: right$'; need '^rulsw: ntfind: dirs hint: right$'; need '^rulsw: ntfind: rename by handle: right (error 0), long path: right (error 0); delete on close: right; groups: right$'; need '^rulsw: ntfind status 0$'; need '^rulsw: ntlate: at base: dpi [0-9]* at .*: right$'; need '^rulsw: ntlate: relocated: dpi [0-9]* at .*: right$'; need '^rulsw: ntlate status 0$'; need '^rulsw: ntunwind: entry chained, handler +80, rbx 1111, rip 2222: right$'; need '^rulsw: ntunwind: growable: added 0, first found, second 0 then found, deleted gone: right$'; need '^rulsw: ntsection: second view 4e4f5453, duplicate.s 4e4f5453, written back 2a: right$'; need '^rulsw: ntsandbox: restricted token primary, job limits 2000: right$'; need '^rulsw: ntsandbox: thread token level 2, after revert 1008: right$'; need '^rulsw: ntsuspend: ntdll read same, child exit 0: right$'; need '^rulsw: region ok, probe 2$'; need '^rulsw: ntfastfail: exit c0000409, handler not run: right$'; need '^rulsw: ntunwind status 0$'; need '^rulsw: ntwinrt: factory 0, foreground ff000000, accent ff0078d7, window ffffffff: right$'; need '^rulsw: ntwinrt status 0$'; need '^rulsw: ntaddr: 20000 turns in [0-9]* ms, all 4 woken, timeout 1/1460, changed 1: right$'; need '^rulsw: ntaddr status 0$'; need '^rulsw: ntlayer: rect 40,40 64x48, left 0000ff, right 00ff00: right$'; need '^rulsw: ntlayer status 0$'
  [[ ${dwcheck:-0} == 1 ]] && need '^rulsw: ntdwrite: families some, arial found, glyph some, advance some, ink some: right$'   # (0236)
  need '^rulsw: dmi: SeaBIOS / QEMU / _SM[3_]* / [1-9][0-9]*$'
  need '^rulsw: ntcb status 0$'
  need '^rulsw: ntmenutext status 0$'; need '^rulsw: ntmenutext: ok$'   # (0154)
  need '^rulsw: ntclip status 0$'; need '^rulsw: ntclip: ok$'   # (0152)
need '^rulsw: ntdirwatch status 0$'; need '^rulsw: ntdirwatch: ok$'   # (NtNotifyChangeDirectoryFile)
need '^rulsw: ntjob status 0$'; need '^rulsw: ntjob: ok$'; need '^rulsw: ntjob: opened by its id, the same process$'   # (job objects: 0195)
if [[ -f ${wowdir:-/nonexistent}/wow64.dll ]]; then   # (with Wine's WoW64 DLLs built: 0200)
  need '^rulsw: ntwow64 status 0$'; need '^rulsw: ntwow64: ok$'
  [[ $wow32 == 1 && -f $ROS_SYSWOW64/cmd.exe ]] && need '^rulsw: cmd64to32 status 7$' && need '^rulsw: cmd32to32 status 6$'   # (a 32-bit program
  #  started by a 64-bit one and by a 32-bit one, its exit status back)
  [[ $wow32 == 1 && -f $ROS_SYSWOW64/notepad.exe ]] && need '^rulsw: notepad32 picture Untitled - Notepad\.ppm: [0-9][0-9]* [0-9][0-9]*$' &&
    need '^rulsw: calc32 picture Calculator\.ppm: [0-9][0-9]* [0-9][0-9]*$'   # (0203: ReactOS's 32-bit notepad and calc, their windows)
  if [[ $wow32 == 1 ]]; then need '^rulsw: nthello32 status 5$'; need '^rulsw: nthello32: hello from 32-bit$'; need '^rulsw: nthello32: thread ok$'; need '^rulsw: nthello32: seh ok$'; need '^rulsw: nthello32: fault seh ok$'; need '^rulsw: nthello32: unwind seh ok$'; need '^rulsw: nthello32: big reserve ok$'; need '^rulsw: nthello32: drives ok$'; if [[ -f $ROS_SYSWOW64/cmd.exe ]]; then need '^rulsw: cmd32 status 0$'; need '^rulsw: cmd32: cmd from 32-bit'; for k in ' status 7' ': class ok' ': window ok' ': create messages ok' ': message ok' ': extra bytes ok' ': text ok' ': message loop ok' ': dc attributes ok' ': paint ok' ': asking' ': cbt hook ok' ': getmessage hook ok' ': send callback ok' ': painted' ': handle structures ok' ': props ok' ': enumprops ok' ': messagebox ok' ': destroyed' ' ppm 200 100 red ff0000'; do need "^rulsw: ntwin32$k$"; done; fi; fi
fi
  need '^rulsw: nttoolbar status 0$'; need '^rulsw: nttoolbar: ok$'   # (0154: toolbar labels, comctl32's system32 one)
  need '^rulsw: ntwin status 0$'
  need "^rulsw: ntwin: the host's title followed SetWindowText$"
  need '^rulsw: ntwin: an ANSI dialog'"'"'s text right$'
  need '^rulsw: ntwin: enumprops 1 3 heap 1$'   # (0226: NtUserBuildPropList's sizes in bytes, system properties left out)
  for m in 'class registered' 'window made' 'WM_NCCREATE and WM_CREATE, with its parameter' 'IsWindow' 'its text' \
           'its rectangle' 'its client area, inside the frame and caption' 'its extra bytes and style' 'its procedure' \
           'SendMessage' 'PostMessage, PeekMessage, DispatchMessage' 'DeferWindowPos' 'FindWindowEx, PostThreadMessage' "window's ids, display mode, own process opened" 'GetGuiResources' 'WM_SIZE at first showing, parents painted first' 'clipboard right' 'clipboard bitmaps right' 'clipboard rendered by another thread' 'context help id kept' 'keyboard state read and set' 'class longs set' 'keyboard layout right' 'gui thread info, cursor info right' 'caret drawn as its bitmap' 'CreateWindowExA'"'"'s title whole' 'key names, keyboard type, display devices right' 'ScrollBar control' 'destroyed' 'local class beside a global one' 'hot keys registered' 'class menu name and atom set, unregistered' 'done' 'focus set to itself again: nothing sent' 'GetComboBoxInfo' "caret's window destroyed with its parent" 'a long text at creation kept whole'; do
    need "^rulsw: ntwin: $m\$"
  done
  need '^rulsw: ntpaint status 0$'
  need '^rulsw: ntpaint: SetBitmapBits, GetBitmapBits right$'
  need "^rulsw: ntpaint: PAINTSTRUCT's hdc BeginPaint's$"
  need '^rulsw: ntpaint: RoundRect, GradientFill, MaskBlt, map mode and arc direction right$'
  need '^rulsw: ntpaint: text into a DIB section there at once$'
  need '^rulsw: ntpaint: queue status, font smoothing, console window right$'
  need '^rulsw: ntpaint: a posted WM_QUIT ends GetMessage right$'   # (Far's window thread, 0225)
  for m in 'window visible' 'WM_PAINT and WM_ERASEBKGND once each' 'painted, so no second WM_PAINT' \
           'the background white, the rectangle red, its edges exact' 'invalidated: WM_PAINT again through the message loop' \
           'memory DCs, BitBlt, StretchDIBits, monochrome bitmaps right' 'lines, rectangles, ellipses, polygons, DSTINVERT right' \
           'DIB sections shared both ways' 'GetDIBits right' "V4 headers' masks right" 'GetClassName, hooks right' 'cross-thread sends right' 'send callbacks right' 'send timeout right' 'children clipped right' 'hooks called right' 'alpha right' 'cbt refusing right' 'regions right' 'savedc right' 'dcx right' 'cbt moved right' 'palette right' 'pattern colours right' 'DIB section alpha kept' 'a selected bitmap deleted lives till let go' 'BeginPaint clipped to the update area' 'the screen read composed' 'shell window, desktop paint, window region, minimized metrics right' 'icon spacing fits two title lines' 'monitors enumerated, task manager window kept' 'window region kept, hit tests keep to it' 'children painted after a parent that covers them' 'transparent children painted over by their parent' 'done'; do
    need "^rulsw: ntpaint: $m\$"
  done
  need '^rulsw: ppm P6 200 150 255 $'
  need '^rulsw: ppm white ffffff$'
  need '^rulsw: ppm red ff0000$'
  need '^rulsw: nttext status 0$'
  need '^rulsw: ntpath: ok 15$'
  need '^rulsw: nthost: ok$'
  need '^rulsw: nttext: Verdana drawn by Arial$'
  need '^rulsw: ntinput status 0$'
  for m in 'down 46 38 focus yes capture yes' 'up 46 38 capture released' 'keydown 41' 'char a' 'moved 54 52' \
           'down through the glass' 'moved 74 62' \
           'size 0 292 174' 'size 0 312 194' 'size 0 292 154' 'moved 104 142' 'workarea 0 0 1024 728' 'menu font Tahoma -11' \
           'cursor 33 44' 'maximized within the work area yes' 'wheel 120' 'dblclk 46 38' 'timers set, the thread.s has an ID' 'timer 7 three times, killed' 'timer procedure called' 'activateapp 1' 'activate 1' 'setfocus' 'activate 0' 'activateapp 0' \
           'killfocus' 'close' 'destroy' 'done'; do
    need "^rulsw: ntinput: $m\$"
  done
  grep -aq '^rulsw: ntinput: the glass clicked' "$c" && { echo "rulswtest: the HTTRANSPARENT child took a click"; ok=0; }
  need '^rulsw: ntinput: keyboard hook took Z$'
  need '^rulsw: ntinput: low-level keyboard hook took Q$'
  need '^rulsw: ntinput: low-level mouse hook saw a down at [0-9]* [0-9]*$'
  need '^rulsw: ntinput: char c$'
  need '^rulsw: ntinput: noact asked, top itself$'
  need '^rulsw: ntinput: noact down, posted first, active main$'
  need '^rulsw: ntinput: noact left$'
  need '^rulsw: ntinput: input language 4070407 charset 0, now 4070407, 2 layouts (4090409 4070407), name 00000407$'   # (the host's layouts: BKM_LAYOUT)
  need '^rulsw: ntinput: keymap: z 5a, @ 651, u-umlaut ba, scan 15 vk 5a, vk Z scan 15, vk Z char 5a, oem1 1 fc, shifted 1 dc, AltGr+Q 1 40$'
  need '^rulsw: ntinput: keymap: z 5a, @ 132, u-umlaut ffff, scan 15 vk 59, vk Z scan 2c, vk Z char 5a, oem1 1 3b, shifted 1 3a, AltGr+Q 0 0$'   # (US English's again)
  need '^rulsw: ntxproc: server copydata 42 5 hello$'
  need '^rulsw: ntxproc: cross-process sends right$'
  if [[ -f $fonts/SourceSansPro-Regular.ttf ]]; then    # (0103: a program's own font, from its file and from memory)
    sz=$(stat -c %s "$fonts/SourceSansPro-Regular.ttf")
    need '^rulsw: ntfonts status 0$'; need '^rulsw: ntfonts: AddFontResourceEx 1$'
    for k in file memory; do
      need "^rulsw: ntfonts: $k: face of $sz bytes, enumerated 1\$"; need "^rulsw: ntfonts: $k: drawn, ink yes, unlike Tahoma's 1\$"
    done
    need '^rulsw: ntfonts: file: resource info 1: 1 LOGFONTs, the first Source Sans Pro weight 400; title 1: Source Sans Pro$'
    need '^rulsw: ntfonts: RemoveFontResourceEx 1$'; need '^rulsw: ntfonts: AddFontMemResourceEx a handle, 1 faces'
    need '^rulsw: ntfonts: RemoveFontMemResourceEx 1$'; need '^rulsw: ntfonts: done$'
    [[ $(grep -a '^rulsw: ntfonts: \(before\|removed\): face of [0-9]* bytes, enumerated 0$' "$c" | grep -vc " $sz bytes") == 3 ]] ||
      { echo "rulswtest: missing: ntfonts' font not there before added, gone when removed"; ok=0; }
  fi
  need '^rulsw: ntgpu: device right (the helper started, messages both ways, memory shared as a section)$'   # (0120: \\.\NotGpu)
  need '^rulsw: ntgl status 0$'; need '^rulsw: ntgl: pixel format [1-9][0-9]*, set 1, context made, current 1$'   # (0104: GL)
  need '^rulsw: ntgl: back buffer at the middle 255,0,0$'; need '^rulsw: ntgl: window at the middle 0000ff, at a corner ff0000$'
  need '^rulsw: ntaudio status 0$'; need '^rulsw: ntaudio: 1 wave out, 1 mixer$'; need '^rulsw: ntaudio: mixer "Master Volume", 2 controls, volume set 0x8000 read 0x8000$'
  need '^rulsw: ntaudio: 3 buffers done, position 13230 samples$'; need '^rulsw: ntaudio: waveOutClose 0$'; need '^rulsw: audio: volume 32768 32768 mute 0$'
  for k in tone PlaySound; do    # (0101: the samples the helper took, as the program gave them)
    l=$(grep -a "^rulsw: ntaudio: $k" "$c" | head -1); n=$(echo "$l" | sed -n 's/.* \([0-9]*\) bytes, hash \([0-9a-f]*\)$/\1 bytes, hash \2/p')
    [[ -n $n ]] && grep -aq "^rulsw: audio: close .*, $n\$" "$c" || { echo "rulswtest: missing: not-audio's record of ntaudio's $k ($n)"; ok=0; }
  done
  need '^rulsw: ntaudio: PlaySound 1,'
  [[ $tlstest == 1 && ${PATCHED_NTDLL:-1} == 1 && -f $pfeat/ntdll.dll ]] && { need '^rulsw: nttls status 0$'; need '^rulsw: nttls: static TLS of a DLL loaded later right$'; }   # (0128: the patched ntdll's)
  need '^rulsw: ntwasapi status 0$'; need '^rulsw: ntwasapi: render default 0, 1 render endpoints, capture default 0x80070490$'   # (0124)
  need '^rulsw: ntwasapi: "NOT Speakers"$'; need '^rulsw: ntwasapi: 48000 Hz, 2 channels, 32 bits, initialized 0, buffer 4800 frames$'
  need '^rulsw: ntwasapi drained 1, position 24000 of 24000 frames (frequency 48000), stopped 0$'; need '^rulsw: ntwasapi endpoint volume set 0.25 read 0.25$'
  n=$(grep -a '^rulsw: ntwasapi tone' "$c" | sed -n 's/.* \([0-9]*\) bytes, hash \([0-9a-f]*\)$/\1 bytes, hash \2/p')
  [[ -n $n ]] && grep -aq "^rulsw: ntwasapi: audio: close .*: 48000 Hz, 2 channels, 32 bits float, $n\$" "$c" || { echo "rulswtest: missing: not-audio's record of ntwasapi's tone ($n)"; ok=0; }
  [[ -f $pfeat/winmm.dll ]] && need '^rulsw: ntaudio: DirectSound played 0, cursor moved 1, stopped 1$'   # (0009's winmm)
  [[ -f $pfeat/winmm.dll ]] && need '^rulsw: ntaudio: DirectSound took its time 1$'   # (0141: not-audio's file backend paced)
  need '^rulsw: ntwaitbench: round trip [0-9.]* us, wait [0-9.]* us$'; need '^rulsw: ntwaitbench: call [0-9.]* us$'     # (0085: the waits work; their times said)
  need '^rulsw: ntpipe: anonymous pipe right'
  need '^rulsw: ntpipe: message pipe right'
  need '^rulsw: ntpipe: overlapped right'
  need '^rulsw: ntpipe: lpc port right'
  need '^rulsw: ntpipe: cancel and flush right'
  need '^rulsw: ntpipe: token right'
  need '^rulsw: ntpipe: first thread gone, the other one served'
  need '^rulsw: ntpipe: another process.s memory and a thread in it'
  need '^rulsw: ntpipe: completion port right'
  need '^rulsw: ntpipe: pipe handle waited on'
  need '^rulsw: ntpipe: child: two words inherited'
  need '^rulsw: ntpipe: process made, waited, its status'
  need '^rulsw: ntpipe: disk space, unique ids'
  need '^rulsw: ntpipe: logical processors right$'
  need '^rulsw: ntpipe: thread fp state right$'
  need '^rulsw: ntpipe: command line split right$'
  need '^rulsw: ntpipe: attribute list.s process made$'
  need '^rulsw: ntpipe: own process.s real handle right$'
  need '^rulsw: ntpipe: handles inherited, the pipe.s end at the child.s exit'
  need '^rulsw: ntpipe: SMBIOS read'
  need '^rulsw: ntsock: tcp right'
  need '^rulsw: ntsock: select and non-blocking right'
  need '^rulsw: ntsock: refused right'
  need '^rulsw: ntsock: udp right'
  need '^rulsw: ntsock: event select right'
  need '^rulsw: ntsock: async select right'
  [[ -n $pfeat ]] && need '^rulsw: ntsock: names right'   # (the live CD's ws2_32 garbles getaddrinfo's canonical name: a
  #  patched or one-commit tree's is right)
  need '^rulsw: ntxproc: server done, its text from the client$'
  need '^rulsw: ntinput: char b$'
  need '^rulsw: ntinput: mouse hook saw a click at 50 [0-9]*, hit 1$'
  grep -aq '^rulsw: ntinput: char z' "$c" && { echo "rulswtest: the keyboard hook's Z came through"; ok=0; }
  grep -aq '^rulsw: ntinput: char q' "$c" && { echo "rulswtest: the low-level hook's Q came through"; ok=0; }
  need '^rulsw: log: not-ppm: warp 33 44$'
  need '^rulsw: log: not-ppm: shape Shaped in NOT [0-9]* 0,0-100,80$'
  need '^rulsw: log: not-ppm: shape Shaped in NOT 0 0,0-0,0$'
  need '^rulsw: ntinput: cursor loaded, the class.s it, shared yes$'
  need '^rulsw: log: not-ppm: cursor Input in NOT xterm$'
  need '^rulsw: log: not-ppm: cursor Input in NOT bottom_right_corner$'
  need '^rulsw: ntmenu status 0$'
  for m in 'client ffffff' 'model ok' 'check was 8, enable was 1' 'menu set' 'bar made the client smaller' 'command 101' 'initpopup 1' \
           'command 301' 'command 102' 'tracked 501' 'sysinitpopup 7, restore grayed' 'syscommand f010' 'moved' 'destroy' 'done'; do
    need "^rulsw: ntmenu: $m\$"
  done
  for m in 'enterloop 1' 'exitloop 1' 'menuselect 0 flags 8090' 'menuselect 0 flags 90' 'menuselect closed' 'initpopup 4'; do
    need "^rulsw: ntmenu: $m\$"                                         # (0091: the loop's messages, Alt alone, F10)
  done
  for m in 'measure 601 data 1234' 'measure 604 data 0' 'drawitem 601 state 0 size [0-9]* 24, its menu' 'drawitem 601 state 1 size [0-9]* 24, its menu' \
           'drawitem 604 state 0 size 14 14, its menu' 'enteridle 2 a popup'; do
    need "^rulsw: ntmenu: $m\$"                                         # (0094: owner-drawn and bitmap items, WM_ENTERIDLE)
  done
  for m in green red blue magenta; do need "^rulsw: menu picture $m seen\$"; done
  [ "$(grep -ac '^rulsw: ntmenu: syscommand f100$' "$c")" -ge 3 ] || { echo "rulswtest: Alt alone and F10 did not open the bar"; ok=0; }   # (and Alt+Space's)
  need '^rulsw: ntdlg status 0$'
  for m in 'device open' 'other code refused 1' '1 result 0 bytes [0-9]* Z:\\var\\lib\\not\\machine.reg' '2 result 1 bytes 0' \
           '3 result 0 bytes [0-9]* Z:\\var\\lib\\not\\machine.reg C:\\ReactOS\\system32\\ntdll.dll' '4 result 2 bytes 0' 'done'; do
    need "^rulsw: ntdlg: $m\$"
  done
  need '^rulsw: log: not-ppm: file dialog open flags 2 filter 2: "Pick" "/usr/lib/not/c/ReactOS" "" "Text (\*.txt)" "\*.txt" "All" "\*.\*"$'
  need '^rulsw: log: not-ppm: file dialog save flags 4 filter 0: "" "/usr/lib/not/c/ReactOS/system32" "notes.txt"$'
  need '^rulsw: ntinput: size 2 [0-9]* [0-9]*$'
  need '^rulsw: ntinput: size 1 0 0$'
  [ "$(grep -ac '^rulsw: ntinput: size 2 ' "$c")" -ge 2 ] && [ "$(grep -ac '^rulsw: ntinput: size 0 292 154$' "$c")" -ge 2 ] \
    || { echo "rulswtest: the caption's double clicks did not maximize and restore"; ok=0; }
  for n in 2 0 1; do need "^rulsw: log: not-ppm: state Input in NOT $n\$"; done
  need '^rulsw: frame: edge d4d0c8 ffffff 404040; caption 0a246a; close button ffffff d4d0c8$'
  need '^rulsw: frame: title pixels white$'
  for m in '1 paint' 'red pixels: many inside the box, 0 outside' 'opaque rectangle ff0000 ff0000' 'big text: drawn' 'font families right' 'disabled text right' 'done'; do
    need "^rulsw: nttext: $m\$"
  done
  for m in 'nested callbacks: 5! = 120, five deep' 'nonvolatile registers kept' "a callback's own return: its status" \
           'fifty in a row' 'no callback: NtCallbackReturn refused' 'done'; do
    need "^rulsw: ntcb: $m\$"
  done
  for a in "hostname.exe" "sort.exe < t.txt" "find.exe an t.txt" "tree.com /f" "attrib.exe t.txt" "where.exe sort.exe" "xcopy.exe t.txt sub" "reg.exe query HKLM\\\\\\\\Software" "cmd.exe"; do
    need "^rulsw: app $a: status 0\$"
  done
  need '^rulsw: app fc.exe t.txt u.txt: status 1$'
  need '^rulsw: app fc.exe> apricot'
  need '^rulsw: app fc.exe> FC: File t.txt and u.txt are different'
  need '^rulsw: app xcopy.exe> 1 file(s) copied'
  need '^rulsw: app reg.exe> HKEY_LOCAL_MACHINE\\Software\\Microsoft'
  need '^rulsw: app cmd.exe> *1 file(s) copied'
  need '^rulsw: app cmd.exe> w.txt -> x.txt'
  need '^rulsw: app cmd.exe> banana'
  for m in '\[1\]apple' '\[2\]banana' '\[3\]pear' '\[1\]pear' '\[3\]apple' 'rainyday' 'started' 'got rainyday'; do    # (cmd's pipes, redirections: programs it starts)
    need "^rulsw: app cmd programs> $m"
  done
  [[ $(grep -ac '^rulsw: app cmd.exe> x.txt' "$c") == 1 ]] || { echo "rulswtest: cmd's del"; ok=0; }   # (dir: x.txt once, then gone)
  need '^rulsw: app hostname.exe> rainyday'
  need '^rulsw: app whoami> rainyday.administrator *S-1-5-21-[0-9]*-[0-9]*-[0-9]*-500'   # (GetUserName: lsass's SAM, the token's SID)
  [[ $(grep -a '^rulsw: app sort.exe> ' "$c" | tr -d '\r' | sed 's/.*> //' | tr '\n' ' ') == 'apple banana pear ' ]] || { echo "rulswtest: sort's order"; ok=0; }
  need '^rulsw: app find.exe> banana'
  [[ -n $pfeat ]] && need '^rulsw: app ping> Reply from 127.0.0.1: bytes=32 time.*TTL=64'     # (ICMP: \\Device\\Ip, iphlpapi patched: 0004;
  #  the live CD's: bytes=20 TTL=3)
  [[ -z $pfeat ]] && need '^rulsw: app ping> Reply from 127.0.0.1: '
  need '^rulsw: app ping unreachable> Reply from 10.9.9.9: Destination network unreachable'       # (an error told as a reply's status)
  need '^rulsw: app ping no-arp> Reply from 10.0.2.15: Destination host unreachable'      # (the kernel's ARP failure, 0093)
  need '^rulsw: app ipconfig.exe> Ethernet Adapter: eth0$'           # (iphlpapi's TDI queries, the adapters' keys: 0091)
  need '^rulsw: app ipconfig.exe> .IPv4 Address[. ]*: 10.0.2.15$'
  need '^rulsw: app ipconfig.exe> .Default Gateway[. ]*: 10.0.2.2$'
  need '^rulsw: app route.exe print: status 0$'
  need '^rulsw: app route.exe> 0x2 .*52 54 00 12 34 56 .*\(eth0 (Linux\|Network controller (1af4:1000)\|Virtio\)'   # (its device's name: the virtio function's once Rainyday links the NIC to it, 0105)
  need '^rulsw: app route.exe> *0.0.0.0 *0.0.0.0 *10.0.2.2 *10.0.2.15 '
  need '^rulsw: app netstat.exe> *TCP *0.0.0.0:7777 *0.0.0.0:0 *LISTENING'
  need '^rulsw: app arp.exe> *10.0.2.2 *52-55-0a-00-02-02 *dynamic'
  for w in "a console, the terminal's size and cursor right" "written, read back with its attribute right" \
           "filled, a block written and read right" "scrolled right" "title right" \
           "keys right (a letter, an arrow, F1), the input waited on" "a line read right (echoed, backspace taken)"; do
    need "^rulsw: app ntcon: $w"
  done
  need '^rulsw: app ntcon: a second screen buffer right'                 # (CreateConsoleScreenBuffer, shown, back)
  need '^rulsw: app ntcon: a buffer taller than the window right'       # (SetConsoleScreenBufferSize, SetConsoleWindowInfo: 0091)
  need '^rulsw: app ntcon: process groups right'                         # (GenerateConsoleCtrlEvent's group)
  need '^rulsw: app ntcon: close event right'                            # (the terminal hung up: CTRL_CLOSE_EVENT)
  need '^rulsw: app ntcon close: status [0-9]'
  need '^rulsw: shut ntcon: shutdown event right'                        # (NOT's SIGTERM: CTRL_SHUTDOWN_EVENT)
  need '^rulsw: not gone after TERM'
  need '^rulsw: app ntcon screen> .*second-buf'
  need '^rulsw: app ntcon: Ctrl+C handler ran right'                    # (kernel32's control routine on a new thread)
  need "^rulsw: app ntcon: GenerateConsoleCtrlEvent's Ctrl+Break handled right"
  need '^rulsw: app ntcon: status 58$'                                   # (no handler: ExitProcess(CONTROL_C_EXIT))
  need '^rulsw: app telnet> .*hi-42'                                     # (ReactOS's telnet in NOT's console)
  [[ -n ${BBTELNETD:-} ]] && need '^rulsw: app telnetd> .*td-42'          # (and against busybox's telnetd)
  if [[ -f $pfeat/ftp.exe ]]; then   # (ftp patched, 0005: its buffers)
    need '^rulsw: app ftp> -rw-r--r-- .* hello.txt'
    need '^rulsw: app ftp got> hello-from-ftpd'
  fi
  need '^rulsw: app tree.com> Folder PATH Listing'
  LC_ALL=C grep -aq '^rulsw: app tree.com> ....sub' "$c" || { echo "rulswtest: tree's OEM bytes"; ok=0; }   # (to a file: OEM's 4 bytes, as Windows)
  need '^└───sub'                                    # (to the terminal: drawn)
  need '^rulsw: app tree.com>             b.txt'
  need '^rulsw: app attrib.exe> .*Z:\\tmp\\w\\t.txt'
  need '^rulsw: app where.exe> C:\\ReactOS\\system32\\sort.exe'
  need '^rulsw: saved: kept 1 volatile 0 deleted 0$'
  need '^rulsw: saved: "Note"="kept \\"quoted\\" \\x00e9"$'

  if [[ -n $patched && -f $patched/kernel32.dll ]]; then
    need '^rulsw: patched ntm3 status 0$'
    need '^rulsw: patched ntm3: system time in steps under 1 ms$'   # (Rainyday's: the counter)
  else
    echo "rulswtest: patched kernel32 not built (tools/ros-build.sh): its run skipped"
  fi
  need '^rulsw: ntm3 status 0$'
  need '^rulsw: ntm3 crash status 5$'
  grep -aq '^rulsw: ntm3: still here' "$c" && { echo "rulswtest: the crash went on"; ok=0; }
  grep -a '^rulsw: log: ros: .*Failed' "$c" && { echo "rulswtest: ReactOS reports a failure"; ok=0; }
fi
grep -a '^rulsw: log: not: not implemented' "$c" | grep -v 'NtAddBootEntry (9)$' && { echo "rulswtest: calls not implemented"; ok=0; }
need '^RULSW-DONE'
grep -aq 'NtTerminateProcess returned' "$c" && { echo "rulswtest: NtTerminateProcess returned"; ok=0; }
if [[ " ${x86:-} " == *" ntcon "* ]]; then   # (0225: the 32-bit console's, as the 64-bit one's but its close)
  for w in "a console, the terminal's size and cursor right" "written, read back with its attribute right" \
           "filled, a block written and read right" "scrolled right" "title right" "a second screen buffer right" \
           "a buffer taller than the window right" "keys right (a letter, an arrow, F1), the input waited on" \
           "a line read right (echoed, backspace taken)" "process groups right" "Ctrl+C handler ran right" \
           "GenerateConsoleCtrlEvent's Ctrl+Break handled right" "status 58$"; do
    need "^rulsw: x86 app ntcon: $w"
  done
fi
x86gaps=(                              # (0200: the i386 runs' known gaps, reported, not failed; each one out once fixed)
)
for p in ${x86:-}; do                  # (0200: each i386 program's lines as its 64-bit one's, 'rulsw: x86 ')
  for pat in "${needs[@]}"; do
    [[ $pat == "^rulsw: $p "* || $pat == "^rulsw: $p:"* ]] || continue
    x="^rulsw: x86 ${pat#^rulsw: }" gap=0
    for g in "${x86gaps[@]}"; do [[ ${pat#^rulsw: } == "$g"* ]] && gap=1; done
    if [[ $gap == 1 ]]; then
      grep -aq "$x" "$c" && echo "rulswtest: x86 known gap now passes: $x" || echo "rulswtest: x86 known gap: $x"
    else
      need "$x"
    fi
  done
done
[[ $ok == 1 ]] && echo "rulswtest: PASS" || { echo "rulswtest: FAILED"; exit 1; }
