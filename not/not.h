/* NOT (nilOT: OT, "old technology", is our name for the NT interface): the userland server of NT processes (ticket 0084).
   Shared by its files: not.c (the loop, calls, delegation), nt_proc.c
   (processes, threads, the system), nt_mem.c (virtual memory),
   nt_file.c (files, sections), nt_sync.c (events, waits), nt_csr.c
   (the CSR server's part: kernel32's connects), nt_reg.c (the registry). */
#ifndef NOT_H
#define NOT_H
#include <stdint.h>
#include <stddef.h>
#include <rainyday/rulsw.h>

#define STATUS_SUCCESS              0x00000000u
#define STATUS_PENDING              0x00000103u
#define STATUS_USER_APC             0x000000C0u
#define STATUS_BUFFER_OVERFLOW      0x80000005u
#define STATUS_NO_MORE_ENTRIES      0x8000001Au
#define STATUS_UNSUCCESSFUL         0xC0000001u
#define STATUS_NOT_IMPLEMENTED      0xC0000002u
#define STATUS_NOT_SUPPORTED            0xC00000BBu
#define STATUS_INVALID_INFO_CLASS   0xC0000003u
#define STATUS_INFO_LENGTH_MISMATCH 0xC0000004u
#define STATUS_ACCESS_VIOLATION     0xC0000005u
#define STATUS_INVALID_HANDLE       0xC0000008u
#define STATUS_INVALID_PARAMETER    0xC000000Du
#define STATUS_NO_SUCH_FILE         0xC000000Fu
#define STATUS_END_OF_FILE          0xC0000011u
#define STATUS_NO_MEMORY            0xC0000017u
#define STATUS_CONFLICTING_ADDRESSES 0xC0000018u
#define STATUS_MEMORY_NOT_ALLOCATED 0xC00000A0u
#define STATUS_ACCESS_DENIED        0xC0000022u
#define STATUS_BUFFER_TOO_SMALL     0xC0000023u
#define STATUS_OBJECT_TYPE_MISMATCH 0xC0000024u
#define STATUS_OBJECT_NAME_INVALID  0xC0000033u
#define STATUS_OBJECT_NAME_NOT_FOUND 0xC0000034u
#define STATUS_OBJECT_NAME_COLLISION 0xC0000035u
#define STATUS_OBJECT_PATH_NOT_FOUND 0xC000003Au
#define STATUS_SECTION_NOT_IMAGE    0xC0000049u
#define STATUS_INVALID_IMAGE_FORMAT 0xC000007Bu
#define STATUS_INVALID_IMAGE_NOT_MZ 0xC000012Fu
#define STATUS_INSUFFICIENT_RESOURCES 0xC000009Au
#define STATUS_FILE_IS_A_DIRECTORY  0xC00000BAu
#define STATUS_NOT_A_DIRECTORY      0xC0000103u
#define STATUS_PORT_NOT_SET         0xC0000353u
#define STATUS_IO_DEVICE_ERROR      0xC0000185u
#define STATUS_INVALID_PAGE_PROTECTION 0xC0000045u
#define STATUS_IMAGE_NOT_AT_BASE    0x40000003u

/* Linux x86-64 system call numbers NOT delegates */
enum { L_read = 0, L_write = 1, L_open = 2, L_close = 3, L_fstat = 5, L_lseek = 8, L_mmap = 9,
       L_mprotect = 10, L_munmap = 11, L_pread64 = 17, L_pwrite64 = 18, L_exit_group = 231,
       L_dup = 32, L_memfd_create = 319, L_openat = 257, L_mkdirat = 258, L_newfstatat = 262, L_ftruncate = 77, L_fsync = 74, L_rename = 82, L_unlinkat = 263, L_utimensat = 280 };

/* a call in progress: NOT's state for it until its answer */
struct call {
    struct rulsw_req q;
    void (*k)(struct call *c, int64_t result);  /* where the delegated call's result goes */
    uint64_t v[12];                             /* the handler's own */
    void *p;
    int busy;                                   /* a pending wait asked something of: not answered meanwhile */
    int inherit;                                /* its OBJECT_ATTRIBUTES ask OBJ_INHERIT: the handles it makes */
    int traced;                                 /* NOT_TRACE logged it: with "result" too, its answer logged */
    int sa_n;                                   /* (arg's cache of the stack's arguments 4..: how many read, -1 none) */
    uint64_t sa[12];
    int wow;                                    /* a 32-bit caller's (WoW64, 0200: nt_csr.c's NtWow64Call): its
                                                   arguments made 64-bit here, the structures they point at 32-bit */
    void (*k32)(struct call *c, int64_t result);/* (a WoW64 mmap's own continuation: MAP_32BIT's 1 GiB full, the
                                                   call again in a gap below 4 GiB) */
    uint64_t m32[7];                            /* (its arguments, and the gaps tried) */
};

extern int verbose;

uint64_t arg(struct call *c, int i);            /* the i-th argument (0..), 0 if unreadable */
int peek(int pid, uint64_t addr, void *buf, size_t n);
int thread_live_tid(int pid);
/* work in another process: go(req, held) runs once a thread of pid is held; its Linux calls delegated on held
   (their results to the continuations with held: remote_req gives req); remote_end(held) when done */
