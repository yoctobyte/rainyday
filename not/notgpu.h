/* \Device\NotGpu (ticket 0120): a Windows program's way to the host's GPU, through NOT's 3D helper not-gpu
   (not/not-gpu.c). Shared by NOT (nt_gpu.c) and the program's side (Mesa's notgpu winsys).

   Opening \\.\NotGpu (\Device\NotGpu) starts a not-gpu for the program; the handle is the program's end of a
   stream to it. On it, virglrenderer's vtest protocol (vtest_protocol.h), unchanged: NtWriteFile sends,
   NtReadFile receives (straight between the program's memory and the socket: NOT copies nothing). No not-gpu
   installed: STATUS_OBJECT_NAME_NOT_FOUND (the program keeps its software GL).

   Where vtest sends a file descriptor (a resource's memory, after RESOURCE_CREATE2 and RESOURCE_CREATE_BLOB),
   the program asks for it as a section instead:
     IOCTL_NOTGPU_RECV_FD: no input; output a struct notgpu_fd: the section's handle (mapped with
     NtMapViewOfSection, shared with not-gpu) and its size. */
#pragma once
#include <stdint.h>

#define IOCTL_NOTGPU_RECV_FD 0x00222040u   /* CTL_CODE(FILE_DEVICE_UNKNOWN, 0x810, METHOD_BUFFERED, FILE_ANY_ACCESS) */

struct notgpu_fd {
    uint64_t section;                       /* a HANDLE */
    uint64_t size;                          /* bytes */
};
