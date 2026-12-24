/* Rainyday riscv32: the system call numbers, Linux's generic table as a 32-bit
   arch of today has it: time in 64 bits only, no stat but statx, no wait4.
   Where the table has a wider call for 32 bits (fcntl64, sendfile64), the
   plain name here is that one's. The calls other arches have and this one
   does not get numbers past 32 bits, which no program can ask for. */
#ifndef RAINYDAY_ASM_UNISTD_H
#define RAINYDAY_ASM_UNISTD_H

#define __NR_io_setup                           0
#define __NR_io_destroy                         1
#define __NR_io_submit                          2
#define __NR_io_cancel                          3
#define __NR_setxattr                           5
#define __NR_lsetxattr                          6
#define __NR_fsetxattr                          7
#define __NR_getxattr                           8
#define __NR_lgetxattr                          9
#define __NR_fgetxattr                          10
#define __NR_listxattr                          11
#define __NR_llistxattr                         12
#define __NR_flistxattr                         13
#define __NR_removexattr                        14
#define __NR_lremovexattr                       15
#define __NR_fremovexattr                       16
#define __NR_getcwd                             17
#define __NR_lookup_dcookie                     18
#define __NR_eventfd2                           19
#define __NR_epoll_create1                      20
#define __NR_epoll_ctl                          21
#define __NR_epoll_pwait                        22
#define __NR_dup                                23
#define __NR_dup3                               24
#define __NR_fcntl                              25
#define __NR_inotify_init1                      26
#define __NR_inotify_add_watch                  27
#define __NR_inotify_rm_watch                   28
#define __NR_ioctl                              29
#define __NR_ioprio_set                         30
#define __NR_ioprio_get                         31
#define __NR_flock                              32
#define __NR_mknodat                            33
#define __NR_mkdirat                            34
#define __NR_unlinkat                           35
#define __NR_symlinkat                          36
#define __NR_linkat                             37
#define __NR_umount2                            39
#define __NR_mount                              40
#define __NR_pivot_root                         41
#define __NR_nfsservctl                         42
#define __NR_statfs64                           43
#define __NR_fstatfs64                          44
#define __NR_truncate64                         45
#define __NR_ftruncate64                        46
#define __NR_fallocate                          47
#define __NR_faccessat                          48
#define __NR_chdir                              49
#define __NR_fchdir                             50
#define __NR_chroot                             51
#define __NR_fchmod                             52
#define __NR_fchmodat                           53
#define __NR_fchownat                           54
#define __NR_fchown                             55
#define __NR_openat                             56
#define __NR_close                              57
#define __NR_vhangup                            58
#define __NR_pipe2                              59
#define __NR_quotactl                           60
#define __NR_getdents64                         61
#define __NR__llseek                            62
#define __NR_read                               63
#define __NR_write                              64
#define __NR_readv                              65
#define __NR_writev                             66
#define __NR_pread64                            67
#define __NR_pwrite64                           68
#define __NR_preadv                             69
#define __NR_pwritev                            70
#define __NR_sendfile                           71
#define __NR_signalfd4                          74
#define __NR_vmsplice                           75
#define __NR_splice                             76
#define __NR_tee                                77
#define __NR_readlinkat                         78
#define __NR_sync                               81
#define __NR_fsync                              82
#define __NR_fdatasync                          83
#define __NR_sync_file_range                    84
#define __NR_timerfd_create                     85
#define __NR_acct                               89
#define __NR_capget                             90
#define __NR_capset                             91
#define __NR_personality                        92
#define __NR_exit                               93
#define __NR_exit_group                         94
#define __NR_waitid                             95
#define __NR_set_tid_address                    96
#define __NR_unshare                            97
#define __NR_set_robust_list                    99
#define __NR_get_robust_list                    100
#define __NR_getitimer                          102
#define __NR_setitimer                          103
#define __NR_kexec_load                         104
#define __NR_init_module                        105
#define __NR_delete_module                      106
#define __NR_timer_create                       107
#define __NR_timer_getoverrun                   109
#define __NR_timer_delete                       111
#define __NR_syslog                             116
#define __NR_ptrace                             117
#define __NR_sched_setparam                     118
#define __NR_sched_setscheduler                 119
#define __NR_sched_getscheduler                 120
#define __NR_sched_getparam                     121
#define __NR_sched_setaffinity                  122
#define __NR_sched_getaffinity                  123
#define __NR_sched_yield                        124
#define __NR_sched_get_priority_max             125
#define __NR_sched_get_priority_min             126
#define __NR_restart_syscall                    128
#define __NR_kill                               129
#define __NR_tkill                              130
#define __NR_tgkill                             131
#define __NR_sigaltstack                        132
#define __NR_rt_sigsuspend                      133
#define __NR_rt_sigaction                       134
#define __NR_rt_sigprocmask                     135
#define __NR_rt_sigpending                      136
#define __NR_rt_sigqueueinfo                    138
#define __NR_rt_sigreturn                       139
#define __NR_setpriority                        140
#define __NR_getpriority                        141
#define __NR_reboot                             142
#define __NR_setregid                           143
#define __NR_setgid                             144
#define __NR_setreuid                           145
#define __NR_setuid                             146
#define __NR_setresuid                          147
#define __NR_getresuid                          148
#define __NR_setresgid                          149
#define __NR_getresgid                          150
#define __NR_setfsuid                           151
#define __NR_setfsgid                           152
#define __NR_times                              153
#define __NR_setpgid                            154
#define __NR_getpgid                            155
#define __NR_getsid                             156
#define __NR_setsid                             157
#define __NR_getgroups                          158
#define __NR_setgroups                          159
#define __NR_uname                              160
#define __NR_sethostname                        161
#define __NR_setdomainname                      162
#define __NR_getrusage                          165
#define __NR_umask                              166
#define __NR_prctl                              167
#define __NR_getcpu                             168
#define __NR_getpid                             172
#define __NR_getppid                            173
#define __NR_getuid                             174
#define __NR_geteuid                            175
#define __NR_getgid                             176
#define __NR_getegid                            177
#define __NR_gettid                             178
#define __NR_sysinfo                            179
#define __NR_mq_open                            180
#define __NR_mq_unlink                          181
#define __NR_mq_notify                          184
#define __NR_mq_getsetattr                      185
#define __NR_msgget                             186
#define __NR_msgctl                             187
#define __NR_msgrcv                             188
#define __NR_msgsnd                             189
#define __NR_semget                             190
#define __NR_semctl                             191
#define __NR_semop                              193
#define __NR_shmget                             194
#define __NR_shmctl                             195
#define __NR_shmat                              196
#define __NR_shmdt                              197
#define __NR_socket                             198
#define __NR_socketpair                         199
#define __NR_bind                               200
#define __NR_listen                             201
#define __NR_accept                             202
#define __NR_connect                            203
#define __NR_getsockname                        204
#define __NR_getpeername                        205
#define __NR_sendto                             206
#define __NR_recvfrom                           207
#define __NR_setsockopt                         208
#define __NR_getsockopt                         209
#define __NR_shutdown                           210
#define __NR_sendmsg                            211
#define __NR_recvmsg                            212
#define __NR_readahead                          213
#define __NR_brk                                214
#define __NR_munmap                             215
#define __NR_mremap                             216
#define __NR_add_key                            217
#define __NR_request_key                        218
#define __NR_keyctl                             219
#define __NR_clone                              220
#define __NR_execve                             221
#define __NR_mmap2                              222
#define __NR_fadvise64_64                       223
#define __NR_swapon                             224
#define __NR_swapoff                            225
#define __NR_mprotect                           226
#define __NR_msync                              227
#define __NR_mlock                              228
#define __NR_munlock                            229
#define __NR_mlockall                           230
#define __NR_munlockall                         231
#define __NR_mincore                            232
#define __NR_madvise                            233
#define __NR_remap_file_pages                   234
#define __NR_mbind                              235
#define __NR_get_mempolicy                      236
#define __NR_set_mempolicy                      237
#define __NR_migrate_pages                      238
#define __NR_move_pages                         239
#define __NR_rt_tgsigqueueinfo                  240
#define __NR_perf_event_open                    241
#define __NR_accept4                            242
#define __NR_prlimit64                          261
#define __NR_fanotify_init                      262
#define __NR_fanotify_mark                      263
#define __NR_name_to_handle_at                  264
#define __NR_open_by_handle_at                  265
#define __NR_syncfs                             267
#define __NR_setns                              268
#define __NR_sendmmsg                           269
#define __NR_process_vm_readv                   270
#define __NR_process_vm_writev                  271
#define __NR_kcmp                               272
#define __NR_finit_module                       273
#define __NR_sched_setattr                      274
#define __NR_sched_getattr                      275
#define __NR_renameat2                          276
#define __NR_seccomp                            277
#define __NR_getrandom                          278
#define __NR_memfd_create                       279
#define __NR_bpf                                280
#define __NR_execveat                           281
#define __NR_userfaultfd                        282
#define __NR_membarrier                         283
#define __NR_mlock2                             284
#define __NR_copy_file_range                    285
#define __NR_preadv2                            286
#define __NR_pwritev2                           287
#define __NR_pkey_mprotect                      288
#define __NR_pkey_alloc                         289
#define __NR_pkey_free                          290
#define __NR_statx                              291
#define __NR_rseq                               293
#define __NR_kexec_file_load                    294
#define __NR_clock_gettime64                    403
#define __NR_clock_settime64                    404
#define __NR_clock_adjtime64                    405
#define __NR_clock_getres_time64                406
#define __NR_clock_nanosleep_time64             407
#define __NR_timer_gettime64                    408
#define __NR_timer_settime64                    409
#define __NR_timerfd_gettime64                  410
#define __NR_timerfd_settime64                  411
#define __NR_utimensat_time64                   412
#define __NR_pselect6_time64                    413
#define __NR_ppoll_time64                       414
#define __NR_io_pgetevents_time64               416
#define __NR_recvmmsg_time64                    417
#define __NR_mq_timedsend_time64                418
#define __NR_mq_timedreceive_time64             419
#define __NR_semtimedop_time64                  420
#define __NR_rt_sigtimedwait_time64             421
#define __NR_futex_time64                       422
#define __NR_sched_rr_get_interval_time64       423
#define __NR_pidfd_send_signal                  424
#define __NR_io_uring_setup                     425
#define __NR_io_uring_enter                     426
#define __NR_io_uring_register                  427
#define __NR_open_tree                          428
#define __NR_move_mount                         429
#define __NR_fsopen                             430
#define __NR_fsconfig                           431
#define __NR_fsmount                            432
#define __NR_fspick                             433
#define __NR_pidfd_open                         434
#define __NR_clone3                             435
#define __NR_close_range                        436
#define __NR_openat2                            437
#define __NR_pidfd_getfd                        438
#define __NR_faccessat2                         439
#define __NR_process_madvise                    440
#define __NR_epoll_pwait2                       441
#define __NR_mount_setattr                      442
#define __NR_quotactl_fd                        443
#define __NR_landlock_create_ruleset            444
#define __NR_landlock_add_rule                  445
#define __NR_landlock_restrict_self             446
#define __NR_process_mrelease                   448
#define __NR_futex_waitv                        449
#define __NR_set_mempolicy_home_node            450
#define __NR_cachestat                          451
#define __NR_fchmodat2                          452
#define __NR_map_shadow_stack                   453
#define __NR_futex_wake                         454
#define __NR_futex_wait                         455
#define __NR_futex_requeue                      456
#define __NR_statmount                          457
#define __NR_listmount                          458
#define __NR_lsm_get_self_attr                  459
#define __NR_lsm_set_self_attr                  460
#define __NR_lsm_list_modules                   461
#define __NR_mseal                              462
#define __NR_setxattrat                         463
#define __NR_getxattrat                         464
#define __NR_listxattrat                        465
#define __NR_removexattrat                      466
#define __NR_open_tree_attr                     467
#define __NR_file_getattr                       468
#define __NR_file_setattr                       469
#define __NR_listns                             470
#define __NR_rseq_slice_yield                   471

