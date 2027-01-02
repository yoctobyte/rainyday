/* Rainyday: key retention (Linux's keyrings: add_key, request_key, keyctl),
   the unit CONFIG_KEYS (keys.c). systemd gives each service a session
   keyring, cryptsetup and fscrypt keep keys there, logins have their user
   keyrings. Off: the calls are ENOSYS, as on a Linux built without
   CONFIG_KEYS, and everyone falls back. */
#ifndef RAINYDAY_KEYS_H
#define RAINYDAY_KEYS_H

#include <stdint.h>
#include <stddef.h>
#include "config.h"

struct proc;

#ifdef CONFIG_KEYS
long sys_add_key(uint64_t type, uint64_t desc, uint64_t payload, uint64_t plen, int32_t ring);
long sys_request_key(uint64_t type, uint64_t desc, uint64_t callout, int32_t dest);
long sys_keyctl(int op, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5);
void keys_fork(struct proc *c, struct proc *p, int thread);    /* the session keyring inherited */
void keys_exec(struct proc *p);         /* the thread and process keyrings dropped */
void keys_exit(struct proc *p);
long keys_proc_keys(char *buf, size_t n);       /* /proc/keys: what the reader may view */
long keys_proc_users(char *buf, size_t n);      /* /proc/key-users */
long keys_limit(int which);     /* /proc/sys/kernel/keys: 0 maxkeys, 1 maxbytes, 2 root_maxkeys, 3 root_maxbytes */
int *keys_limit_ptr(int which); /* (the same, to set) */
static inline int keys_on(void) { return 1; }
#else
#include "errno.h"
static inline long sys_add_key(uint64_t type, uint64_t desc, uint64_t payload, uint64_t plen, int32_t ring)
{
    (void)type; (void)desc; (void)payload; (void)plen; (void)ring;
    return -ENOSYS;
}
static inline long sys_request_key(uint64_t type, uint64_t desc, uint64_t callout, int32_t dest)
{
    (void)type; (void)desc; (void)callout; (void)dest;
    return -ENOSYS;
}
static inline long sys_keyctl(int op, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
{
    (void)op; (void)a2; (void)a3; (void)a4; (void)a5;
    return -ENOSYS;
}
static inline void keys_fork(struct proc *c, struct proc *p, int thread) { (void)c; (void)p; (void)thread; }
static inline void keys_exec(struct proc *p) { (void)p; }
static inline void keys_exit(struct proc *p) { (void)p; }
static inline long keys_proc_keys(char *buf, size_t n) { (void)buf; (void)n; return 0; }
static inline long keys_proc_users(char *buf, size_t n) { (void)buf; (void)n; return 0; }
static inline long keys_limit(int which) { (void)which; return 0; }
static inline int *keys_limit_ptr(int which) { (void)which; return 0; }
static inline int keys_on(void) { return 0; }      /* (no /proc/keys, as Linux without CONFIG_KEYS) */
#endif

#endif