typedef void remote_fn(struct call *req, struct call *held);
void remote_run(int pid, struct call *req, remote_fn *go);
struct call *remote_req(struct call *held);
int thread_inject(int pid, uint64_t entry, uint64_t param);    /* NOT's own thread in pid: entry(param) */
void remote_end(struct call *held);                   /* nt_thread.c: a running thread's tid, not pid's (0: none) */
int poke(int pid, uint64_t addr, const void *buf, size_t n);
int traced(const char *name);
void nt_where(struct call *c, uint64_t a, char *out, size_t n);   /* ("module+offset", else "": nt_thread.c) */
void done(struct call *c, uint32_t status);     /* the answer; c is freed */
void done_value(struct call *c, uint64_t value);/* (win32k's calls: a value, 64 bits, not a status) */
/* k 0: a call that does not come back (exit_group); c is freed */
void delegate(struct call *c, void (*k)(struct call *, int64_t), uint64_t nr,
              uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5);
uint32_t out(struct call *c, uint64_t addr, uint64_t room, const void *data, uint64_t n, uint64_t retlen);
uint64_t peb_of(struct call *c);
/* room in the client for data a delegated call reads (a path): below its
   stack pointer, where nothing lives while it waits (x64 Windows code
   keeps no red zone); slot 0.. for more than one at a time */
uint64_t scratch(struct call *c, int slot, const void *data, size_t n);
void threads_show(void);                    /* (SIGUSR2: each live thread's rip, stack, modules: nt_thread.c) */
uint32_t from_errno(int64_t r);                 /* a failed Linux call's -errno as an NTSTATUS */
/* a UNICODE_STRING (in the client, at addr) as UTF-8 into buf; 0 or a status */
uint32_t read_ustr(struct call *c, uint64_t addr, char *buf, size_t n);
/* (the same: bytes of UTF-16 at addr) */
/* a Linux pid or tid as NT shows ids: multiples of 4, as Windows' (gdi32 masks the low bits) */
#define NT_ID(id) ((uint64_t)(uint32_t)(id) << 2)
size_t utf8(uint32_t ch, char *o);              /* a character as UTF-8: its length */
uint32_t read_wstr(struct call *c, uint64_t addr, uint32_t bytes, char *buf, size_t n);
const char *dos_runner(void);           /* (0218: nt_file.c: the DOS runner installed, else 0) */
int dos_image(const char *path, const uint8_t *hdr, long n);
const char *win16_runner(void);         /* (0218: otvdm.exe at C:\otvdm, its Linux path; else 0) */
int ne_image(const uint8_t *hdr, long n);
/* an OBJECT_ATTRIBUTES' name (RootDirectory must be 0 for now) */
uint32_t read_oa_name(struct call *c, uint64_t oa, char *buf, size_t n);