/* The kernel's names for what it does at the 64-bit calls above (syscall.c,
   dispatch): numbers of its own, refused when a program asks for them */
#define ARCH_NR_INNER 480
#define __NR_clock_adjtime                      (ARCH_NR_INNER + 0)
#define __NR_clock_getres                       (ARCH_NR_INNER + 1)
#define __NR_clock_gettime                      (ARCH_NR_INNER + 2)
#define __NR_clock_nanosleep                    (ARCH_NR_INNER + 3)
#define __NR_clock_settime                      (ARCH_NR_INNER + 4)
#define __NR_futex                              (ARCH_NR_INNER + 5)
#define __NR_mq_timedreceive                    (ARCH_NR_INNER + 6)
#define __NR_mq_timedsend                       (ARCH_NR_INNER + 7)
#define __NR_ppoll                              (ARCH_NR_INNER + 8)
#define __NR_pselect6                           (ARCH_NR_INNER + 9)
#define __NR_recvmmsg                           (ARCH_NR_INNER + 10)
#define __NR_rt_sigtimedwait                    (ARCH_NR_INNER + 11)
#define __NR_sched_rr_get_interval              (ARCH_NR_INNER + 12)
#define __NR_semtimedop                         (ARCH_NR_INNER + 13)
#define __NR_timer_gettime                      (ARCH_NR_INNER + 14)
#define __NR_timer_settime                      (ARCH_NR_INNER + 15)
#define __NR_timerfd_gettime                    (ARCH_NR_INNER + 16)
#define __NR_timerfd_settime                    (ARCH_NR_INNER + 17)
#define __NR_utimensat                          (ARCH_NR_INNER + 18)
#define __NR_truncate                           (ARCH_NR_INNER + 19)
#define __NR_ftruncate                          (ARCH_NR_INNER + 20)

