---
id: 0150
type: bug
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-13
summary: Wine 11.0's dwrite.dll, stripped of its debug sections (x86_64-w64-mingw32-strip --strip-debug), no longer loads under NOT (d2d1's delay-load of it finds nothing); the unstripped one does; the sections' layout is the same
---

# 0150 A strip-rewritten dwrite.dll does not load under NOT

What and why.

Done when: 

## Log

- 2026-12-13: opened.
- 2026-12-13: Found 12-13 doing 0145. With wine-build.sh's DLLs stripped (--strip-debug), tools/d3d11-check.sh NOTGPU=1's d2drect crashed at 0 (d2d1.dll+0x1a2dc, its call to DWriteCreateFactory: dwrite.dll not loaded, so the delay-load hook gave nothing). Everything stripped but dwrite: PASS; nothing stripped: PASS. Stripped vs not: the sections' names, sizes, addresses and file offsets the same, only the .debug_* sections gone; the headers differ in Characteristics (+0x200, IMAGE_FILE_DEBUG_STRIPPED), TimeDateStamp, CheckSum, SizeOfImage (0x32b000 -> 0x73000). The other stripped DLLs (d3d11, dxgi, wined3d, d3dcompiler_47, d2d1...) load. Next: load the stripped dwrite.dll with a LoadLibrary probe in the VM and read NOT's log (peload's mapping, its DllMain: init_local_fontfile_loader, __wine_init_unix_call). Until then wine-build.sh copies the DLLs as built.
