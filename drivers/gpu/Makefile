# drivers/gpu: Linux's DRM drivers as processes (README.md; ticket 0064).
#   make            the kernel side (build/kernel.a), the host side
#                   (build/host.a) and what the kernel side still needs
#                   from the host side (build/undefined)
# The trees: DRMKMOD=, LINUX=, FREEBSD=, LKPI= (defaults under ~/gpu-ref).
DRMKMOD ?= $(HOME)/gpu-ref/drm-kmod
LINUX   ?= $(HOME)/gpu-ref/linux-6.14
export DRMKMOD LINUX
export LC_ALL := C
OUT := build
D := $(DRMKMOD)/drivers/gpu/drm

# drm-kmod's drm.ko (its drm/Makefile's SRCS, but FreeBSD's console glue,
# linux_fb.c and vt_drmfb.c), and the fbdev and client files it adds
CORE := drm_atomic.c drm_atomic_helper.c drm_atomic_state_helper.c drm_atomic_uapi.c drm_aperture.c drm_auth.c drm_buddy.c drm_blend.c drm_bridge.c drm_cache.c drm_color_mgmt.c drm_connector.c drm_crtc.c drm_crtc_helper.c drm_damage_helper.c drm_drv.c drm_dumb_buffers.c drm_edid.c drm_eld.c drm_displayid.c drm_encoder.c drm_file.c drm_flip_work.c drm_fourcc.c drm_framebuffer.c drm_gem.c drm_format_helper.c drm_gpuvm.c drm_hdmi_audio_helper.c drm_hdmi_state_helper.c drm_ioctl.c drm_lease.c drm_managed.c drm_mm.c drm_modes.c drm_mode_config.c drm_mode_object.c drm_modeset_lock.c drm_modeset_helper.c drm_os_freebsd.c drm_panel.c drm_pci.c drm_plane.c drm_plane_helper.c drm_print.c drm_prime.c drm_probe_helper.c drm_property.c drm_rect.c drm_self_refresh_helper.c drm_suballoc.c drm_syncobj.c drm_sysctl_freebsd.c drm_sysfs.c drm_vblank.c drm_vblank_work.c drm_vma_manager.c  \
	drm_fb_helper.c drm_fbdev_client.c drm_client.c drm_client_modeset.c drm_client_event.c drm_client_setup.c \
	drm_exec.c drm_hdmi_helper.c drm_writeback.c drm_panel_orientation_quirks.c drm_dp_helper.c drm_dp_mst_topology.c \
	drm_dsc_helper.c drm_scdc_helper.c drm_dp_dual_mode_helper.c drm_hdcp_helper.c drm_mipi_dsi.c \
	drm_panel_backlight_quirks.c sched_main.c sched_entity.c sched_fence.c
# Linux's own where drm-kmod has a public-domain stub that lacks what the
# drivers call (the shadow-plane helpers, drm_gem_fb_vmap), with their
# headers (linux-headers-first)
LINUX_DRM := drm_gem_atomic_helper.c drm_gem_framebuffer_helper.c drm_simple_kms_helper.c
# LinuxKPI's own .c files, on FreeBSD's primitives (which kern/ provides):
# unchanged. Not here: what DRM does not need (802.11, USB, netdev, skbuff)
FREEBSD ?= $(HOME)/gpu-ref/freebsd-src/sys
LKPISRC := $(FREEBSD)/compat/linuxkpi/common/src
LKPI_KEPT := linux_compat.c linux_pci.c linux_aperture.c linux_cmdline.c linux_i2c.c linux_i2cbb.c linux_current.c linux_devres.c linux_dmi.c linux_domain.c linux_eventfd.c linux_firmware.c \
	linux_folio.c linux_fpu.c linux_hdmi.c linux_hrtimer.c linux_idr.c linux_interrupt.c linux_kobject.c \
	linux_kthread.c linux_lock.c linux_math.c linux_page.c linux_radix.c linux_schedule.c \
	linux_seq_buf.c linux_seq_file.c linux_shmemfs.c linux_shrinker.c linux_simple_attr.c linux_siphash.c \
	linux_slab.c linux_tasklet.c linux_timesub.c linux_work.c linux_xarray.c