/* handles: per process, each a kind and its data */
enum { H_FREE, H_FILE, H_KEY, H_SECTION, H_EVENT, H_PORT, H_DIR, H_KEYED, H_THREAD, H_MUTANT, H_SEMAPHORE, H_TIMER, H_LINK, H_DEVICE, H_PIPE, H_IOCP, H_PROCESS, H_TOKEN, H_AFD, H_JOB };
struct handle {
    int kind;
    int fd;                                     /* H_FILE, H_SECTION: the client's fd */
    int fd_pid;                                 /* (0: fd is the handle's process's; else that process's, till
                                                   its own: a handle duplicated into a process not started) */
    uint64_t x[6];                              /* (H_SECTION: x[4] its data's start in its fd, 0 but for not-gpu's;
                                                   x[5] 1: the pagefile's, a memfd of the process) */
    char *name;                                 /* its NT name (for names relative to it) */
    char *path;                                 /* its Linux path */
    struct obj *o;                              /* H_EVENT, H_MUTANT, H_SEMAPHORE, H_TIMER: the object (nt_sync.c) */
    uint32_t access;                            /* granted (as asked; 0: not recorded, everything) */
    int inherit;                                /* OBJ_INHERIT: a child made with bInheritHandles gets it */
};
void obj_put(struct obj *o);                    /* a handle's reference dropped */
struct obj *obj_get(struct obj *o);             /* another one (0: 0) */
int process_alive(int pid);                     /* NOT knows it (not gone) */
struct handle *handle_get(int pid, uint64_t h, int kind);
void file_locks_process_gone(int pid);
void file_locks_drop(int pid, uint64_t h);              /* nt_file.c: a closed handle's byte-range locks */   /* 0: none of that kind */
uint64_t handle_new(int pid, int kind, struct handle **out);/* 0: no room */
void handle_free(int pid, uint64_t h);
int client_pids(int *out, int max);
int client_handles(int pid);
/* named pipes (nt_pipe.c) */
int pipe_open(struct call *c, const char *nt, uint32_t options);    /* 0: not a pipe's name */
void pipe_rw(struct call *c, struct handle *h, int write);
int pipe_query_info(struct call *c, struct handle *h);              /* 0: not a class it answers */
int pipe_set_info(struct call *c, struct handle *h);
void pipe_handle_dup(struct handle *h);
void pipe_handle_close(struct handle *h);
int pipes_gone(uint64_t tag);
void pipes_process_gone(int pid);
void pipes_tick(void);
int pipe_cancel(int pid, struct handle *h);     /* its overlapped operations: cancelled; how many */
/* LPC ports (nt_port.c) */
void lpc_connect(struct call *c, const char *name, int secure);
int port_handle_is_lpc(int pid, uint64_t h);
void nt_request_wait_reply_port_lpc(struct call *c);
void port_handle_close(struct handle *h);
void port_handle_dup(struct handle *h);
int ports_gone(uint64_t tag);
void ports_tick(void);
void ports_init(void);
void iocp_handle_close(struct handle *h);
void iocp_handle_dup(struct handle *h);
struct iocp;
int iocp_post(struct iocp *q, uint64_t key, uint64_t ctx, uint32_t status, uint64_t info);
struct iocp *iocp_ref(int pid, uint64_t h);     /* a port's, referenced (0: not a port) */
void iocp_unref(struct iocp *q);
struct pollfd;
/* Winsock's AFD over Linux sockets (nt_afd.c) */
int afd_open(struct call *c, const char *nt, uint64_t ea, uint32_t ealen);  /* 0: not AFD's name */
void afd_ioctl(struct call *c, struct handle *h);
int afd_set_info(struct call *c, struct handle *h);     /* 0: not a class it sets */
void afd_handle_dup(struct handle *h);
void afd_handle_close(struct handle *h);
void afds_process_gone(int pid);
int afd_cancel(int pid, struct handle *h);
int afd_pollfds(struct pollfd *pf, int max);    /* the sockets to watch, into pf; how many */
void afd_polled(const struct pollfd *pf, int n);
/* directory change notification (nt_dirwatch.c) */
int dirwatch_pollfd(struct pollfd *pf);         /* the inotify fd into pf: 1, or none: 0 */
void dirwatch_polled(const struct pollfd *pf);
void dirwatch_drop(int pid, uint64_t h);        /* a handle closed (~0: the process gone) */
int dirwatch_cancel(int pid, uint64_t h);       /* NtCancelIoFile: its waiting calls; how many */
uint32_t file_bind_port(int pid, uint64_t h, uint64_t port, uint64_t key);   /* FileCompletionInformation on a file */
int file_port_post(int pid, uint64_t h, uint64_t ctx, uint32_t st, uint64_t info);   /* its packet, if bound */
uint32_t file_port_modes(int pid, uint64_t h, uint32_t fl);   /* SetFileCompletionNotificationModes' flags */
int file_port_post_now(int pid, uint64_t h, uint64_t ctx, uint32_t st, uint64_t info);   /* an at-once end's packet (or none) */
void job_handle_dup(struct handle *h);          /* job objects (nt_proc.c) */
void job_handle_close(struct handle *h);
int proc_pid_of(int pid, uint64_t h);           /* a process handle's Linux pid (nt_spawn.c), 0: none */
void proc_kill_pid(int lpid, uint32_t code);
void nt_notify_change_directory_file(struct call *c);
int afd_tick(void);                             /* the ms till a select's timeout (-1: none) */
int con_connect(int pid, uint64_t had, int console_app, uint64_t ctrl, uint64_t h[5]);    /* nt_con.c: consoles on terminals */
int con_call(struct call *c, uint32_t api);
void con_process_gone(int pid);
void con_new_process(int pid, int parent, int newgroup);    /* (its process group) */
int con_session_end(uint32_t event);    /* logoff 5, shutdown 6 to every console; the consoles left */
int con_pollfds(struct pollfd *pf, int max);
void con_polled(const struct pollfd *pf, int n);
int con_tick(void);
void con_dump(void);                    /* (SIGUSR2: the consoles, held calls; 0127) */
int w32k_char_key(uint32_t ch, uint16_t *vk, uint16_t *sc, int *shift);
uint16_t w32k_vk_scan(uint32_t vk);
struct obj *event_named_new(const char *name, int set, int manual);   /* NOT's own, kept (nt_sync.c) */
struct obj *event_ref(int pid, uint64_t h);     /* an event's object, referenced (0: not an event) */
void event_obj_set(struct obj *o, int set);
struct obj *event_obj_new(int set, int manual);
void process_gone(int pid);

/* the handlers (by name, in not.c's table) */
typedef void handler(struct call *c);
/* nt_spawn.c: processes made by others */
struct fdmove { int pid, fd, to; };
void handles_take_fds(int pid, struct fdmove *f, int *n, int max);
void handles_inherit(int from, int to);
void profiles_init(void);
handler nt_power_information;                       /* nt_file.c: the profiles' folders, made when missing */         /* not.c: the inheritable ones, at the same values */
handler nt_set_information_object;     /* not.c: fds from others: told, renumbered */
handler nt_apphelp_cache_control, nt_allocate_locally_unique_id, nt_set_uuid_seed;
handler nt_create_process_ex, nt_create_process, nt_read_virtual_memory, nt_write_virtual_memory;
void proc_handle_close(struct handle *h);
void proc_handle_dup(struct handle *h);
int proc_handle_signaled(struct handle *h);
int proc_handle_pid(int pid, uint64_t h);
uint64_t proc_self_handle(int pid, uint32_t access, struct handle **out);
uint64_t proc_open_handle(int pid, uint64_t ntid, uint32_t access);
void procs_process_gone(int pid);
int proc_handle_is_self(int pid, uint64_t h);
int proc_is_pending(int pid);                   /* made, not started yet */
void proc_exiting(int pid, uint32_t code);
void procs_tick(void);
int proc_mem(struct call *c, int op);           /* 0 allocate, 1 free, 2 protect, 3 query; 1: answered */
int proc_create_thread(struct call *c);
int proc_resume(struct call *c);
int proc_query(struct call *c);
int proc_query_thread(struct call *c);
int proc_terminate(struct call *c);
handler nt_create_io_completion, nt_open_io_completion, nt_set_io_completion, nt_remove_io_completion,
        nt_query_io_completion;
