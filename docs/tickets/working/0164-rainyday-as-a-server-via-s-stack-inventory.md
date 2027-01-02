---
id: 0164
type: umbrella
area: net
prio: 30
parent: 
blocked-by:
owner: rainyday-2
created: 2026-12-19
summary: a server's stack (nginx, Python apps, VPNs, firewall) on Rainyday in QEMU: what works, what was fixed, what is missing
---

# 0164 Rainyday as a server: a server's stack, inventory

Owner 2026-12-19: could Rainyday take over server tasks? The example is a small gateway:
nginx, Python apps, VPN tunnels. Don't build everything yet; first test what
works and list what is missing. amd64 hardware dodges the aarch64 port (see
0163 part 2).

How it was tested: Alpine 3.24 on the pxx kernel in QEMU (1 CPU, 1 GB, user
net), `tools/alpineboot.sh` with `CMDS='sh /root/srv.sh'`. The guest script
is `tools/srvcheck-guest.sh`: apk add, then one `SRV ok|FAIL` line per
check. The run takes about 40 min under SCHED_IDLE; most of that is apk and pip.

## Works (run 7, on 5860cb8)

- **nginx:** static files, TLS (ed25519), HTTP/2, sendfile of 8 MB, basic
  auth, reload, and proxy_pass to gunicorn.
- **Python 3.12:** sqlite3, ssl, asyncio, threads, multiprocessing (with
  /dev/shm mounted), subprocess, a venv with pip installing flask and
  gunicorn from PyPI, gunicorn -w 2 behind nginx (50 requests).
