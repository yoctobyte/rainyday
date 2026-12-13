# include/uapi: the system's interface, as Rainyday implements it

Headers a program compiles against to talk to Rainyday's kernel: `linux/vfio.h`
(the device gate), `linux/uinput.h`, `linux/seccomp.h`, `linux/audit.h`
(seccomp's architecture tags), `linux/fuse.h` (filesystems served by a process,
`kernel/fs/fuse.c`). The drivers (`drivers/`) and the kernel
(`kernel/dev/vfio.c`, `kernel/seccomp.c`) both include them, so the two
cannot disagree.

`sound/asound.h` is ALSA's interface to sound cards, which a process serves
on Rainyday (`drivers/lib/alsa.c`, usbhid's USB Audio); `tools/asoundabi.sh`
checks every number and layout in it against Linux's own header.

`rainyday/drihost.h` is Rainyday's own, not Linux's: `/dev/dri-host`, through
which a process serves a DRM device (`kernel/dev/dri.c`, `docs/gpu.md`). Unit
tests find it through `-idirafter`, behind the system's own headers.

They are written for Rainyday, not copied: the numbers and structure layouts
are Linux's, as facts of its ABI (see `PROVENANCE.md`), and must stay equal
to Linux's. Each holds only what Rainyday implements. What Linux has beyond
it is named in a comment where it would go, so a program that needs it
fails when it is compiled, not with ENOTTY when it runs. When the kernel
learns a feature, its definitions move out of the comment.

The C library's own headers (`linux/types.h`, `linux/input.h`, `sys/ioctl.h`)
come from the compiler's C library (glibc, musl, or pxx's); in the kernel,
from `kernel/include/`.