# drm-kmod's dma-buf module (Linux's drivers/dma-buf, GPL-2: in a process,
# never in the kernel)
DMABUF := dma-buf.c dma-fence-array.c dma-fence-chain.c dma-fence-unwrap.c dma-fence.c dma-resv.c sync_file.c

# FreeBSD's own, unchanged, on kern/'s primitives
# the kobj interfaces FreeBSD's build generates (kflags.sh makes them)
GEN := $(or $(TMPDIR),/tmp)/rainyday-gpu-arch/gen
KOBJIF := device_if.c bus_if.c pci_if.c pcib_if.c pci_iov_if.c iicbus_if.c iicbb_if.c backlight_if.c fb_if.c lkpi_iic_if.c
BSD_KEPT := $(KOBJIF) subr_rman.c subr_pctrie.c subr_sglist.c subr_msgbuf.c subr_hints.c subr_taskqueue.c subr_gtaskqueue.c subr_sbuf.c ck_epoch.c subr_kobj.c subr_bus.c \
	subr_eventhandler.c kern_sysctl.c subr_firmware.c kern_environment.c subr_prf.c subr_unit.c subr_hash.c subr_uio.c subr_scanf.c asprintf.c pci.c vga_pci.c pcib_support.c iicbus.c iicbb.c iiconf.c backlight.c \
	kern_sema.c strnstr.c
# ours: FreeBSD's primitives in a process (kern/), the hypercalls (host/)
KERN := thread.c lock.c sleep.c clock.c malloc.c misc.c vm.c init.c file.c machdep.c busdma.c pcib.c
HOST := hc.c pci.c vfiodev.c istolen.c
# ours on DRM's side: the GEM shmem helper on memfds, and what drm-kmod
# keeps static (drm/)
OURDRM := gem_memfd.c compat.c bridge.c fence.c ids.c fbdev_ttm.c debugfs.c rcu.c

vpath %.c kern drm $(GEN) $(FREEBSD)/kern $(FREEBSD)/libkern $(FREEBSD)/dev/pci $(FREEBSD)/dev/iicbus $(FREEBSD)/dev/backlight $(FREEBSD)/contrib/ck/src $(D) $(D)/clients $(D)/display $(D)/scheduler $(LKPISRC) $(DRMKMOD)/drivers/dma-buf

KOBJ := $(addprefix $(OUT)/k/,$(CORE:.c=.o) $(LKPI_KEPT:.c=.o) $(DMABUF:.c=.o) $(BSD_KEPT:.c=.o) $(KERN:.c=.o) $(OURDRM:.c=.o)) \
	$(addprefix $(OUT)/l/,$(LINUX_DRM:.c=.o))
HOBJ := $(addprefix $(OUT)/h/,$(HOST:.c=.o))

# the PCI drivers each binary registers, kept for `drmhost --ids` (drm/ids.c)
PCIWRAP := -Wl,--wrap=linux_pci_register_driver -Wl,--wrap=linux_pci_register_drm_driver

all: $(OUT)/kernel.a $(OUT)/host.a $(OUT)/undefined

$(addprefix $(GEN)/,$(KOBJIF)):
	./kflags.sh > /dev/null

$(OUT)/h/%.o: host/%.c host/hc.h
	@mkdir -p $(dir $@)
	nice $(CC) -c -O2 -g -Wall -Wextra -I../../include/uapi -idirafter $(DRMKMOD)/include/uapi -D__user= $< -o $@

# host/istolen.c's decoding on a fake configuration space (make build/istolentest)
$(OUT)/istolentest: test/istolentest.c host/istolen.c
	$(CC) -O2 -Wall -Wextra -I../../include/uapi -idirafter $(FREEBSD) -o $@ $^

