---
id: 0230
type: bug
area: proc
prio: 3
parent: 0200
blocked-by:
owner:
created: 2026-12-28
summary: Notepad3 7.26 32-bit (Windows 10 told): Error loading hello.txt, ERROR_NOACCESS: a 31-byte NtReadFile with a NULL buffer
---

# 0230 Notepad3 32-bit reads its file into a NULL buffer

What and why.

Done when: 

## Log

- 2026-12-28: opened.
- 2026-12-28: Jobs 9c5c, ce9f (sys-ab/sys32-y, wow32-ai, NOT_WINVER=manifest): after a FilePositionInformation seek (NtSetInformationFile class 0xe) on the file's handle, NtReadFile(h, 0,0,0 | iosb, buffer 0, len 0x1f = hello.txt's 31 bytes, 0) -> c0000005; the 64-bit one the same sequence with a heap buffer, PASS. Wine's wow64_NtReadFile passes the 32-bit buffer through as it is and notext does not intercept NtReadFile: the program's own 32-bit code passed NULL. All of its 5862 NtAllocateVirtualMemory calls succeeded (no failed allocation behind it). Notepad3 master's FileJob.cpp _ReadFileData checks AllocMem's NULL before ReadFileXL and has no seek there, so the path is another (7.26.602.1's own; crypto's?). Next: the i386 caller's return address at that NtReadFile (a NOT_TRACE stack option), or the 32-bit binary disassembled around its ReadFile calls. Zero-length reads and writes now done without touching the buffer (nt_file.c), as Windows: not this.
- 2026-12-30: 12-30: cause found. The 31-byte read's buffer comes from GlobalLock(p) (Notepad3 0x4d4b42), where p is HeapAlloc's pointer (0x529e7d), which Windows hands back as it is. ReactOS's GlobalLock fails a plain pointer at or above kernel32's SystemRangeStart. That variable comes from NtQuerySystemInformation(SystemRangeStartInformation), which Wine's wow64 does not convert (INVALID_INFO_CLASS), so in every 32-bit process it stayed 0 and every pointer was refused. ReactOS 0090 falls back to SystemBasicInformation's MaximumUserModeAddress + 1. Building the i386 tree sys32-ab with it (job 9f94; WOW32 wow32-am).
- 2026-12-30: 12-30: with 0090 (i386 tree sys32-ab, job 9f94; WOW32 wow32-am) the read succeeds: Notepad3 32-bit loads hello.txt (it writes its Recent hello.txt.lnk). It then ends on an access violation at address 0 on the 64-bit side, rsp 0x7ffce210, calls on the stack: wow64.dll+0x14fd, opengl32.dll+0x36e06, ntdll, notext.dll+0x1e3e/+0x89fc/+0x1eea, wow64.dll+0x3999/+0x12d82/+0x1526/+0x3339, wow64cpu+0x1110. This is its Direct2D path (d2d1, d3d11, wined3d, Mesa's i386 opengl32) going through a WoW64 thunk that calls a null pointer. Next: name wow64.dll+0x14fd (Wine 11's wow64, a function-pointer call: a 64-bit callback or a Unix call through __wine_unix_call_wow64_funcs).
- 2026-12-30: 12-30 (job c6a6, NOT_TRACE=exception): the first exception is 32-bit wined3d calling a null pointer: wined3d.dll+0xb63cb, in match_fbo_tex_update (format probing), call *0x34e0(%ebx) with (1, &id): an extension function from its GL table, glGen* (FBO probably), whose pointer is NULL. So wined3d i386 believes the extension is there but got no entry for it through Mesa i386's opengl32 (wglGetProcAddress). No handler takes it; wow64's delivery then ends in the call to address 0 seen before. Next: which entry sits at gl_info+0x34e0 (wined3d_gl.h's order in the i386 build), and what Mesa i386's wglGetProcAddress answers for it (a 32-bit probe: wglCreateContext, then wglGetProcAddress('glGenFramebuffers')).
- 2026-12-30: 12-30 (job 2128): on Mesa's i386 GL (apps-check notepad3x86 gl=1; NAMEx86 programs now get WOW32's mesa/ too) Notepad3 32-bit passes. Its window 'hello.txt [C:\apps] - Notepad3' stays up with the file loaded (status bar: Ln 1/3, Col 1/15, U+0048), menus and toolbar drawn. Its Scintilla text area is blank: Direct2D's text (d2d1 i386 over wined3d) does not show. That is what is left here.
- 2026-12-30: 12-30: the blank text area explained (jobs da65, 6098). 64-bit Notepad3 draws its text through GDI: Notepad3 delay-loads d2d1, so a 64-bit run is not staged with Wine's d2d1 and Scintilla falls back to GDI. In 32-bit runs wow32-build copies all of WINE32's DLLs into syswow64, d2d1 among them, so Scintilla takes Direct2D. d2d1's D3D10.1 device then fails: wined3d says 'None of the requested D3D feature levels is supported ... with the current shader backend'. Mesa's i386 build is softpipe with OpenGL 3.3 compatibility (Mesa 24.2.8, no LLVM), too little for D3D 10 in wined3d. The fix is Mesa i386 with llvmpipe (LLVM for i686), which is to be planned. Workaround for a user: none yet; a test could leave d2d1 out of syswow64 for this program.