handler nt_flush_buffers_file, nt_cancel_io_file, nt_cancel_io_file_ex;
handler nt_create_port, nt_listen_port, nt_accept_connect_port, nt_complete_connect_port, nt_request_port,
        nt_reply_port, nt_reply_wait_receive_port, nt_reply_wait_receive_port_ex;
handler nt_query_information_process, nt_open_process, nt_open_thread, nt_create_job_object,
    nt_set_information_job_object, nt_query_information_job_object, nt_assign_process_to_job_object, nt_is_process_in_job, nt_set_information_process, nt_query_system_information,
        nt_query_information_thread, nt_set_information_thread, nt_terminate_process, nt_test_alert,
        nt_query_performance_counter, nt_query_default_locale, nt_query_default_ui_language,
        nt_query_install_ui_language;
handler nt_allocate_virtual_memory, nt_free_virtual_memory, nt_protect_virtual_memory,
        nt_query_virtual_memory, nt_flush_instruction_cache,
    nt_flush_virtual_memory, nt_lock_virtual_memory, nt_unlock_virtual_memory;
handler nt_create_named_pipe_file, nt_fs_control_file;
handler nt_read_file, nt_write_file, nt_close, nt_query_object, nt_open_file, nt_create_file,
        nt_query_attributes_file, nt_query_full_attributes_file, nt_query_information_file, nt_create_section, nt_map_view_of_section,
        nt_unmap_view_of_section, nt_are_mapped_files_the_same, nt_query_volume_information_file, nt_query_section,
        nt_query_directory_file, nt_open_section;
handler nt_open_key, nt_create_key, nt_query_value_key, nt_enumerate_value_key, nt_set_value_key,
        nt_delete_value_key, nt_delete_key, nt_query_key, nt_enumerate_key, nt_flush_key, nt_notify_change_key;
/* paths (nt_file.c): an NT name as a Linux path (all but the last component must exist); a Linux path as DOS */
uint32_t nt_to_linux(const char *nt, char *lin, size_t n);
void linux_to_dos(const char *lin, char *dos, size_t n);
/* the host device (nt_host.c): \\.\\NotHost, the host desktop's dialogs for comdlg32 */
void host_device_open(struct call *c);
handler nt_device_io_control_file;
int host_gone(uint64_t tag);                    /* a call it holds went (RULSW_GONE): freed, 1 */
void host_answer(uint64_t cookie, int kind, int32_t index, const char *body, uint32_t len);
void reg_init(void);                            /* the registry read in (nt_reg.c) */
void reg_tick(void);
void reg_put(const char *path, const char *name, uint32_t type, const void *data, uint32_t len);  /* volatile */
void reg_drop(const char *path);                /* (with its subkeys) */
void pnp_init(void);                            /* the device tree, from the host's (nt_pnp.c) */
const char *pnp_net_instance(const char *ifname);   /* a network interface's device (its ID), 0 none */
void nt_plug_play_control(struct call *c);
void nt_get_plug_play_event(struct call *c);
void wait_forever(struct call *c);              /* a wait nothing ends but the thread's end (nt_sync.c) */                            /* changes written, a second after */
size_t to_utf16(const char *s, uint16_t *o, size_t max);    /* UTF-8 to UTF-16 units (nt_file.c) */
handler nt_continue, nt_create_thread, nt_resume_thread, nt_suspend_thread, nt_terminate_thread,
        nt_queue_apc_thread, nt_get_context_thread, nt_alert_thread;
handler exception, thread_start;                /* RULSW_NR_EXCEPTION, RULSW_NR_THREAD_START */
void cont(struct call *c, uint64_t ctx);        /* RULSW_CONTINUE: the thread goes on from that CONTEXT; c freed */
void get_context(struct call *c, uint64_t at, void (*k)(struct call *, int64_t));
/* win32k's callbacks (nt_thread.c): the thread runs PEB->KernelCallbackTable[api](copy of buf, len);
   at its NtCallbackReturn, k(that call, state, result, length, status), which ends the first call
   with callback_finish(c, value) (rax) or calls back again with user_callback(c, ..); state is
   freed with the callback (malloc'd or 0) */