$(OUT)/h/istolen.o: host/istolen.c host/hc.h
	@mkdir -p $(dir $@)
	nice $(CC) -c -O2 -g -Wall -Wextra -I../../include/uapi -idirafter $(FREEBSD) $< -o $@

$(OUT)/h/vfiodev.o: ../lib/vfiodev.c ../lib/vfiodev.h
	@mkdir -p $(dir $@)
	nice $(CC) -c -O2 -g -Wall -Wextra -I../../include/uapi $< -o $@

# the kernel side linked whole (SYSINITs are only reached through their
# linker set) into a process that starts it
$(OUT)/boot: $(OUT)/h/boot.o $(OUT)/kernel.a $(OUT)/host.a
	$(CC) -no-pie -o $@ $< -Wl,--whole-archive $(OUT)/kernel.a -Wl,--no-whole-archive $(OUT)/host.a $(PCIWRAP) -lpthread

# the primitives under load (test/ktest.c, kernel side)
$(OUT)/t/ktest.o: test/ktest.c kcc.sh kflags.sh kconfig $(FBSD_OWN)
	@mkdir -p $(dir $@)
	MOD=ktest nice ./kcc.sh $< $@

$(OUT)/ktest: $(OUT)/h/ktest-main.o $(OUT)/t/ktest.o $(OUT)/kernel.a $(OUT)/host.a
	$(CC) -no-pie -o $@ $< $(OUT)/t/ktest.o -Wl,--whole-archive $(OUT)/kernel.a -Wl,--no-whole-archive $(OUT)/host.a $(PCIWRAP) -lpthread

# the kernel side with a driver, driven in-process (host/gputest.c; on the
# gated device: in a VM, tools/gputest.sh). DRIVERS: which (Linux's,
# patches/NAME.patch)
DRIVERS ?= bochs
DOBJ := $(addprefix $(OUT)/drv/,$(DRIVERS:=.o))
# and drm-kmod's driver modules (KMODS: radeon, with ttm under it)
KMODS ?= radeon ttm
KMA := $(addprefix $(OUT)/,$(KMODS:=.a))
$(OUT)/gputest: $(OUT)/h/gputest.o $(DOBJ) $(KMA) $(OUT)/kernel.a $(OUT)/host.a
	$(CC) -static -no-pie -o $@ $< -Wl,--whole-archive $(DOBJ) $(KMA) $(OUT)/kernel.a -Wl,--no-whole-archive $(OUT)/host.a $(PCIWRAP) -lpthread

# the same, served to other processes: /dev/dri/card0 (host/drmhost.c)
$(OUT)/drmhost: $(OUT)/h/drmhost.o $(DOBJ) $(KMA) $(OUT)/kernel.a $(OUT)/host.a
	$(CC) -static -no-pie -o $@ $< -Wl,--whole-archive $(DOBJ) $(KMA) $(OUT)/kernel.a -Wl,--no-whole-archive $(OUT)/host.a $(PCIWRAP) -lpthread

# AMD's since GCN 1.2 (amdgpu, with ttm)
$(OUT)/drmhost-amdgpu: $(OUT)/h/drmhost.o $(OUT)/amdgpu.a $(OUT)/ttm.a $(OUT)/kernel.a $(OUT)/host.a
	$(CC) -static -no-pie -o $@ $< -Wl,--whole-archive $(OUT)/amdgpu.a $(OUT)/ttm.a $(OUT)/kernel.a -Wl,--no-whole-archive $(OUT)/host.a $(PCIWRAP) -lpthread

# NVIDIA's (nouveau, with ttm)
$(OUT)/drmhost-nouveau: $(OUT)/h/drmhost.o $(OUT)/nouveau.a $(OUT)/ttm.a $(OUT)/kernel.a $(OUT)/host.a
	$(CC) -static -no-pie -o $@ $< -Wl,--whole-archive $(OUT)/nouveau.a $(OUT)/ttm.a $(OUT)/kernel.a -Wl,--no-whole-archive $(OUT)/host.a $(PCIWRAP) -lpthread

