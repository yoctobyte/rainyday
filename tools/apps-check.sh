#!/usr/bin/env bash
# NOT's everyday-apps acceptance set (ticket 0106): each program of tools/apps.list (fetched by tools/apps-fetch.sh,
# never shipped) run in rulswtest's APP mode, one VM each (the lock taken for each), with a file of user/apps/ to
# open. Checked: no unhandled exception, the program still running at the end (a GUI program) or its exit status
# (a console one), its window by title, and what each program shows (7-Zip: the archive it made and listed;
# SumatraPDF, JPEGView: the file's red, and blue, in the window; mpg123: the MP3's tones in what it played, 0132;
# sumatrapdf-print: SumatraPDF's printing, the PDF NOT made rendered and checked, 0137). ReactOS's COM DLLs are
# registered first (APPREG: as installed; WIC for JPEGView).
# Services run (APPSTART), as on Windows: COM waits for the service manager when a class is not in-process.
# The windows' pictures are kept in CACHE/shot/NAME.
#   tools/apps-check.sh KERNEL BUSYBOX [NAME...]     (default all, and sumatrapdf-print: NAME-print, NAME's program printing;
#   dos, win16, win16gui, win16exec: tools/dos-check.sh's and win16-check.sh's, 0218: win16 ones with ROS_SYSWOW64 and WOW32;
#   WIN16_EXE, WIN16_GUI_EXE, WIN16_EXEC_EXE: their programs prebuilt, else Open Watcom's)
#   APPS_CACHE=dir (default /scratch/rainyday/us/apps); APPS_SHOT=dir: the pictures and logs there, not CACHE/shot (jobs at once); APPS_SECS=N: each program's time; APPS_PART=i/n: every n-th name from the i-th; APPS_TRACE=1: NOT's call log (verbose) in its not.log (2: from
#   APPS_PRE=cmd: a shell command run first in each program's guest script (export QT_DEBUG_PLUGINS=1, say: debugging)
#   the program's own steps before it on, an installer's say); ROS_SYSTEM32 as rulswtest's (default the ISO's)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
kernel=$1 bb=$2; shift 2
cache=${APPS_CACHE:-/scratch/rainyday/us/apps}
fetch=(); for n in "$@"; do case $n in dos|win16|win16gui|win16exec) ;; *) fetch+=("${n%-*}") ;; esac; done   # (0218's: no fetch)
fetched=$("$here/apps-fetch.sh" "$cache" "${fetch[@]}" 2>&1) || { printf '%s\n' "$fetched" | tail -3; echo "apps-check: FAILED: apps-fetch"; exit 1; }
names=("$@")
((${#names[@]})) || { mapfile -t names < <(grep -v '^#' "$here/apps.list" | cut -f1 | grep .)
                     names+=(sumatrapdf-print w64devkit-sh dos)
                     [[ -n ${ROS_SYSWOW64:-} ]] && names+=(win16 win16gui win16exec); }   # (16-bit: otvdm is 32-bit)
if [[ -n ${APPS_PART:-} ]]; then   # (i/n: every n-th name from the i-th: the full set is over 220 minutes, n jobs at once)
  pi=${APPS_PART%/*} pn=${APPS_PART#*/}; part=()
  for k in "${!names[@]}"; do (( k % pn == pi - 1 )) && part+=("${names[k]}"); done; names=("${part[@]}")
fi
failed=()
for name in "${names[@]}"; do
  case $name in   # (0218: a DOS program through DOSBox, Win16 ones through otvdm: their own checks, one VM each)
    dos|win16|win16gui|win16exec)
      l=${APPS_SHOT:-$cache/shot}/$name.log; mkdir -p "$(dirname "$l")"
      case $name in
        dos) "$here/dos-check.sh" "$kernel" "$bb" > "$l" 2>&1 ;;
        win16) "$here/win16-check.sh" "$kernel" "$bb" > "$l" 2>&1 ;;
        win16gui) WIN16_GUI=1 WIN16_EXE=${WIN16_GUI_EXE:-} "$here/win16-check.sh" "$kernel" "$bb" > "$l" 2>&1 ;;
        win16exec) WIN16_EXEC=1 WIN16_EXE=${WIN16_EXEC_EXE:-} "$here/win16-check.sh" "$kernel" "$bb" > "$l" 2>&1 ;;
      esac
      if (($?)); then failed+=("$name"); echo "apps-check: $name: FAIL: $(grep -a 'missing\|FAILED' "$l" | head -3 | tr '\n' ';')"
      else echo "apps-check: $name: PASS"; fi
      continue ;;
  esac
  dir=$cache/x/${name%-*}   # (NAME-WHAT: NAME's program again, another way: -print printing, 0137)
  w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-apps.XXXXXX")
  tar -C "$dir" --exclude=.done --format=ustar -cf "$w/app.tar" .   # (ustar: busybox tar reads its long paths)
  # its DLLs: what its programs and DLLs import (delay-loaded too) that it does not carry itself
  dlls=$(cd "$dir" && for f in $(find . -maxdepth 2 -iname '*.exe' -o -maxdepth 2 -iname '*.dll'); do
           x86_64-w64-mingw32-objdump -p "$f" 2>/dev/null | sed -n 's/.*DLL Name: //p'; "$here/pe-delay-imports.py" "$f"
         done | tr 'A-Z' 'a-z' | sort -u | while read -r d; do find . -maxdepth 2 -iname "$d" | grep -q . || echo "$d"; done | tr '\n' ' ')
  pre="mkdir -p ../../apps/$name && tar -C ../../apps/$name -xf /tmp/app.tar && { chmod +x ../../apps/$name/*.exe ../../apps/$name/*.EXE 2>/dev/null; true; } && cp /tmp/hello.txt /tmp/hello2.txt /tmp/hello.pdf /tmp/redblue.jxl /tmp/redblue.com ../../apps/${APPS_PRE:+ && $APPS_PRE}"   # (APPS_PRE after the program is unpacked: it may start it once)
  [[ ${APPS_TRACE:-0} == 2 ]] && pre+=" && kill -USR1 \$(pidof not)"   # (APPS_TRACE=2: from its own steps on)
  [[ -n ${APPS_GFLAGS:-} ]] && pre+=" && export NOT_GFLAG32=$APPS_GFLAGS"   # (APPS_GFLAGS=0xF0: 32-bit ntdll's heap checks, its PEB's NtGlobalFlag)
  pre0=$pre                             # (the steps before the entry's own: gl's Mesa goes in after them, 0232)
  status=137 title= out=() secs=45 colours= mem=1G reg=1 extra=0 post=true print=0 gl=0 winver= appenv=     # (137: killed at the end, still running: a GUI program's)
  case $name in
    putty)      app='putty.exe' title='PuTTY Configuration' ;;
    putty32)    app='putty.exe' title='PuTTY Configuration' ;;   # (the 32-bit build: WoW64, its DLLs syswow64's, 0203)
    doublecmd|doublecmd32) app='doublecmd.exe' title='Double Commander [0-9]*' mem=2G secs=90 ;;   # (Free Pascal's LCL, its own Win32 widgets: a two-panel file manager)
    far|far32)  # (Far Manager's viewer, a full-screen console program, on a terminal (ptyrun's): NOT's console, its
                #  screen buffer drawn there; F10 leaves it)
                pre+=" && printf 'wait Second line\nsleep 5000\nsend \\\\e[21~\nsleep 20000\nkill\n' > /tmp/far.in && { (i=0; while [ \$i -lt 600 ] && ! grep -q 'Second line' /tmp/far.raw 2>/dev/null; do usleep 100000; i=\$((i+1)); done; sleep 3; cp /tmp/far.raw /tmp/far1.raw; sleep 18; kill -USR2 \$(pidof not)) & timeout -s KILL 90 ptyrun /tmp/far.raw /tmp/far.in 60 ../../apps/$name/Far.exe -v C:/apps/hello.txt > /tmp/bg-far.out 2>&1; echo \"far status \$?\" >> /tmp/bg-far.out; for f in far1 far; do base64 /tmp/\$f.raw 2>/dev/null | sed \"s/^/\$f-raw /\" >> /tmp/bg-far.out; done; }"
                app='Far.exe -?' status=0 reg=0 secs=30 extra=100 mem=2G
                out=('rulsw: bg-far.out> far status 0') ;;
    7zip)       pre+=" && ../../apps/7zip/7z.exe a C:/apps/t.7z C:/apps/hello.txt > /dev/null 2>&1"
                app='7z.exe l C:/apps/t.7z' status=0 out=('rulsw: app> .*hello.txt') ;;   # (listed: the archive made first)
    7zipmsi)    # (an installer: ReactOS's msiexec installs the MSI unattended, then the installed 7z.exe works)
                pre+=" && ./msiexec.exe /i 'C:\\apps\\7zipmsi\\7z2501-x64.msi' /qn 'INSTALLDIR=C:\\apps\\7zi'; echo \"rulsw: app> msiexec status \$?\"; ls ../../apps/7zi | sed 's/^/rulsw: app> installed: /'"
                pre+=" && ../../apps/7zi/7z.exe a C:/apps/t.7z C:/apps/hello.txt > /dev/null 2>&1"
                dlls+=" msiexec.exe msi.dll cabinet.dll"
                app='../7zi/7z.exe l C:/apps/t.7z' status=0 out=('rulsw: app> msiexec status 0' 'rulsw: app> installed: 7z.exe' 'rulsw: app> .*hello.txt') ;;
    7zipinst32) # (a 32-bit installer, silent: /S /D=; the installed 32-bit 7z.exe then makes and lists an archive)
                pre+=" && ../../apps/7zipinst32/7z2501.exe /S '/D=C:\\apps\\7z32' > /tmp/bg-inst.out 2>&1; echo \"rulsw: app> installer status \$?\"; ls ../../apps/7z32 | sed 's/^/rulsw: app> installed: /'"
                pre+=" && ../../apps/7z32/7z.exe a C:/apps/t.7z C:/apps/hello.txt > /dev/null 2>&1"
                dlls+=" oleaut32.dll ole32.dll shell32.dll comctl32.dll"
                app='../7z32/7z.exe l C:/apps/t.7z' status=0 out=('rulsw: app> installer status 0' 'rulsw: app> installed: 7z.exe' 'rulsw: app> .*hello.txt') ;;
    innoinst32) # (an Inno Setup installer, 32-bit, silent: it runs its own setup .tmp, a second 32-bit process; the
                #  installed ISCC.exe, a 32-bit console program, then compiles a small setup of its own)
                pre+=" && timeout -s KILL 240 ../../apps/innoinst32/innosetup-6.4.3.exe /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /NOICONS '/DIR=C:\\apps\\inno32' '/LOG=C:\\apps\\inno-setup.log' > /tmp/bg-inst.out 2>&1; echo \"rulsw: app> installer status \$?\"; head -20 /tmp/bg-inst.out | sed 's/^/rulsw: app> inst: /'; tail -25 ../../apps/inno-setup.log 2>/dev/null | tr -d '\\r' | sed 's/^/rulsw: app> inno log: /'; ls ../../apps/inno32 | sed 's/^/rulsw: app> installed: /'"
                pre+=" && printf '[Setup]\\r\\nAppName=t\\r\\nAppVersion=1\\r\\nDefaultDirName=C:\\\\t\\r\\nOutputDir=C:\\\\apps\\r\\nOutputBaseFilename=tsetup\\r\\n[Files]\\r\\nSource: \"C:\\\\apps\\\\hello.txt\"; DestDir: \"{app}\"\\r\\n' > ../../apps/t.iss"
                dlls+=" comctl32.dll shell32.dll ole32.dll oleaut32.dll version.dll shlwapi.dll imm32.dll comdlg32.dll mpr.dll uxtheme.dll msimg32.dll winspool.drv netapi32.dll winmm.dll shfolder.dll userenv.dll crypt32.dll wintrust.dll wtsapi32.dll dwmapi.dll psapi.dll propsys.dll winhttp.dll wininet.dll urlmon.dll iphlpapi.dll secur32.dll"   # (wtsapi32 onwards: the .tmp's own, unpacked at run time: no import scan sees them)
                app='../inno32/ISCC.exe C:/apps/t.iss' status=0 out=('rulsw: app> installer status 0' 'rulsw: app> installed: ISCC.exe' 'rulsw: app> .*Successful compile') extra=300 ;;   # (the installer killed at 240 s: a hang keeps its log)
    nppinst32)  # (an NSIS installer, 32-bit, silent: /S /D= (last, unquoted); the installed 32-bit Notepad++ opens hello.txt)
                pre+=" && ../../apps/nppinst32/npp.8.7.5.Installer.exe /S '/D=C:\\apps\\npp32' > /tmp/bg-inst.out 2>&1; echo \"rulsw: app> installer status \$?\"; ls ../../apps/npp32 | sed 's/^/rulsw: app> installed: /'"
                dlls+=" comctl32.dll shell32.dll ole32.dll oleaut32.dll uxtheme.dll comdlg32.dll msimg32.dll version.dll dbghelp.dll wininet.dll shlwapi.dll imm32.dll"
                app='../npp32/notepad++.exe C:/apps/hello.txt' title='*hello.txt - Notepad++*' out=('rulsw: app> installer status 0' 'rulsw: app> installed: notepad++.exe') extra=60 ;;
    winforms)   # (.NET: wine-mono where ReactOS's mscoree looks, C:\ReactOS\mono\mono-2.0; its mcs, a .NET program,
                #  compiles user/apps/nethello.cs; that WinForms program runs: its window, red, and what it wrote)
                pre+=" && mkdir -p ../mono && mv ../../apps/winforms ../mono/mono-2.0 && mkdir ../../apps/winforms && cp /tmp/nethello.cs ../../apps/"
                pre+=" && { timeout 240 ../mono/mono-2.0/lib/mono/4.5/mcs.exe -target:winexe -r:System.Windows.Forms.dll -r:System.Drawing.dll -out:'C:\\apps\\nethello.exe' 'C:\\apps\\nethello.cs' 2>&1; echo \"mcs status \$?\"; } > /tmp/bg-mcs.out"
                pre+=" && { (i=0; while [ \$i -lt 200 ] && ! grep -q 'nethello: ok' ../../apps/nethello.out 2>/dev/null; do sleep 1; i=\$((i+1)); done; cat ../../apps/nethello.out > /tmp/bg-net.out 2>&1) & }"   # (up to 200 s: the one-commit tree's mcs is slower; was a fixed 115)
                dlls+=" mscoree.dll fusion.dll gdiplus.dll"
                app='../nethello.exe' title='NOT .NET hello' colours=red secs=120 mem=2G reg=0 extra=300   # (no COM registered: not needed; mcs's time)
                out=('rulsw: bg-mcs.out> mcs status 0' 'rulsw: bg-net.out> nethello: ok') ;;
    mpg123|mpg123x86)   # (a sound player, 0132: the MP3 through waveOut (-o win32) first, then WASAPI; not-audio keeps
                #  both streams; tonecheck.sh counts each channel's cycles: 2 s of 440 Hz left, 660 Hz right)
                pre+=" && cp /tmp/tone.mp3 ../../apps/ && { ../../apps/$name/mpg123.exe -q -o win32 'C:\\apps\\tone.mp3' > /tmp/bg-waveout.out 2>&1; echo \"waveout status \$?\" >> /tmp/bg-waveout.out; }"   # (in a file: a console program's terminal takes the console's lines)
                app="mpg123.exe -q -o win32_wasapi 'C:\\apps\\tone.mp3'" status=0 reg=0 secs=40
                post='i=0; while ! grep -q "^close 2" /tmp/audio/audio.log 2>/dev/null && [ $i -lt 10 ]; do sleep 1; i=$((i + 1)); done; sh /tmp/tonecheck.sh /tmp/audio'
                # (the WASAPI stream's close waited for: not-audio's file backend plays at the real pace since 0141,
                #  so it may still be taking the last of it as the program ends)
                out=('rulsw: bg-waveout.out> waveout status 0'
                     'rulsw: bg-post.out> tonecheck: stream [0-9]\{1,9\}: 2\.0[0-9] s, channel 1 8[67][0-9] cycles, channel 2 13[0-4][0-9] cycles, some non-zero$'
                     'rulsw: bg-post.out> tonecheck: stream 2[0-9]\{9\}: 2\.0[0-9] s, channel 1 8[67][0-9] cycles, channel 2 13[0-4][0-9] cycles, some non-zero$') ;;   # (waveOut's stream, then WASAPI's: NOT's mmdevapi's ids from 0x80000000 on)
    curl)       # (an HTTPS download by a real program, 0133: curl for Windows (LibreSSL: curl.se's build has no
                #  Schannel) trusts the Windows certificate store, NOT's crypt32 root store (NOT_CA_FILE's test CA), from
                #  rulswtest's https-srv: 8443's certificate from that CA, 8444's from a rogue one, refused)
                pre+=" && { timeout -s KILL 60 ./regsvr32.exe /s rsaenh.dll; echo \"rsaenh registered \$?\"; } > /tmp/bg-pre.out 2>&1"
                app='bin/curl.exe -sS -o C:/apps/got.txt https://127.0.0.1:8443/' status=0 secs=120
                post='cat ../../apps/got.txt; echo; ../../apps/curl/bin/curl.exe -V | head -1; ../../apps/curl/bin/curl.exe -sS -o NUL https://127.0.0.1:8444/; echo "rogue status $?"'
                dlls+=" regsvr32.exe rsaenh.dll"
                out=('rulsw: bg-pre.out> rsaenh registered 0' 'rulsw: bg-post.out> rainyday https ok 8443'
                     'rulsw: bg-post.out> curl 8\.24\.0 .* LibreSSL/' 'rulsw: bg-post.out> rogue status 60'
                     'rulsw: app https-srv: https-srv: 8443: TLSv1\.[23], .*: GET / HTTP/1\.1$') ;;
    aria2)      # (an HTTPS download through Schannel, 0133: aria2's WinTLS (secur32, ReactOS's schannel over mbedtls),
                #  the same server, CA and rogue port as curl's; schannel checks the certificate itself, as Windows': 0029, 0030)
                pre+=" && { timeout -s KILL 60 ./regsvr32.exe /s rsaenh.dll; echo \"rsaenh registered \$?\"; } > /tmp/bg-pre.out 2>&1"
                app='aria2c.exe -q --allow-overwrite=true -d C:/apps -o got2.txt https://127.0.0.1:8443/' status=0 secs=120
                post='cat ../../apps/got2.txt; echo; ../../apps/aria2/aria2c.exe -q --allow-overwrite=true -d C:/apps -o rogue.txt https://127.0.0.1:8444/; echo "rogue status $?"'
                dlls+=" regsvr32.exe rsaenh.dll schannel.dll mbedtls.dll"
                out=('rulsw: bg-pre.out> rsaenh registered 0' 'rulsw: bg-post.out> rainyday https ok 8443'
                     'rulsw: bg-post.out> rogue status [1-9][0-9]*'
                     "rulsw: log: ros: [0-9]*: \(err:([^)]*) \)\{0,1\}the server's certificate refused: 800b0109"   # (CERT_E_UNTRUSTEDROOT, schannel's own check: 0029)
                     'rulsw: app https-srv: https-srv: 8444: TLSv1\.2, [^ ]*: $'           # (the rogue: no request sent)
                     'rulsw: app https-srv: https-srv: 8443: TLSv1\.[0-3], .*: GET / HTTP/1\.1$') ;;
    notepad3)   app='Notepad3.exe C:/apps/hello.txt' title='*hello.txt*Notepad3*' winver=manifest ;;
    notepad3x86) app='Notepad3.exe C:/apps/hello.txt' title='*hello.txt*Notepad3*' winver=manifest gl=1 ;;   # (Mesa's i386 GL: its Direct2D's wined3d found ReactOS's old opengl32 without its extensions' entries, 0230)   # (Scintilla's Direct2D/GDI editor, its own ini beside it)
    notepadpp)  app='notepad++.exe C:/apps/hello.txt' title='*hello.txt - Notepad++*' ;;   # (its title: the file's whole path, and ' [Administrator]' from Windows 6 on)
    sumatrapdf) app='SumatraPDF-3.5.2-64.exe C:/apps/hello.pdf' title='hello.pdf - SumatraPDF' colours=red ;;
    sumatrapdf-print)   # (a program's printing, 0137: SumatraPDF prints hello.pdf to File Printer, C:\print.prn;
                #  NOT draws the pages as PDF; the PDF rendered here has the file's red and its text)
                app='SumatraPDF-3.5.2-64.exe -print-to "File Printer" -silent C:/apps/hello.pdf' status=0 secs=90
                post='f=/usr/lib/not/c/print.prn; i=0; s=x; while [ $i -lt 30 ]; do t=$(wc -c < $f 2>/dev/null); [ -n "$t" ] && [ "$t" = "$s" ] && [ "$t" -gt 0 ] && break; s=$t; sleep 1; i=$((i + 1)); done; echo "print size $(wc -c < $f)"; head -c 8 $f; echo; echo pdf-begin; base64 $f; echo pdf-end'
                out=('rulsw: bg-post.out> %PDF-1\.4$') print=1 ;;
    jpegview)   app='JPEGView.exe "C:\apps\redblue.jxl"'   # (its own path parsing: backslashes)
                title='redblue.jxl*' colours='red blue' ;;
    # round 3 (12-16, 0152): DirectDraw and Direct3D 9 (DOSBox-X), and a desktop program (WinMerge). gl=1: Mesa's opengl32 (softpipe) in
    #  system32, for Wine's wined3d under their d3d9/d3d11/ddraw (Wine 11.0's: rulswtest's APP closure, 0145)
    dosboxx|dosboxx32)    # (a DOS program's VGA picture through DOSBox-X's SDL 1 on SDL's windib (GDI) driver, its surface output:
                #  redblue.com fills mode 13h half red, half blue; the window titled by the program running)
                app='dosbox-x.exe -nopromptfolder -set "sdl videodriver=windib" -set "sdl output=surface" -c "mount c C:/apps" -c "c:" -c "redblue.com"'
                title='DOSBox-X*REDBLUE*' colours='red blue' mem=2G secs=40 ;;
    dosboxx-ddraw)  # (not in the default set: 0153. DirectDraw: SDL's directx driver; hangs in DirectDraw's set-up)
                app='dosbox-x.exe -nopromptfolder -set "sdl videodriver=directx" -set "sdl output=surface" -c "mount c C:/apps" -c "c:" -c "redblue.com"'
                title='DOSBox-X*REDBLUE*' colours='red blue' gl=1 mem=2G secs=40 dlls+=" ddraw.dll" ;;
    dosboxx-d3d9)   # (not in the default set: 0153. Direct3D 9: DOSBox-X's direct3d output; its DOS side stops before
                #  the first command, the window black)
                app='dosbox-x.exe -nopromptfolder -set "sdl videodriver=windib" -set "sdl output=direct3d" -c "mount c C:/apps" -c "c:" -c "redblue.com"'
                title='DOSBox-X*REDBLUE*' colours='red blue' gl=1 mem=2G secs=40 dlls+=" d3d9.dll" ;;
    audacity|audacity32)    # (wxWidgets and PortAudio: Audacity 3.7 opens tone.mp3 (its own libmpg123), its project
                #  window titled after it; its settings in the program's own Portable Settings: in English, no
                #  file-association question, splash screen or update check at its first run)
                pre+=" && cp /tmp/tone.mp3 ../../apps/ && mkdir -p '../../apps/$name/Portable Settings' && printf 'WantAssociateFiles=0\\nNewPrefsInitialized=1\\nPrefsVersion=3.7.3\\n[Locale]\\nLanguage=en\\n[GUI]\\nShowSplashScreen=0\\n[Update]\\nDefaultUpdatesChecking=0\\nUpdateNoticeShown=1\\n' > '../../apps/$name/Portable Settings/audacity.cfg'"
                #  (its first run's update notice, modal, holds the file back whatever its settings say: its main
                #  window, titled Audacity, is what is checked)
                app='Audacity.exe C:/apps/tone.mp3' title='Audacity' mem=2G secs=90 extra=60 ;;
    vlc|vlc32)  # (Qt 5 and VLC's own audio output: VLC 3.0.21 plays tone.mp3, its window titled after it; no
                #  first-run privacy question, no update notice)
                app="vlc.exe --no-qt-privacy-ask --no-qt-updates-notif file:///C:/apps/tone.mp3"   # (a URL: VLC 3.0 takes a drive path only with a backslash after C:, 0224)
                title='tone.mp3 - VLC media player'
                pre+=" && cp /tmp/tone.mp3 ../../apps/" mem=2G secs=120 extra=60
                [[ $name == vlc ]] && secs=240 ;;   # (the 64-bit one slower: its plugin scan, no plugins.dat, then the stream probe)
    winmerge)   # (a Win32/GDI program: the two files compared, the changed line in its yellow; its frame titled 'WinMerge')
                app='WinMergeU.exe /noprefs C:/apps/hello.txt C:/apps/hello2.txt' title='WinMerge' colours=yellow ;;
    python|python32)    # (a scripting runtime, 0161: CPython 3.12's embeddable build runs user/apps/pyhello.py: files, json,
                #  hashlib (OpenSSL), zlib, lzma, sqlite3, threads, a subprocess, a TCP socket, time; the UCRT's API sets
                #  and Wine's PathCch (api-ms-win-core-path-l1-1-0) from not-winrt)
                #  (run first with its output in a file, as mpg123: a console program's own output goes to its console)
                pre+=" && cp /tmp/pyhello.py ../../apps/ && { timeout -s KILL 200 ../../apps/$name/python.exe C:/apps/pyhello.py > /tmp/bg-py.out 2>&1; echo \"pyhello status \$?\" >> /tmp/bg-py.out; }"
                [[ $name == python32 || $name == python ]] && pre+=" && cp /tmp/pymath.py ../../apps/ && { timeout -s KILL 60 ../../apps/$name/python.exe C:/apps/pymath.py > /tmp/bg-pym.out 2>&1; echo \"pymath status \$?\" >> /tmp/bg-pym.out; }"   # (0200: the i386 C runtime's math, ReactOS patches 0062-0064)
                app='python.exe -V' status=0 reg=0 secs=30 extra=220 mem=2G post='cat ../../apps/pyhello.out'
                out=('rulsw: bg-py.out> pyhello: Python 3\.12\.10 on win32' 'rulsw: bg-py.out> pyhello: ok' 'rulsw: bg-py.out> pyhello status 0'
                     'rulsw: bg-post.out> pyhello: ok')
                [[ $name == python32 || $name == python ]] && out+=('rulsw: bg-pym.out> pymath: all ok') ;;
    w64devkit-sh)   # (w64devkit's own sh.exe, unabashed, kept as sh-unabashed.exe: 64-bit fibers, ReactOS patch 0036, 0162)
                pre+=" && { timeout -s KILL 60 ../../apps/w64devkit-sh/bin/sh-unabashed.exe -c 'echo sh says hi' > /tmp/bg-sh.out 2>&1; echo \"sh status \$?\" >> /tmp/bg-sh.out; }"
                app='bin/make.exe --version' status=0 reg=0 secs=30 extra=80 mem=2G
                out=('rulsw: bg-sh.out> sh says hi' 'rulsw: bg-sh.out> sh status 0') ;;
    teeworlds|teeworlds32)  # (OpenGL from a real program, 0161: Teeworlds 0.7.5, SDL2's window and GL context on Mesa's WGL
                #  (softpipe); its first-run menu drawn by OpenGL alone: white, its text and flags from textures)
                app='teeworlds.exe' title='Teeworlds' colours=white gl=1 mem=2G secs=90 ;;
    w64devkit)  # (a toolchain, 0161: w64devkit's make builds user/apps/cc (gcc for each file; cc1, as, collect2, ld:
                #  processes of their own, through pipes and temporary files), then the program it made runs; in the
                #  pre step with their output in a file, as mpg123's)
                pre+=" && mkdir -p ../../apps/cc && cp /tmp/cc-main.c ../../apps/cc/main.c && cp /tmp/cc-sum.c ../../apps/cc/sum.c && cp /tmp/cc-sum.h ../../apps/cc/sum.h && cp /tmp/cc-Makefile ../../apps/cc/Makefile"
                pre+=" && { timeout -s KILL 400 ../../apps/w64devkit/bin/make.exe -C C:/apps/cc > /tmp/bg-cc.out 2>&1; echo \"make status \$?\" >> /tmp/bg-cc.out; timeout -s KILL 60 ../../apps/cc/cchello.exe >> /tmp/bg-cc.out 2>&1; echo \"cchello status \$?\" >> /tmp/bg-cc.out; }"
                app='bin/make.exe --version' status=0 reg=0 secs=30 extra=460 mem=3G dlls+=" cmd.exe"   # (cmd.exe: make's recipes as batch files, no sh.exe)
                out=('rulsw: bg-cc.out> make status 0'
                     'rulsw: bg-cc.out> cchello: sum to 1000 is 500500; built by gcc 16\.'
                     'rulsw: bg-cc.out> cchello status 0') ;;
    ripgrep)    # (Rust, 0193: ripgrep searches a small tree: Rust's std (NtCreateFile, GetFinalPathNameByHandle,
                #  WaitOnAddress from api-ms-win-core-synch-l1-2-0, ProcessPrng from bcryptprimitives: not-winrt's),
                #  its directory walk on threads of its own)
                pre+=" && mkdir -p ../../apps/rgt/a/b && echo 'one needle here' > ../../apps/rgt/a/x.txt && echo 'no hay' > ../../apps/rgt/a/y.txt && echo 'needle again' > ../../apps/rgt/a/b/z.txt"
                pre+=" && { timeout -s KILL 60 ../../apps/ripgrep/rg.exe -c --sort path needle C:/apps/rgt > /tmp/bg-rg.out 2>&1; echo \"rg status \$?\" >> /tmp/bg-rg.out; }"
                app='rg.exe --version' status=0 reg=0 secs=30 extra=80 mem=2G
                out=('rulsw: bg-rg.out> C:/apps/rgt[/\\]a[/\\]b[/\\]z\.txt:1' 'rulsw: bg-rg.out> C:/apps/rgt[/\\]a[/\\]x\.txt:1'
                     'rulsw: bg-rg.out> rg status 0') ;;
    mingit|mingit32)    # (Git for Windows' MinGit: cmd/git.exe starts mingw*/bin/git.exe (a child, its handles
                #  inherited); a repository made, a file added, a commit, the log read back)
                pre+=" && find ../../apps/$name -iname '*.exe' | xargs chmod +x"   # (its programs below cmd/, mingw*/bin, libexec: the zip has no modes)
                pre+=" && mkdir -p ../../apps/gt && echo hi > ../../apps/gt/a.txt && { export GIT_TEST_DEBUG_UNSAFE_DIRECTORIES=true; G=../../apps/$name/cmd/git.exe; c='-c user.name=t -c user.email=t@example.invalid -c core.autocrlf=false';"
                pre+=" timeout -s KILL 60 \$G -C C:/apps/gt init -q > /tmp/bg-git.out 2>&1 && timeout -s KILL 60 \$G -C C:/apps/gt \$c add a.txt >> /tmp/bg-git.out 2>&1 &&"
                pre+=" timeout -s KILL 60 \$G -C C:/apps/gt \$c commit -q -m first >> /tmp/bg-git.out 2>&1 && timeout -s KILL 60 \$G -C C:/apps/gt --no-pager log --format=%s >> /tmp/bg-git.out 2>&1; echo \"git status \$?\" >> /tmp/bg-git.out; }"
                app='cmd/git.exe --version' status=0 reg=0 secs=30 extra=200 mem=2G
                out=('rulsw: bg-git.out> first' 'rulsw: bg-git.out> git status 0') ;;
    ffmpeg)     # (FFmpeg: a test picture encoded to H.264 in MP4 (x264's threads), a tone to MP3, both probed back)
                pre+=" && chmod +x ../../apps/$name/bin/*.exe"   # (the zip has no modes)
                pre+=" && { F=../../apps/$name/bin; timeout -s KILL 120 \$F/ffmpeg.exe -hide_banner -loglevel error -f lavfi -i testsrc=size=64x48:rate=10 -t 1 -c:v libx264 -pix_fmt yuv420p C:/apps/t.mp4 > /tmp/bg-ff.out 2>&1 &&"
                pre+=" timeout -s KILL 120 \$F/ffmpeg.exe -hide_banner -loglevel error -f lavfi -i sine=frequency=440:duration=1 -c:a libmp3lame C:/apps/t.mp3 >> /tmp/bg-ff.out 2>&1 &&"
                pre+=" timeout -s KILL 60 \$F/ffprobe.exe -v error -count_frames -show_entries stream=codec_name,width,height,nb_read_frames -of csv=p=0 C:/apps/t.mp4 >> /tmp/bg-ff.out 2>&1 &&"
                pre+=" timeout -s KILL 60 \$F/ffprobe.exe -v error -show_entries stream=codec_name,sample_rate -of csv=p=0 C:/apps/t.mp3 >> /tmp/bg-ff.out 2>&1; echo \"ffmpeg status \$?\" >> /tmp/bg-ff.out; }"
                app='bin/ffmpeg.exe -version' status=0 reg=0 secs=30 extra=240 mem=2G
                out=('rulsw: bg-ff.out> h264,64,48,10' 'rulsw: bg-ff.out> mp3,44100' 'rulsw: bg-ff.out> ffmpeg status 0') ;;
    firefox)    # (Firefox headless: its processes (content, GPU, sockets), a page rendered to a PNG; it wants Windows 10; gl=1: its wined3d on Mesa, ReactOS's opengl32 has a NULL extension entry, 0232)
                pre+=" && { timeout -s KILL 60 ./regsvr32.exe /s rsaenh.dll; echo \"rsaenh registered \$?\"; } > /tmp/bg-pre.out 2>&1"   # (reg=1: rsaenh registers through ATL's registrar. crypt32's root store import hashes through rsaenh; unregistered, ReactOS's crypt32 went on with a failed context's garbage hash handle: CryptHashData crashed, 0232)
                pre+=" && mkdir -p ../../apps/fxp"
                pre+=" && { timeout -s KILL 240 ../../apps/$name/firefox.exe --headless --no-remote --profile C:/apps/fxp --screenshot C:/apps/fx.png --window-size=400,300 file:///C:/apps/hello.txt > /tmp/bg-fx.out 2>&1;"
                pre+=" echo \"firefox status \$?\" >> /tmp/bg-fx.out; head -c 8 ../../apps/fx.png | od -An -c | tr -d ' ' >> /tmp/bg-fx.out; }"
                app='firefox.exe --version' status=0 reg=1 secs=30 extra=300 mem=4G winver=manifest gl=1
                dlls+=" dwrite.dll d2d1.dll d3d11.dll dxgi.dll regsvr32.exe rsaenh.dll"   # (loaded at run time, not imported: Wine's not staged, a NULL DirectWrite factory crashed it, 0232)
                out=('rulsw: bg-pre.out> rsaenh registered 0' 'rulsw: bg-fx.out> firefox status 0' 'rulsw: bg-fx.out> .*PNG') ;;
    neovim)     # (Neovim headless: libuv's loop, threads and pipes, LuaJIT; hello.txt's first line deleted, the rest written;
                #  a Lua script's print)
                pre+=" && chmod +x ../../apps/$name/bin/*.exe && echo 'print(6 * 7, vim.fn.has([[win32]]))' > ../../apps/nvlua.lua"
                pre+=" && { N=../../apps/$name/bin/nvim.exe; timeout -s KILL 90 \$N --headless -u NONE -i NONE -c 'normal ggdd' -c 'w! C:/apps/nv.txt' -c 'qa!' C:/apps/hello.txt > /tmp/bg-nv.out 2>&1;"
                pre+=" s=\$?; echo >> /tmp/bg-nv.out; echo \"nvim status \$s\" >> /tmp/bg-nv.out; cat ../../apps/nv.txt >> /tmp/bg-nv.out 2>&1;"
                pre+=" timeout -s KILL 60 \$N --headless -u NONE -i NONE -l C:/apps/nvlua.lua >> /tmp/bg-nv.out 2>&1; }"
                app='bin/nvim.exe --version' status=0 reg=0 secs=30 extra=200 mem=2G
                out=('rulsw: bg-nv.out> nvim status 0' 'rulsw: bg-nv.out> Second line.' 'rulsw: bg-nv.out> 42.1') ;;
    audacity4)  # (Audacity 4.0.2, the audio editor rewritten: Qt 6 and Qt Quick (its scene: Mesa's GL), PortAudio; its main
                #  window. Its 7z: one folder, lifted; the program in bin/)
                app='bin/Audacity4.exe' title='*Audacity*' gl=1 mem=4G secs=120 winver=manifest appenv=QSG_RHI_BACKEND=opengl ;;   # (Qt Quick on Mesa's GL: D3D11's RHI fails)
    keepassxc)  # (KeePassXC 2.8: Qt 6 (the WinRT sets, Windows 10's DPI calls, its ICU converters: not-winrt's icuuc.dll),
                #  its main window)
                app='KeePassXC.exe' title='KeePassXC' gl=1 mem=2G secs=90 winver=manifest ;;   # (gl=1: Qt's GPU probe, d3d9 by wined3d, wants a GL)
    dbbrowser|dbbrowser32) app='dbbrowser.exe' title='DB Browser for SQLite' secs=90 gl=1 ;;   # (Qt 5 widgets, its plugins, OpenSSL 1.1; Mesa's GL: Qt asks the GPU through Direct3D, wined3d needs more than ReactOS's GL 1.1)
    peazip|peazip32) app='peazip.exe' title="Computer's root" secs=90 ;;   # (Lazarus/LCL as Double Commander: its browser at the drives, sizes and filesystems)
    imagemagick|imagemagick32)  # (ImageMagick 7: a PNG drawn (zlib, its own threads: OpenMP), resized to a JPEG,
                #  both read back by identify)
                pre+=" && { M=../../apps/$name/magick.exe; timeout -s KILL 90 \$M -size 64x32 xc:red -fill blue -draw 'rectangle 0,0 31,31' C:/apps/im.png > /tmp/bg-im.out 2>&1 &&"
                pre+=" timeout -s KILL 90 \$M C:/apps/im.png -resize 200% -quality 90 C:/apps/im.jpg >> /tmp/bg-im.out 2>&1 &&"
                pre+=" timeout -s KILL 90 \$M identify -format '%w %h %[pixel:p{5,5}] %[pixel:p{50,5}]\\n' C:/apps/im.png >> /tmp/bg-im.out 2>&1 &&"
                pre+=" timeout -s KILL 90 \$M identify -format '%m %w %h\\n' C:/apps/im.jpg >> /tmp/bg-im.out 2>&1; echo \"magick status \$?\" >> /tmp/bg-im.out; }"
                app='magick.exe -version' status=0 reg=0 secs=30 extra=200 mem=2G
                out=('rulsw: bg-im.out> 64 32 srgb(0,0,255) srgb(255,0,0)' 'rulsw: bg-im.out> JPEG 128 64' 'rulsw: bg-im.out> magick status 0') ;;
    fzf)        # (Go, 0193: fzf filters stdin non-interactively: Go's runtime (its own threads, timers, its I/O)
                pre+=" && { printf 'apple\\nbanana\\ncherry\\n' | timeout -s KILL 60 ../../apps/fzf/fzf.exe --filter=nan > /tmp/bg-fzf.out 2>&1; echo \"fzf status \$?\" >> /tmp/bg-fzf.out; }"
                app='fzf.exe --version' status=0 reg=0 secs=30 extra=80 mem=2G
                out=('rulsw: bg-fzf.out> banana' 'rulsw: bg-fzf.out> fzf status 0') ;;
    sqlite)     # (0193: sqlite3 makes a database in WAL mode (its -shm mapped, byte-range locks), then a second
                #  process reads it)
                pre+=" && { timeout -s KILL 60 ../../apps/sqlite/sqlite3.exe C:/apps/t.db 'pragma journal_mode=wal; create table t(x); insert into t values(1),(2),(3);' > /tmp/bg-sq.out 2>&1; echo \"sqlite status \$?\" >> /tmp/bg-sq.out;"
                pre+=" timeout -s KILL 60 ../../apps/sqlite/sqlite3.exe C:/apps/t.db 'select sum(x) from t;' >> /tmp/bg-sq.out 2>&1; echo \"sqlite status \$?\" >> /tmp/bg-sq.out; }"
                app='sqlite3.exe -version' status=0 reg=0 secs=30 extra=80 mem=2G
                out=('rulsw: bg-sq.out> wal' 'rulsw: bg-sq.out> 6' 'rulsw: bg-sq.out> sqlite status 0') ;;
    java)       # (a JVM, 0193: Temurin 21's HotSpot runs user/apps/JHello (apps-fetch compiles it): a thread pool, an
                #  implicit null check (a fault at 0 made NullPointerException), its stack guard pages
                #  (StackOverflowError), a file, a loopback TCP socket)
                pre+=" && { timeout -s KILL 300 ../../apps/java/bin/java.exe -Xmx256m -Xss1m -cp C:/apps/java/app JHello > /tmp/bg-java.out 2>&1; echo \"java status \$?\" >> /tmp/bg-java.out; }"
                app='bin/java.exe -version' status=0 reg=0 secs=60 extra=320 mem=3G
                out=('rulsw: bg-java.out> jhello: threads sum 500000500000' 'rulsw: bg-java.out> jhello: null pointer caught'
                     'rulsw: bg-java.out> jhello: stack overflow caught$' 'rulsw: bg-java.out> jhello: ok' 'rulsw: bg-java.out> java status 0') ;;
    node)       # (0195: Node.js 16, the last for Windows 8.1, runs user/apps/nodehello.js: libuv's completion-port
                #  I/O (an HTTP server and client on loopback, a child's pipe), timers, a worker thread, a file,
                #  OpenSSL's hash, zlib; notext.dll's ETW, ResolveLocaleName and ConvertInterfaceIndexToLuid)
                #  (NODE_SKIP_PLATFORM_CHECK: Node's own switch past its Windows 8.1 check; NOT reports ReactOS's
                #  version, and that stays: a newer one for every program would be a claim NOT does not keep)
                pre+=" && export NODE_SKIP_PLATFORM_CHECK=1 && cp /tmp/nodehello.js ../../apps/"
                [[ -n ${NODE_DIAG:-} ]] && for e in 'console.log(1)' 'console.log(require(`fs`).existsSync(`C:/`))' 'setTimeout(()=>console.log(`t`),50)' 'console.log(require(`os`).cpus().length)'; do   # (NODE_DIAG=1: smaller steps first)
                  pre+=" && { timeout -s KILL 60 ../../apps/node/node.exe -e '$e' >> /tmp/bg-nd.out 2>&1; echo \"nd status \$?\" >> /tmp/bg-nd.out; }"; done
                pre+=" && { timeout -s KILL 300 ../../apps/node/node.exe C:/apps/nodehello.js > /tmp/bg-node.out 2>&1; echo \"node status \$?\" >> /tmp/bg-node.out; }"
                app='node.exe -v' status=0 reg=0 secs=60 extra=320 mem=3G
                out=('rulsw: bg-node.out> nodehello: http hi over http' 'rulsw: bg-node.out> nodehello: worker sum 500000500000'
                     'rulsw: bg-node.out> nodehello: child child says hi' 'rulsw: bg-node.out> nodehello: ok' 'rulsw: bg-node.out> node status 0') ;;
    *) echo "apps-check: $name: no run for it"; failed+=("$name"); continue ;;
  esac
  secs=${APPS_SECS:-$secs}   # (APPS_SECS=N: each program kept N seconds, a slow one's: 0153)
  [[ ${APPS_MEM_WATCH:-0} == 1 ]] && pre+=" && { (while sleep 5; do echo \"rulsw: app mem \$(grep MemAvailable /proc/meminfo) vmas \$(for f in /proc/[0-9]*/maps; do wc -l < \$f; done 2>/dev/null | sort -n | tail -1)\"; [ -f /tmp/mapsdone ] || for f in /proc/[0-9]*/maps; do [ \$(wc -l < \$f) -gt 5000 ] && { sed 's/^/rulsw: app maps /' \$f; touch /tmp/mapsdone; break; }; done 2>/dev/null; done) & }"   # (APPS_MEM_WATCH=1: the VM's free memory every 5 s, on its console: 0153)
  [[ -n ${APPS_MAPS_AT:-} ]] && pre+=" && { (sleep ${APPS_MAPS_AT}; m=; n=0; for f in /proc/[0-9]*/maps; do c=\$(wc -l < \$f); [ \$c -gt \$n ] && n=\$c m=\$f; done 2>/dev/null; sed 's/^/rulsw: app maps /' \$m) & }"
   # (APPS_MAPS_AT=N: N s in, the biggest process's maps once, on its console: to place a sampled RIP, 0153)
  files=
  if ((gl)) && [[ $name == *32 || $name == *x86 ]]; then   # (NAME32, NAMEx86)   # (a 32-bit program: Mesa's i386 GL, WOW32's mesa/, beside it: system32 is
    mesa=${WOW32:-}/mesa                 #  syswow64 to it, 0200)
    [[ -f $mesa/opengl32.dll ]] || { echo "apps-check: $name: 32-bit GL needs WOW32 with mesa/ (tools/wow32-build.sh MESA32)"; failed+=("$name"); continue; }
    files=" opengl32.dll=$mesa/opengl32.dll libgallium_wgl.dll=$mesa/libgallium_wgl.dll"
    pre="$pre0 && cp /tmp/opengl32.dll /tmp/libgallium_wgl.dll ../../apps/$name/${pre#"$pre0"}"   # (before the entry's own steps: Firefox runs in them)
  elif ((gl)); then
    mesa=${MESA_OUT:-${MESA_DIR:-/scratch/rainyday/us/mesa}/out}
    [[ -f $mesa/opengl32.dll ]] || "$here/mesa-build.sh" "$mesa" > /dev/null || exit 1
    files=" opengl32.dll=$mesa/opengl32.dll libgallium_wgl.dll=$mesa/libgallium_wgl.dll"
    pre="$pre0 && cp /tmp/opengl32.dll /tmp/libgallium_wgl.dll .${pre#"$pre0"}"   # (before the entry's own steps: Firefox runs in them)
  fi
  [[ ${APPS_TRACE:-0} == 1 ]] && pre+=" && kill -USR1 \$(pidof not)"   # (APPS_TRACE=1: NOT logs the program's calls)
  app32=
  exe=${app%% *}; exe=${exe//\'/}        # (32-bit: by the name, NAME32, or by the program's own header, mpg123x86)
  if [[ $name == *32 ]] || x86_64-w64-mingw32-objdump -f "$dir/$exe" 2>/dev/null | grep -q 'pei-i386'; then   # (a 32-bit program: its DLLs ReactOS i386's, in syswow64 (ROS_SYSWOW64), 0203)
    [[ -n ${ROS_SYSWOW64:-} ]] || { echo "apps-check: $name: 32-bit, needs ROS_SYSWOW64"; failed+=("$name"); continue; }
    for f in "$dir"/*.exe; do           # (an installer: what its own programs and DLLs import too, 7z reading NSIS and SFX)
      x=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-inst.XXXXXX")
      if 7z x -y -o"$x" "$f" > /dev/null 2>&1; then
        own=" $(find "$x" -type f \( -iname '*.dll' -o -iname '*.exe' \) -printf '%f\n' | tr 'A-Z' 'a-z' | tr '\n' ' ') "
        for d in $(find "$x" -type f \( -iname '*.dll' -o -iname '*.exe' \) -exec x86_64-w64-mingw32-objdump -p {} \; 2>/dev/null |
                   sed -n 's/.*DLL Name: //p' | tr 'A-Z' 'a-z' | sort -u); do
          [[ $own == *" $d "* || " $dlls " == *" $d "* ]] || dlls+=" $d"
        done
      fi
      rm -rf "$x"
    done
    app32=$dlls dlls=
  fi
  shot=${APPS_SHOT:-$cache/shot}/$name; rm -rf "$shot"; mkdir -p "$shot"
  flock /tmp/rainyday-vm.lock nice -n 10 env ${winver:+NOT_WINVER=$winver} APPENV="$appenv${APPENV:+ $APPENV}" VMMEM=$mem APPWINRT=1 APPREG=$reg APPEXTRA=$extra APPSTART=1 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
    APPSECS=$secs APPSHOT="$shot" APPDLLS="$dlls" APP32DLLS="$app32" APPLOG="$shot/not.log" \
    APPFILES="app.tar=$w/app.tar hello.txt=$here/../user/apps/hello.txt hello.pdf=$here/../user/apps/hello.pdf redblue.jxl=$here/../user/apps/redblue.jxl nethello.cs=$here/../user/apps/nethello.cs tone.mp3=$here/../user/apps/tone.mp3 pyhello.py=$here/../user/apps/pyhello.py pymath.py=$here/../user/apps/pymath.py nodehello.js=$here/../user/apps/nodehello.js cc-main.c=$here/../user/apps/cc/main.c cc-sum.c=$here/../user/apps/cc/sum.c cc-sum.h=$here/../user/apps/cc/sum.h cc-Makefile=$here/../user/apps/cc/Makefile tonecheck.sh=$here/../user/apps/tonecheck.sh hello2.txt=$here/../user/apps/hello2.txt redblue.com=$here/../user/apps/redblue.com$files" \
    APPPRE="$pre" APPPOST="$post" APP="../../apps/$name/$app" "$here/rulswtest.sh" "$kernel" "$bb" > "$shot/out" 2>&1
  why=()
  grep -aq "^rulsw: app status $status\$" "$shot/out" || why+=("status $(grep -a -o '^rulsw: app status [0-9]*' "$shot/out" | grep -o '[0-9]*$'), not $status")
  grep -aq 'unhandled exception' "$shot/out" && why+=("$(grep -a -m1 -o 'unhandled exception .*' "$shot/out")")
  for l in "${out[@]}"; do grep -aq -- "^$l" "$shot/out" || why+=("no line: $l"); done
  if [[ $name == far || $name == far32 ]]; then   # (Far's screens, its terminal's: the viewer's, then the last)
    for f in far1 far; do
      sed -n "s/^rulsw: bg-far.out> $f-raw //p" "$shot/out" | base64 -d > "$shot/$f.raw" 2>/dev/null
      python3 -I "$here/vt-render.py" "$shot/$f.raw" > "$shot/$f.txt" 2>/dev/null
      grep -v '^ *$' "$shot/$f.txt" | sed "s/^/apps-check: $name: $f screen| /"
    done
    grep -q 'Second line' "$shot/far1.txt" || why+=("its viewer not drawn: no hello.txt on its screen")
  fi
  if ((print)); then   # (the printed PDF: its first page has the file's red box and its text)
    sed -n 's/^rulsw: bg-post.out> //; /^pdf-begin/,/^pdf-end/p' "$shot/out" | grep -v '^pdf-' | base64 -d > "$shot/print.pdf" 2>/dev/null
    if pdftoppm -r 30 -f 1 -l 1 "$shot/print.pdf" "$shot/print" 2>/dev/null; then
      python3 -I - "$shot"/print-*1.ppm <<'EOP' || why+=("the printed page lacks the file's red or its text")
import sys
d = open(sys.argv[1], 'rb').read().split(b'\n', 3)[3]
px = [d[i:i + 3] for i in range(0, len(d) - 2, 3)]
red = sum(1 for p in px if p[0] > 200 and p[1] < 60 and p[2] < 60)
dark = sum(1 for p in px if max(p) < 80)
print('apps-check: printed page: %d red, %d dark' % (red, dark))
sys.exit(0 if red > 100 and dark > 10 else 1)
EOP
    else why+=("no printed PDF pdftoppm reads"); fi
  fi
  if [[ -n $title ]]; then
    pic=$(cd "$shot" && for f in *.ppm; do [[ $f == $title.ppm ]] && echo "$f"; done | head -1)
    [[ -n $pic ]] || why+=("no window \"$title\" (windows: $(cd "$shot" && ls *.ppm 2>/dev/null | tr '\n' ' '))")
    if [[ -n $pic && -n $colours ]]; then   # (the file's own colours in its window: drawn, not only a frame)
      python3 -I - "$shot/$pic" $colours <<'EOP' || why+=("not all of $colours in its window")
import sys
d = open(sys.argv[1], 'rb').read().split(b'\n', 3)[3]
px = [d[i:i + 3] for i in range(0, len(d) - 2, 3)]
red = sum(1 for p in px if p[0] > 200 and p[1] < 60 and p[2] < 60)
blue = sum(1 for p in px if p[2] > 200 and p[0] < 60 and p[1] < 60)
yellow = sum(1 for p in px if p[0] > 200 and p[1] > 160 and p[2] < 80)
white = sum(1 for p in px if min(p) > 200)
sys.exit(0 if all({'red': red, 'blue': blue, 'yellow': yellow, 'white': white}[c] > 500 for c in sys.argv[2:]) else 1)
EOP
    fi
  fi
  grep -a 'not implemented' "$shot/out" | sed 's/^rulsw: log: //' | sort | uniq -c | sed "s/^/apps-check: $name: /"
  if ((${#why[@]})); then
    failed+=("$name"); printf 'apps-check: %s: FAIL: %s\n' "$name" "$(IFS=';'; echo "${why[*]}")"
  else
    echo "apps-check: $name: PASS"
  fi
  rm -rf -- "$w"
done
if ((${#failed[@]})); then echo "apps-check: FAILED: ${failed[*]}"; exit 1; fi
echo "apps-check: PASS"
