#!/usr/bin/env bash
# The programs and DLLs ReactOS's services run from (ticket 0099): each service's ImagePath and ServiceDll in
# NOT's registry (not/registry/machine.reg; drivers, .sys, left out), services.exe and lsass.exe, and the DLLs
# services load by name, not imported (the spooler's localspl, localmon, winprint). One name a line, lower case.
#   tools/not-service-files.sh [MACHINE.REG]
here=$(cd "$(dirname "$0")" && pwd)
reg=${1:-$here/../not/registry/machine.reg}
{
  grep -i '^"\(ImagePath\|ServiceDll\)"' "$reg" | grep -io '[a-z0-9_]*\.\(exe\|dll\)'
  printf '%s\n' services.exe lsass.exe localspl.dll localmon.dll winprint.dll
} | tr 'A-Z' 'a-z' | sort -u
