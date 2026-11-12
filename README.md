# Gibux

A small Unix-like kernel and userland, **built entirely by
[pxx](https://github.com/yoctobyte/pxx)**: kernel, busybox, and pxx itself,
which compiles itself on the running system. One source tree aims at two very
different machines: an x86-64 PC and an ESP32.

Status: **design stage, private.** Nothing here boots yet.

## How we got here

`prototype/` is **Gibix**: the experiment that proved the chain works.
Gibix ran pxx-built programs on [Ginux](https://github.com/gmkurtzer/ginux)'s
bootable kernel (tag `bootable-kernel-final`, Apache-2.0), a Linux-ABI kernel
written in Rust that upstream has since frozen. On it, under QEMU/KVM:

- pxx compiled itself, byte-identical to the host build (2m38s);
- pxx compiled and ran hello;
- a pxx-built busybox (19 applets, linked by pxx, no libc) ran.

![pxx on the Ginux kernel](prototype/shots/gibix-demo.png)

Ginux also showed its limits for us: no incoming TCP for programs, no PTYs, no
exec of runtime-written files, and 118k lines of Rust that pxx cannot compile
and nobody maintains. So Gibux starts over in C, small, with Ginux as a source
of distilled design knowledge rather than code. See `docs/design.md`.

## Layout

| Path | What |
|---|---|
| `docs/design.md` | Goals, tiers, architecture, first rungs |
| `prototype/` | The Gibix-on-Ginux scripts, notes and screenshots |
| `kernel/` | rung 1: multiboot boot to long mode, serial hello (`make TOOLCHAIN=gcc test` passes; pxx build waits on pxx features) |
| `user/` | (to come) building the userland with pxx |

## Name

Working name, private. Before anything goes public: trademark and domain
check. (`github.com/gibix` is an unrelated, active user, which is why the
prototype's name was not kept.)
