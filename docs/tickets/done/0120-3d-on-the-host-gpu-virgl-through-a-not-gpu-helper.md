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
- 2026-12-12: Steps 1-2 coded (poke 12-12: build against the softpipe-in-helper setup; the test choice stays the owner's):
- **not-gpu** (not/not-gpu.c): virglrenderer's vtest protocol on fd 3, one client. The command table follows vtest_server.c (MIT, credited); vtest_renderer.c, vtest_shm.c and util.c are linked from virglrenderer unchanged. NOTGPU_SOFT=1 uses EGL surfaceless (software).
- **tools/virgl-build.sh**: virglrenderer 1.3.0 from its tarball, SHA-256 pinned. Not 1.2.0: its C11 threads emulation clashes with glibc 2.43's call_once, and 1.3.0 guards it. Built EGL only, -j2, nice'd, capped.
- **tools/notgpu-test.sh** (host): not-gpu on softpipe, started on fd 3 as NOT does, with the host Mesa's virgl over vtest (virpipe) running user/vgsmoke.c. Everything runs in bwrap with no /dev/dri, so homeai's GPU is untouched. PASS: renderer 'virgl (softpipe)', the triangle and the clear read back right, not-gpu ends with status 0.
- **NOT** (not/nt_gpu.c, not/notgpu.h): \\.\NotGpu. A socketpair is made in the program (delegated) and the program's end is an H_FILE, so reads and writes go straight between its memory and the socket. NOT takes the other end with pidfd_getfd (NOT reaches into the program, never the reverse), starts not-gpu on it (forked twice, init reaps it), and closes the program's copy. IOCTL_NOTGPU_RECV_FD takes a resource's memory (recvmsg, delegated; fstat for its size) as an H_SECTION on that fd, shared when mapped. With no not-gpu installed the open gives STATUS_OBJECT_NAME_NOT_FOUND, so the program keeps softpipe.
- **VM check**: user/ntgpu.c against user/notgpu-stub.c (a static stand-in: the VM has no GL for the real one). It got the protocol, a 64 KiB resource as a section reading the stub's bytes, and the program's write seen by the stub: 'ntgpu: device right'. In rulswtest now.
- **Step 3 started**: tools/mesa-notgpu.patch, a marked patch (267 lines). Mesa already builds virgl for Windows but not its vtest winsys. The patch builds it there with the transport on \\.\NotGpu and sections in place of mmap'd fds, makes a failed connect fail the wrap, and has wgl try virgl before softpipe, presenting through flush_frontbuffer (read back, drawn by GDI: the first presentation step). tools/mesa-build.sh NOTGPU=1 builds it; building now.
- **In-VM GL option (owner question 11)**: on Rainyday proper, not-gpu would use Alpine's prebuilt mesa and virglrenderer packages (docs/gpu.md: 3D through Alpine's Mesa), not a Mesa of ours.
- 2026-12-12: Step 3 built: tools/mesa-notgpu.patch (marked, 269 lines). tools/mesa-build.sh NOTGPU=1 applies it to its own source copy and builds softpipe plus virgl into out-notgpu (clean build PASS; the default softpipe build stays cached). The vtest code includes util/os_mman.h, which has no Windows branch; the include is skipped on Windows. Fallback check: d3ddemo with the patched opengl32 and no not-gpu draws right on softpipe (118 frames in 30 s, the host busy with the Mesa build). Known limit: Mesa's vtest code abort()s when its server hangs up, so a not-gpu that dies mid-session ends the program. That's as virpipe behaves on Linux; to soften later (a lost device instead). Not run yet: the whole chain with a real not-gpu where NOT runs. On Rainyday that needs not-gpu in the image (Alpine's mesa and virglrenderer): owner question 11.
- 2026-12-12: Packaging check (no image touched; a throwaway Alpine v3.24 root in /scratch/rainyday/us/alpine-notgpu, rootless via apk.static and bwrap):
- Alpine v3.24 has virglrenderer 1.3.0, the version pinned in virgl-build.sh. not-gpu builds under musl against Alpine's packaged libvirglrenderer.so.1. vtest's internals and the small static util libraries come from building the same 1.3.0 source inside the root (meson, gnu11 fine under musl). Runtime packages: virglrenderer, mesa-egl, mesa-dri-gallium, libepoxy, libdrm.
- Alpine's Mesa (26.1.6) has **no softpipe**: its libgallium carries only llvmpipe (and virgl, so virpipe works as a client). On Rainyday the helper's software GL would be Alpine's prebuilt llvmpipe, which links LLVM; on a GPU it's the hardware driver (radeonsi links LLVM as well, iris doesn't). Under the standing softpipe-only rule I didn't run llvmpipe, so the in-root end-to-end test stopped at EGL. Options for the owner (question 11): allow Alpine's prebuilt llvmpipe for the helper (we build no LLVM); build our own LLVM-free Mesa (softpipe) for musl, about an hour at -j2; or test only on a real GPU.
- 2026-12-12: Surviving a not-gpu death (poke 12-12, the isolation promise):
- NOT: writes to \\.\NotGpu go as sendto(MSG_NOSIGNAL), so a dead not-gpu means WriteFile fails, not SIGPIPE killing the program (programs keep SIGPIPE's default).
- Mesa (in the patch, now 317 lines): the vtest code's abort() on a lost server is gone. The connection is marked lost once, with the line 'virgl: the rendering server is gone ...: no more 3D, the program goes on'. After that, writes are dropped, reads give zeros (no fence busy) and new resources fail (GL_OUT_OF_MEMORY). At connect time, a lost server fails the wrap and wgl falls back to softpipe.
- Checked in the VM: the stub hangs up at Mesa's PING (a server dying while connecting). Mesa logged the line (write -1: EPIPE, no signal), fell back to softpipe, and d3ddemo passed (166 frames in 20 s). A death mid-frame takes the same paths (dropped writes, zero reads) but is not run yet.
- Found on the way: vtest's CREATE_RENDERER length is in bytes (its one exception). The stub and ntgpu.c had it in dwords and agreed with each other, so the earlier check passed; against Mesa the stub waited for bytes that never came. Both fixed; the suite passes.
- 2026-12-12: End to end in the VM, PASS (tools/notgpu-e2e-check.sh, with the test-only overlay tools/notgpu-overlay.sh: Alpine v3.24's virglrenderer and prebuilt llvmpipe at /opt/alp, 236 MB, nothing in the real image; poke 12-12):
- ntgl got 'virgl (LLVMPIPE (LLVM 22.1.3, 256 bits)); 4.3 (Compatibility Profile) Mesa 24.2.8'. The back buffer and the window pixels were right.
- d3ddemo (Direct3D 9 on wined3d on virgl): ok, 1616 frames in 60 s (26.9 a second; softpipe 6-8). The VM has no GPU: these are llvmpipe's numbers, in not-gpu. A real GPU needs a homeai lease and is the owner's to choose.
- Bug found on the way: NOT took not-gpu's socket for a console. stat() of /proc/PID/fd/N fails for sockets on our kernel (kernel ticket 0121), and fd_device_type took the failure for a screen. So writes went through the OEM->UTF-8 conversion and the vtest stream was mangled from the first byte >= 0x80. Fixed in NOT: a GPU handle's writes are never converted, and a failed stat reads the link's name (socket:/pipe: -> named pipe). That also helps any program writing to sockets or pipes.
- not-gpu: virglrenderer's log goes to stderr (warnings and errors). NOTGPU_LOG=debug adds every command and its input words.
- 2026-12-12: Mid-frame death checked: E2E_KILL=20 tools/notgpu-e2e-check.sh kills not-gpu (SIGKILL) 20 s into d3ddemo on virgl. Mesa printed its one line (write -1: EPIPE, no signal); the program kept running and exited by itself, status 0 (2361 frames counted in 60 s; once the server is gone the frames draw nothing). A stray fragment ('U', 'Una': the start of Mesa's 'Unable to get a valid fd' on stderr) shows up on the frame line: two writers sharing the terminal, harmless. So both deaths, during connect and mid-frame, leave the program running. Left for later: a GL program that checks glGetError will see GL_OUT_OF_MEMORY for resources created after the server is gone, but no lost-context signal (wgl has no GL_KHR_robustness reset path). That would need more Mesa patching; not worth it now.
- 2026-12-12: open -> blocked. Everything short of a real GPU done and checked in the VM (llvmpipe in not-gpu: end to end, 26.9 fps vs softpipe's 6-8; helper death during connect and mid-frame survived). Done-when needs a real GPU: plexus's is homeai's (lease from poke) or a test box; the owner picks (morning list), as well as question 11 (Alpine's packages in the image).
- 2026-12-14: 12-14, the real-GPU test prepared (poke: the NUC, not plexus: Rainyday runs only in the VM, which has no GPU, so plexus's GPU would mean vfio passthrough; the NUC's HD 6000 runs under Rainyday since 0087). tools/notgpu-nuc.sh prepare: the payload (130 MB: NOT's bundle with Wine 11.0's DLLs and Mesa's virgl opengl32, the Alpine overlay with NOTGPU_HW=1: iris and crocus, not-gpu on renderD128; ntgl, d3ddemo, d3d11tri, d2drect), each build under a memory cap and a timeout; built and its files checked. NUC_GO=yes tools/notgpu-nuc.sh run: boots the NUC into Rainyday once, unpacks into its RAM root, runs headless (NOT_DISPLAY=ppm:), reboots it back to Alpine, checks the lines. Not run: the owner's go (they want to be there), the slot agreed with rainyday.
- 2026-12-15: 12-15, on the NUC with the owner there (go given, and the NUC ours to use in lockstep with rainyday), Rainyday 17be6f5 (rainyday's full mklive of head). Run 1 failed: not-gpu had no renderer ('failed to initialize vrend winsys'), and the programs fell back to softpipe. Cause in user space: Mesa 26's libgbm loads its backend from gbm/dri_gbm.so, which wasn't in the overlay's closure. Shown under the NUC's Alpine (Linux i915, no reboot): same error without the file, renderer up with it. Fixed: notgpu-overlay.sh NOTGPU_HW=1 adds gbm/dri_gbm.so, and the wrapper sets GBM_BACKENDS_PATH. Run 2 PASS: ntgl's renderer 'virgl (Mesa Intel(R) HD Graphics 6000 (BDW GT3))', GL 4.3; d3ddemo (Direct3D 9, Wine 11) 43.6 fps, 0 calls failed (llvmpipe on plexus's much faster CPU: 84; softpipe on the NUC: 12.1); d3d11tri at FL 11_0 draws and reads back; d2drect ok. Nothing on the kernel side: drmhost-i915 carried all of it. Noise in the log: glTexStorage2DMultisample GL_SR8_EXT INVALID_ENUM, 8 times (virgl's format probe; harmless). Script fixes: the status lines' names, EGL debug and kmsg lines in the output.
- 2026-12-15: blocked -> done.
