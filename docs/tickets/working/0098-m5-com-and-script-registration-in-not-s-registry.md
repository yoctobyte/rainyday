---
id: 0098
type: feature
area: proc
prio: 60
parent:
blocked-by:
owner:
created: 2026-12-10
summary: COM classes, ProgIDs, file types and script engines registered in NOT's registry as ReactOS setup does (DllRegisterServer of its DLLs, syssetup.inf's list): cscript finds no engine for .js; mshta and control show nothing
---

# 0098 M5: COM and script registration in NOT's registry

Part of 0083's M5 (Wine's higher DLLs, everyday apps). From the M5 survey of
2026-12-10 (13 ReactOS programs in rulswtest's APP mode; see 0083's log).

ReactOS setup registers its COM DLLs (syssetup.inf's RegisterDlls: DllRegisterServer each); NOT's registry has none of it, so script engines (.js/.vbs), scrrun's Scripting.Dictionary, mshtml's document, shell folders and control panel items are unknown.

Done when: cscript runs a .js using Scripting.Dictionary and FileSystemObject; mshta shows an .hta; control opens the control panel; the registration is made once (at NOT's first start or by tools/not-bundle.sh), not by hand-written .reg lines.

## Log

- 2026-12-10: opened.
- 2026-12-10: open -> working. started
- 2026-12-11: Registration: not/not-register runs ReactOS's regsvr32 /s on each DLL syssetup.inf lists ([OleControlDlls], the second setup stage), once, at NOT's first start (NOT starts it detached after ready; NOT_REGISTER=0: not). not-bundle ships it with the INF, regsvr32, atl100 and the DLLs; rulswtest APPREG=1 does it before the APP program. jscript and scrrun registered: cscript runs a .js using Scripting.Dictionary and FileSystemObject. Two NOT bugs found on the way, both fixed: (1) NOT's view table (1024) was never cleared when a process exited, so after ~42 processes a new view went unrecorded and its unmap failed; ReactOS's loader then asserted in a loop (regsvr32's 43rd run hung, eating memory). Views now go with their process, and a full table is logged (rulswtest fails on it). (2) Handles with tag bits (the low two, which NT ignores) were rejected: ATL's registrar closes keys that way. ntm3 checks it. Debug aid: SIGUSR1 to NOT toggles verbose. NOT_STATS lines now count processes. Still to do: a full registration pass with the views fix, and the failures it leaves.
