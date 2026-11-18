/* pxx 066259624a: "no member named 'p_list'" at the last line, from
   sys/uvm/uvm_swapstub.c preprocessed (gcc -E) and reduced by cvise; gcc
   compiles it. Still ~1900 struct/union bodies (syscallargs.h-style
   anonymous ones): the same tag-count threshold as g35, but a short
   prefix of forward declarations does not trigger this one. Compile
   with --freestanding -nostdinc. */
typedef struct __pxx_va_elem {
   }
      __pxx_va_elem;
      typedef struct __pxx_va_save {
   }
      __pxx_va_save;
                      typedef signed char __int8_t;
      typedef unsigned char __uint8_t;
      typedef short unsigned int __uint16_t;
      typedef int __int32_t;
      typedef unsigned int __uint32_t;
      typedef long int __int64_t;
      typedef long unsigned int __uint64_t;
      typedef long int __intptr_t;
      typedef long unsigned int __uintptr_t;
      typedef __int8_t int8_t;
      typedef __uint8_t uint8_t;
      typedef __int32_t int32_t;
      typedef __uint32_t uint32_t;
      typedef __int64_t int64_t;
      typedef __uint64_t uint64_t;
      typedef __uintptr_t uintptr_t;
      typedef struct label_t {
   }
      label_t;
      typedef long int register_t;
      typedef unsigned char __cpu_simple_lock_nv_t;
      typedef __uint32_t __gid_t;
      typedef __uint32_t __mode_t;
      typedef __int64_t __off_t;
      typedef __int32_t __pid_t;
      typedef __uint8_t __sa_family_t;
      typedef unsigned int __socklen_t;
      typedef __uint32_t __uid_t;
      typedef struct __tag_wctrans_t *__wctrans_t;
      typedef struct __tag_wctype_t *__wctype_t;
      typedef union {
   }
      __mbstate_t;
      typedef unsigned int u_int;
      typedef unsigned long u_long;
      typedef int64_t quad_t;
      typedef uint64_t dev_t;
      typedef uint32_t id_t;
      typedef long key_t;
      typedef int32_t lwpid_t;
      typedef int mqd_t;
      typedef volatile __cpu_simple_lock_nv_t __cpu_simple_lock_t;
                               union __semun {
    struct semid_ds *buf;
   };
      typedef unsigned int clock_t;
      typedef long unsigned int size_t;
      typedef int clockid_t;
      typedef int timer_t;
      typedef struct fd_set {
   }
      fd_set;
      typedef struct kauth_cred *kauth_cred_t;
      typedef struct {
   }
      sigset_t;
      typedef struct                sigaltstack       {
   }
      stack_t;
      enum {
   _REG_RDI = 0, _REG_RSI = 1, _REG_RDX = 2, _REG_R10 = 6, _REG_R8 = 4, _REG_R9 = 5, _REG_RCX = 3, _REG_R11 = 7, _REG_R12 = 8, _REG_R13 = 9, _REG_R14 = 10, _REG_R15 = 11, _REG_RBP = 12, _REG_RBX = 13, _REG_RAX = 14, _REG_GS = 15, _REG_FS = 16, _REG_ES = 17, _REG_DS = 18, _REG_TRAPNO = 19, _REG_ERR = 20, _REG_RIP = 21, _REG_CS = 22, _REG_RFLAGS = 23, _REG_RSP = 24, _REG_SS = 25, _NGREG = 26 };
      typedef union {
    struct {
  }
   }
      __fpregset_t;
      typedef struct {
   }
      mcontext_t;
      typedef unsigned int __greg32_t;
      typedef struct {
    union {
   struct {    int __fp_state[27];   }
 __fpchip_state;
   struct {    char __fp_xmm[512];   }
 __fp_xmm_state;
   struct {    char __fxsave[416];    char __rsvd[48];    __greg32_t __xsaveptr;    __greg32_t __xsavelen;    char __pad[40];   }
  }
   }
      __fpregset32_t;
      typedef struct {
   }
      mcontext32_t;
      typedef union sigval {
   }
      sigval_t;
      struct _ksiginfo {
    union {
   struct {    __pid_t _pid;    __uid_t _uid;    sigval_t _value;   }
 _rt;
   struct {    __pid_t _pid;    __uid_t _uid;    int _status;    clock_t _utime;    clock_t _stime;   }
 _child;
   struct {    void *_addr;    int _trap;    int _trap2;    int _trap3;   }
 _fault;
   struct {    long _band;    int _fd;   }
 _poll;
   struct {    int _sysnum;    int _retval[2];    int _error;    uint64_t _args[8];   }
 _syscall;
   struct {    int _pe_report_event;    union {     __pid_t _pe_other_pid;     lwpid_t _pe_lwp;    } _option;   }
  }
   };
      typedef struct ksiginfo {
    struct {
 }
   }
      ksiginfo_t;
      typedef union siginfo {
   }
      siginfo_t;
      typedef struct __ucontext ucontext_t;
           struct __ctassert0_struct {
   };
      struct sigaction {
    union {
  }
   };
      struct sigstack {
   };
          struct trapframe {
   };
      struct intrframe {
   };
      struct switchframe {
   };
      struct sigframe_siginfo {
   };
      struct sys_segment_descriptor {
   }
      __attribute__((__packed__));
      struct mem_segment_descriptor {
   }
      __attribute__((__packed__));
      struct common_segment_descriptor {
   }
      __attribute__((__packed__));
      typedef struct gate_descriptor idt_descriptor_t;
         struct x86_64_tss {
   }
      __attribute__((__packed__));
      struct x86_cache_info {
   };
      struct sched_param {
   };
      typedef struct _cpuset cpuset_t;
           struct timeval {
   };
      struct timezone {
   };
      struct bintime {
   };
                  struct itimerval {
   };
                                                                                 typedef union {
   }
      max_align_t;
                                                                                       struct in_addr;
                                        struct disklabel;
         typedef struct callout {
   }
      callout_t;
      typedef struct device *device_t;
                         struct ifnet;
      struct itimer {
    union {
   struct {    callout_t it_ch;    struct { struct itimer *le_next; struct itimer **le_prev; } it_rtchgq;   }
 it_real;
   struct {    struct itlist *it_vlist;    struct { struct itimer *le_next; struct itimer **le_prev; } it_list;    _Bool it_active;   }
  };
    const struct itimer_ops *it_ops;
   };
      struct ptimer {
    struct {
 }
   };
      struct ptimers {
   };
      struct schedstate_percpu {
    struct {
 }
   };
                                                 typedef struct kcondvar {
   }
      kcondvar_t;
      typedef struct percpu percpu_t;
      typedef struct percpu_cpu {
   }
      percpu_cpu_t;
      typedef struct kcpuset kcpuset_t;
      typedef struct {
   }
      ipi_msg_t;
      struct evcnt {
    union {
  };
    struct {
 }
   };
      extern struct evcntlist allevents;
      struct pic {
    struct intrstub *pic_edge_stubs;
    struct ioapic_softc *pic_ioapic;
    struct msipic *pic_msipic;
    struct intrhand *is_handlers;
    struct percpu_evcnt *is_saved_evcnt;
    struct {
 struct intrsource *sqe_next;
 }
   };
      typedef struct {
   }
      ipl_cookie_t;
      struct pcibus_attach_args;
      struct cpu_data {
    struct uvm_cpu *cpu_uvm;
    struct {
 struct buf * *tqh_last;
 }
   cpu_biodone;
    struct {
 }
   };
      struct clockframe {
   };
      struct idt_vec {
   };
      struct cpu_info {
    struct pmap *ci_pmap;
    union {
   struct {    uint64_t ci_ipending:56;    uint64_t ci_ilevel:8;   };
  }
   __attribute__((__aligned__(8)));
    const struct cpu_functions *ci_func;
    union descriptor *ci_gdt;
    struct cpu_tss *ci_tss;
   };
          struct region_descriptor;
               struct disklist {
    struct biosdisk_info {
  }
   dl_biosdisks[16];
    struct nativedisk_info {
  }
   };
        struct __ctassert3_struct {
   };
      struct orlimit {
   };
      struct pcred;
       struct uucred {
   };
      struct kmutex {
    union {
   struct {    volatile uint8_t mtxs_dummy;    ipl_cookie_t mtxs_ipl;                         __cpu_simple_lock_t mtxs_lock;    volatile uint8_t mtxs_unused;   }
  }
   };
      typedef enum {
    P_MYID = -1,  P_ALL,  P_PID,  P_LWPID,  P_PPID,  P_PGID,  P_SID,  P_CID,  P_UID,  P_GID,  P_TASKID,  P_PROJID,  P_POOLID,  P_ZONEID,  P_CTID,  P_CPUID,  P_PSETID,  _P_MAXIDTYPE = 0x7fffffff }
      idtype_t;
      typedef struct {
   }
      fsid_t;
      struct fid {
   };
      typedef struct fhandle fhandle_t;
      typedef struct krwlock krwlock_t;
      typedef struct specificdata_domain *specificdata_domain_t;
      typedef struct specificdata_container *specificdata_container_t;
      typedef struct {
    const struct wapbl_ops    *mnt_wapbl_op;
    struct wapbl *mnt_wapbl;
    struct wapbl_replay    *mnt_wapbl_replay;
    struct {
 struct vnode_impl * *tqh_last;
 }
   };
      struct quotastat;
      struct quotaidtypestat;
      struct quotaobjtypestat;
      struct quotakcursor;
      struct quotakey;
      struct quotaval;
      struct vfsops {
    int (*vfs_newvnode) (struct mount *, struct vnode *, struct vnode *,         struct vattr *, kauth_cred_t, void *,         size_t *, const void **);
    const struct vnodeopv_desc * const *vfs_opv_descs;
    struct {
 }
   };
      struct vfs_hooks {
    struct {
 }
   };
           struct export_args30 {
   };
      struct mnt_export_args30 {
   };
                                               struct vnode_iterator;
                      typedef struct mount_iterator mount_iterator_t;
      extern struct vfs_list_head vfs_list;
      typedef int acl_type_t;
      struct oldacl_entry {
   };
      struct oldacl {
   };
      struct acl_entry {
   };
      typedef struct acl_t_struct *acl_t;
      typedef enum {
    PROP_TYPE_UNKNOWN = 0x00000000,  PROP_TYPE_BOOL = 0x626f6f6c,  PROP_TYPE_NUMBER = 0x6e6d6272,  PROP_TYPE_STRING = 0x73746e67,  PROP_TYPE_DATA = 0x64617461,  PROP_TYPE_ARRAY = 0x61726179,  PROP_TYPE_DICTIONARY = 0x64696374,  PROP_TYPE_DICT_KEYSYM = 0x646b6579 }
      prop_format_t;
           typedef struct _prop_object_iterator *prop_object_iterator_t;
            typedef struct _prop_array *prop_array_t;
                                                                                             typedef struct _prop_bool *prop_bool_t;
           typedef struct _prop_data *prop_data_t;
                  typedef struct _prop_dictionary *prop_dictionary_t;
      typedef struct _prop_dictionary_keysym *prop_dictionary_keysym_t;
                                                                   typedef struct _prop_number *prop_number_t;
                                          typedef struct _prop_string *prop_string_t;
      typedef struct _prop_ingest_context *prop_ingest_context_t;
      typedef struct {
   }
      prop_ingest_table_entry;
             struct plistref {
    struct {
 struct secmodel_descr **le_prev;
 }
   };
      typedef const struct namei_simple_flags_type *namei_simple_flags_t;
                                    struct nchstats {
   };
      struct linger {
   };
      struct accept_filter_arg {
   };
      struct sockaddr {
   };
      struct sockproto {
   };
      struct sockaddr_big {
       union {
  struct {      __uint8_t sb_len;      __sa_family_t sb_family;      char sb_data[254];  };
     };
   };
      struct sockaddr_storage {
   };
      struct sockcred {
   };
      struct kinfo_pcb {
    union {
  }
   ki_s;
    union {
  }
   };
      struct msghdr {
    struct iovec *msg_iov;
   };
      struct cmsghdr {
   };
      struct sys_syscall_args {
    union {
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 }
   code;
    union {
 struct { register_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (register_t)) ? 0 : sizeof (register_t) - sizeof (register_t)]; register_t datum; }
 }
   };
      struct sys_exit_args {
    union {
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 }
   };
      struct sys_read_args {
    union {
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 }
   fd;
    union {
 struct { void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (void *)) ? 0 : sizeof (register_t) - sizeof (void *)]; void * datum; }
 }
   buf;
    union {
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 }
   };
      struct sys_write_args {
    union {
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 }
   fd;
    union {
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 }
   buf;
    union {
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 }
   };
      struct sys_open_args {
    union {
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 }
   path;
    union {
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 }
   flags;
    union {
 struct { __mode_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__mode_t)) ? 0 : sizeof (register_t) - sizeof (__mode_t)]; __mode_t datum; }
 }
   };
      struct sys_close_args {
    union {
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 }
   };
      struct compat_50_sys_wait4_args {
    union {
 struct { __pid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__pid_t)) ? 0 : sizeof (register_t) - sizeof (__pid_t)]; __pid_t datum; }
 }
   pid;
    union {
 struct { int * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int *)) ? 0 : sizeof (register_t) - sizeof (int *)]; int * datum; }
 }
   status;
    union {
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 }
   options;
    union {
 struct { struct rusage50 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct rusage50 *)) ? 0 : sizeof (register_t) - sizeof (struct rusage50 *)]; struct rusage50 * datum; }
 }
   };
      struct compat_43_sys_creat_args {
    union {
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 }
   path;
    union {
 struct { __mode_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__mode_t)) ? 0 : sizeof (register_t) - sizeof (__mode_t)]; __mode_t datum; }
 }
   };
      struct sys_link_args {
    union {
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 }
   path;
    union {
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   };
      struct sys_unlink_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   };
      struct sys_chdir_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   };
      struct sys_fchdir_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct compat_50_sys_mknod_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { __mode_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__mode_t)) ? 0 : sizeof (register_t) - sizeof (__mode_t)]; __mode_t datum; }
 be;
 }
   mode;
    union {
 register_t pad;
 struct { uint32_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (uint32_t)) ? 0 : sizeof (register_t) - sizeof (uint32_t)]; uint32_t datum; }
 be;
 }
   };
      struct sys_chmod_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { __mode_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__mode_t)) ? 0 : sizeof (register_t) - sizeof (__mode_t)]; __mode_t datum; }
 be;
 }
   };
      struct sys_chown_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { __uid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__uid_t)) ? 0 : sizeof (register_t) - sizeof (__uid_t)]; __uid_t datum; }
 be;
 }
   uid;
    union {
 register_t pad;
 struct { __gid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__gid_t)) ? 0 : sizeof (register_t) - sizeof (__gid_t)]; __gid_t datum; }
 be;
 }
   };
      struct sys_obreak_args {
    union {
 register_t pad;
 struct { char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (char *)) ? 0 : sizeof (register_t) - sizeof (char *)]; char * datum; }
 be;
 }
   };
      struct compat_20_sys_getfsstat_args {
    union {
 register_t pad;
 struct { struct statfs12 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct statfs12 *)) ? 0 : sizeof (register_t) - sizeof (struct statfs12 *)]; struct statfs12 * datum; }
 be;
 }
   buf;
    union {
 register_t pad;
 struct { long datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (long)) ? 0 : sizeof (register_t) - sizeof (long)]; long datum; }
 be;
 }
   bufsize;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct compat_43_sys_lseek_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { long datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (long)) ? 0 : sizeof (register_t) - sizeof (long)]; long datum; }
 be;
 }
   offset;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct compat_40_sys_mount_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   type;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   flags;
    union {
 register_t pad;
 struct { void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (void *)) ? 0 : sizeof (register_t) - sizeof (void *)]; void * datum; }
 be;
 }
   };
      struct sys_unmount_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_setuid_args {
    union {
 register_t pad;
 struct { __uid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__uid_t)) ? 0 : sizeof (register_t) - sizeof (__uid_t)]; __uid_t datum; }
 be;
 }
   };
      struct sys_ptrace_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   req;
    union {
 register_t pad;
 struct { __pid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__pid_t)) ? 0 : sizeof (register_t) - sizeof (__pid_t)]; __pid_t datum; }
 be;
 }
   pid;
    union {
 register_t pad;
 struct { void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (void *)) ? 0 : sizeof (register_t) - sizeof (void *)]; void * datum; }
 be;
 }
   addr;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_recvmsg_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   s;
    union {
 register_t pad;
 struct { struct msghdr * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct msghdr *)) ? 0 : sizeof (register_t) - sizeof (struct msghdr *)]; struct msghdr * datum; }
 be;
 }
   msg;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_sendmsg_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   s;
    union {
 register_t pad;
 struct { const struct msghdr * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct msghdr *)) ? 0 : sizeof (register_t) - sizeof (const struct msghdr *)]; const struct msghdr * datum; }
 be;
 }
   msg;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_recvfrom_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   s;
    union {
 register_t pad;
 struct { void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (void *)) ? 0 : sizeof (register_t) - sizeof (void *)]; void * datum; }
 be;
 }
   buf;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   len;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   flags;
    union {
 register_t pad;
 struct { struct sockaddr * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct sockaddr *)) ? 0 : sizeof (register_t) - sizeof (struct sockaddr *)]; struct sockaddr * datum; }
 be;
 }
   from;
    union {
 register_t pad;
 struct { __socklen_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__socklen_t *)) ? 0 : sizeof (register_t) - sizeof (__socklen_t *)]; __socklen_t * datum; }
 be;
 }
   };
      struct sys_accept_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   s;
    union {
 register_t pad;
 struct { struct sockaddr * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct sockaddr *)) ? 0 : sizeof (register_t) - sizeof (struct sockaddr *)]; struct sockaddr * datum; }
 be;
 }
   name;
    union {
 register_t pad;
 struct { __socklen_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__socklen_t *)) ? 0 : sizeof (register_t) - sizeof (__socklen_t *)]; __socklen_t * datum; }
 be;
 }
   };
      struct sys_getpeername_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fdes;
    union {
 register_t pad;
 struct { struct sockaddr * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct sockaddr *)) ? 0 : sizeof (register_t) - sizeof (struct sockaddr *)]; struct sockaddr * datum; }
 be;
 }
   asa;
    union {
 register_t pad;
 struct { __socklen_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__socklen_t *)) ? 0 : sizeof (register_t) - sizeof (__socklen_t *)]; __socklen_t * datum; }
 be;
 }
   };
      struct sys_getsockname_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fdes;
    union {
 register_t pad;
 struct { struct sockaddr * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct sockaddr *)) ? 0 : sizeof (register_t) - sizeof (struct sockaddr *)]; struct sockaddr * datum; }
 be;
 }
   asa;
    union {
 register_t pad;
 struct { __socklen_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__socklen_t *)) ? 0 : sizeof (register_t) - sizeof (__socklen_t *)]; __socklen_t * datum; }
 be;
 }
   };
      struct sys_access_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_chflags_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { u_long datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (u_long)) ? 0 : sizeof (register_t) - sizeof (u_long)]; u_long datum; }
 be;
 }
   };
      struct sys_pwrite_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 be;
 }
   buf;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   nbyte;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   PAD;
    union {
 register_t pad;
 struct { __off_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__off_t)) ? 0 : sizeof (register_t) - sizeof (__off_t)]; __off_t datum; }
 be;
 }
   };
      struct compat_30_sys_ntp_gettime_args {
    union {
 register_t pad;
 struct { struct ntptimeval30 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct ntptimeval30 *)) ? 0 : sizeof (register_t) - sizeof (struct ntptimeval30 *)]; struct ntptimeval30 * datum; }
 be;
 }
   };
      struct sys_ntp_adjtime_args {
    union {
 register_t pad;
 struct { struct timex * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct timex *)) ? 0 : sizeof (register_t) - sizeof (struct timex *)]; struct timex * datum; }
 be;
 }
   };
      struct sys_timerfd_create_args {
    union {
 register_t pad;
 struct { clockid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (clockid_t)) ? 0 : sizeof (register_t) - sizeof (clockid_t)]; clockid_t datum; }
 be;
 }
   clock_id;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_timerfd_settime_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   flags;
    union {
 register_t pad;
 struct { const struct itimerspec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct itimerspec *)) ? 0 : sizeof (register_t) - sizeof (const struct itimerspec *)]; const struct itimerspec * datum; }
 be;
 }
   new_value;
    union {
 register_t pad;
 struct { struct itimerspec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct itimerspec *)) ? 0 : sizeof (register_t) - sizeof (struct itimerspec *)]; struct itimerspec * datum; }
 be;
 }
   };
      struct sys_timerfd_gettime_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { struct itimerspec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct itimerspec *)) ? 0 : sizeof (register_t) - sizeof (struct itimerspec *)]; struct itimerspec * datum; }
 be;
 }
   };
      struct sys_setgid_args {
    union {
 register_t pad;
 struct { __gid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__gid_t)) ? 0 : sizeof (register_t) - sizeof (__gid_t)]; __gid_t datum; }
 be;
 }
   };
      struct sys_setegid_args {
    union {
 register_t pad;
 struct { __gid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__gid_t)) ? 0 : sizeof (register_t) - sizeof (__gid_t)]; __gid_t datum; }
 be;
 }
   };
      struct sys_seteuid_args {
    union {
 register_t pad;
 struct { __uid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__uid_t)) ? 0 : sizeof (register_t) - sizeof (__uid_t)]; __uid_t datum; }
 be;
 }
   };
      struct sys_lfs_bmapv_args {
    union {
 register_t pad;
 struct { fsid_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (fsid_t *)) ? 0 : sizeof (register_t) - sizeof (fsid_t *)]; fsid_t * datum; }
 be;
 }
   fsidp;
    union {
 register_t pad;
 struct { struct block_info * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct block_info *)) ? 0 : sizeof (register_t) - sizeof (struct block_info *)]; struct block_info * datum; }
 be;
 }
   blkiov;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_lfs_markv_args {
    union {
 register_t pad;
 struct { fsid_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (fsid_t *)) ? 0 : sizeof (register_t) - sizeof (fsid_t *)]; fsid_t * datum; }
 be;
 }
   fsidp;
    union {
 register_t pad;
 struct { struct block_info * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct block_info *)) ? 0 : sizeof (register_t) - sizeof (struct block_info *)]; struct block_info * datum; }
 be;
 }
   blkiov;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_lfs_segclean_args {
    union {
 register_t pad;
 struct { fsid_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (fsid_t *)) ? 0 : sizeof (register_t) - sizeof (fsid_t *)]; fsid_t * datum; }
 be;
 }
   fsidp;
    union {
 register_t pad;
 struct { u_long datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (u_long)) ? 0 : sizeof (register_t) - sizeof (u_long)]; u_long datum; }
 be;
 }
   };
      struct compat_50_sys_lfs_segwait_args {
    union {
 register_t pad;
 struct { fsid_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (fsid_t *)) ? 0 : sizeof (register_t) - sizeof (fsid_t *)]; fsid_t * datum; }
 be;
 }
   fsidp;
    union {
 register_t pad;
 struct { struct timeval50 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct timeval50 *)) ? 0 : sizeof (register_t) - sizeof (struct timeval50 *)]; struct timeval50 * datum; }
 be;
 }
   };
      struct compat_12_sys_stat_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { struct stat12 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct stat12 *)) ? 0 : sizeof (register_t) - sizeof (struct stat12 *)]; struct stat12 * datum; }
 be;
 }
   };
      struct compat_12_sys_fstat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { struct stat12 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct stat12 *)) ? 0 : sizeof (register_t) - sizeof (struct stat12 *)]; struct stat12 * datum; }
 be;
 }
   };
      struct compat_12_sys_lstat_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { struct stat12 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct stat12 *)) ? 0 : sizeof (register_t) - sizeof (struct stat12 *)]; struct stat12 * datum; }
 be;
 }
   };
      struct sys_pathconf_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_fpathconf_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_getsockopt2_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   s;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   level;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   name;
    union {
 register_t pad;
 struct { void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (void *)) ? 0 : sizeof (register_t) - sizeof (void *)]; void * datum; }
 be;
 }
   val;
    union {
 register_t pad;
 struct { __socklen_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__socklen_t *)) ? 0 : sizeof (register_t) - sizeof (__socklen_t *)]; __socklen_t * datum; }
 be;
 }
   };
      struct sys_getrlimit_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   which;
    union {
 register_t pad;
 struct { struct rlimit * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct rlimit *)) ? 0 : sizeof (register_t) - sizeof (struct rlimit *)]; struct rlimit * datum; }
 be;
 }
   };
      struct sys_setrlimit_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   which;
    union {
 register_t pad;
 struct { const struct rlimit * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct rlimit *)) ? 0 : sizeof (register_t) - sizeof (const struct rlimit *)]; const struct rlimit * datum; }
 be;
 }
   };
      struct compat_12_sys_getdirentries_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (char *)) ? 0 : sizeof (register_t) - sizeof (char *)]; char * datum; }
 be;
 }
   buf;
    union {
 register_t pad;
 struct { u_int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (u_int)) ? 0 : sizeof (register_t) - sizeof (u_int)]; u_int datum; }
 be;
 }
   count;
    union {
 register_t pad;
 struct { long * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (long *)) ? 0 : sizeof (register_t) - sizeof (long *)]; long * datum; }
 be;
 }
   };
      struct sys_mmap_args {
    union {
 register_t pad;
 struct { void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (void *)) ? 0 : sizeof (register_t) - sizeof (void *)]; void * datum; }
 be;
 }
   addr;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   len;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   prot;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   flags;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { long datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (long)) ? 0 : sizeof (register_t) - sizeof (long)]; long datum; }
 be;
 }
   PAD;
    union {
 register_t pad;
 struct { __off_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__off_t)) ? 0 : sizeof (register_t) - sizeof (__off_t)]; __off_t datum; }
 be;
 }
   };
      struct sys___syscall_args {
    union {
 register_t pad;
 struct { quad_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (quad_t)) ? 0 : sizeof (register_t) - sizeof (quad_t)]; quad_t datum; }
 be;
 }
   code;
    union {
 register_t pad;
 struct { register_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (register_t)) ? 0 : sizeof (register_t) - sizeof (register_t)]; register_t datum; }
 be;
 }
   };
      struct sys_lseek_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   PAD;
    union {
 register_t pad;
 struct { __off_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__off_t)) ? 0 : sizeof (register_t) - sizeof (__off_t)]; __off_t datum; }
 be;
 }
   offset;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_truncate_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   PAD;
    union {
 register_t pad;
 struct { __off_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__off_t)) ? 0 : sizeof (register_t) - sizeof (__off_t)]; __off_t datum; }
 be;
 }
   };
      struct sys_ftruncate_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   PAD;
    union {
 register_t pad;
 struct { __off_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__off_t)) ? 0 : sizeof (register_t) - sizeof (__off_t)]; __off_t datum; }
 be;
 }
   };
      struct sys___sysctl_args {
    union {
 register_t pad;
 struct { const int * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const int *)) ? 0 : sizeof (register_t) - sizeof (const int *)]; const int * datum; }
 be;
 }
   name;
    union {
 register_t pad;
 struct { u_int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (u_int)) ? 0 : sizeof (register_t) - sizeof (u_int)]; u_int datum; }
 be;
 }
   namelen;
    union {
 register_t pad;
 struct { void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (void *)) ? 0 : sizeof (register_t) - sizeof (void *)]; void * datum; }
 be;
 }
   oldv;
    union {
 register_t pad;
 struct { size_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t *)) ? 0 : sizeof (register_t) - sizeof (size_t *)]; size_t * datum; }
 be;
 }
   oldlenp;
    union {
 register_t pad;
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 be;
 }
   newv;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   };
      struct sys_mlock_args {
    union {
 register_t pad;
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 be;
 }
   addr;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   };
      struct sys_munlock_args {
    union {
 register_t pad;
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 be;
 }
   addr;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   };
      struct sys_undelete_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   };
      struct compat_50_sys_futimes_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const struct timeval50 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timeval50 *)) ? 0 : sizeof (register_t) - sizeof (const struct timeval50 *)]; const struct timeval50 * datum; }
 be;
 }
   };
      struct sys_getpgid_args {
    union {
 register_t pad;
 struct { __pid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__pid_t)) ? 0 : sizeof (register_t) - sizeof (__pid_t)]; __pid_t datum; }
 be;
 }
   };
      struct sys_reboot_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   opt;
    union {
 register_t pad;
 struct { char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (char *)) ? 0 : sizeof (register_t) - sizeof (char *)]; char * datum; }
 be;
 }
   };
      struct sys_poll_args {
    union {
 register_t pad;
 struct { struct pollfd * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct pollfd *)) ? 0 : sizeof (register_t) - sizeof (struct pollfd *)]; struct pollfd * datum; }
 be;
 }
   fds;
    union {
 register_t pad;
 struct { u_int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (u_int)) ? 0 : sizeof (register_t) - sizeof (u_int)]; u_int datum; }
 be;
 }
   nfds;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_afssys_args {
    union {
 register_t pad;
 struct { long datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (long)) ? 0 : sizeof (register_t) - sizeof (long)]; long datum; }
 be;
 }
   id;
    union {
 register_t pad;
 struct { long datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (long)) ? 0 : sizeof (register_t) - sizeof (long)]; long datum; }
 be;
 }
   a1;
    union {
 register_t pad;
 struct { long datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (long)) ? 0 : sizeof (register_t) - sizeof (long)]; long datum; }
 be;
 }
   a2;
    union {
 register_t pad;
 struct { long datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (long)) ? 0 : sizeof (register_t) - sizeof (long)]; long datum; }
 be;
 }
   a3;
    union {
 register_t pad;
 struct { long datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (long)) ? 0 : sizeof (register_t) - sizeof (long)]; long datum; }
 be;
 }
   a4;
    union {
 register_t pad;
 struct { long datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (long)) ? 0 : sizeof (register_t) - sizeof (long)]; long datum; }
 be;
 }
   a5;
    union {
 register_t pad;
 struct { long datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (long)) ? 0 : sizeof (register_t) - sizeof (long)]; long datum; }
 be;
 }
   };
      struct compat_14_sys___semctl_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   semid;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   semnum;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   cmd;
    union {
 register_t pad;
 struct { union __semun * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (union __semun *)) ? 0 : sizeof (register_t) - sizeof (union __semun *)]; union __semun * datum; }
 be;
 }
   };
      struct sys_semget_args {
    union {
 register_t pad;
 struct { key_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (key_t)) ? 0 : sizeof (register_t) - sizeof (key_t)]; key_t datum; }
 be;
 }
   key;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   nsems;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_semop_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   semid;
    union {
 register_t pad;
 struct { struct sembuf * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct sembuf *)) ? 0 : sizeof (register_t) - sizeof (struct sembuf *)]; struct sembuf * datum; }
 be;
 }
   sops;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   };
      struct sys_semconfig_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct compat_14_sys_msgctl_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   msqid;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   cmd;
    union {
 register_t pad;
 struct { struct msqid_ds14 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct msqid_ds14 *)) ? 0 : sizeof (register_t) - sizeof (struct msqid_ds14 *)]; struct msqid_ds14 * datum; }
 be;
 }
   };
      struct sys_msgget_args {
    union {
 register_t pad;
 struct { key_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (key_t)) ? 0 : sizeof (register_t) - sizeof (key_t)]; key_t datum; }
 be;
 }
   key;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_msgsnd_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   msqid;
    union {
 register_t pad;
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 be;
 }
   msgp;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   msgsz;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_msgrcv_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   msqid;
    union {
 register_t pad;
 struct { void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (void *)) ? 0 : sizeof (register_t) - sizeof (void *)]; void * datum; }
 be;
 }
   msgp;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   msgsz;
    union {
 register_t pad;
 struct { long datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (long)) ? 0 : sizeof (register_t) - sizeof (long)]; long datum; }
 be;
 }
   msgtyp;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_shmat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   shmid;
    union {
 register_t pad;
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 be;
 }
   shmaddr;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct compat_14_sys_shmctl_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   shmid;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   cmd;
    union {
 register_t pad;
 struct { struct shmid_ds14 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct shmid_ds14 *)) ? 0 : sizeof (register_t) - sizeof (struct shmid_ds14 *)]; struct shmid_ds14 * datum; }
 be;
 }
   };
      struct sys_shmdt_args {
    union {
 register_t pad;
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 be;
 }
   };
      struct sys_shmget_args {
    union {
 register_t pad;
 struct { key_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (key_t)) ? 0 : sizeof (register_t) - sizeof (key_t)]; key_t datum; }
 be;
 }
   key;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   size;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct compat_50_sys_clock_gettime_args {
    union {
 register_t pad;
 struct { clockid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (clockid_t)) ? 0 : sizeof (register_t) - sizeof (clockid_t)]; clockid_t datum; }
 be;
 }
   clock_id;
    union {
 register_t pad;
 struct { struct timespec50 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct timespec50 *)) ? 0 : sizeof (register_t) - sizeof (struct timespec50 *)]; struct timespec50 * datum; }
 be;
 }
   };
      struct compat_50_sys_clock_settime_args {
    union {
 register_t pad;
 struct { clockid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (clockid_t)) ? 0 : sizeof (register_t) - sizeof (clockid_t)]; clockid_t datum; }
 be;
 }
   clock_id;
    union {
 register_t pad;
 struct { const struct timespec50 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec50 *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec50 *)]; const struct timespec50 * datum; }
 be;
 }
   };
      struct compat_50_sys_clock_getres_args {
    union {
 register_t pad;
 struct { clockid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (clockid_t)) ? 0 : sizeof (register_t) - sizeof (clockid_t)]; clockid_t datum; }
 be;
 }
   clock_id;
    union {
 register_t pad;
 struct { struct timespec50 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct timespec50 *)) ? 0 : sizeof (register_t) - sizeof (struct timespec50 *)]; struct timespec50 * datum; }
 be;
 }
   };
      struct sys_timer_create_args {
    union {
 register_t pad;
 struct { clockid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (clockid_t)) ? 0 : sizeof (register_t) - sizeof (clockid_t)]; clockid_t datum; }
 be;
 }
   clock_id;
    union {
 register_t pad;
 struct { struct sigevent * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct sigevent *)) ? 0 : sizeof (register_t) - sizeof (struct sigevent *)]; struct sigevent * datum; }
 be;
 }
   evp;
    union {
 register_t pad;
 struct { timer_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (timer_t *)) ? 0 : sizeof (register_t) - sizeof (timer_t *)]; timer_t * datum; }
 be;
 }
   };
      struct sys_timer_delete_args {
    union {
 register_t pad;
 struct { timer_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (timer_t)) ? 0 : sizeof (register_t) - sizeof (timer_t)]; timer_t datum; }
 be;
 }
   };
      struct compat_50_sys_timer_settime_args {
    union {
 register_t pad;
 struct { timer_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (timer_t)) ? 0 : sizeof (register_t) - sizeof (timer_t)]; timer_t datum; }
 be;
 }
   timerid;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   flags;
    union {
 register_t pad;
 struct { const struct itimerspec50 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct itimerspec50 *)) ? 0 : sizeof (register_t) - sizeof (const struct itimerspec50 *)]; const struct itimerspec50 * datum; }
 be;
 }
   value;
    union {
 register_t pad;
 struct { struct itimerspec50 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct itimerspec50 *)) ? 0 : sizeof (register_t) - sizeof (struct itimerspec50 *)]; struct itimerspec50 * datum; }
 be;
 }
   };
      struct compat_50_sys_timer_gettime_args {
    union {
 register_t pad;
 struct { timer_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (timer_t)) ? 0 : sizeof (register_t) - sizeof (timer_t)]; timer_t datum; }
 be;
 }
   timerid;
    union {
 register_t pad;
 struct { struct itimerspec50 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct itimerspec50 *)) ? 0 : sizeof (register_t) - sizeof (struct itimerspec50 *)]; struct itimerspec50 * datum; }
 be;
 }
   };
      struct sys_timer_getoverrun_args {
    union {
 register_t pad;
 struct { timer_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (timer_t)) ? 0 : sizeof (register_t) - sizeof (timer_t)]; timer_t datum; }
 be;
 }
   };
      struct compat_50_sys_nanosleep_args {
    union {
 register_t pad;
 struct { const struct timespec50 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec50 *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec50 *)]; const struct timespec50 * datum; }
 be;
 }
   rqtp;
    union {
 register_t pad;
 struct { struct timespec50 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct timespec50 *)) ? 0 : sizeof (register_t) - sizeof (struct timespec50 *)]; struct timespec50 * datum; }
 be;
 }
   };
      struct sys_fchroot_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct compat_30_sys_fhopen_args {
    union {
 register_t pad;
 struct { const struct compat_30_fhandle * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct compat_30_fhandle *)) ? 0 : sizeof (register_t) - sizeof (const struct compat_30_fhandle *)]; const struct compat_30_fhandle * datum; }
 be;
 }
   fhp;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct compat_30_sys_fhstat_args {
    union {
 register_t pad;
 struct { const struct compat_30_fhandle * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct compat_30_fhandle *)) ? 0 : sizeof (register_t) - sizeof (const struct compat_30_fhandle *)]; const struct compat_30_fhandle * datum; }
 be;
 }
   fhp;
    union {
 register_t pad;
 struct { struct stat13 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct stat13 *)) ? 0 : sizeof (register_t) - sizeof (struct stat13 *)]; struct stat13 * datum; }
 be;
 }
   };
      struct sys___clock_getres50_args {
    union {
 register_t pad;
 struct { clockid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (clockid_t)) ? 0 : sizeof (register_t) - sizeof (clockid_t)]; clockid_t datum; }
 be;
 }
   clock_id;
    union {
 register_t pad;
 struct { struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct timespec *)) ? 0 : sizeof (register_t) - sizeof (struct timespec *)]; struct timespec * datum; }
 be;
 }
   };
      struct sys___nanosleep50_args {
    union {
 register_t pad;
 struct { const struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec *)]; const struct timespec * datum; }
 be;
 }
   rqtp;
    union {
 register_t pad;
 struct { struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct timespec *)) ? 0 : sizeof (register_t) - sizeof (struct timespec *)]; struct timespec * datum; }
 be;
 }
   };
      struct sys_____sigtimedwait50_args {
    union {
 register_t pad;
 struct { const sigset_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const sigset_t *)) ? 0 : sizeof (register_t) - sizeof (const sigset_t *)]; const sigset_t * datum; }
 be;
 }
   set;
    union {
 register_t pad;
 struct { siginfo_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (siginfo_t *)) ? 0 : sizeof (register_t) - sizeof (siginfo_t *)]; siginfo_t * datum; }
 be;
 }
   info;
    union {
 register_t pad;
 struct { struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct timespec *)) ? 0 : sizeof (register_t) - sizeof (struct timespec *)]; struct timespec * datum; }
 be;
 }
   };
      struct sys___mq_timedsend50_args {
    union {
 register_t pad;
 struct { mqd_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (mqd_t)) ? 0 : sizeof (register_t) - sizeof (mqd_t)]; mqd_t datum; }
 be;
 }
   mqdes;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   msg_ptr;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   msg_len;
    union {
 register_t pad;
 struct { unsigned datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (unsigned)) ? 0 : sizeof (register_t) - sizeof (unsigned)]; unsigned datum; }
 be;
 }
   msg_prio;
    union {
 register_t pad;
 struct { const struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec *)]; const struct timespec * datum; }
 be;
 }
   };
      struct sys___mq_timedreceive50_args {
    union {
 register_t pad;
 struct { mqd_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (mqd_t)) ? 0 : sizeof (register_t) - sizeof (mqd_t)]; mqd_t datum; }
 be;
 }
   mqdes;
    union {
 register_t pad;
 struct { char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (char *)) ? 0 : sizeof (register_t) - sizeof (char *)]; char * datum; }
 be;
 }
   msg_ptr;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   msg_len;
    union {
 register_t pad;
 struct { unsigned * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (unsigned *)) ? 0 : sizeof (register_t) - sizeof (unsigned *)]; unsigned * datum; }
 be;
 }
   msg_prio;
    union {
 register_t pad;
 struct { const struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec *)]; const struct timespec * datum; }
 be;
 }
   };
      struct compat_60_sys__lwp_park_args {
    union {
 register_t pad;
 struct { const struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec *)]; const struct timespec * datum; }
 be;
 }
   ts;
    union {
 register_t pad;
 struct { lwpid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (lwpid_t)) ? 0 : sizeof (register_t) - sizeof (lwpid_t)]; lwpid_t datum; }
 be;
 }
   unpark;
    union {
 register_t pad;
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 be;
 }
   hint;
    union {
 register_t pad;
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 be;
 }
   };
      struct compat_100_sys___kevent50_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const struct kevent100 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct kevent100 *)) ? 0 : sizeof (register_t) - sizeof (const struct kevent100 *)]; const struct kevent100 * datum; }
 be;
 }
   changelist;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   nchanges;
    union {
 register_t pad;
 struct { struct kevent100 * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct kevent100 *)) ? 0 : sizeof (register_t) - sizeof (struct kevent100 *)]; struct kevent100 * datum; }
 be;
 }
   eventlist;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   nevents;
    union {
 register_t pad;
 struct { const struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec *)]; const struct timespec * datum; }
 be;
 }
   };
      struct sys___pselect50_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   nd;
    union {
 register_t pad;
 struct { fd_set * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (fd_set *)) ? 0 : sizeof (register_t) - sizeof (fd_set *)]; fd_set * datum; }
 be;
 }
   in;
    union {
 register_t pad;
 struct { fd_set * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (fd_set *)) ? 0 : sizeof (register_t) - sizeof (fd_set *)]; fd_set * datum; }
 be;
 }
   ou;
    union {
 register_t pad;
 struct { fd_set * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (fd_set *)) ? 0 : sizeof (register_t) - sizeof (fd_set *)]; fd_set * datum; }
 be;
 }
   ex;
    union {
 register_t pad;
 struct { const struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec *)]; const struct timespec * datum; }
 be;
 }
   ts;
    union {
 register_t pad;
 struct { const sigset_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const sigset_t *)) ? 0 : sizeof (register_t) - sizeof (const sigset_t *)]; const sigset_t * datum; }
 be;
 }
   };
      struct sys___pollts50_args {
    union {
 register_t pad;
 struct { struct pollfd * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct pollfd *)) ? 0 : sizeof (register_t) - sizeof (struct pollfd *)]; struct pollfd * datum; }
 be;
 }
   fds;
    union {
 register_t pad;
 struct { u_int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (u_int)) ? 0 : sizeof (register_t) - sizeof (u_int)]; u_int datum; }
 be;
 }
   nfds;
    union {
 register_t pad;
 struct { const struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec *)]; const struct timespec * datum; }
 be;
 }
   ts;
    union {
 register_t pad;
 struct { const sigset_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const sigset_t *)) ? 0 : sizeof (register_t) - sizeof (const sigset_t *)]; const sigset_t * datum; }
 be;
 }
   };
      struct sys___aio_suspend50_args {
    union {
 register_t pad;
 struct { const struct aiocb *const * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct aiocb *const *)) ? 0 : sizeof (register_t) - sizeof (const struct aiocb *const *)]; const struct aiocb *const * datum; }
 be;
 }
   list;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   nent;
    union {
 register_t pad;
 struct { const struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec *)]; const struct timespec * datum; }
 be;
 }
   };
      struct sys___stat50_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { struct stat * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct stat *)) ? 0 : sizeof (register_t) - sizeof (struct stat *)]; struct stat * datum; }
 be;
 }
   };
      struct sys___fstat50_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { struct stat * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct stat *)) ? 0 : sizeof (register_t) - sizeof (struct stat *)]; struct stat * datum; }
 be;
 }
   };
      struct sys___lstat50_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { struct stat * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct stat *)) ? 0 : sizeof (register_t) - sizeof (struct stat *)]; struct stat * datum; }
 be;
 }
   };
      struct sys_____semctl50_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   semid;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   semnum;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   cmd;
    union {
 register_t pad;
 struct { union __semun * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (union __semun *)) ? 0 : sizeof (register_t) - sizeof (union __semun *)]; union __semun * datum; }
 be;
 }
   };
      struct sys___shmctl50_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   shmid;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   cmd;
    union {
 register_t pad;
 struct { struct shmid_ds * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct shmid_ds *)) ? 0 : sizeof (register_t) - sizeof (struct shmid_ds *)]; struct shmid_ds * datum; }
 be;
 }
   };
      struct sys___msgctl50_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   msqid;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   cmd;
    union {
 register_t pad;
 struct { struct msqid_ds * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct msqid_ds *)) ? 0 : sizeof (register_t) - sizeof (struct msqid_ds *)]; struct msqid_ds * datum; }
 be;
 }
   };
      struct sys___getrusage50_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   who;
    union {
 register_t pad;
 struct { struct rusage * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct rusage *)) ? 0 : sizeof (register_t) - sizeof (struct rusage *)]; struct rusage * datum; }
 be;
 }
   };
      struct sys___timer_settime50_args {
    union {
 register_t pad;
 struct { timer_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (timer_t)) ? 0 : sizeof (register_t) - sizeof (timer_t)]; timer_t datum; }
 be;
 }
   timerid;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   flags;
    union {
 register_t pad;
 struct { const struct itimerspec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct itimerspec *)) ? 0 : sizeof (register_t) - sizeof (const struct itimerspec *)]; const struct itimerspec * datum; }
 be;
 }
   value;
    union {
 register_t pad;
 struct { struct itimerspec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct itimerspec *)) ? 0 : sizeof (register_t) - sizeof (struct itimerspec *)]; struct itimerspec * datum; }
 be;
 }
   };
      struct sys___timer_gettime50_args {
    union {
 register_t pad;
 struct { timer_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (timer_t)) ? 0 : sizeof (register_t) - sizeof (timer_t)]; timer_t datum; }
 be;
 }
   timerid;
    union {
 register_t pad;
 struct { struct itimerspec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct itimerspec *)) ? 0 : sizeof (register_t) - sizeof (struct itimerspec *)]; struct itimerspec * datum; }
 be;
 }
   };
      struct sys___ntp_gettime50_args {
    union {
 register_t pad;
 struct { struct ntptimeval * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct ntptimeval *)) ? 0 : sizeof (register_t) - sizeof (struct ntptimeval *)]; struct ntptimeval * datum; }
 be;
 }
   };
      struct sys___wait450_args {
    union {
 register_t pad;
 struct { __pid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__pid_t)) ? 0 : sizeof (register_t) - sizeof (__pid_t)]; __pid_t datum; }
 be;
 }
   pid;
    union {
 register_t pad;
 struct { int * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int *)) ? 0 : sizeof (register_t) - sizeof (int *)]; int * datum; }
 be;
 }
   status;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   options;
    union {
 register_t pad;
 struct { struct rusage * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct rusage *)) ? 0 : sizeof (register_t) - sizeof (struct rusage *)]; struct rusage * datum; }
 be;
 }
   };
      struct sys___mknod50_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { __mode_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__mode_t)) ? 0 : sizeof (register_t) - sizeof (__mode_t)]; __mode_t datum; }
 be;
 }
   mode;
    union {
 register_t pad;
 struct { dev_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (dev_t)) ? 0 : sizeof (register_t) - sizeof (dev_t)]; dev_t datum; }
 be;
 }
   };
      struct sys___fhstat50_args {
    union {
 register_t pad;
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 be;
 }
   fhp;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   fh_size;
    union {
 register_t pad;
 struct { struct stat * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct stat *)) ? 0 : sizeof (register_t) - sizeof (struct stat *)]; struct stat * datum; }
 be;
 }
   };
      struct sys_pipe2_args {
    union {
 register_t pad;
 struct { int * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int *)) ? 0 : sizeof (register_t) - sizeof (int *)]; int * datum; }
 be;
 }
   fildes;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct compat_100_sys_dup3_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   from;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   to;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_kqueue1_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_paccept_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   s;
    union {
 register_t pad;
 struct { struct sockaddr * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct sockaddr *)) ? 0 : sizeof (register_t) - sizeof (struct sockaddr *)]; struct sockaddr * datum; }
 be;
 }
   name;
    union {
 register_t pad;
 struct { __socklen_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__socklen_t *)) ? 0 : sizeof (register_t) - sizeof (__socklen_t *)]; __socklen_t * datum; }
 be;
 }
   anamelen;
    union {
 register_t pad;
 struct { const sigset_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const sigset_t *)) ? 0 : sizeof (register_t) - sizeof (const sigset_t *)]; const sigset_t * datum; }
 be;
 }
   mask;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_linkat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd1;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   name1;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd2;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   name2;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_renameat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fromfd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   from;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   tofd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   };
      struct sys_mkfifoat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { __mode_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__mode_t)) ? 0 : sizeof (register_t) - sizeof (__mode_t)]; __mode_t datum; }
 be;
 }
   };
      struct sys_mknodat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { __mode_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__mode_t)) ? 0 : sizeof (register_t) - sizeof (__mode_t)]; __mode_t datum; }
 be;
 }
   mode;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   PAD;
    union {
 register_t pad;
 struct { dev_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (dev_t)) ? 0 : sizeof (register_t) - sizeof (dev_t)]; dev_t datum; }
 be;
 }
   };
      struct sys_mkdirat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { __mode_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__mode_t)) ? 0 : sizeof (register_t) - sizeof (__mode_t)]; __mode_t datum; }
 be;
 }
   };
      struct sys_faccessat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   amode;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_fchmodat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { __mode_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__mode_t)) ? 0 : sizeof (register_t) - sizeof (__mode_t)]; __mode_t datum; }
 be;
 }
   mode;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_fchownat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { __uid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__uid_t)) ? 0 : sizeof (register_t) - sizeof (__uid_t)]; __uid_t datum; }
 be;
 }
   owner;
    union {
 register_t pad;
 struct { __gid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__gid_t)) ? 0 : sizeof (register_t) - sizeof (__gid_t)]; __gid_t datum; }
 be;
 }
   group;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_fexecve_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { char *const * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (char *const *)) ? 0 : sizeof (register_t) - sizeof (char *const *)]; char *const * datum; }
 be;
 }
   argp;
    union {
 register_t pad;
 struct { char *const * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (char *const *)) ? 0 : sizeof (register_t) - sizeof (char *const *)]; char *const * datum; }
 be;
 }
   };
      struct sys_fstatat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { struct stat * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct stat *)) ? 0 : sizeof (register_t) - sizeof (struct stat *)]; struct stat * datum; }
 be;
 }
   buf;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_utimensat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { const struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec *)]; const struct timespec * datum; }
 be;
 }
   tptr;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_openat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   oflags;
    union {
 register_t pad;
 struct { __mode_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__mode_t)) ? 0 : sizeof (register_t) - sizeof (__mode_t)]; __mode_t datum; }
 be;
 }
   };
      struct sys_readlinkat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (char *)) ? 0 : sizeof (register_t) - sizeof (char *)]; char * datum; }
 be;
 }
   buf;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   };
      struct sys_symlinkat_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path1;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   };
      struct sys_unlinkat_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_futimens_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec *)]; const struct timespec * datum; }
 be;
 }
   };
      struct sys___quotactl_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { struct quotactl_args * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct quotactl_args *)) ? 0 : sizeof (register_t) - sizeof (struct quotactl_args *)]; struct quotactl_args * datum; }
 be;
 }
   };
      struct sys_posix_spawn_args {
    union {
 register_t pad;
 struct { __pid_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__pid_t *)) ? 0 : sizeof (register_t) - sizeof (__pid_t *)]; __pid_t * datum; }
 be;
 }
   pid;
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { const struct posix_spawn_file_actions * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct posix_spawn_file_actions *)) ? 0 : sizeof (register_t) - sizeof (const struct posix_spawn_file_actions *)]; const struct posix_spawn_file_actions * datum; }
 be;
 }
   file_actions;
    union {
 register_t pad;
 struct { const struct posix_spawnattr * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct posix_spawnattr *)) ? 0 : sizeof (register_t) - sizeof (const struct posix_spawnattr *)]; const struct posix_spawnattr * datum; }
 be;
 }
   attrp;
    union {
 register_t pad;
 struct { char *const * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (char *const *)) ? 0 : sizeof (register_t) - sizeof (char *const *)]; char *const * datum; }
 be;
 }
   argv;
    union {
 register_t pad;
 struct { char *const * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (char *const *)) ? 0 : sizeof (register_t) - sizeof (char *const *)]; char *const * datum; }
 be;
 }
   };
      struct sys_recvmmsg_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   s;
    union {
 register_t pad;
 struct { struct mmsghdr * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct mmsghdr *)) ? 0 : sizeof (register_t) - sizeof (struct mmsghdr *)]; struct mmsghdr * datum; }
 be;
 }
   mmsg;
    union {
 register_t pad;
 struct { unsigned int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (unsigned int)) ? 0 : sizeof (register_t) - sizeof (unsigned int)]; unsigned int datum; }
 be;
 }
   vlen;
    union {
 register_t pad;
 struct { unsigned int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (unsigned int)) ? 0 : sizeof (register_t) - sizeof (unsigned int)]; unsigned int datum; }
 be;
 }
   flags;
    union {
 register_t pad;
 struct { struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct timespec *)) ? 0 : sizeof (register_t) - sizeof (struct timespec *)]; struct timespec * datum; }
 be;
 }
   };
      struct sys_sendmmsg_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   s;
    union {
 register_t pad;
 struct { struct mmsghdr * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct mmsghdr *)) ? 0 : sizeof (register_t) - sizeof (struct mmsghdr *)]; struct mmsghdr * datum; }
 be;
 }
   mmsg;
    union {
 register_t pad;
 struct { unsigned int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (unsigned int)) ? 0 : sizeof (register_t) - sizeof (unsigned int)]; unsigned int datum; }
 be;
 }
   vlen;
    union {
 register_t pad;
 struct { unsigned int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (unsigned int)) ? 0 : sizeof (register_t) - sizeof (unsigned int)]; unsigned int datum; }
 be;
 }
   };
      struct sys_clock_nanosleep_args {
    union {
 register_t pad;
 struct { clockid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (clockid_t)) ? 0 : sizeof (register_t) - sizeof (clockid_t)]; clockid_t datum; }
 be;
 }
   clock_id;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   flags;
    union {
 register_t pad;
 struct { const struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec *)]; const struct timespec * datum; }
 be;
 }
   rqtp;
    union {
 register_t pad;
 struct { struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct timespec *)) ? 0 : sizeof (register_t) - sizeof (struct timespec *)]; struct timespec * datum; }
 be;
 }
   };
      struct sys____lwp_park60_args {
    union {
 register_t pad;
 struct { clockid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (clockid_t)) ? 0 : sizeof (register_t) - sizeof (clockid_t)]; clockid_t datum; }
 be;
 }
   clock_id;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   flags;
    union {
 register_t pad;
 struct { struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct timespec *)) ? 0 : sizeof (register_t) - sizeof (struct timespec *)]; struct timespec * datum; }
 be;
 }
   ts;
    union {
 register_t pad;
 struct { lwpid_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (lwpid_t)) ? 0 : sizeof (register_t) - sizeof (lwpid_t)]; lwpid_t datum; }
 be;
 }
   unpark;
    union {
 register_t pad;
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 be;
 }
   hint;
    union {
 register_t pad;
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 be;
 }
   };
      struct sys_posix_fallocate_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   PAD;
    union {
 register_t pad;
 struct { __off_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__off_t)) ? 0 : sizeof (register_t) - sizeof (__off_t)]; __off_t datum; }
 be;
 }
   pos;
    union {
 register_t pad;
 struct { __off_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__off_t)) ? 0 : sizeof (register_t) - sizeof (__off_t)]; __off_t datum; }
 be;
 }
   };
      struct sys_fdiscard_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   PAD;
    union {
 register_t pad;
 struct { __off_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__off_t)) ? 0 : sizeof (register_t) - sizeof (__off_t)]; __off_t datum; }
 be;
 }
   pos;
    union {
 register_t pad;
 struct { __off_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (__off_t)) ? 0 : sizeof (register_t) - sizeof (__off_t)]; __off_t datum; }
 be;
 }
   };
      struct sys_wait6_args {
    union {
 register_t pad;
 struct { idtype_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (idtype_t)) ? 0 : sizeof (register_t) - sizeof (idtype_t)]; idtype_t datum; }
 be;
 }
   idtype;
    union {
 register_t pad;
 struct { id_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (id_t)) ? 0 : sizeof (register_t) - sizeof (id_t)]; id_t datum; }
 be;
 }
   id;
    union {
 register_t pad;
 struct { int * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int *)) ? 0 : sizeof (register_t) - sizeof (int *)]; int * datum; }
 be;
 }
   status;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   options;
    union {
 register_t pad;
 struct { struct wrusage * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct wrusage *)) ? 0 : sizeof (register_t) - sizeof (struct wrusage *)]; struct wrusage * datum; }
 be;
 }
   wru;
    union {
 register_t pad;
 struct { siginfo_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (siginfo_t *)) ? 0 : sizeof (register_t) - sizeof (siginfo_t *)]; siginfo_t * datum; }
 be;
 }
   };
      struct sys_clock_getcpuclockid2_args {
    union {
 register_t pad;
 struct { idtype_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (idtype_t)) ? 0 : sizeof (register_t) - sizeof (idtype_t)]; idtype_t datum; }
 be;
 }
   idtype;
    union {
 register_t pad;
 struct { id_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (id_t)) ? 0 : sizeof (register_t) - sizeof (id_t)]; id_t datum; }
 be;
 }
   id;
    union {
 register_t pad;
 struct { clockid_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (clockid_t *)) ? 0 : sizeof (register_t) - sizeof (clockid_t *)]; clockid_t * datum; }
 be;
 }
   };
      struct sys___getvfsstat90_args {
    union {
 register_t pad;
 struct { struct statvfs * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct statvfs *)) ? 0 : sizeof (register_t) - sizeof (struct statvfs *)]; struct statvfs * datum; }
 be;
 }
   buf;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   bufsize;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys___statvfs190_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { struct statvfs * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct statvfs *)) ? 0 : sizeof (register_t) - sizeof (struct statvfs *)]; struct statvfs * datum; }
 be;
 }
   buf;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys___fstatvfs190_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { struct statvfs * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct statvfs *)) ? 0 : sizeof (register_t) - sizeof (struct statvfs *)]; struct statvfs * datum; }
 be;
 }
   buf;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys___fhstatvfs190_args {
    union {
 register_t pad;
 struct { const void * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const void *)) ? 0 : sizeof (register_t) - sizeof (const void *)]; const void * datum; }
 be;
 }
   fhp;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   fh_size;
    union {
 register_t pad;
 struct { struct statvfs * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct statvfs *)) ? 0 : sizeof (register_t) - sizeof (struct statvfs *)]; struct statvfs * datum; }
 be;
 }
   buf;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys___acl_get_link_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { acl_type_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (acl_type_t)) ? 0 : sizeof (register_t) - sizeof (acl_type_t)]; acl_type_t datum; }
 be;
 }
   type;
    union {
 register_t pad;
 struct { struct acl * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct acl *)) ? 0 : sizeof (register_t) - sizeof (struct acl *)]; struct acl * datum; }
 be;
 }
   };
      struct sys___acl_set_link_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { acl_type_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (acl_type_t)) ? 0 : sizeof (register_t) - sizeof (acl_type_t)]; acl_type_t datum; }
 be;
 }
   type;
    union {
 register_t pad;
 struct { struct acl * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct acl *)) ? 0 : sizeof (register_t) - sizeof (struct acl *)]; struct acl * datum; }
 be;
 }
   };
      struct sys___acl_delete_link_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { acl_type_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (acl_type_t)) ? 0 : sizeof (register_t) - sizeof (acl_type_t)]; acl_type_t datum; }
 be;
 }
   };
      struct sys___acl_aclcheck_link_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { acl_type_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (acl_type_t)) ? 0 : sizeof (register_t) - sizeof (acl_type_t)]; acl_type_t datum; }
 be;
 }
   type;
    union {
 register_t pad;
 struct { struct acl * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct acl *)) ? 0 : sizeof (register_t) - sizeof (struct acl *)]; struct acl * datum; }
 be;
 }
   };
      struct sys___acl_get_file_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { acl_type_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (acl_type_t)) ? 0 : sizeof (register_t) - sizeof (acl_type_t)]; acl_type_t datum; }
 be;
 }
   type;
    union {
 register_t pad;
 struct { struct acl * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct acl *)) ? 0 : sizeof (register_t) - sizeof (struct acl *)]; struct acl * datum; }
 be;
 }
   };
      struct sys___acl_set_file_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { acl_type_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (acl_type_t)) ? 0 : sizeof (register_t) - sizeof (acl_type_t)]; acl_type_t datum; }
 be;
 }
   type;
    union {
 register_t pad;
 struct { struct acl * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct acl *)) ? 0 : sizeof (register_t) - sizeof (struct acl *)]; struct acl * datum; }
 be;
 }
   };
      struct sys___acl_get_fd_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   filedes;
    union {
 register_t pad;
 struct { acl_type_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (acl_type_t)) ? 0 : sizeof (register_t) - sizeof (acl_type_t)]; acl_type_t datum; }
 be;
 }
   type;
    union {
 register_t pad;
 struct { struct acl * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct acl *)) ? 0 : sizeof (register_t) - sizeof (struct acl *)]; struct acl * datum; }
 be;
 }
   };
      struct sys___acl_set_fd_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   filedes;
    union {
 register_t pad;
 struct { acl_type_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (acl_type_t)) ? 0 : sizeof (register_t) - sizeof (acl_type_t)]; acl_type_t datum; }
 be;
 }
   type;
    union {
 register_t pad;
 struct { struct acl * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct acl *)) ? 0 : sizeof (register_t) - sizeof (struct acl *)]; struct acl * datum; }
 be;
 }
   };
      struct sys___acl_delete_file_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { acl_type_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (acl_type_t)) ? 0 : sizeof (register_t) - sizeof (acl_type_t)]; acl_type_t datum; }
 be;
 }
   };
      struct sys___acl_delete_fd_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   filedes;
    union {
 register_t pad;
 struct { acl_type_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (acl_type_t)) ? 0 : sizeof (register_t) - sizeof (acl_type_t)]; acl_type_t datum; }
 be;
 }
   };
      struct sys___acl_aclcheck_file_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { acl_type_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (acl_type_t)) ? 0 : sizeof (register_t) - sizeof (acl_type_t)]; acl_type_t datum; }
 be;
 }
   type;
    union {
 register_t pad;
 struct { struct acl * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct acl *)) ? 0 : sizeof (register_t) - sizeof (struct acl *)]; struct acl * datum; }
 be;
 }
   };
      struct sys___acl_aclcheck_fd_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   filedes;
    union {
 register_t pad;
 struct { acl_type_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (acl_type_t)) ? 0 : sizeof (register_t) - sizeof (acl_type_t)]; acl_type_t datum; }
 be;
 }
   type;
    union {
 register_t pad;
 struct { struct acl * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct acl *)) ? 0 : sizeof (register_t) - sizeof (struct acl *)]; struct acl * datum; }
 be;
 }
   };
      struct sys_lpathconf_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   path;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_memfd_create_args {
    union {
 register_t pad;
 struct { const char * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const char *)) ? 0 : sizeof (register_t) - sizeof (const char *)]; const char * datum; }
 be;
 }
   name;
    union {
 register_t pad;
 struct { unsigned int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (unsigned int)) ? 0 : sizeof (register_t) - sizeof (unsigned int)]; unsigned int datum; }
 be;
 }
   };
      struct sys___kevent100_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { const struct kevent * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct kevent *)) ? 0 : sizeof (register_t) - sizeof (const struct kevent *)]; const struct kevent * datum; }
 be;
 }
   changelist;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   nchanges;
    union {
 register_t pad;
 struct { struct kevent * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct kevent *)) ? 0 : sizeof (register_t) - sizeof (struct kevent *)]; struct kevent * datum; }
 be;
 }
   eventlist;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   nevents;
    union {
 register_t pad;
 struct { const struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec *)]; const struct timespec * datum; }
 be;
 }
   };
      struct sys_epoll_create1_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_epoll_ctl_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   epfd;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   op;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   fd;
    union {
 register_t pad;
 struct { struct epoll_event * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct epoll_event *)) ? 0 : sizeof (register_t) - sizeof (struct epoll_event *)]; struct epoll_event * datum; }
 be;
 }
   };
      struct sys_epoll_pwait2_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   epfd;
    union {
 register_t pad;
 struct { struct epoll_event * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct epoll_event *)) ? 0 : sizeof (register_t) - sizeof (struct epoll_event *)]; struct epoll_event * datum; }
 be;
 }
   events;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   maxevents;
    union {
 register_t pad;
 struct { const struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const struct timespec *)) ? 0 : sizeof (register_t) - sizeof (const struct timespec *)]; const struct timespec * datum; }
 be;
 }
   timeout;
    union {
 register_t pad;
 struct { const sigset_t * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (const sigset_t *)) ? 0 : sizeof (register_t) - sizeof (const sigset_t *)]; const sigset_t * datum; }
 be;
 }
   };
      struct sys___dup3100_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   from;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   to;
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   };
      struct sys_semtimedop_args {
    union {
 register_t pad;
 struct { int datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (int)) ? 0 : sizeof (register_t) - sizeof (int)]; int datum; }
 be;
 }
   semid;
    union {
 register_t pad;
 struct { struct sembuf * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct sembuf *)) ? 0 : sizeof (register_t) - sizeof (struct sembuf *)]; struct sembuf * datum; }
 be;
 }
   sops;
    union {
 register_t pad;
 struct { size_t datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (size_t)) ? 0 : sizeof (register_t) - sizeof (size_t)]; size_t datum; }
 be;
 }
   nsops;
    union {
 register_t pad;
 struct { struct timespec * datum; }
 le;
 struct { int8_t pad[ (sizeof (register_t) < sizeof (struct timespec *)) ? 0 : sizeof (register_t) - sizeof (struct timespec *)]; struct timespec * datum; }
 be;
 }
   };
      struct core;
      struct loadavg;
      struct pglist;
      struct uio;
      struct uvm_pctparam {
   };
      struct uvmexp_sysctl {
   };
      extern struct uvmexp uvmexp;
      struct vmtotal {
   };
      typedef struct vmem vmem_t;
      typedef struct pmap_statistics *pmap_statistics_t;
      typedef struct rb_node {
   }
      rb_node_t;
      typedef struct {
   }
      rb_tree_ops_t;
      typedef struct rb_tree {
   }
      rb_tree_t;
      struct pv_pte {
    struct {
 struct pv_entry *le_next;
 struct pv_entry **le_prev;
 }
   };
      struct pmap_page {
    union {
   rb_tree_t rb;
   struct { struct vm_page *le_next; struct vm_page **le_prev; }
 link;
   struct {    struct pv_pte pte;    struct { struct pv_entry *lh_first; } pvlist;    uint8_t attrs;   }
 s;
  }
   pp_u;
   };
                                           struct vm_page_md {
   };
                              struct pool_sysctl {
    struct {
 struct callback_entry *tqe_next;
 struct callback_entry * *tqe_prev;
 }
   };
      struct callback_head {
    struct {
 struct callback_entry *tqh_first;
 struct callback_entry * *tqh_last;
 }
   ch_q;
   };
      struct pool_allocator {
    struct {
 }
   };
      struct pool_pagelist {
   };
      struct phtree {
   struct pool_item_header *sph_root;
   };
      typedef struct {
   }
      pool_quar_t;
      struct pool {
    struct {
 }
      pr_poollist;
    struct {
 struct pool *tqe_next;
 struct pool * *tqe_prev;
 }
   };
      typedef struct pcgpair {
   }
      pcgpair_t;
      typedef struct pool_cache_group {
   }
      pcg_t;
      typedef struct pool_cache_cpu {
    struct {
 struct pool_cache *tqe_next;
 struct pool_cache * *tqe_prev;
 }
   };
                                           struct vm_anon {
   };
      struct vm_aref {
    struct vm_amap *ar_amap;
   };
            struct vm_map_entry {
    union {
   struct uvm_object *uvm_obj;
   struct vm_map *sub_map;
  }
   object;
   };
      struct uvm_map_args {
   };
      typedef struct ksiginfoq {
   }
      ksiginfoq_t;
      struct sigacts {
    struct sigact_sigdesc {
   int sd_vers;
  }
   sa_sigdesc[64];
   };
      typedef struct sigpend {
   }
      sigpend_t;
      struct sigctx {
   };
      struct coredump_iostate;
      typedef volatile const void *wchan_t;
       union fp_addr {
    struct {
   uint32_t fa_off;
  }
   }
      __attribute__((__packed__)) __attribute__((__aligned__(4)));
      struct fpacc87 {
   }
      __attribute__((__packed__)) __attribute__((__aligned__(2)));
      struct fpaccfx {
    struct fpacc87 r __attribute__((__aligned__(16)));
   };
      struct xmmreg {
    uint8_t xmm_bytes[16];
   };
      struct ymmreg {
    uint8_t ymm_bytes[16];
   };
      struct zmmreg {
    uint8_t zmm_bytes[32];
   };
      struct hi16_zmmreg {
    uint8_t zmm_bytes[64];
   };
      struct save87 {
   };
      struct __ctassert4_struct {
   };
      struct fxsave {
   }
      __attribute__((__aligned__(16)));
      struct __ctassert5_struct {
   };
      struct xsave_header {
    uint8_t xsh_fxsave[512];
   };
      struct __ctassert6_struct {
   };
      struct xsave_ymm {
    struct ymmreg xs_ymm[16];
   };
      struct __ctassert7_struct {
   };
      struct xsave_opmask {
    uint64_t xs_k[8];
   };
      struct __ctassert8_struct {
   };
      struct xsave_zmm_hi256 {
    struct zmmreg xs_zmm[16];
   };
      struct __ctassert9_struct {
   };
      struct xsave_hi16_zmm {
    struct hi16_zmmreg xs_hi16_zmm[16];
   };
      struct __ctassert10_struct {
   };
      struct xstate {
   };
      union savefpu {
   };
                                  struct reg {
   };
      struct fpreg {
   };
      struct pcb {
    uint64_t pcb_gs;
    struct dbreg *pcb_dbregs;
   };
      struct __ctassert11_struct {
   };
      struct __ctassert12_struct {
   };
      struct mdlwp {
   };
      struct mdproc {
    struct {
 struct lwp *tqe_next;
 struct lwp * *tqe_prev;
 }
   l_runq;
    union {
  }
   l_sched;
    struct {
 struct turnstile *slh_first;
 }
   l_pi_lenders;
    struct lwpctl *l_lwpctl;
    struct lcpage *l_lcpage;
    const struct syncobj *l_syncobj;
    struct {
 }
   l_sleepchain;
    struct sleepq *l_sleepq;
    struct {
 }
   l_list;
    struct {
 struct lwp *le_next;
 struct lwp **le_prev;
 }
   l_sibling;
    struct {
 struct selinfo *slh_first;
 }
   l_selwait;
    struct selcluster *l_selcluster;
    struct {
 struct lwp *le_next;
 struct lwp **le_prev;
 }
   l_sigwaiter;
    struct filedesc *l_fd;
    struct fstrans_lwp_info *l_fstrans;
    struct {
 volatile struct lockdebug *tqh_first;
 volatile struct lockdebug *volatile *tqh_last;
 }
   l_ld_locks;
    struct kdtrace_thread *l_dtrace;
   };
      extern struct lwplist alllwp;
      struct aiowaitgroup {
   };
      struct aiowaitgrouplk {
    struct file *fp;
    struct {
 }
   list;
    struct lio_req *lio;
   };
      struct aiost_file_group {
    struct {
 }
   tree;
    struct {
 struct aio_job *tqh_first;
 struct aio_job * *tqh_last;
 }
   queue;
   };
      struct aiost {
    struct {
 }
   };
      struct aiocbp {
    struct {
 }
   };
      struct aiost_list {
   };
      struct aiosp {
    struct {
 }
   jobs;
    struct aiocbp_list *aio_hash;
    struct aiost_file_tree *fg_root;
   };
      struct aioproc {
   };
                         struct mq_attr {
   };
      struct klist {
   };
      struct winsize {
   };
      struct ptmget {
   };
      struct ttysize {
   };
      struct ioctl_pt {
   };
      struct ttychars {
   };
      struct tchars {
   };
      struct ltchars {
   };
      struct sgttyb {
   };
      struct kfilter_mapping {
    struct {
 struct knote *sle_next;
 }
   kn_link;
    struct {
 struct knote *sle_next;
 }
   kn_selnext;
    struct {
 struct knote *tqe_next;
 struct knote * *tqe_prev;
 }
   kn_tqe;
    struct kqueue *kn_kq;
    const struct filterops *kn_fop;
    struct kfilter *kn_kfilter;
   };
      struct kevent_ops {
    struct {
 struct selinfo *sle_next;
 }
   sel_chain;
    struct {
 struct mq_msg *tqh_first;
 struct mq_msg * *tqh_last;
 }
   mq_head[1 + 32];
    struct {
 struct mqueue *le_next;
 struct mqueue **le_prev;
 }
   mq_list;
    struct {
 struct mq_msg *tqe_next;
 struct mq_msg * *tqe_prev;
 }
   msg_queue;
   }
      mq_msg_t;
           struct radix_tree {
   };
      struct uprof {
   };
      struct pstats {
    struct plimit * pl_sv_limit;
   };
       struct session {
    struct tty *s_ttyp;
   };
      struct pgrp {
    struct {
 struct proc *lh_first;
 }
   pg_members;
   };
      struct ras;
      struct emul {
    struct sc_autoload *e_sc_autoload;
    void (*e_proc_exec)(struct proc *, struct exec_package *);
    struct sysctlnode *e_sysctlovly;
    void (*e_dtrace_syscall)(uint32_t, register_t,        const struct sysent *, const void *,        const register_t *, int);
   };
      struct vmspace;
      struct proc {
    struct {
 struct proc *le_next;
 struct proc **le_prev;
 }
   p_list;
    int p_flag;
   };
                                                                static __inline struct proc * _proclist_skipmarker(struct proc *p0) {
    struct proc *p = p0;
    while (p != ((void *)0) && p->p_flag & 0x80000000)   p = ((p)->p_list.le_next);
   }