typedef void callback_k(struct call *c, void *state, const void *result, uint32_t len, uint32_t status);
void user_callback(struct call *c, uint32_t api, const void *buf, uint32_t len, callback_k *k, void *state);
void callback_finish(struct call *c, uint64_t value);
void *callback_state(struct call *c);
void callback_state_set(struct call *c, void *st);   /* the running callback's state replaced (the old freed) */
int callback_running(struct call *c);           /* c an NtCallbackReturn standing in for its call */
void callback_state_drop(struct call *c);   /* (the running callback's state freed: a chained step's own follows) */
handler nt_callback_return;
void set_context(struct call *c, uint64_t at, void (*k)(struct call *, int64_t));
void unask(struct call *c);                     /* its answer came (or never will): out of the pending table */
void interrupt(int tid);                        /* RULSW_INTERRUPT: the thread comes by (RULSW_NR_INTERRUPT) */
struct call *waits_find(int pid, int tid);      /* its pending wait, left in place (0: none, or busy) */
void waits_remove(struct call *c);              /* out of the wait list, not answered */
void threads_end_others(struct call *c, uint32_t status);
void thread_forget(struct call *c);             /* a call that went (RULSW_GONE): no thread holds it any more */
handler thread_interrupted, nt_set_context_thread;
void start_thread(struct call *c, uint64_t ctx, uint64_t gs, void (*k)(struct call *, int64_t));
/* threads (nt_thread.c) */
int thread_exited(int pid, uint64_t tid);       /* 1: gone (a wait on it is satisfied) */
uint32_t thread_exit_status(int pid, uint64_t tid);
uint64_t thread_teb(int pid, uint64_t tid);
void thread_seen(int pid, int tid, uint64_t teb);      /* (each call's thread: its TEB kept) */
uint32_t threads_tls_replace(int pid, uint64_t info, uint32_t len);   /* (ProcessTlsInformation: 0022) */
int thread_count(int pid);                      /* those not gone */
int apc_pending(int pid, int tid);
void apc_deliver(struct call *c, uint32_t status);  /* into its first queued APC; c answered */
struct call *waits_take(int pid, int tid);      /* its pending alertable wait, out of the list (0: none) */
void waits_wake(int pid);                       /* its waits that are satisfied now: answered */
void threads_gone(int pid);
handler nt_raise_exception, nt_raise_hard_error, nt_open_directory_object, nt_create_directory_object;
handler nt_create_event, nt_set_event, nt_reset_event, nt_clear_event, nt_wait_for_single_object,
        nt_wait_for_multiple_objects, nt_delay_execution, nt_yield_execution, nt_set_thread_execution_state, nt_create_keyed_event, nt_wait_for_keyed_event,
        nt_release_keyed_event, nt_query_debug_filter_state;
uint64_t event_new(int pid, int set, int manual);  /* a handle; 0: no room */
handler nt_create_mutant, nt_create_semaphore, nt_create_timer, nt_open_event, nt_open_mutant,
        nt_open_semaphore, nt_open_timer, nt_pulse_event, nt_release_mutant, nt_release_semaphore,
        nt_set_timer, nt_cancel_timer, nt_query_event, nt_query_mutant, nt_query_semaphore, nt_query_timer,
        nt_signal_and_wait_for_single_object, nt_duplicate_object;
void apc_queue(int pid, int tid, uint64_t routine, uint64_t a0, uint64_t a1, uint64_t a2);   /* (an alertable waiter: woken) */
int waits_expire(void);                         /* answers expired waits; ms to the next deadline, -1 none */
int waits_gone(uint64_t tag);
handler nt_connect_port, nt_secure_connect_port, nt_request_wait_reply_port, nt_register_thread_terminate_port,
        nt_wow64_call;
int wow_process(struct call *c);
void wow64_w32k(struct call *c, uint32_t nr32, const uint32_t *a32, int n);
extern int w32k32_novs;                         /* (nt_w32k32.c: argument overlays live) */
int w32k32_ov_peek(int pid, uint64_t addr, void *buf, size_t n);
int w32k32_ov_poke(int pid, uint64_t addr, const void *buf, size_t n);
int w32k32_args_in(struct call *c);
int w32k32_args_out(struct call *c);
int callback_depth(int pid, int tid);
const char *nt_call_name(uint64_t nr);
void wow_call_end(struct call *c);      /* (not.c: a 32-bit program's win32k call ends) */
void w32k32_mirror(void);
int w32k_wow(int pid);                          /* (nt_w32k.c: the process's user32 is i386's: 0203) */
int w32k32_cb_args(uint32_t api, const uint8_t *a, uint32_t len, uint8_t **out, uint32_t *olen, uint64_t *tag);
void w32k32_cb_result(uint32_t api, uint64_t tag, const uint8_t *r, uint32_t len, uint8_t **out, uint32_t *olen);   /* (not.c: NtWow64Call 6) */                /* (not.c: a WoW64 process's call) */
void nt_wow64_create_thread(struct call *c);    /* (nt_thread.c: NtWow64Call's NtCreateThread) */
void sys_basic_info(uint8_t b[0x40]);           /* SYSTEM_BASIC_INFORMATION */
uint32_t *console_cp(int pid, int output);      /* its console's input or output code page (0: no room) */
handler nt_query_system_time, nt_open_symbolic_link_object, nt_query_symbolic_link_object;
/* nt_w32k.c: win32k's (M4) */
handler nt_set_information_file, nt_open_thread_token, nt_open_thread_token_ex, nt_open_process_token;
void thread_set_token(struct call *c);
/* access tokens (nt_token.c) */
handler nt_open_process_token_ex, nt_duplicate_token, nt_filter_token, nt_query_information_token, nt_set_information_token,
    nt_adjust_privileges_token, nt_privilege_check, nt_access_check, nt_query_security_object, nt_set_security_object;
