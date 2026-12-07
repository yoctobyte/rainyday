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
