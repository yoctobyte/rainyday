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