# QEMU's virtio-gpu (virtio-gpu, on Linux's virtio core; no ttm)
$(OUT)/drmhost-virtio: $(OUT)/h/drmhost.o $(OUT)/virtio.a $(OUT)/kernel.a $(OUT)/host.a
	$(CC) -static -no-pie -o $@ $< -Wl,--whole-archive $(OUT)/virtio.a $(OUT)/kernel.a -Wl,--no-whole-archive $(OUT)/host.a $(PCIWRAP) -lpthread

# one per driver family: Intel's (i915, with ttm for discrete cards' memory)
$(OUT)/drmhost-i915: $(OUT)/h/drmhost.o $(OUT)/i915.a $(OUT)/ttm.a $(OUT)/kernel.a $(OUT)/host.a
	$(CC) -static -no-pie -o $@ $< -Wl,--whole-archive $(OUT)/i915.a $(OUT)/ttm.a $(OUT)/kernel.a -Wl,--no-whole-archive $(OUT)/host.a $(PCIWRAP) -lpthread

ktest: $(OUT)/ktest
	timeout 120 ./$(OUT)/ktest

boot: $(OUT)/boot
	./$(OUT)/boot

$(OUT)/host.a: $(HOBJ)
	rm -f $@
	ar rcs $@ $^

FBSD_OWN := $(shell find fbsd -name "*.h")
$(OUT)/k/%.o: %.c kcc.sh kflags.sh kconfig linux-headers linux-headers-first $(FBSD_OWN)
	@mkdir -p $(dir $@)
	MOD=$(if $(filter $(notdir $<),$(LKPI_KEPT)),linuxkpi,$(if $(filter $(notdir $<),$(DMABUF)),dmabuf,$(if $(filter $(notdir $<),$(KERN) $(BSD_KEPT)),kernel,drm))) nice ./kcc.sh $< $@
	$(if $(filter linux_page.c,$(notdir $<)),objcopy --redefine-sym vmap=lkpi_vmap_unused --redefine-sym vunmap=lkpi_vunmap_unused $@)
# (linux_page.c's vmap and vunmap: ours instead, kern/vm.c: pages are mapped
# once, where they are; theirs remaps into kernel VA, which a process lacks)

$(OUT)/l/%.o: $(LINUX)/drivers/gpu/drm/%.c kcc.sh kflags.sh kconfig linux-headers linux-headers-first $(FBSD_OWN)
	@mkdir -p $(dir $@)
	MOD=drm nice ./kcc.sh $< $@

# the drivers: Linux's, patched where LinuxKPI differs (patches/NAME.patch,
# applied to a copy in build/src)
# the patched sources kept after the link (make deletes intermediates; a
# compiler census, pxx's, wants them)
.PRECIOUS: $(OUT)/src/%.c $(OUT)/nv-src/%.c $(OUT)/vt-src/%.c

$(OUT)/src/%.c: patches/%.patch
	@mkdir -p $(dir $@)
	cp $(LINUX)/$$(sed -n 's/^--- a\/\([^	 ]*\).*/\1/p' $< | head -1) $@
	patch -s $@ < $<

$(OUT)/drv/%.o: $(OUT)/src/%.c kcc.sh kflags.sh kconfig linux-headers linux-headers-first $(FBSD_OWN) redefine.syms
	@mkdir -p $(dir $@)
	MOD=$* nice ./kcc.sh $< $@
	objcopy --redefine-syms=redefine.syms $@

# drm-kmod's driver modules (radeon, ttm): ported to LinuxKPI already,
# built as drm-kmod builds them (their sources from its module Makefiles'
# SRCS, KBUILD_MODNAME the module's), each an archive
kmodsrcs = $(shell awk '/^SRCS=/{on=1} on{for(i=1;i<=NF;i++) if($$i ~ /\.c$$/) print $$i} on && !/\\$$/{on=0}' $(DRMKMOD)/$(1)/Makefile)
RADEON := $(call kmodsrcs,radeon)
TTM := $(call kmodsrcs,ttm)
KMDEPS := kcc.sh kflags.sh kconfig linux-headers linux-headers-first $(FBSD_OWN) redefine.syms