const char *token_user_sid(void);
void token_domain_sid(uint8_t *d);               /* S-1-5-21-...: the one user's SID */
void token_process_gone(int pid);
handler nt_gdi_open_dcw;
handler nt_gdi_start_doc, nt_gdi_start_page, nt_gdi_end_page, nt_gdi_end_doc, nt_gdi_abort_doc, nt_gdi_get_device_caps_all;   /* (0137) */
handler nt_gdi_init, nt_user_process_connect, nt_user_initialize_client_pfn_arrays, nt_user_call_one_param;
/* nt_win.c: windows, classes, messages */
handler nt_user_register_class_ex_wow, nt_user_get_class_info, nt_user_find_existing_cursor_icon,
        nt_user_create_window_ex, nt_user_def_set_text, nt_user_translate_message, nt_user_get_key_state, nt_user_track_mouse_event, nt_user_get_combo_box_info,
        nt_user_get_async_key_state, nt_user_set_capture, nt_user_set_focus, nt_user_call_no_param, nt_user_destroy_window, nt_user_set_window_long_ptr,
        nt_user_set_window_long, nt_user_post_thread_message, nt_user_find_window_ex, nt_user_query_window, nt_user_enum_display_settings, nt_user_change_display_settings, nt_user_open_clipboard, nt_user_close_clipboard, nt_user_empty_clipboard, nt_user_set_clipboard_data, nt_user_get_clipboard_data, nt_user_count_clipboard_formats, nt_user_is_clipboard_format_available, nt_user_get_clipboard_sequence_number, nt_user_get_clipboard_owner, nt_user_get_open_clipboard_window, nt_user_get_clipboard_viewer, nt_user_get_priority_clipboard_format, nt_user_set_clipboard_viewer, nt_user_change_clipboard_chain, nt_user_convert_mem_handle, nt_user_create_local_mem_handle, nt_user_get_clipboard_format_name, nt_user_call_hwnd, nt_user_get_keyboard_state, nt_user_set_keyboard_state, nt_user_set_class_long, nt_user_set_class_long_ptr, nt_user_set_window_fnid, nt_user_map_virtual_key_ex, nt_user_to_unicode_ex, nt_user_vk_key_scan_ex, nt_user_activate_keyboard_layout, nt_user_get_keyboard_layout_list, nt_user_get_keyboard_layout_name, nt_lock_file, nt_unlock_file, nt_user_get_gui_resources, nt_user_post_message, nt_user_peek_message, nt_user_get_message,
        nt_user_message_call, nt_user_get_thread_state;
/* painting (nt_win.c), GDI (nt_gdi.c) */
handler nt_gdi_create_compatible_dc, nt_gdi_select_bitmap, nt_gdi_get_dc_for_bitmap, nt_gdi_bit_blt, nt_gdi_stretch_blt,
        nt_gdi_stretch_dibits_internal, nt_gdi_set_dibits_to_device_internal, nt_gdi_create_bitmap,
        nt_gdi_get_bitmap_bits, nt_gdi_set_bitmap_bits,
        nt_gdi_create_compatible_bitmap, nt_gdi_ext_get_object_w, nt_gdi_get_device_caps,
        nt_gdi_create_dibitmap_internal, nt_gdi_create_pen, nt_gdi_ext_create_pen, nt_gdi_line_to, nt_gdi_rectangle,
        nt_gdi_ellipse, nt_gdi_arc_internal, nt_user_disable_thread_ime, nt_user_get_thread_desktop, nt_user_get_process_window_station, nt_user_open_input_desktop, nt_user_open_desktop, nt_user_open_window_station, nt_user_create_window_station, nt_user_create_desktop, nt_user_desktop_true, nt_user_get_object_information, nt_gdi_poly_poly_draw, nt_gdi_begin_path, nt_gdi_end_path, nt_gdi_abort_path, nt_gdi_close_figure, nt_gdi_fill_path, nt_gdi_stroke_path, nt_gdi_stroke_and_fill_path, nt_gdi_path_to_region, nt_gdi_select_clip_path, nt_gdi_poly_draw, nt_gdi_create_pattern_brush_internal, nt_gdi_get_dc_object, nt_gdi_get_glyph_indices_w, nt_gdi_get_font_data,
        nt_gdi_get_char_set, nt_gdi_get_font_realization_info, nt_gdi_get_font_file_info, nt_gdi_get_text_charset_info, nt_gdi_get_char_width_info,
        nt_gdi_rect_visible, nt_gdi_add_font_resource_w, nt_gdi_remove_font_resource_w,
        nt_gdi_add_font_mem_resource_ex, nt_gdi_remove_font_mem_resource_ex, nt_gdi_get_font_resource_info_internal_w,
        nt_gdi_get_dc_dword, nt_gdi_get_and_set_dc_dword, nt_gdi_round_rect, nt_gdi_gradient_fill, nt_gdi_mask_blt, nt_gdi_ext_escape, nt_gdi_get_device_gamma_ramp,
        nt_gdi_set_device_gamma_ramp;
