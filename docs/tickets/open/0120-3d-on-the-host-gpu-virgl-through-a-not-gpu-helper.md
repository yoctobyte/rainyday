---
id: 0120
type: feature
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: Windows programs' GL (and d3d via wined3d) on the host's GPU: Mesa's virgl driver in the program, virglrenderer in a new helper (not-gpu) on the host's EGL; NOT relays and checks, no LLVM of ours
---

# 0120 3D on the host GPU: virgl through a not-gpu helper

Poke's item 3 (12-12): the host GPU for 3D, after 0119. Today 3D is software only (0104: Mesa's opengl32,
softpipe, GL 3.3: d3ddemo at 6 fps).

## Design (proposal, for the owner)

**The shape: virgl, as a VM does it.** The Windows program's opengl32 is the Mesa we already build
(tools/mesa-build.sh), with gallium's **virgl** driver in place of softpipe. virgl turns GL into a command
stream (TGSI shaders, state, draws) and keeps its buffers and textures as resources. The stream is run by
**virglrenderer** (MIT, the library QEMU and crosvm use for virtio-gpu), which replays it on a real GL
context. virglrenderer is built for untrusted guests: it checks every command. That fits our isolation
goal (umbrella 0051): the program never touches the GPU driver.

**Where each part lives** (as not-wl / not-x11 already: host libraries only in helpers, NOT stays static):
- **not-gpu**: a new helper process linked against virglrenderer and the host's EGL (libEGL, GBM on a
  render node, or a surfaceless EGL). It is started like the display helpers, with a socketpair as fd 3.
  Its protocol is virglrenderer's own **vtest** protocol (what virgl_test_server speaks), so the helper is
  small: virglrenderer's vtest server code with our socket.
- **NOT**: relays the stream. A device `\Device\NotGpu` that the program's virgl winsys opens.
  NtWriteFile/NtReadFile (or IOCTLs) carry vtest messages to not-gpu. Resources' memory: an NT section that
  NOT creates on a memfd. The program maps the section; NOT passes the memfd to not-gpu (SCM_RIGHTS), so
  uploads and readbacks are shared, never copied through NOT. NOT checks sizes and which program owns which
  context and resource; virglrenderer checks the commands.
- **The program**: Mesa built for Windows with `-Dgallium-drivers=softpipe,virgl` and a small new winsys
  (`notgpu`: Mesa's vtest winsys with the socket swapped for the NT device and shm fds for sections).
  That's a new file in Mesa plus a meson line: a marked patch file under tools/ (no-patching rule: a marked
  patch where unavoidable; Mesa is built by us anyway). GALLIUM_DRIVER picks virgl when not-gpu is there,
  else softpipe as today: the graceful fallback.

**Showing the picture, in two steps:**
1. First: SwapBuffers reads the frame back (a transfer from the host into the shared resource) and draws it
   through GDI, as softpipe does now. Works on every backend, the GPU renders, one copy a frame.
2. Then: not-gpu exports the frame as a dma-buf and the display helper shows it directly
   (wl_linux_dmabuf on Wayland, DRI3/Present on X11), zero copy. The window's pixels stay NOT's for
   everything that isn't 3D.

**Direct3D:** wined3d over that GL (what d3ddemo uses today) works unchanged. Later, faster: Mesa's
**venus** (Vulkan over virglrenderer, same helper and transport) with DXVK for d3d9-11. That's a second
ticket, once virgl runs.

**LLVM:** none built by us. virgl and venus need no LLVM in the program. The host's driver (radeonsi) may
use the host distro's LLVM: that's the host's, not ours.

**On Rainyday itself** the same helper runs on Rainyday's Mesa over its own DRM drivers (0064, 0065), so
the design doesn't depend on Linux the host.

## Steps
1. not-gpu: virglrenderer built (meson, nice'd, capped) and a vtest server on fd 3; host test with
   virglrenderer's own vtest client (Mesa's virgl over vtest on Linux) to see it draw.
2. NOT: \Device\NotGpu relay, sections on memfds passed to the helper; per-program contexts.
3. Mesa for Windows with virgl + the notgpu winsys (marked patch); ntgl/ntd3d9/d3ddemo through it.
4. Presenting by dma-buf in not-wl and not-x11.
5. (next ticket) venus + DXVK.

## Testing
The rulswtest VM has no GPU. Options (owner decides):
- virglrenderer's host side over softpipe (a Mesa we build without LLVM, for the helper): checks the whole
  path in the VM, slowly.
- Plexus's real GPU: belongs to homeai, VRAM usually full; only with a homeai GPU lease asked from poke.
- An S3 / Intel / NVIDIA test box from fleet-notes over netboot.

Done when: d3ddemo (and ntgl) draw through not-gpu on a real GPU, read back right, faster than softpipe;
softpipe stays the fallback with no helper.

## Log

- 2026-12-12: opened.