$(OUT)/km/radeon/%.o: $(DRMKMOD)/drivers/gpu/drm/radeon/%.c $(KMDEPS)
	@mkdir -p $(dir $@)
	MOD=radeonkms nice ./kcc.sh $< $@
$(OUT)/km/ttm/%.o: $(DRMKMOD)/drivers/gpu/drm/ttm/%.c $(KMDEPS)
	@mkdir -p $(dir $@)
	MOD=ttm nice ./kcc.sh $< $@
$(OUT)/km/ttm/drm_gem_ttm_helper.o: $(DRMKMOD)/drivers/gpu/drm/drm_gem_ttm_helper.c $(KMDEPS)
	@mkdir -p $(dir $@)
	MOD=ttm nice ./kcc.sh $< $@

# i915 (its Makefile's SRCS: also those under the options we set)
I915D := $(DRMKMOD)/drivers/gpu/drm/i915
# (CONFIG_ACPI for its OpRegion, intel_opregion.c: an iGPU's VBT is there,
# host/pci.c registers the gate's copy of it at ASLS; not intel_acpi.c, the
# firmware's _DSM and video methods, which a driver process cannot reach:
# drm/i915_noacpi.c has its functions as no-ops)
I915 := $(filter-out intel_acpi.c,$(shell ./kmodsrcs.sh $(DRMKMOD)/i915/Makefile DRM_FBDEV_EMULATION)) i915_noacpi.c
define i915dir
$$(OUT)/km/i915/%.o: $(1)/%.c $$(KMDEPS) kconfig-i915kms
	@mkdir -p $$(dir $$@)
	MOD=i915kms KCFLAGS="$$(KCFLAGS)" nice ./kcc.sh $$< $$@
endef
$(foreach d,$(I915D) $(addprefix $(I915D)/,display gem gt gt/uc oa pxp soc),$(eval $(call i915dir,$(d))))
# (intel_freebsd.c defines the ACPI video registration intel_acpi.h has as a
# stub without CONFIG_ACPI: its own, unused, built as with ACPI)
$(OUT)/km/i915/%.o: KCFLAGS += -DCONFIG_ACPI
$(OUT)/km/i915/i915_noacpi.o: drm/i915_noacpi.c $(KMDEPS) kconfig-i915kms
	@mkdir -p $(dir $@)
	MOD=i915kms nice ./kcc.sh $< $@

# amdgpu (its Makefile's SRCS, each in the first of its .PATH that has it),
# with drm-kmod's options (kconfig-amdgpu): display (DC) and DC's
# floating-point code (DCN cards' display needs it; a process may use the
# FPU), SI and CIK too (radeon comes first in rainyday-gpud's table)
AMDM := $(DRMKMOD)/amd/amdgpu/Makefile
AMDOPTS := DRM_FBDEV_EMULATION DRM_AMDGPU_CIK DRM_AMDGPU_SI DRM_AMD_DC DRM_AMD_DC_SI DRM_AMD_DC_FP DRM_AMD_ISP DEBUG_FS
AMDSRC := $(shell ./kmodpaths.sh $(AMDM) src $(AMDOPTS))
AMDOBJ := $(addprefix $(OUT)/km/amdgpu/,$(notdir $(AMDSRC:.c=.o)))
AMDINC := $(addprefix -I,$(shell ./kmodpaths.sh $(AMDM) inc $(AMDOPTS)))
$(foreach s,$(AMDSRC),$(eval $(OUT)/km/amdgpu/$(notdir $(s:.c=.o)): $(s)))
$(AMDOBJ): $(KMDEPS) kconfig-amdgpu
	@mkdir -p $(dir $@)
	MOD=amdgpu KCFLAGS="$(AMDINC) -Wno-error=incompatible-pointer-types $(KCFLAGS)" nice ./kcc.sh $(filter %.c,$^) $@
$(OUT)/amdgpu.a: $(AMDOBJ)

