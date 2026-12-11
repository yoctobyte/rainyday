---
id: 0116
type: bug
area: proc
prio: 30
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: now and then a process dies at load: ReactOS's loader says shlwapi.dll imports InitializeConditionVariable, which the ISO's shlwapi does not
---

# 0116 Loader intermittently snaps kernel32!InitializeConditionVariable for shlwapi.dll (0xc0000139)

Now and then a process dies at load with hard error 0xc0000139. ReactOS's loader logs 'Failed to snap kernel32.dll!InitializeConditionVariable for shlwapi.dll' (ldrpe.c:1034; the name after 'for' is the importing module). Seen in 2 of about 6 runs on 2026-12-11/12: once in a svchost under APPSTART=1, once in fc.exe in the plain suite (which then misses its fc lines).

What is known:
- The image holds only the ISO's shlwapi (md5 435fe7ab...). Neither its imports nor its delay imports include condition variables (checked). It resolves against the ISO's kernel32 (pe-missing rc 0).
- The only image DLLs that import condition variables are kernelbase_ros.dll and shcore.dll. They are in the image since 0112 (built into ros-patched; rulswtest stages patched DLLs the ISO lacks). No ISO module imports them or their api-ms-win names.
- NOT maps an image section by re-reading its file by path (nt_file.c img_parse/img_fill). It has no cache and is single-threaded, so the static buffer in img_fill is not a race.
- The failure was seen before 0111's thread-stack change too, so that change is not its cause.

Next: catch it with the path that NOT mapped for the shlwapi section (log the path when the section's name and file differ, or log every image section's path in a few runs). Also try leaving kernelbase_ros and shcore out of the plain image (stage them only with APPWINRT, as for shell32 and shlwapi).

Done when: the cause is found and fixed; 10 plain suite runs without the snap failure.

## Log

- 2026-12-12: opened.
- 2026-12-12: A second form, in fc.exe: 'LdrpMapDll failed with status c0000135 for dll combase.dll'. Only the patched shcore.dll imports combase, and fc.exe imports only shlwapi, msvcrt and kernel32. So the module loaded as shlwapi.dll has shcore's contents. A passing run with a log line for every image section made from shcore or kernelbase_ros printed none.