/* not in this ABI */
#define __NR__sysctl                            (~0ULL - 1000)
#define __NR_access                             (~0ULL - 1001)
#define __NR_adjtimex                           (~0ULL - 1002)
#define __NR_afs_syscall                        (~0ULL - 1003)
#define __NR_alarm                              (~0ULL - 1004)
#define __NR_arch_prctl                         (~0ULL - 1005)
#define __NR_bdflush                            (~0ULL - 1006)
#define __NR_chmod                              (~0ULL - 1007)
#define __NR_chown                              (~0ULL - 1008)
#define __NR_creat                              (~0ULL - 1014)
#define __NR_create_module                      (~0ULL - 1015)
#define __NR_dup2                               (~0ULL - 1016)
#define __NR_epoll_create                       (~0ULL - 1017)
#define __NR_epoll_ctl_old                      (~0ULL - 1018)
#define __NR_epoll_wait                         (~0ULL - 1019)
#define __NR_epoll_wait_old                     (~0ULL - 1020)
#define __NR_eventfd                            (~0ULL - 1021)
#define __NR_fadvise64                          (~0ULL - 1022)
#define __NR_fork                               (~0ULL - 1023)
#define __NR_fstat                              (~0ULL - 1024)
#define __NR_fstat64                            (~0ULL - 1025)
#define __NR_fstatat64                          (~0ULL - 1026)
#define __NR_fstatfs                            (~0ULL - 1027)
#define __NR_futimesat                          (~0ULL - 1030)
#define __NR_get_kernel_syms                    (~0ULL - 1031)
#define __NR_get_thread_area                    (~0ULL - 1032)
#define __NR_getdents                           (~0ULL - 1033)
#define __NR_getpgrp                            (~0ULL - 1034)
#define __NR_getpmsg                            (~0ULL - 1035)
#define __NR_getrlimit                          (~0ULL - 1036)
#define __NR_gettimeofday                       (~0ULL - 1037)
#define __NR_inotify_init                       (~0ULL - 1038)
#define __NR_io_getevents                       (~0ULL - 1039)
#define __NR_io_pgetevents                      (~0ULL - 1040)
#define __NR_ioperm                             (~0ULL - 1041)
#define __NR_iopl                               (~0ULL - 1042)
#define __NR_lchown                             (~0ULL - 1043)
#define __NR_link                               (~0ULL - 1044)
#define __NR_lseek                              (~0ULL - 1045)
#define __NR_lstat                              (~0ULL - 1046)
#define __NR_lstat64                            (~0ULL - 1047)
#define __NR_memfd_secret                       (~0ULL - 1048)
#define __NR_mkdir                              (~0ULL - 1049)
#define __NR_mknod                              (~0ULL - 1050)
#define __NR_mmap                               (~0ULL - 1051)
#define __NR_modify_ldt                         (~0ULL - 1052)
#define __NR_nanosleep                          (~0ULL - 1055)
#define __NR_newfstatat                         (~0ULL - 1056)
#define __NR_nice                               (~0ULL - 1057)
#define __NR_open                               (~0ULL - 1058)
#define __NR_pause                              (~0ULL - 1059)
#define __NR_pciconfig_iobase                   (~0ULL - 1060)
#define __NR_pciconfig_read                     (~0ULL - 1061)
#define __NR_pciconfig_write                    (~0ULL - 1062)
#define __NR_pipe                               (~0ULL - 1063)
#define __NR_poll                               (~0ULL - 1064)
#define __NR_putpmsg                            (~0ULL - 1067)
#define __NR_query_module                       (~0ULL - 1068)
#define __NR_readlink                           (~0ULL - 1069)
#define __NR_recv                               (~0ULL - 1070)
#define __NR_rename                             (~0ULL - 1072)
#define __NR_renameat                           (~0ULL - 1073)
#define __NR_rmdir                              (~0ULL - 1074)
#define __NR_security                           (~0ULL - 1077)
#define __NR_select                             (~0ULL - 1078)
#define __NR_send                               (~0ULL - 1080)
#define __NR_sendfile32                         (~0ULL - 1081)
#define __NR_set_thread_area                    (~0ULL - 1082)
#define __NR_setrlimit                          (~0ULL - 1083)
#define __NR_settimeofday                       (~0ULL - 1084)
#define __NR_sigaction                          (~0ULL - 1085)
#define __NR_signalfd                           (~0ULL - 1086)
#define __NR_sigpending                         (~0ULL - 1087)
#define __NR_sigprocmask                        (~0ULL - 1088)
#define __NR_sigreturn                          (~0ULL - 1089)
#define __NR_sigsuspend                         (~0ULL - 1090)
#define __NR_stat                               (~0ULL - 1091)
#define __NR_stat64                             (~0ULL - 1092)
#define __NR_statfs                             (~0ULL - 1093)
#define __NR_symlink                            (~0ULL - 1094)
#define __NR_sync_file_range2                   (~0ULL - 1095)
#define __NR_sysfs                              (~0ULL - 1096)
#define __NR_time                               (~0ULL - 1097)
#define __NR_tuxcall                            (~0ULL - 1103)
#define __NR_umount                             (~0ULL - 1104)
#define __NR_unlink                             (~0ULL - 1105)
#define __NR_uprobe                             (~0ULL - 1106)
#define __NR_uretprobe                          (~0ULL - 1107)
#define __NR_uselib                             (~0ULL - 1108)
#define __NR_ustat                              (~0ULL - 1109)
#define __NR_utime                              (~0ULL - 1110)
#define __NR_utimes                             (~0ULL - 1112)
#define __NR_vfork                              (~0ULL - 1113)
#define __NR_vserver                            (~0ULL - 1114)
#define __NR_wait4                              (~0ULL - 1115)

/* clone(2)'s arguments: flags, stack, parent_tid, tls, child_tid (Linux's
   CLONE_BACKWARDS) */
#define CLONE_BACKWARDS 1

#endif
