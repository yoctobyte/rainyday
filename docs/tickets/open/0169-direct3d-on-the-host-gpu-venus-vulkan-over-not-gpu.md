---
id: 0169
type: feature
area: proc
prio: 60
parent: 0083
blocked-by:
owner:
created: 2026-12-22
summary: Direct3D 9-11 on the host GPU through DXVK on venus (Mesa's Vulkan over not-gpu), virgl/softpipe kept as the fallback
---

# 0169 Direct3D on the host GPU: venus (Vulkan over not-gpu) with DXVK

Direct3D 9-11 through Wine's wined3d draws with GL today: on the host GPU via virgl (0120) or softpipe. DXVK on venus (Mesa's Vulkan driver over the same not-gpu helper, virglrenderer's venus side on the host's Vulkan) would give D3D 10/11 (and 9 via DXVK's d3d9) the host GPU's Vulkan, the faster path. The owner, 12-22: later, as its own ticket, after virgl (0120, done).

Done when: d3d11tri and d3ddemo draw through DXVK on venus on a real GPU (the NUC), with the virgl/softpipe fallback kept.

## Log

- 2026-12-22: opened.
- 2026-12-23: the plan, from Mesa 24.2.8's venus (src/virtio/vulkan) and not-gpu as they are:
  - host: virglrenderer with venus (tools/virgl-build.sh VIRGL_VENUS=1: -Dvenus=true, its render server per context, virgl_render_server beside not-gpu); not-gpu turns VIRGL_RENDERER_VENUS on in such a build (NOTGPU_VENUS=0: off). not-gpu's command table already has protocol 3 (CONTEXT_INIT, RESOURCE_CREATE_BLOB, SYNC_*, SUBMIT_CMD2), which venus uses.
  - program: Mesa's virtio Vulkan driver (vulkan_virtio.dll) built for Windows, its vn_renderer_vtest over \\.\NotGpu as 0120's virgl winsys (tools/mesa-notgpu.patch's transport: WriteFile/ReadFile, blob memory as a section from IOCTL_NOTGPU_RECV_FD, MapViewOfFile for mmap); vn_renderer_virtgpu left out on Windows. SYNC_WAIT answers with an eventfd, which NOT does not pass as a handle: first by polling SYNC_READ, later an ioctl that waits on it. WSI: Mesa's win32 WSI (lavapipe's: the image copied to a DIB, StretchDIBits), venus's vn_wsi built for win32.
  - then: the Khronos loader (vulkan-1.dll, mingw), the ICD's JSON in HKLM\SOFTWARE\Khronos\Vulkan\Drivers (machine.reg), DXVK's d3d9/d3d11/dxgi (mingw) where tools/apps-check now puts wined3d's.
  - testable without a GPU: venus on the host's lavapipe (VK_ICD_FILENAMES for not-gpu) in the test VM; the NUC for the done-when.
- 2026-12-23: Vulkan through NOT works end to end on lavapipe in rulswtest's VM: tools/notgpu-vk-check.sh PASS (seven
  20261223-052836-d1e6): user/ntvk.c names the device ("Virtio-GPU Venus (llvmpipe (LLVM 22.1.3, 128 bits))", Vulkan
  1.3.269), has the GPU fill a 64 KiB buffer, waits on its fence and reads it back. What it took, each found in a run:
  - tools/mesa-venus.patch (Mesa 24.2.8, VENUS=1 in tools/mesa-build.sh: vulkan_virtio.dll): vn_renderer_vtest over
    \\.\NotGpu (ReadFile/WriteFile, blobs as sections, syncs polled), virtgpu and libdrm out, the Linux-only bits fenced
    (gettid, getpriority, libsync, calibrated timestamps, drm.h's ioctls), and the win32 WSI without DXGI or
    DirectComposition (CPU images through GDI: venus has no D3D12 queue anyway; it failed vkEnumeratePhysicalDevices).
  - the Khronos loader 1.3.289 (tools/vulkan-loader-build.sh, mingw): tools/vulkan-loader.patch (no dxgi.dll: it called
    CreateDXGIFactory1 through NULL, and without a factory read no drivers), tools/vulkan-secure-crt.c (five secure CRT
    calls ReactOS's msvcrt has not). Found by not/registry/machine.reg's HKLM\SOFTWARE\Khronos\Vulkan\Drivers.
  - NOT: NtYieldExecution (venus spins on its ring with it); a not-gpu blob's section starts where its data does.
  - tools/virgl-vtest.patch (vtest in not-gpu): lavapipe without /dev/udmabuf exports opaque memfds, which vtest
    refused; taken when they map, and their data's start (Mesa's os_malloc_aligned_fd puts a header page first) sent
    as the fd's byte. On a real GPU vkr prefers dma-bufs: that path is unchanged.
  - the VM's host side: tools/notgpu-overlay.sh NOTGPU_VK=1 (vtest with venus, Alpine's virgl_render_server, loader,
    lavapipe). Next: DXVK (d3d9/d3d11/dxgi) on it, then the NUC for the done-when (no GPU lease needed there).
- 2026-12-23: DXVK 2.5.3 (release DLLs, pinned in not/upstream.conf; tools/dxvk-check.sh runs user/d3d11tri.c against them over venus and lavapipe). Found on the way: (1) d3dcompiler_47 imports wined3d: shipped. (2) A hang: the Vulkan loader's DXGI adapter search loads system32's dxgi.dll, which was DXVK's, and it called the loader back and spun on its SRW lock; seen with NOT's new SIGUSR2 thread dump (OP_SHOW: each live thread's rip, registers, modules, stack). DXVK now lives in C:\dxvk beside the program. (3) The instance is made (VK_KHR_surface, win32_surface), then ud2 in dxgi.dll: MinGW libgcc runs a C++ cleanup by RtlUnwindEx to its own frame from its handler (a collided unwind), and ReactOS's amd64 unwinder did not set EXCEPTION_TARGET_UNWIND when it came back to the target frame, so it went round until RtlUnwindEx returned. ReactOS patch not/reactos/2f40c31/0044; user/ntthrow.cc tests MinGW exceptions (plain, deep, big frames, frame pointers, a destructor on the way). Verifying on the rebuilt tree (seven 20261223-092629-3cdb).
- 2026-12-23: 0044 verified (seven 20261223-092629-3cdb): ntthrow's destructor case failed on sys-f and passes on sys-h (tree in seven's cache as in/ros-2f40c31-sys-h). DXVK's throw is now caught: it reports vkCreateInstance failing ("Failed to create Vulkan 1.1 instance", then no DXGI factory, d3d11tri 80004005). Next: why the instance fails (debug run seven 20261223-104207-a279).
- 2026-12-23: venus offered no VK_KHR_win32_surface (its win32 WSI was built, the extension not listed): mesa-venus.patch now lists it; DXVK's instance is made (get_surface_capabilities2, surface, win32_surface) and its DXGI factory, then it hangs (seven 20261223-110211-78e2, killed at the app's timeout). Next: where (thread dump: seven 20261223-110844-d02e).
- 2026-12-23: DXVK through venus on the one-commit tree: the D3D11 device is made (status 0, feature level b000), its shaders and buffer, a swapchain (B8G8R8A8, FIFO, 2 images, CPU images through GDI). On the way (all in tools/mesa-venus.patch): the win32 WSI asks for no DXGI factory (it loaded DXVK's dxgi.dll from inside DXVK's own adapter enumeration, which then waited on DXVK's lock: a deadlock); venus offers VK_KHR_swapchain on Windows and is a software WSI device there (the common WSI waits for each image before GDI copies it); the renderer is asked for none of the dma-buf, modifier or foreign-queue extensions there, only external_semaphore_fd (an acquired image's semaphore is signalled by importing a sync fd). The first present then waited for ever: that semaphore extension was missing; rebuilding.
- 2026-12-23: DXVK PASS (seven 20261223-125929-f198, sys-h, 3 frames): d3d11tri's D3D11 device over DXVK 2.5.3, venus and not-gpu (lavapipe on the VM's side) draws its triangle: middle ff0000, corner 0000ff, its window there. The last fix: the renderer's device keeps VK_KHR_external_semaphore_fd. Slow: 30 frames did not fit in 150 s (each present waits for the queue, then GDI copies the image); measuring next (d3d11tri prints its frames' time).
- 2026-12-23: dxvk-check PASS at its defaults (seven 20261223-130927-254e): 30 frames in 2483 ms (8 in 744 ms: ~85 ms a frame on lavapipe, each present waiting for the queue and GDI copying the image); its window's picture kept (d3d11tri.ppm). The earlier 30-frame stall did not come back (that run logged venus's results and WSI). Next for the done-when: the NUC (a real GPU under venus; rainyday told before and after), and DXVK built from source (glslang).
- 2026-12-23: d3ddemo (Direct3D 9) through DXVK's d3d9 on venus too: dxvk-check DXVK_APP=d3ddemo PASS, its lit textured cube in its window; d3d11tri again PASS (seven 20261223-131501-1fe6). Both of the done-when's programs draw through DXVK on venus in QEMU (lavapipe); left: the same on the NUC's real GPU, the virgl/softpipe fallback kept (notgpu-e2e-check passes).
- 2026-12-23: DXVK built from source (tools/dxvk-build.sh: the v2.5.3 tag's tree and submodules, DXVK_COMMIT pinned; mingw-w64 13, Alpine's glslang; tools/dxvk.patch, marked: a header clash with mingw-w64 13): both checks PASS on its DLLs (seven 20261223-140448-8f1d): d3ddemo 194 frames in 20 s (9.7/s), cube lit, square hidden, moving; d3d11tri 30 frames in 2.7 s. dxvk-check now takes the source build where it is built (seven: in/scratch/us/dxvk-src), the release otherwise.
- 2026-12-23: The fallbacks kept: notgpu-e2e (GL through virgl, seven 20261223-141854-7ace) and notgpu-vk (ntvk on venus, 20261223-141411-c860) PASS with the changed mesa-venus.patch. In QEMU everything of the done-when is met; left: the NUC's real GPU (asked poke for the owner's go 12-23: first vulkaninfo on its Alpine, hasvk on Gen8 against DXVK 2.5's Vulkan 1.3 needs; rainyday: the GPU path is there, drmhost-i915).
- 2026-12-23: A rare hang, only with VN_DEBUG=result,wsi (1 of about 7 runs; seven 20261223-142008-48c1): before the first frame, the main thread inside NtUserDispatchMessage, callbacks deep, then NtWaitForKeyedEvent (a lock); threads 58 and 60 each have a RULSW_NR_EXCEPTION (vector 0xe, error 6: a user write to a missing page) NOT has not answered for 198 s. With NOT_TRACE=exception it did not come back in 5 runs (20261223-143317-4d8b, 20261223-143549-8722): timing. Next time: a fault held before exception()'s trace (the stack-growth mprotect or get_context), its delegate not answered. Open, not blocking: without VN_DEBUG every run passed.
- 2026-12-23: decided (the owner let me decide this one, directly): the NUC run (rainyday-userspace's last step): go, on the usual NUC terms, vulkaninfo on Alpine first.
- 2026-12-23: NUC run attempted 21:10 CET: not reachable. plexus's enp0s25 has no carrier, and plug PM3 isn't heard on the LAN (its power log stops 12-17), so it can't be cycled. Left for the morning, per poke: the owner should check the NUC's power and cable. The QEMU part of the done-when is met.
