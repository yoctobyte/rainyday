---
id: 0169
type: feature
area: proc
prio: 60
parent: 0083
blocked-by:
owner:
created: 2026-12-22
summary: 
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
