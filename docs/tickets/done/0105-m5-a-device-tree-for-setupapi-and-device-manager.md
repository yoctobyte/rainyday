---
id: 0105
type: feature
area: proc
prio: 20
parent:
blocked-by:
owner:
created: 2026-12-10
summary: setupapi/cfgmgr32's device tree from the host's (sysfs): devmgmt shows an empty tree
---

# 0105 M5: a device tree for setupapi and Device Manager

Part of 0083's M5 (Wine's higher DLLs, everyday apps). From the M5 survey of
2026-12-10 (13 ReactOS programs in rulswtest's APP mode; see 0083's log).

setupapi/cfgmgr32 enumerate no devices (no PnP manager), so Device Manager shows an empty tree. The host's devices (sysfs) as a read-only device tree.

Done when: devmgmt shows the VM's devices by class.

## Log

- 2026-12-10: opened.
- 2026-12-11: **done: the host's devices in Device Manager.**
  - **not/nt_pnp.c** builds the device tree once at start from sysfs and writes it into volatile keys under
    SYSTEM\CurrentControlSet\Enum (DeviceDesc, HardwareID, CompatibleIDs, Class, ClassGUID, Mfg,
    LocationInformation, ConfigFlags).
    - Contents: HTREE\ROOT\0; the computer (ROOT\ACPI_HAL); NOT's keyboard and mouse (the host desktop's);
      the PCI functions; the USB devices under their controller or hub; the disks and CD drives; the
      network interfaces.
    - Each device's parent is the nearest one above it in sysfs.
    - Names come from the host's pci.ids when it has one, otherwise from the PCI class ("Network
      controller (1af4:1000)").
  - **NtPlugPlayControl** answers from the same tree:
    - GetRelatedDevice (parent, child, sibling), DeviceStatus (started, driver loaded; set and clear
      ignored) and GetDeviceDepth.
    - GetInterfaceDeviceList returns none. Property returns not found (the registry holds every value).
    - Anything else (enumerate, start, remove, eject) returns STATUS_NOT_SUPPORTED: the host's devices are
      the host's.
  - **NtGetPlugPlayEvent** waits for ever: there are no hot-plug events yet.
  - **The PlugPlay service** (umpnpmgr, in svchost -k DcomLaunch) is now auto-start, as ReactOS's syssetup
    sets it on install. cfgmgr32 and setupapi talk to it over \pipe\plugplay.
  - **machine.reg** gains the setup classes ReactOS's INFs define and the tree uses: Computer, HDC, MEDIA,
    Net, SCSIAdapter.
  - **Network interfaces:** an interface whose sysfs device is a PCI or USB node is that node. Without one
    (virtual: Rainyday's, a tap) it gets ROOT\LINUXNET\NAME. NOT's adapters (nt_reg.c) point their
    PnpInstanceID at it. Only a LINUXNET node takes the adapter's "eth0 (Linux ...)" description; a PCI
    one keeps its name.
    - On Rainyday the NIC shows twice (the virtio function and eth0), because Rainyday's
      /sys/class/net/eth0 has no device link (suggested to the kernel session).
  - **Check: tools/ntdevs-check.sh** (APP mode with services). user/ntdevs.c walks the tree through
    cfgmgr32 and lists every present device by class through setupapi; the counts must agree. It then
    starts devmgmt, whose picture shows Computer, Display adapters, IDE ATA/ATAPI controllers, Keyboard,
    Mouse, Network adapters and System Devices.
  - **Host run** (the tree builder alone on plexus): 89 devices, PCI names from pci.ids, USB hubs and
    their devices, SATA/SAS disks, the DVD drive.
  - **Not done:**
    - Hot-plug events (udev to NtGetPlugPlayEvent).
    - Device properties beyond the registry's (resources, power).
    - Processors (ReactOS's INFs define no Processor class).
    - Driver installs: umpnpmgr tries one for HTREE\ROOT\0, which has no Class in ReactOS's hive either,
      and fails harmlessly.
  - Also: NOT's hard-error line names the process. The crash seen in these runs (spoolsv.exe, before
    this change too) is 0111.
