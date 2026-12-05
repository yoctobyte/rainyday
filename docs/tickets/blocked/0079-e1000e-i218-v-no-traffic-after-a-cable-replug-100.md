---
id: 0079
type: bug
area: net
prio: 60
parent: 
blocked-by:
owner:
created: 2026-12-05
summary: On the NUC (I218-V), after the cable is pulled and replugged (100 to 1000 Mb/s) no frame goes out; NIC stuck or system hung unknown.
---

# 0079 e1000e (I218-V): no traffic after a cable replug (100 to 1000 Mb/s)

What and why.

Done when: 

## Log

- 2026-12-05: opened.

Reported by poke-bc, 2026-12-05, on the Intel NUC5i5RYK (I218-V 8086:15a3, e1000e),
running rainyday-nuc.elf (724ff8f, netbooted). Up at 10.66.0.76 with sshd, link 100 Mb/s
through a PoE switch; 18:16:23 the cable pulled, 18:16:32 plugged straight into plexus,
link 1000 Mb/s full duplex on plexus's side. After that no frame from the NUC for
minutes: no ARP or ping replies, no DHCP renew. Headless: whether only the NIC is stuck
or the system hung is unknown.

Suspects: the link-status-change interrupt (LSC) not handled or not re-armed; the MAC's
speed/duplex not following the PHY's new autonegotiation (100 -> 1000); the PCH's
(I218 is a PCH-integrated LOM) K1/power state after link loss.

To reproduce: netboot the NUC, pull and replug the cable while it is up (best with a
serial-less log: rainyday.report= to plexus, or a second interface).
Done when: a replug (same speed and 100 <-> 1000) keeps the network working, on the NUC.
- 2026-12-05: poke-bc: most likely plexus's fault: NetworkManager re-applied its profile on enp0s25 at the replug and dropped the hand-added 10.66.0.1/24, so plexus had no route to the NUC; an idle Rainyday sends nothing, so the silence proved nothing. Fixed on plexus (the address is in the NM profile). Unconfirmed: a replug test on the NUC would settle it.
- 2026-12-05: open -> blocked. unconfirmed: waits for a replug test on the NUC