handler nt_gdi_create_dib_section, nt_user_get_control_brush, nt_user_get_control_color, nt_user_set_parent, nt_user_internal_get_window_text, nt_user_invalidate_rgn;
handler nt_user_set_scroll_info, nt_user_sb_get_parms, nt_user_show_scroll_bar, nt_user_enable_scroll_bar,
        nt_user_get_scroll_bar_info, nt_user_set_scroll_bar_info, nt_user_draw_caption, nt_user_call_hwnd_param, nt_user_build_hwnd_list, nt_user_scroll_window_ex,
        nt_user_set_prop, nt_user_remove_prop, nt_user_build_prop_list;
handler nt_user_monitor_from_window, nt_user_monitor_from_rect, nt_user_monitor_from_point, nt_user_get_monitor_info,
        nt_user_get_ancestor, nt_user_get_atom_name, nt_user_get_class_name, nt_user_set_windows_hook_ex,
        nt_user_unhook_windows_hook_ex, nt_user_call_next_hook_ex, nt_user_call_msg_filter,
        nt_user_draw_icon_ex, nt_gdi_alpha_blend,
        nt_gdi_create_elliptic_rgn, nt_gdi_create_round_rect_rgn, nt_gdi_ext_create_region, nt_gdi_get_region_data,
        nt_gdi_combine_rgn, nt_gdi_get_rgn_box, nt_gdi_offset_rgn, nt_gdi_pt_in_region, nt_gdi_rect_in_region,
        nt_gdi_set_rect_rgn, nt_gdi_equal_rgn, nt_gdi_fill_rgn, nt_gdi_invert_rgn, nt_gdi_frame_rgn,
        nt_gdi_exclude_clip_rect, nt_gdi_offset_clip_rgn,
        nt_gdi_save_dc, nt_gdi_restore_dc;
handler nt_user_create_accelerator_table, nt_user_copy_accelerator_table, nt_user_destroy_accelerator_table,
        nt_user_translate_accelerator;
handler nt_user_get_window_placement, nt_user_set_window_placement;
handler nt_user_create_caret, nt_user_show_caret, nt_user_hide_caret;
handler nt_user_register_window_message, nt_add_atom, nt_find_atom, nt_delete_atom, nt_query_information_atom;
handler nt_user_set_timer, nt_user_set_system_timer, nt_user_kill_timer, nt_user_validate_timer_callback;
handler nt_user_set_cursor_icon_data, nt_user_destroy_cursor, nt_user_get_icon_size, nt_user_get_icon_info,
        nt_user_get_cursor_frame_info, nt_user_set_cursor, nt_user_get_gui_thread_info, nt_user_get_cursor_info, nt_user_clip_cursor, nt_user_get_clip_cursor,
        nt_user_get_double_click_time, nt_user_get_caret_blink_time, nt_user_get_key_name_text, nt_user_enum_display_devices,
        nt_user_paint_desktop, nt_user_set_shell_window_ex, nt_user_set_window_rgn,
        nt_user_enum_display_monitors, nt_user_call_hwnd_opt,
        nt_user_register_hot_key, nt_user_unregister_hot_key,
        nt_user_window_from_point, nt_user_child_window_from_point_ex,
        nt_user_unregister_class;
handler nt_user_call_two_param, nt_user_system_parameters_info, nt_user_set_active_window, nt_user_get_foreground_window;
handler nt_user_thunked_menu_item_info, nt_user_destroy_menu, nt_user_delete_menu, nt_user_remove_menu,
    nt_user_check_menu_item, nt_user_enable_menu_item, nt_user_set_menu_default_item, nt_user_thunked_menu_info,
    nt_user_track_popup_menu_ex, nt_user_end_menu, nt_user_set_menu, nt_user_get_menu_item_rect, nt_user_get_menu_bar_info,
    nt_user_hilite_menu_item, nt_user_get_system_menu;
void nt_user_create_menu(struct call *c, int popup);
handler nt_user_show_window, nt_user_show_window_async, nt_user_defer_window_pos, nt_user_end_defer_window_pos_ex, nt_user_set_window_pos, nt_user_move_window, nt_user_call_hwnd_lock, nt_user_invalidate_rect, nt_user_validate_rect,
        nt_user_redraw_window, nt_user_lock_window_update, nt_user_get_update_rect, nt_user_get_update_rgn, nt_user_begin_paint, nt_user_end_paint, nt_user_get_dc,
        nt_user_get_window_dc, nt_user_get_dc_ex, nt_user_dispatch_message;
handler nt_gdi_pat_blt, nt_gdi_flush, nt_gdi_get_pixel, nt_gdi_set_pixel, nt_gdi_transform_points, nt_gdi_get_dibits_internal, nt_gdi_get_app_clip_box, nt_gdi_create_solid_brush,
        nt_gdi_get_stock_object, nt_gdi_delete_object_app;