- **Firewall:** nft tables, chains and rules, and a drop that takes effect.
- **Other:** socat as a TCP forwarder (systemd-socket-proxyd's role),
  outbound HTTPS.
- **OpenVPN 2.7:** p2p over UDP, both ends "Initialization Sequence
  Completed".
- **Tailscale:** tailscaled with `--tun=userspace-networking` (no tun, no
  routes, needs no kernel support) starts; not logged in.

## Fixed on the way

- 48ee64a: FIOASYNC, O_ASYNC, F_SETOWN and SIGIO on sockets. nginx
  served nothing because its workers never started.
- 273cbc9, 09ea7ce: TUN flags IFF_ONE_QUEUE and IFF_VNET_HDR, and
  offloads (checksum, TSO4 segmentation). TUNSETIFF had refused OpenVPN,
  wireguard-go and tailscaled.
- 5860cb8: per-device MTU (SIOCSIFMTU, ip link set mtu). TCP's MSS follows
  it, and IP sends nothing over it.

## Missing, roughly in order of what it needs

1. **IPv6: done (0165, 12-20/21).** Real IPv6: addresses, SLAAC, DAD, neighbour discovery, routes and rules, multicast, path MTU, raw sockets, fragments; [::] servers and Python's http.server work.
2. **Policy routing: done in 9516109** (tables, rules, fwmark, SO_MARK). tailscaled with a real tun now starts, installs its rules 5210-5270, and waits at NeedsLogin. Logging in needs an auth key from the owner. At `tailscale up`, its netfilter rules go through iptables (item 4): use `--netfilter-mode=off` until then. Before: no `ip rule`, one table. tailscaled with a
   real tun stops at "router.Up: adding IP rules: operation not supported".
   A Tailscale gate in two tailnets needs it. Alternatively, run two
   tailscaleds in userspace-networking mode (works now, but has no
   tailnet IPs on the host: SOCKS/HTTP proxy only).
3. **wireguard-go: works since 467df44 and 38a3aa3** (handshake and transfer between two local interfaces). Before: the device started (tun, offloads, MTU), but `wg set`
   gets EPROTO from its UAPI socket and the daemon then exits. The likely
   cause is wireguard-go reading the request off the unix stream socket
   (Go's netpoll, edge-triggered epoll). Not yet found; the strace recipe
   is in the log below. Kernel WireGuard is absent, which is fine:
   userspace is how Tailscale runs it anyway.
4. **iptables: done (12-21).** iptables-nft and ufw work: the xtables
   matches an ordinary or ufw ruleset uses (tcp, udp, icmp, comment,
   state/conntrack --ctstate, multiport, addrtype, limit; REJECT, LOG), the
   revision probe, nft's own limit and log, base chains with counters, and
   ip6 tables (run on IPv6 packets since 0165). ufw enable, allow,
   reload and disable pass; REJECT is enforced. Any other match is refused
   by name, so iptables says which one is missing.
5. **IP fragmentation: done (270f684, 0165)**, IPv4 and IPv6: reassembled before the filter, sent past the path MTU (not TCP). Jumbo frames are a future ticket (a 10 Gb adapter).
6. **Not tried yet:** libvirt/KVM. It needs /dev/kvm inside
   Rainyday, i.e. nested virtualization or the hardware, plus bridges or
   veth. Bridges since ed9dcc1 (0166), KVM since 0166 (libvirt's virtqemud runs a guest). Still none: veth, and moving interfaces between network namespaces (a second namespace has its own lo only; RTM_NEWLINK of another kind: EOPNOTSUPP). That is what containers (podman, Docker) and libvirt's per-guest networks need: its own ticket when wanted (devices, addresses and routes per namespace through net.c). Also not tried: cloudflared
   (outbound only, should be easy) and systemd units with their
   sandboxing (0070; OpenRC is used here).

Done when: each item has a decision (do it, ticket it, or work around it),
and a run of `srvcheck-guest.sh` on the NUC (amd64 hardware) matches
QEMU's.

## Log

- 2026-12-19: opened. Seven runs: nginx, Python, OpenVPN and nft pass;
  four kernel fixes (above). wireguard-go strace recipe:
  `strace -f -o /tmp/st wireguard-go -f wg0 & wg set wg0 listen-port 51820
  private-key K`, then look at the UAPI connection's reads (fd after
  accept4 on wg0.sock). Logs are in /scratch/rainyday/srv/run*.log, vpn*.log.
- 2026-12-19: wireguard-go fixed. (1) accept of an already-closed unix client left
  the peer name unwritten; Go failed the accept and wireguard-go exited
  (467df44). (2) UDP delivery gave datagrams to the IPV6_V6ONLY twin
  socket (38a3aa3). The IPv6 stub is 99c3bb6. http.server works; it just
  starts slowly (check wait 15 s). Left: policy routing, iptables xt-compat,
  fragmentation, libvirt.
- 2026-12-19: policy routing (9516109, fibtest). tailscaled on tailscale0:
  Engine created, rules in place, NeedsLogin. Next: iptables-nft's two
  kernel gaps (the xtables revision probe, base chains with a policy),
  then a real login on an ephemeral key, if the owner wants one.
- 2026-12-21: iptables-nft and ufw (nft.c, nfttest). Left: a real
  Tailscale login (owner's key), the NUC run, libvirt later.
- 2026-12-23: the Missing list brought up to date: IPv6 and fragments done (0165), ip6 rules run, bridges and KVM there (0166); veth and namespaces moving links the one big gap left.
- 2026-12-24: open -> working. taken by rainyday-2 (branch night): Docker, now that veth (0191) and overlayfs (0198) are there
- 2026-12-24: Docker runs (tools/dockercheck-guest.sh: run, exec, bridge, NAT out, published ports, names, build, commit, pull, volumes). Fixed on the way: bpf(2) device programs (0206), overlay and openat2 details (0198), disable_ipv6 per interface, RTM_GETROUTE for one address, half-closed UNIX sockets told POLLHUP, filter chains before NAT by priority (Docker's raw table), threads share cwd, root and umask, unshare(CLONE_FS|CLONE_NEWNS). Without: --memory (0208), --cpus (0204). Still untried: cloudflared, OpenVPN on veth
- 2026-12-24: put to use: docker compose with PostgreSQL, Redis, nginx and a Node app (tools/composecheck-guest.sh, 38 checks: restarts, volumes, load, e2fsck after). What it found, all fixed: (1) files lost and directories damaged on ext2/ext4 when several processes used the disk at once: two reads of one block, a block changed while being written, directories not locked (770d7819, extpartest); (2) each connection over lo or veth waited for the 10 ms tick (now 0.3 ms); (3) a SYN from a port still in TIME_WAIT dropped, a second's wait (conntest); (4) a full bucket of connection tracking: a published port's connection sent to nowhere for 15 s (one pool of 8192 now, nfttest); (5) TIME_WAIT kept a connection's two buffers: some 2000 quick closes filled 1 GiB; (6) each epoll_ctl and each packet woke every process asleep in poll: Redis got slower with every idle container (GET with two containers idle 4300 a second before, 7100 after). Still untried: cloudflared, OpenVPN on veth
- 2026-12-26: VPNs over veth (tools/vpncheck-guest.sh): OpenVPN with certificates over UDP and TCP, wireguard-go; pushed routes, a LAN behind the server, client to client, both at once, masquerade, a cut line, roaming, clean end. What it found, all fixed: (1) TCP dropped what came after a gap and said so twice a second at most, never acknowledged the last segment sent again, ignored an ACK past what it had resent after a timeout, and mended one loss per timeout: 20 MB through OpenVPN over TCP did not end in a minute, now 4 to 8 s (tcplosstest, the same on Linux 6.18); (2) pings of more than 1500 bytes unanswered, and answered from the wrong one of two addresses; (3) a datagram of more than some 45 KB lost on veth or as the first to a neighbour; (4) nft's iifname/oifname never matched a new veth, bridge, VLAN or TUN (its name's padding was stack rubbish, which TUNGETIFF gave out too); (5) a half-closed connection kept its deleted namespace, and the veth, a minute. Left: no SACK; /proc/net/tcp does not list connections their program left; ip -br link says UP for a veth whose peer is down; cloudflared untried (an outside service)
- 2026-12-27: tcpstresstest (new): two namespaces, the test the lossy
  wire between them (3% dropped, 1% twice, 2% late), 8 client threads
  sending 256 KiB..1 MiB each, a minute. -smp 1, -smp 4 and BIGLOCK=n
  -smp 4: about 800 connections and 500 MiB a run, every byte right.
  One BIGLOCK=n run had one connect refused: find() matched a CLOSED
  connection on the same ports (the client picks ports at random) before
  the listener, and the SYN got a RST. A CLOSED one is no longer matched
  (as Linux keeps closed sockets out of its hash); three runs since, none
  refused (once in ~800 before: not proof, but the path is plainly wrong).
- 2026-12-27: sockstresstest (new): 12 threads of unix stream, seqpacket
  and datagram pairs (random sizes, fds passed, one end closed early) and
  UDP 4 to 4 on loopback, a minute. -smp 1, -smp 4, BIGLOCK=n -smp 4
  (twice): no wrong byte, no wrong fd, no fd left over. Open: loopback UDP
  loses 33..47% with 4 CPUs (receive queue full) against 7% on one CPU
  and 6% on Linux: allowed, but the receivers fall behind; worth a look.
- 2026-12-27: the UDP loss with 4 CPUs: not the queue. units.sh's
  kmalloc.poison=1 costs ~7 ns a byte (measure with APPEND=""); without
  it, recvfrom held the big lock 145..200 us a call on -smp 4 (4.5 us on
  one CPU): kmalloc kept only 4 freed large blocks of a size, so with
  hundreds alive (a datagram over 2 KiB each, recvfrom's bounce buffer)
  most frees unmapped, a TLB shootdown of every CPU with the big lock
  held. Now 64 of up to 4 pages are kept (2.6 MiB at most): udpbenchtest
  (new, 4 to 4 on loopback under kprof) arrives 9527/s on -smp 4 (was
  2847), 9202/s BIGLOCK=n (was 4027); sockstresstest's UDP loss 38% ->
  17%. What is left is the big lock itself (sendto holds it ~20 us for
  4 KB): the network stack under its own locks, later.
- 2026-12-27: /proc/net/tcp and tcp6 list the connections without a program too (not accepted yet, closed and finishing, TIME_WAIT: inode 0), the bytes queued and the maker's uid; one reset is not listed any more. A veth, or a VLAN, whose link below is down is lowerlayerdown (ip link, /sys), not UP; a VLAN on a veth follows its link. proctcptest and netnstest's link checks pass on Linux 6.18 too
- 2026-12-27: TCP: selective acknowledgement (RFC 2018, recovery as RFC 6675), net.ipv4.tcp_sack (1), told by TCP_INFO. All a window lost goes again in one round trip, what the peer has is not sent again (after a timeout either), a segment lost twice is noticed by what came after it, and the ACK in a segment past a gap counts. tcpstresstest (3% lost, a minute, 4 CPUs): 503 MiB without, 725 with; CONFIG_BIGLOCK=n 529, 673; Linux 6.18 on 2 CPUs 1383. tcplosstest's cases for it pass on Linux too. Not done: telling of duplicates (RFC 2883), timestamps, RACK and tail loss probes, SACK blocks beside data
- 2026-12-27: correction to SACK's numbers: the ones above are from separate jobs, with kmalloc.poison=1 on Rainyday's side only. Again within one boot, 4 CPUs, no poisoning, 24 s each, tcp_sack 0, 1, 0, 1: 236, 579, 233, 571 MiB (2.5 times as much with it); Linux 6.18 the same way 134, 994, 161, 992. With nothing lost, a minute: 2295 MiB, Linux 2915. Left of the gap with losses, guessed and not measured: the last segments of a connection lost wait for the timer (200 ms at least), which Linux's tail loss probe does not
- 2026-12-27: TCP: what was sent again before the timer. Measured first (tcpstresstest, 3 % lost, 8 connections, a minute): of 480 connection-seconds 348 were waits for a timer: 138 a handshake's (1 s, as Linux), 70 in a recovery whose resent segment was lost too, 54 a single segment on a timer still at 1 s (no round trip taken from the handshake), 45 a FIN alone (ours, dropped by the receiver if past a gap), 18 a gap with too little after it; whole tails lost (the guess above): 1. Now: the timer from the handshake's round trip, a FIN past a gap kept, and a probe after two round trips and 10-20 ms of silence (net.ipv4.tcp_early_retrans, 3 or 0). Waits other than handshakes 30-43 s -> 5-11 s in 14 s of 8 connections. Moved, 14 s, same boots, two connections: 76 98 96 81 114 MiB before, 152 182 138 173 134 with all three; the probe alone 77 106 83 95: it needs the handshake's round trip. With 8 connections no difference: the test's one-process wire is the limit there. Linux 6.18, two connections, another job on the same loaded host: 81-132. Rainyday ACKs every data segment, Linux every second: a quarter fewer packets, not done
- 2026-12-27: TCP: delayed ACKs (RFC 1122): of a stream every second full segment is answered, an odd one within 40 ms; at once as before what is not full, around a gap, a new or resumed connection, a FIN, with little window left, after TCP_QUICKACK. The sender's window grows by bytes acknowledged (RFC 3465, two segments at most) so fewer ACKs do not slow it. Same boot, 8 connections: 1498 -> 1170 packets a MiB, 1424 -> 1324 with 3 % lost; ACKs over lo halved; to a peer without window scaling every read sent an ACK too (its 65535 always counted as a small window): no more; throughput not clearly different (lo 66 -> 73 MiB/s, three runs each on a loaded host, within its noise)
- 2026-12-27 (kernel session): UDP sends one copy less (the payload is built
  behind room for the IP header; ip_send_in) and a datagram in on lo is not
  checksummed again (our own, summed a moment before; Linux's loopback marks
  them CHECKSUM_UNNECESSARY too; veth, TUN and devices still checked).
  udpbenchtest, APPEND="", 2 runs each of old and new in one job, smp4: sendto
  4000 B 22.4 -> 13.4 us, 16000 B 81 -> 51 us, 1472 B ~12 -> ~8.5 us;
  sendto + recv of 4000 B 26.2 -> 20.4 us (smp1 alike). Quick list 182/182,
  inet6test netnstest sockopttest sockstresstest tunvnettest socktimeotest ok.
- 2026-12-28 (kernel session): the kernel is built -fno-builtin, so every
  memcpy was a call, even of 4 bytes: inet_checksum took 1.85 ns a byte
  (8.2 us of a 4000-byte sendto's 20, found with a throwaway clock probe at
  each step). lib/string.h now maps memcpy and memset to the compiler's
  builtins, as Linux's string.h: a known small size inline, all else still
  a call to ours (checked in the assembly). udpbenchtest -smp 4, APPEND="",
  old and new twice each in one job: sendto 4000 B 13.5/15.7 -> 6.7/5.4 us,
  1472 B 8.7/8.2 -> 4.7/5.7, 16 B 4.7/4.9 -> 3.6/3.7; sendto + recv of 4000 B
  16.6/16.8 -> 8.2/8.8 us. speedtest too noisy here to say more (getppid
  278..1210 ns within one build). Quick list 184/184; clang units ok; pxx
  builds and passes stringtest tcptest mmaptest udpbenchtest (it does not
  take the builtins); i686 aarch64 riscv64 esp32s3 s390x ppc64le loongarch64
  build.
- 2026-12-28: TCP after 56fd8e9f (memcpy, memset as builtins), tcpstresstest on a crowded host, eight runs each, same job: 20.9 MiB per CPU second used, 17.0 before (23 % more). By the clock the runs vary tenfold with what the host takes (0.8 to 60 of 70 CPU seconds), so the test now says busy, idle and taken time
- 2026-12-28 (kernel session): kmalloc keeps 16 (was 4) of the 64 KiB
  bounce buffers: each thread asleep in a recv with a 64 KiB buffer holds
  one, and with more than 4 such each free unmapped (a flush of every CPU,
  the big lock held). udpbenchtest has a phase for it (8 threads asleep in
  64 KiB recvs, one sender). On seven at load 50-60 the times could not
  tell (10..44 us a datagram either way); counted instead, with a
  throwaway probe: uncached large frees over a run 4000 -> 2000 (counted in
  steps of 2000). Small and cheap (1.1 MiB at most), kept for that reason;
  the time it saves is not shown.
- 2026-12-28 (kernel session): and 256 of the 1-2 page blocks: a waiting
  4000-byte datagram is 2 pages with its header, four full queues (RQ_MAX)
  hold 256, and only 64 were kept, so under load most frees unmapped. Counted
  over one udpbenchtest run (throwaway probe, steps of 250): 13750 and 10500
  uncached large frees before, fewer than 250 after. At most 3 MiB kept;
  each block keeps its guard page. Quick list 183/184 (sigtest's "cpu time
  accounting" once, on seven at load 30-60; 1 of 6 runs, base 0 of 3).
- 2026-12-28: TCP to ourselves in segments of 32640 bytes (an eighth of the ring; Linux 65483), smaller again if one does not go out; a segment built in place behind room for its IPv4 header (two copies fewer). memcpy, memset, the user copy: up to 128 bytes by words, more by rep movsq where the CPU has no fast strings: seven's Xeon E5645 took 36 us for 32 KiB not aligned alike, now 6.5; portable C the same by shifted words. tcpspeedtest (new), one CPU, writes of 64 KiB, three runs each: 170-202 MiB a CPU second before, 367-506 now. tools/memcpy-host-test.sh (new). sigtest spins by CPU time (stolen time, 3b1ecbff: it failed half the time on a full host)
- 2026-12-28 (kernel session): recvfrom and recvmsg on a datagram socket
  (not MSG_PEEK) copy to the user straight from the queue entry, taken off
  the queue first, instead of through a bounce buffer the user buffer's size
  (up to 64 KiB). udpbenchtest A/B on seven at load ~40, 4 senders to 4
  receivers: 15546 / 13610 datagrams a second arrived -> 20672 / 17727;
  8 threads asleep in 64 KiB recvs: 28 / 52 us a datagram -> 16 / 12. Net
  units 11/11, sockstresstest/inet6test without the big lock on smp4 ok.
  Quick list: cpumaxtest, cpuweighttest and kproftest failed, and failed on
  base as well at that load (2 of 3 runs each).
- 2026-12-28 (kernel session): correction to the entry above: base failed
  cpumaxtest/kproftest in 3 of 3 runs (new 2 of 3); rainyday-2 fixed them in
  491d78ae. And recvmsg's datagram pointer cast (a gcc signedness warning).
- 2026-12-28: tcp_send: the copy through a 1 KiB stack buffer is gone (every caller gives it a kernel buffer since user memory is only read by copy_from_user). Not a measurable gain: tcpspeedtest, one CPU, eight runs each in balanced order, MiB per CPU second: 4 KiB writes 333 -> 358, 64 KiB 381 -> 405, 256 KiB 399 -> 408, spread (sd) 24-48. Kept for less code and 1 KiB less kernel stack. (Three runs each had shown -10 % for large writes: noise; compare with eight.)
- 2026-12-28: TCP tells of what came twice (DSACK, RFC 2883): entirely or partly old data, and data held already past a gap, as the first block of the next ACK without data, once; net.ipv4.tcp_dsack (1). A Linux sender then takes back the smaller window of a resend that was not needed. tcplosstest checks the same blocks on Linux. Not done: with data going the other way it waits for an ACK without data (Linux puts blocks beside data); our own sender takes no notice of a DSACK (no undo). Seen: a TUN refuses a packet over 1500 bytes (EINVAL), Linux takes it whatever the MTU: our frames are 1500 at most.
- 2026-12-28: TCP's sender acts on DSACKs: when all it sent again since a loss is told of as come twice, nothing was lost, and the congestion window and threshold are as before it (Linux's tcp_try_undo_dsack; bytes counted, a tail loss probe under way counted too, not before the recovery ends). TCP_INFO's tcpi_dsack_dups. tcplosstest: all, a part and none of the resent told of, the same on Linux. Without SACK nothing is taken back (Linux could with timestamps, which we do not offer).
- 2026-12-28: TCP on lo: no checksum of what is received (the sender summed it a moment ago), as UDP has it and as Linux does. tcpspeedtest, one CPU, 32 runs each, MiB per CPU second: 4 KiB writes 386 -> 410, 64 KiB 438 -> 467, 256 KiB 421 -> 458, IPv6 64 KiB 383 -> 421 (+6 to +10 %, each 1.5 to 2 standard errors, all four the same way); writes of 100 bytes the same. tcplosstest: a wrong checksum from outside is still not taken, nor answered. Left: the sender's sum on lo.
- 2026-12-28: TCP's receive (read, readv, recvfrom, recvmsg, MSG_PEEK and MSG_WAITALL with them) copies to the user straight from the ring, no bounce buffer. The copy may sleep: what is unread keeps its place whatever comes in, and if another reader took it meanwhile the copy starts over. A bad address is EFAULT and takes nothing (before, the data was lost). tcpspeedtest, one CPU, 16 runs each, MiB per CPU second: 4 KiB writes 434 -> 453, 64 KiB 519 -> 558, 256 KiB 507 -> 561, IPv6 64 KiB 454 -> 489 (+4 to +11 %, 1.7 to 2.7 standard errors); 100 bytes the same. New: tcprecvtest (a FUSE server holds back the page being copied into: another reader, more data, a reset meanwhile; a kernel without the check for the other reader fails it; the plain part passes on Linux). Left: the send side's bounce, AF_UNIX's streams.
- 2026-12-28: TCP's send (write, writev, send, sendmsg) copies the user's bytes straight into the ring, no bounce buffer. One writer at a time: while its copy sleeps another waits, a nonblocking one too, as on Linux; what is acknowledged meanwhile does not move its place. A blocking sendmsg of more than 64 KiB sends all of it (it stopped there). tcpspeedtest, one CPU, 16 runs each, MiB per CPU second: 4 KiB writes 418 -> 436, 64 KiB 490 -> 553, 256 KiB 502 -> 546, IPv6 64 KiB 439 -> 490 (+4 to +13 %, 1.3 to 2.9 standard errors); 100 bytes the same. tcprecvtest is tcpcopytest now, with writes: a second writer, acknowledgements and a reset while the copy sleeps (a kernel without the lock fails it). Its reset of a sleeping read had not been one (the child held the other end too): now it is, and passes. Left: recvmsg and sendmsg still take a 64 KiB buffer they do not use for TCP; AF_UNIX's streams.
- 2026-12-28: A TCP segment to ourselves is copied once less: the buffer it was built in goes into lo's queue (net_tx_own: a sender's own buffer, kept by the queue if the packet is too big for a slot), and over IPv6 it is built behind room for its header (ip6_send_in), as over IPv4. tcpspeedtest, one CPU, 16 runs each, MiB per CPU second: 4 KiB writes 480 -> 527, 64 KiB 632 -> 736, 256 KiB 646 -> 727, IPv6 64 KiB 575 -> 694 (+10 to +21 %, 3.9 to 5.7 standard errors); 100 bytes the same. A segment over lo is now copied user -> ring -> packet -> ring -> user. UDP's big datagrams could give their buffer the same way.
- 2026-12-28: Paused (owner, 2026-12-28 midday). Next step: the socket errnos LTP found (sendto01, sendmsg01, shutdown02, socketpair01). user/sockerrtest.c has some 40 cases, each errno as Linux 6.18 gave it; about 38 checks fail here and nothing is changed in the kernel yet; not in tools/units.sh, and it does not bring lo up itself (needed: the connects gave ENETUNREACH). To do: send on a TCP socket never connected, listening or refused: EPIPE and SIGPIPE, one of no bytes too (send_from, tcp.c); a blocking send while connecting waits instead of EAGAIN; shutdown of one not connected, TCP or UDP: ENOTCONN, but marked shut and sleepers woken all the same (a read is then the end); shutdown RD of a listener ends the listening (as tcp_close_held does it), WR alone changes nothing; socket and socketpair: unknown type bits EINVAL, a known family's unknown type ESOCKTNOSUPPORT, socketpair of anything but UNIX: socket's own error, else EOPNOTSUPP. Seen by reading, not tested: rx_wait and send_from keep t over a sleep; another thread's connect after a refused one frees it (tcp_connect): look at s->tcb again after each sleep.
- 2026-12-29: Done: the socket errnos of the entry above, and sockerrtest passes here and on Linux 6.18 (it is in units.sh now). Also: a listener holds one connection more than its backlog says, TCP and UNIX (with a backlog of 1 a second connect waited until its timer; 0 is one, a negative one the most), as Linux; a recv after a refused connect is ENOTCONN. Threads asleep on a TCP socket (recv, send, connect) look at its connection again when they wake: another's connect after a refused one frees it. Found by reading; sockerrtest's six threads did not crash the kernel without the check.
- 2026-12-29: Against Linux 6.18 again (tcpspeedtest, one CPU, eight guests each in turn in one job, twice: Linux as it comes, and with mitigations=off), Rainyday as a share of Linux's MiB per CPU second: writes of 64 KiB 100 and 103 %, 256 KiB 88 and 100 %, IPv6 64 KiB 100 and 96 % (sd 10 to 30 % of the mean). Writes of 4 KiB 231 and 296 %, of 100 bytes 509 and 384 %, a byte there and back a third of Linux's CPU time: not explained, KPTI is not it (mitigations=off changes nothing), so not a result to quote yet. To do: where Linux's time goes for small writes (a segment and a wakeup for each?), whether both count CPU time alike; then the comparison with losses.
- 2026-12-29: The small writes explained: bytes a read gets, Linux 173 to 213 with writes of 100 and some 7000 with writes of 4096; here 100000 to 213000 and 257000. Linux lets the woken reader run after nearly each write, we let the writer go on until its buffer is full: fewer switches, not faster TCP, and a reader that waits longer for its first byte while the CPU is busy. The large writes (100, 88 % and so on) are the comparison to quote. tcpspeedtest's one byte there and back is a switch each way on both: still a third of Linux's CPU time, not looked into.
- 2026-12-29: With losses again (tcpstresstest, 15 s, 4 CPUs, six guests each in turn in one job): 3 % lost 460 MiB, Linux 446; nothing lost 536, Linux 531. 0.58 of Linux's on 27 December: DSACK, the undo and fewer copies came between, which of them did it was not looked at. Not proof of being as fast: the wire is one program in the guest and may be what limits both, CPUs were a third to two thirds idle, and the host was crowded (one of our runs 307 and 345, the others 446 to 505 and 543 to 685). MSG_OOB: was taken and sent as ordinary data; refused now (EOPNOTSUPP); lengths of an address below 0 or past 128: EINVAL (LTP sendto01, sendmsg01).
- 2026-12-29: For 0234 (systemd-resolved): IP_UNICAST_IF and IPV6_UNICAST_IF, set and read, both in network order (Linux 6.18 checked); a UDP, ping or raw datagram to one host leaves by it where no IP_PKTINFO, scope or device says otherwise, and a connected UDP socket has its address; TCP does not look at it, as Linux. Also: an IPv6 group of any scope goes out of the interface named (IPV6_MULTICAST_IF) or the first one up, without a route; a connected UDP socket's getsockname heeds the device it is bound to. unicastiftest, the same on Linux. Not tried with resolved itself. Unlike Linux: no route by that interface is ENETUNREACH here, there the peer is taken to be on the link.
- 2026-12-29: Big UDP datagrams to ourselves: the packet's buffer goes into lo's queue (net_tx_own), IPv6's is built in place, and the two static 64 KiB buffers are gone (kmalloc; ENOBUFS without memory). udpspeedtest, one CPU, 32 values each, medians in MiB per CPU second: 60000 bytes IPv4 595 to 777, IPv6 494 to 833; 20000 bytes 904 to 886 and 782 to 998; 1400 bytes the same. Linux 6.18 in one run (4 CPUs): 1495 and 1875 with 60000, 557 and 597 with 8000, 156 and 160 with 1400. Still copied: the user's bytes to a bounce buffer, that into the packet, lo's packet into the reader's queue, that to the user; Linux has the first and the last. IPv6 datagrams to ourselves of 65488 to 65527 bytes were EMSGSIZE: sent now. inet_checksum: tried by machine words with carries counted, in C without casts: slower (10 against 7 us for 60000 bytes; 5 with casts to unaligned words): left.
- 2026-12-29: For 0233 (LTP recv01, recvfrom01, recvmsg01, send01): a connect to 0.0.0.0 went to 127.0.0.1 already; ENETUNREACH comes with lo down (Linux 6.18 then hangs in SYN-SENT: the guest needs lo up). Found beside it, against Linux with lo up: sendto and sendmsg to 0.0.0.0 said success and the datagram was lost (IPV6_V6ONLY and ::, ENETUNREACH); a socket bound to an address goes to that one, not 127.0.0.1; :: is ::1, not ::ffff:127.0.0.1, but for a socket bound to an IPv4 address. In sockerrtest. By reading: sendmsg read its control messages after the IPv6 destination was put into a static, and that copy may sleep: another thread's send could change where it went; kept now (no test).
- 2026-12-30: A datagram socket's connect to AF_UNSPEC (Linux's __udp_disconnect; glibc's getaddrinfo tries address after address with one socket so) was refused: now it has no peer any more, keeps the address and port bind gave it, and gives back a port it was not asked for. udpdisctest, the same on Linux. A TCP socket's is still refused (Linux: a reset, and the socket may connect anew).
- 2026-12-30: Not landed (kept on a branch of its own, not pushed): UDP to ourselves copied twice, as on Linux, instead of four times. sendto and sendmsg read a datagram past a frame behind room for its headers and send it in place; the reader's queue keeps lo's buffer (net_rx_take). One CPU, medians of 8 guests each, MiB per CPU second (first version): 60000 bytes IPv4 682 to 1440, IPv6 780 to 1561; 8000 bytes 778 to 1052 and 864 to 1128. Why not landed: 100 bytes over IPv4, a send and a recv, 3400 ns to 3670 (16 guests each, standard error 25), IPv6 3328 to 3411 (not clear). Cause not found. Known: 8440 instructions a pair to 8495 (TCG, -icount shift=0), so a stall, not work; not net.c (swapped alone, both ways); padding code or data of the old kernel does nothing; in the first version, udp_send, sendto_one, the queue's take and the free put back to their old form, singly or the last three together, did not cure it; small datagrams kept wholly out of the new send code (the branch as it is) did not either. Left to try: the receive side apart too (udp_deliver, dgram_deliver and struct dgram as they were for small ones). A guest's boots fall into two speeds some 280 ns apart, whatever the kernel: compare every run, not medians of a few; doccheck/run/ubp.sh and user/ubtest.c did.
- 2026-12-31: TCP's rings start with 16 KiB each way and grow by four when that is too small, up to what they were (256 KiB, 64 on 32-bit ports); the window offered is the same, and without memory to grow the data is dropped and comes again. Found by the ports session: a connect over lo mapped 260 pages. On one CPU without poison, 4 boots each: 276 to 483 us a connect to 51 to 79, an idle connection over lo (both ends) 1050 KiB to 88; tcpspeedtest no slower. A reader asleep in its copy while the ring grows: the old one stays until it is through (tcpcopytest, which fails without that); conntest fails an idle connection of over 300 KiB.
- 2026-12-31: UDP to ourselves with two copies, again, still not landed: the receive side apart for small datagrams halves the loss (100 bytes: 8 % to about 4 %, 65 to 90 ns of 2000; some 100 boots each, a copy of main as control within 6 ns). The rest is real: code shifted by 0, 16, 48 and 112 bytes changes neither kernel. net.c alone (lo keeping a buffer) shows most of it, against what the entry before says (too few boots then); its queue entry's size, buffer alignment and writes a packet put back did not cure it, nor did the header written before the data in the send. Cause not known.
- 2027-01-01: A TCP socket's connect to AF_UNSPEC (Linux's tcp_disconnect) was refused: now the connection is reset, its data gone, SO_ERROR says ECONNRESET once, a reader asleep is told EPIPE, and the socket connects or listens anew with what bind gave it. tcpdisctest, the same on Linux 6.18; Linux 7.3 refuses to listen after a connection and to connect after listening (EINVAL), which we allow. EBUSY while a read or write is in the middle of a copy that sleeps (Linux goes on).
- 2027-01-01: MSG_TRUNC on a TCP read (recv, recvmsg, with MSG_WAITALL and MSG_PEEK too): the bytes are thrown away, not copied, and no buffer is needed, as on Linux (7.3, the same test); they were copied. In tcpcopytest.
- 2027-01-02: For the release (not before 9 January): tools/netsoak.sh, hours of tcpstresstest, sockstresstest and tcpfuzztest in four guests, first long run on seven tonight (48fa65fa).
- 2027-01-02: A blocking write, writev, send or sendmsg on a UNIX stream stopped at a full ring (64 KiB) and returned short, where Linux waits until all is sent: bytes lost, without an error, by a program that trusts it. recvmsg with MSG_WAITALL of more than 64 KiB returned 64 KiB, over TCP too. A UNIX datagram of 65536 bytes lost its last one, and a write() of more went as several datagrams: EMSGSIZE now (Linux takes them up to SO_SNDBUF: left). A peer gone after a part was sent: no SIGPIPE. recvmsg and sendmsg take no buffer for TCP any more; the UNIX ring is copied by memcpy. bigmsgtest, the same on Linux 7.0. Found by reading.
- 2027-01-02: Netlink with much to say: an answer was cut at the queue's 64 packets, its end with it: a dump past 256 KiB (some 1500 firewall rules) never ended for its reader. Answers are queued whole now. A batch past 64 KiB was EMSGSIZE, and more than 1024 messages asking for an ACK were refused without one: both work (4 MiB with CAP_NET_ADMIN). Events that find no room (uevents, rtnetlink's groups) were lost in silence: ENOBUFS, as Linux, and NETLINK_NO_ENOBUFS. SO_RCVBUF and SO_RCVBUFFORCE do what they say for datagram sockets (udevd asks for 128 MiB), and a queue is counted in bytes: some 400 small datagrams wait by default, it was 64 (Linux 7.3: 221). 6000 rules in one batch: 97 to 295 ms (each walked all before it). nlbigtest; on Linux 7.3 without its rules part (no nf_tables in that guest). Found by reading. tcplosstest's undo is not judged when the host's stall made a segment go twice (the ports session's find).
- 2027-01-02: net.ipv6.conf.NAME.addr_gen_mode (0, and 1: no link-local address of its own; 2 and 3, secret ones, refused) and proxy_ndp (0 alone), which systemd-networkd on Debian 13 missed. Beside it: an IPv6 address by ioctl (ifconfig NAME add) was ENODEV, and ip addr add of one that is there said nothing: EEXIST. addrgentest, the same on Linux 6.18. Of procfs.c's 122 paths under sys/ and net/ only vm.max_map_count was not made (the kernel session's, being fixed).
- 2027-01-02: The kernel gave its first card QEMU's 10.0.2.15 (gateway 10.0.2.2) and brought it up, on every boot and on real hardware: a silent wrong configuration, and udev could not rename it (Debian 13). Now nothing without ip=; ip= as Linux's static form, the rest of it (DHCP, server, host name, DNS) refused with a line in the log. ipparamtest.sh; the tools that count on QEMU's network pass ip= themselves.
- 2027-01-02: The net soak (48fa65fa, 4.5 h) failed once: 3 of 48555 connections read end of file instead of the answer, in the first seconds after tcpfuzztest. Two faults, both reproduced by orphantest: a RST while we wait for the answer (FIN_WAIT_1/2) read as the end, not ECONNRESET; and from 256 closed connections with data to send on, whatever the memory, a close threw its data away by a RST. The limit goes by memory now. That the fuzzer's leftovers were those 256 is the likely cause, not measured.
- 2027-01-02: The cause of the soak's three failures measured: tcpfuzztest then tcpstresstest on 5b2c89ce, 32 connections failed of 871 in the first of three rounds (closed, or no answer: the one RST lost); on 07783a09 none in three rounds, though the busy host let through fewer connections.
- 2027-01-02: Sockets shut down, compared with Linux (two LTP finds of the ports session, splice07 and epoll_wait05, and what stood beside them). Hangs: a poll or epoll for EPOLLRDHUP after one's own SHUT_RD, for POLLOUT after SHUT_WR, a UDP poller while another thread shuts the socket down, accept on a UNIX listener shut down meanwhile, and a TCP connect called off by shutdown. Wrong results: a read of a UNIX stream or seqpacket socket never connected said end of file (EINVAL, ENOTCONN); UDP and UNIX datagram sockets sent on after SHUT_WR (EPIPE), and UDP dropped what came after SHUT_RD; POLLHUP missing with both directions shut. A signal that came together with a message: EINTR with the message there, 100 of 100 reads of a UNIX datagram socket; now the message. shutpolltest, the same on Linux 6.18.
- 2027-01-02: Said yes to and not done, found by reading and by a systemd guest's ip route. IPv4 host routes: the destination was masked by a shift of 32, nothing on x86, so each /32 was stored as 0.0.0.0/32 (networkd's to its gateway; a second one EEXIST). SIOCADDRT and SIOCDELRT (busybox's route): anything but a default route was answered 0 and dropped; now as netlink's, IPv6 sockets' too. A second default route by NLM_F_EXCL took the first's place: EEXIST. Bits past the prefix: EINVAL. Unreachable, prohibit and blackhole routes: EHOSTUNREACH, EACCES, EINVAL (was ENETUNREACH), and their ICMP codes when forwarding. A UNIX datagram from a bound socket told its receiver no name: no server could answer one. SCM_CREDENTIALS given by the sender was ignored (systemd-notify's --pid): used now, with Linux's EPERM and ESRCH; credentials and name come with each read, not from the socket, where a second reader's could be taken. A bridge's vlan_filtering, group_fwd_mask and nf_call_iptables set to on are EOPNOTSUPP (sysfs and netlink), stp_state taken with a line in the log. listen on a UNIX socket without a name or connected: EINVAL. A UNIX write without memory for the writer's mark slept for ever: ENOMEM. fibtest, addr4test, unixfromtest, scmtest, brtest, shutpolltest; the same on Linux 6.18 but for two older checks (scmtest's full marks, fibtest's last IPv6 delete) and brtest's refusals, which are ours.
- 2027-01-02: /proc/net/route left out the tables' routes (networkd's default route among them): a program that looks for the default interface there found none. lo's packet and byte counters stood at 0 (/proc/net/dev, netlink, sysfs). Both in fibtest, the same on Linux 6.18.
