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
