---
id: 0088
type: chore
area: build
prio: 1
parent: 
blocked-by:
owner:
created: 2026-12-07
summary: live images carry the complete source of the GPL drmhost drivers they ship
---

# 0088 live images: the drmhost drivers' complete source on the same image (PROVENANCE route 2)

What and why.

Done when: 

## Log

- 2026-12-07: opened.

The owner (12-07, via pxx-website): GPL drivers reach a machine built on
site, or shipped built with their complete source on the same image, the
way distributions ship gcc (PROVENANCE.md). tools/mklive.sh puts
drmhost-* binaries (Linux DRM code, GPL-2.0) on the image, but SOURCES
only names the upstream commits (drm-kmod, freebsd-src, linux-6.14).

To do: mklive puts the corresponding source on the image: the files of
those trees drivers/gpu's build actually used (its source lists and the
headers, from the build's dependency files), plus drivers/gpu itself (in
rainyday.tar.gz already), as /usr/src/drmhost-sources.tar.*; SOURCES
names it. Until then, an image with drmhost-* on it is not one to hand
out.
- 2026-12-11: drivers/gpu/srcs.sh OUT BINARY...: every file of the upstream trees the named drmhost binaries were built from or included: it takes the Makefile's own compile of each object (make -n -B), preprocesses it with the same flags (kdeps.sh: gcc -M), and resolves the dependency lists; plus FreeBSD's generated interface headers, the patched copies the build compiles and their originals, COMMITS and a README. drivers/gpu itself stays in rainyday.tar.gz; the compiler's headers are not taken. All five (drmhost, -i915, -amdgpu, -nouveau, -virtio): 2118 objects, 5383 files, 44 MB gzip, about 25 min at nice 19 -j2. tools/mklive.sh: with drmhost-* on the image it installs /usr/src/drmhost-sources.tar.gz (GPUSRC=, else made in GPUDIR again when a binary is newer) and SOURCES names it; with no source it stops rather than ship the drivers.
- 2026-12-11: open -> done.
