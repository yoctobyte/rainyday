#!/usr/bin/env bash
# A test command in a job on seven (the owner, 12-22: CPU-heavy builds and QEMU tests there, not on plexus), its
# inputs from this project's $SEVEN_CACHE/in (copied there from plexus by rsync: ros-iso, ros-patched, Wine's and
# Mesa's PE DLLs, the notgpu overlay, SDL2, the apps, busybox, fonts, a kernel). K and B are set for the command:
#   seven --low -c 8 -m 16 -t 4h -w -- 'tools/seven-run.sh tools/apps-check.sh $K $B'
#   (SEVEN_K=FILE: another kernel under in/k; ROS_SYSTEM32 etc. may be set by the command to override; the suite
#    as on plexus: ROS_SYSTEM32= tools/seven-run.sh 'tools/rulswtest.sh $K $B', ReactOS from the live CD)
set -euo pipefail
in=${SEVEN_CACHE:?seven-run: not in a seven job}/in
export K=$in/k/${SEVEN_K:-rainyday.elf} B=$in/payload/busybox-pxx53fd
export RAINYDAY_PAYLOAD=$in/payload
export ROS_ISO=${ROS_ISO:-$in/reactos-livecd-0.4.17-dev-1354-g0db2415-x64-msvc-win-dbg.iso}   # (the live CD: drivers/etc, winsxs, fonts for the suite)
export ROS_ONE_TREE=${ROS_ONE_TREE:-$in/ros-2f40c31-sys-aj}   # (the one-commit tree, 0149; sys-aj: patches through 0088; tools/ros-default.sh picks it, else ros-iso + ros-patched)
[[ -d $ROS_ONE_TREE/system32 ]] || { export ROS_SYSTEM32=${ROS_SYSTEM32-$in/scratch/ros-iso/system32}; export ROS_PATCHED=${ROS_PATCHED-$in/scratch/ros-patched}; }
export WINE_OUT=${WINE_OUT:-$in/scratch/us/wine/out} WINE_PE=${WINE_PE:-$in/scratch/us/wine/out}
export APPS_CACHE=${APPS_CACHE:-$in/scratch/us/apps} SDL_DIR=${SDL_DIR:-$in/scratch/us/sdl2}
export NOTGPU_OVERLAY=${NOTGPU_OVERLAY:-$in/scratch/us/notgpu-overlay}
export DXVK_SRC_OUT=${DXVK_SRC_OUT:-$in/scratch/us/dxvk-src}   # (0169: tools/dxvk-build.sh's DLLs, built on plexus)
export NOTGPU_VK_OVERLAY=${NOTGPU_VK_OVERLAY:-$in/scratch/us/notgpu-overlay-vk}   # (0169: tools/notgpu-vk-check.sh's)
export VULKAN_OUT=${VULKAN_OUT:-$in/scratch/us/vulkan/out} VULKAN_HEADERS=${VULKAN_HEADERS:-$in/scratch/us/vulkan/include}
export MESA_DIR=$in/scratch/us/mesa   # (MESA_OUT left to the scripts' own choice of out or out-notgpu: set it from this)
export NOT_PORTAL=0 NOT_PRINT_CUPS=0  # (tests never reach a real desktop)
exec bash -c "$*"