# nouveau: Linux's (drm-kmod has none), as Linux's Kbuild lists it,
# objects kept in its tree's layout (its file names repeat)
NVD := $(LINUX)/drivers/gpu/drm/nouveau
NVSRC := $(shell ./kbuildsrcs.sh $(NVD) X86)
NVOBJ := $(addprefix $(OUT)/nv/,$(NVSRC:.c=.o)) $(OUT)/nv/rd/encoder_slave.o
$(OUT)/nv/rd/%.o: nouveau/%.c $(KMDEPS) kconfig-nouveau $(NVHDR)
	@mkdir -p $(dir $@)
	MOD=nouveau KCFLAGS="$(NVINC) $(KCFLAGS)" nice ./kcc.sh $< $@
# (its includes: its own, then ours for what LinuxKPI lacks (nouveau/include:
# empty or minimal, for options not set here), then Linux's i2c encoders')
# (and nouveau/include/rd-nouveau.h before each file: Linux's constants and
# no-ops LinuxKPI lacks; where a file needs more, patches/nouveau/NAME.patch,
# applied to a copy in build/nv-src)
NVINC := -I$(NVD)/include -I$(NVD)/include/nvkm -I$(NVD)/nvkm -I$(NVD) -Inouveau/include -I$(OUT)/nv-inc -include rd-nouveau.h
NVHDR := $(wildcard nouveau/include/*.h nouveau/include/*/*.h nouveau/include/*/*/*.h) $(OUT)/nv-inc/drm/i2c/ch7006.h
NVPATCHED := $(patsubst patches/nouveau/%.patch,%,$(shell find patches/nouveau -name '*.patch' 2>/dev/null))
$(OUT)/nv-src/%.c: patches/nouveau/%.patch
	@mkdir -p $(dir $@)
	cp $(NVD)/$*.c $@
	patch -s $@ < $<
$(addprefix $(OUT)/nv/,$(NVPATCHED:=.o)): $(OUT)/nv/%.o: $(OUT)/nv-src/%.c $(KMDEPS) kconfig-nouveau $(NVHDR)
	@mkdir -p $(dir $@)
	MOD=nouveau KCFLAGS="-I$(NVD)/$(dir $*) $(NVINC) $(KCFLAGS)" nice ./kcc.sh $< $@
$(OUT)/nv-inc/drm/i2c/ch7006.h:
	@mkdir -p $(dir $@)
	ln -sfn $(LINUX)/include/drm/i2c/ch7006.h $(LINUX)/include/drm/i2c/sil164.h $(dir $@)
$(OUT)/nv/%.o: $(NVD)/%.c $(KMDEPS) kconfig-nouveau $(NVHDR)
	@mkdir -p $(dir $@)
	MOD=nouveau KCFLAGS="$(NVINC) $(KCFLAGS)" nice ./kcc.sh $< $@
$(OUT)/nouveau.a: $(NVOBJ)

# virtio-gpu: Linux's (drm-kmod has none), with Linux's virtio core under it
# (the split and packed rings, the PCI transport) and our virtio bus
# (virtio/virtio_bus.c: Linux's virtio.c without its driver model);
# virtio/include/rd-virtio.h before each file (what LinuxKPI lacks); where a
# file needs more, patches/virtio/NAME.patch, applied to a copy in build/vt-src
VTGPU := virtgpu_debugfs virtgpu_display virtgpu_drv virtgpu_fence virtgpu_gem virtgpu_ioctl virtgpu_kms \
	virtgpu_object virtgpu_plane virtgpu_prime virtgpu_submit virtgpu_vq virtgpu_vram
