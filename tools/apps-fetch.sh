#!/usr/bin/env bash
# The everyday-apps acceptance set (ticket 0106): each program of tools/apps.list fetched (once: kept while its
# SHA-256 matches), checked against its pinned hash, and unpacked into CACHE/x/NAME (7z unpacks the zips, the 7z
# archives and 7-Zip's installer; a bare .exe is copied). Never shipped: fetched where it runs.
#   tools/apps-fetch.sh [CACHE] [NAME...]     (default CACHE /scratch/rainyday/us/apps)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cache=${1:-/scratch/rainyday/us/apps}; shift || true
mkdir -p "$cache/dl" "$cache/x"
while IFS=$'\t' read -r name sha url lic; do
  [[ -z $name || $name == \#* ]] && continue
  [[ $# -gt 0 && " $* " != *" $name "* ]] && continue
  f=$cache/dl/$name-${url##*/}
  if [[ ! -f $f ]] || ! echo "$sha  $f" | sha256sum -c --quiet - 2>/dev/null; then
    curl -fsSL --max-time 600 -o "$f.part" "$url" || { echo "apps-fetch: $name: download failed ($url)"; exit 1; }
    echo "$sha  $f.part" | sha256sum -c --quiet - || { echo "apps-fetch: $name: SHA-256 differs: not used"; rm -f "$f.part"; exit 1; }
    mv "$f.part" "$f"
  fi
  if [[ ! -f $cache/x/$name/.done ]]; then
    rm -rf "$cache/x/$name"; mkdir -p "$cache/x/$name"
    case $f in
      *mpg123-*.zip|*curl-*-win64-mingw.zip|*aria2-*-win-64bit-*.zip|*winmerge-*-x64-exe.zip|*KeePassXC-*-x64.zip|*teeworlds-*-win64.zip|*teeworlds-*-win32.zip|*ripgrep-*-windows-msvc.zip|*OpenJDK*-jre_x64_windows_*.zip|*node-v*-win-x64.zip|*audacity-win-*.zip|*audacity-win-*-x86_64.7z|*vlc-*-win64.zip|*vlc-*-win32.zip|*doublecmd-*-win*.zip|*ffmpeg-*-essentials_build.zip|*peazip_portable-*.zip|*nvim-win64.zip)   # (their files below one folder: lifted out of it)
        7z x -y -o"$cache/x/$name" "$f" > /dev/null
        d=("$cache/x/$name"/*/); mv "$d"/* "$cache/x/$name/"; mv "$d"/.[!.]* "$cache/x/$name/" 2>/dev/null || true; rmdir "$d" ;;   # (KeePassXC: its .portable too)
      *dosbox-x-vsbuild-win64-*.zip)     # (DOSBox-X: its SDL 1 build, which has SDL's DirectDraw driver, lifted out)
        7z x -y -o"$cache/x/$name.t" "$f" > /dev/null
        mv "$cache/x/$name.t/bin/x64/Release"/* "$cache/x/$name/"; rm -rf "$cache/x/$name.t" ;;
      *dosbox-x-vsbuild-win32-*.zip)     # (its 32-bit build, the same way: bin/Win32/Release, 0200)
        7z x -y -o"$cache/x/$name.t" "$f" > /dev/null
        mv "$cache/x/$name.t/bin/Win32/Release"/* "$cache/x/$name/"; rm -rf "$cache/x/$name.t" ;;
      *w64devkit-x64-*.7z.exe)          # (w64devkit, 0161: its C toolchain only, the rest of its 750 MB left out: make, busybox's
                                        #  sh, gcc's driver, cc1, as, ld and gcc's default libraries; every header)
        7z x -y -o"$cache/x/$name.t" "$f" > /dev/null
        (cd "$cache/x/$name.t/w64devkit" && g=$(echo lib/gcc/x86_64-w64-mingw32/*/) && e=$(echo libexec/gcc/x86_64-w64-mingw32/*/) &&
         { ls bin/{gcc,cc,as,ld,ar,make,busybox}.exe;   # (not its sh.exe as sh.exe: make would take it for every recipe; it is kept as sh-unabashed.exe below)
           ls "$e"{cc1.exe,collect2.exe,lto-wrapper.exe}
           { ls "$g"*.o "$g"{libgcc.a,libgcc_eh.a,libssp.a,libssp_nonshared.a} 2>/dev/null || true; }; find "$g"{include,include-fixed} -type f
           { ls lib/*.o lib/lib{mingw32,mingwex,msvcrt,ucrt,ucrtbase,moldname,kernel32,advapi32,shell32,user32,gdi32,ntdll,pthread,winpthread}.a 2>/dev/null || true; }
           find include -path include/ddk -prune -o -type f -print; } |
         tar -cf - -T - | tar -C "$cache/x/$name" -xf -)
        mv "$cache/x/$name.t/w64devkit/bin/sh.exe" "$cache/x/$name/bin/sh-unabashed.exe"   # (unabashed: apps-check w64devkit-sh, 0162)
        rm -rf "$cache/x/$name.t" ;;
      *Firefox%20Setup%20*.exe)          # (Firefox: its installer's core/ lifted out, the program as installed)
        7z x -y -o"$cache/x/$name.t" "$f" > /dev/null; mv "$cache/x/$name.t/core"/* "$cache/x/$name/"; rm -rf "$cache/x/$name.t" ;;
      *DB.Browser.for.SQLite-*.zip)      # (its program's name has spaces: a copy without them, apps-check's command line)
        7z x -y -o"$cache/x/$name" "$f" > /dev/null; cp "$cache/x/$name/DB Browser for SQLite.exe" "$cache/x/$name/dbbrowser.exe" ;;
      *.zip|*.7z|*7z*-x64.exe) 7z x -y -o"$cache/x/$name" "$f" > /dev/null ;;
      *.exe|*.msi) cp "$f" "$cache/x/$name/${url##*/}" ;;
      *wine-mono-*.tar.xz)              # (wine-mono: the 64-bit runtime, its config and the 4.x assemblies, as mono-2.0)
        tar -C "$cache/x/$name" --strip-components=1 -xJf "$f" --exclude='*-api' --exclude=msbuild --exclude=xbuild \
          --exclude=xbuild-frameworks --exclude=lldb --exclude='lib/x86' --exclude='libmono-2.0-x86.dll' --exclude=support ;;
    esac
    echo "$sha" > "$cache/x/$name/.done"
  fi
  if [[ $name == java && ! -f $cache/x/$name/app/JHello.class ]]; then   # (0193: the test program, by the host's javac)
    command -v javac > /dev/null || { echo "apps-fetch: java: no javac here for user/apps/JHello.java"; exit 1; }
    javac --release 21 -Xlint:none -d "$cache/x/$name/app" "$here/../user/apps/JHello.java" 2>&1 | grep -v '^Note:' || true
  fi
  echo "apps-fetch: $name: $cache/x/$name ($lic)"
done < "$here/apps.list"