handler nt_gdi_ext_text_out_w, nt_gdi_hfont_create, nt_gdi_select_font, nt_gdi_get_font_family_info, nt_gdi_set_layout, nt_gdi_create_palette_internal, nt_gdi_do_palette, nt_user_select_palette, nt_gdi_get_text_metrics_w, nt_gdi_get_outline_text_metrics_internal_w, nt_gdi_get_transform,
        nt_gdi_get_text_extent, nt_gdi_get_text_extent_ex_w, nt_gdi_get_char_width_w, nt_gdi_get_char_abc_widths_w,
        nt_gdi_get_text_face_w, nt_gdi_create_rect_rgn, nt_gdi_ext_select_clip_rgn,
        nt_gdi_intersect_clip_rect, nt_gdi_get_random_rgn;
void w32k_init(void);
void win_timers(void);                          /* the main loop's tick: SetTimer's timers due */
void w32k_gone(int pid);

/* CLOCK_MONOTONIC in ns as NOT's loop last read it (before its ticks, after each poll): a clock read costs
   microseconds in a VM, and NOT's timers, deadlines and ticks need no more than this */
uint64_t not_mono(void);

int w32k_procs(void);
void sha1(const uint8_t *p, size_t n, uint8_t out[20]);
const char *certs_file(void);
int certs_each(void (*fn)(const uint8_t *der, size_t n, const uint8_t sha[20], void *arg), void *arg);

void views_process_gone(int pid);

#endif

/* nt_png.c: the clipboard's images (pixels 0x00RRGGBB) */
uint8_t *png_encode(const uint32_t *px, int w, int h, size_t *n);
uint32_t *png_decode(const uint8_t *p, size_t n, int *w, int *h);

/* nt_ipinfo.c: the host's IPv4 network (netlink, /proc/net), for \Device\Tcp's queries; addresses in network order */
#define IPINFO_MAXIF 32
#define IPINFO_MAXADDR 64
#define IPINFO_MAXROUTE 128
#define IPINFO_MAXNEIGH 128
#define IPINFO_MAXCONN 256
struct ipif { int index, maclen; uint32_t flags, mtu; uint16_t arptype; char name[16]; uint8_t mac[8];
              uint64_t rx_bytes, rx_packets, rx_errs, rx_drop, rx_mcast, tx_bytes, tx_packets, tx_errs, tx_drop; };
struct ipaddr { int index; uint32_t addr, mask, bcast; };
struct iproute { int index, type, proto, local; uint32_t dest, mask, gw, metric; };
struct ipneigh { int index, maclen; uint16_t state; uint32_t addr; uint8_t mac[8]; };
struct ipconn { int udp, state; uint32_t laddr, raddr; uint16_t lport, rport; };
struct ipinfo {
    int nif, naddr, nroute, nneigh, nconn;
    struct ipif ifs[IPINFO_MAXIF];
    struct ipaddr addrs[IPINFO_MAXADDR];
    struct iproute routes[IPINFO_MAXROUTE];
    struct ipneigh neighs[IPINFO_MAXNEIGH];
    struct ipconn conns[IPINFO_MAXCONN];
};
const struct ipinfo *ipinfo_get(void);
int ipinfo_shown(const struct ipinfo *s, int out[IPINFO_MAXIF]);
void ipinfo_adapter(const struct ipif *f, char out[40]);

/* the host's time zone (nt_tz.c, 0117) */
void tz_tick(void);
void tz_now(int64_t *bias, uint32_t *id);
void tz_rtl(uint8_t *z);
void tz_registry(void);                         /* (the zone in the registry's TimeZoneInformation: 0149) */

/* the host's locale (nt_locale.c, 0117) */
uint32_t host_user_lcid(void);
uint16_t host_ui_lang(void);

/* the system colours and the host's look (nt_gdi.c, nt_win.c, nt_hostset.c, 0117) */
void syscolors_set(int n, const int *idx, const uint32_t *rgb);
void win_syscolors_changed(void);
void nt_user_set_sys_colors(struct call *c);
extern int host_dpi;
/* a size at 96 dpi in the host's DPI (NOT's own metrics and UI fonts scale with it: the owner, 12-22) */
#ifndef NOT_DPI_PX
#define NOT_DPI_PX
static inline int32_t dpi_px(int32_t v) { return (v * host_dpi + (v < 0 ? -48 : 48)) / 96; }
#endif
void metrics_dpi(void);
void host_settings(const char *body, size_t len);
void nt_user_wait_message(struct call *c);
void nt_user_wait_for_input_idle(struct call *c);
void nt_user_set_layered_window_attributes(struct call *c);
void nt_user_update_layered_window(struct call *c);
int gdi_layered_blit(struct call *c, uint32_t w, uint64_t hsrc, int32_t sx, int32_t sy);
void nt_gdi_get_nearest_color(struct call *c);
void nt_gdi_get_glyph_outline(struct call *c);
/* \Device\NotGpu (nt_gpu.c, ticket 0120) */
int gpu_open(struct call *c, const char *nt);   /* 0: not its name */
int gpu_handle(struct handle *h);
void gpu_ioctl(struct call *c, struct handle *h);

/* nt_nls.c: NT 6 calls of ReactOS's later userland (0149) */
void nt_get_current_processor_number_ex(struct call *c);
void nt_get_next_process(struct call *c);
void nt_get_next_thread(struct call *c);
void nt_initialize_nls_files(struct call *c);
void nt_get_nls_section_ptr(struct call *c);