VTCORE := virtio_ring virtio_pci_common virtio_pci_modern virtio_pci_modern_dev virtio_dma_buf
VTOBJ := $(addprefix $(OUT)/vt/,$(VTGPU:=.o) $(VTCORE:=.o)) $(OUT)/vt/rd/virtio_bus.o
VTINC := -Ivirtio/include -I$(OUT)/vt-inc -include rd-virtio.h -Wno-error=incompatible-pointer-types
VTHDR := $(wildcard virtio/include/*.h virtio/include/*/*.h) $(OUT)/vt-inc/.done kconfig-virtio_gpu
VTPATCHED := $(patsubst patches/virtio/%.patch,%,$(wildcard patches/virtio/*.patch))
# (Linux's virtio headers, by the names its files include them: virtio/mkinc.sh)
$(OUT)/vt-inc/.done: virtio/mkinc.sh
	./virtio/mkinc.sh $(LINUX) $(OUT)/vt-inc && touch $@
$(OUT)/vt-src/%.c: patches/virtio/%.patch
	@mkdir -p $(dir $@)
	cp $(LINUX)/$$(sed -n 's/^--- a\/\([^	 ]*\).*/\1/p' $< | head -1) $@
	patch -s $@ < $<
$(OUT)/vt/rd/%.o: virtio/%.c $(KMDEPS) $(VTHDR)
	@mkdir -p $(dir $@)
	MOD=virtio_gpu KCFLAGS="$(VTINC) $(KCFLAGS)" nice ./kcc.sh $< $@
$(addprefix $(OUT)/vt/,$(VTPATCHED:=.o)): $(OUT)/vt/%.o: $(OUT)/vt-src/%.c $(KMDEPS) $(VTHDR)
	@mkdir -p $(dir $@)
	MOD=virtio_gpu KCFLAGS="-I$(LINUX)/drivers/virtio $(VTINC) $(KCFLAGS)" nice ./kcc.sh $< $@
$(OUT)/vt/virtgpu_%.o: $(LINUX)/drivers/gpu/drm/virtio/virtgpu_%.c $(KMDEPS) $(VTHDR)
	@mkdir -p $(dir $@)
	MOD=virtio_gpu KCFLAGS="$(VTINC) $(KCFLAGS)" nice ./kcc.sh $< $@
$(OUT)/vt/virtio_%.o: $(LINUX)/drivers/virtio/virtio_%.c $(KMDEPS) $(VTHDR)
	@mkdir -p $(dir $@)
	MOD=virtio_gpu KCFLAGS="$(VTINC) $(KCFLAGS)" nice ./kcc.sh $< $@
$(OUT)/virtio.a: $(VTOBJ)

$(OUT)/i915.a: $(addprefix $(OUT)/km/i915/,$(I915:.c=.o))
$(OUT)/radeon.a: $(addprefix $(OUT)/km/radeon/,$(RADEON:.c=.o))
$(OUT)/ttm.a: $(addprefix $(OUT)/km/ttm/,$(TTM:.c=.o))
$(OUT)/nouveau.a:     # (ar q: its members' names repeat, r would replace them)
	rm -f $@
	ar qcs $@ $^
	objcopy --redefine-syms=redefine.syms $@
$(OUT)/radeon.a $(OUT)/ttm.a $(OUT)/i915.a $(OUT)/amdgpu.a $(OUT)/virtio.a:
	rm -f $@
	ar rcs $@ $^
	objcopy --redefine-syms=redefine.syms $@

# the kernel side's names that are also the C library's but mean another
# thing there (malloc and free with a malloc type, syslog's log): renamed
$(OUT)/kernel.a: $(KOBJ) redefine.syms
	rm -f $@
	ar rcs $@ $(KOBJ)
	objcopy --redefine-syms=redefine.syms $@

$(OUT)/undefined: $(OUT)/kernel.a $(OUT)/host.a
	nm -u $(OUT)/kernel.a | awk '{print $$2}' | sort -u > $@.u
	nm --defined-only $(OUT)/kernel.a $(OUT)/host.a | awk '$$2 != "U" {print $$3}' | sort -u > $@.d
	comm -23 $@.u $@.d > $@
	rm -f $@.u $@.d
	@echo "undefined: $$(wc -l < $@) (build/undefined)"

clean:
	rm -rf $(OUT)
.PHONY: boot ktest all clean
