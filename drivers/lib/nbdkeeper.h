/* nbdkeeper: disks a confined driver serves, made block devices by a
   small helper that stays root. Setting up an nbd takes CAP_SYS_ADMIN
   (on Linux and on Gibux); the driver gives that up once its device is
   held, so before that it forks the keeper, which does only this: given
   one end of a socket and a size, it binds a free /dev/nbdN to it and
   sits in NBD_DO_IT (a thread per disk); told to let one go, it does.
   The keeper leaves when the driver does (its end of their socket
   closes), letting its disks go first. Runs on Gibux and on Linux. */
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

#endif
