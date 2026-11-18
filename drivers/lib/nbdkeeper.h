/* nbdkeeper: disks a confined driver serves, made block devices by a
   small helper that stays root. Setting up an nbd takes CAP_SYS_ADMIN
   (on Linux and on Rainyday); the driver gives that up once its device is
   held, so before that it forks the keeper, which does only this: given
   one end of a socket and a size, it binds a free /dev/nbdN to it and
   sits in NBD_DO_IT (a thread per disk); told to let one go, it does.
   The keeper leaves when the driver does (its end of their socket
   closes), letting its disks go first. Runs on Rainyday and on Linux.
   It makes network interfaces too (a TAP takes CAP_NET_ADMIN as well):
   a USB network adapter's, whose descriptor it hands back; the
   interface goes when the driver closes that. */
#ifndef NBDKEEPER_H
#define NBDKEEPER_H

#include <stdint.h>

/* fork the keeper (before giving up root); 0, or -1 (errno) */
int nbdkeeper_start(void);
/* make a disk of the socket end fd (the keeper takes a copy: close yours),
   bytes in blocks of bsize; its nbd's number, or -errno */
int nbdkeeper_attach(int fd, uint64_t bytes, uint32_t bsize, int readonly);
/* let nbd index go (not waited for: close your end of its socket first,
   so whatever it still sends fails at once) */
void nbdkeeper_detach(int index);
/* a TAP interface (Ethernet frames, no packet information) named name
   (eth%d: the lowest free), with the link-layer address mac; its
   descriptor, its name in got (16 bytes), or -errno. Without the keeper
   (not started): made here. */
int nbdkeeper_tap(const char *name, const uint8_t *mac, char *got);

#endif
