---
id: 0122
type: feature
area: proc
prio: 40
parent: 0083
blocked-by:
owner:
created: 2026-12-12
summary: host desktop dialogs: xdg portal first, zenity/kdialog next, comdlg32/user32 own last; marked ReactOS patches that fall back
---

# 0122 Common dialogs from the host desktop: the portal first, then zenity/kdialog; file (also IFileDialog), folder, colour, MessageBox

Owner (docs/not-owner-decisions.md): dialogs and common dialogs from the host desktop where possible (portal,
zenity, kdialog: "fill in the void"). poke 12-12 asked for: GetOpenFileName/GetSaveFileName and IFileDialog, then the
colour, font and folder pickers, MessageBox where it makes sense. The portal first, then zenity/kdialog, comdlg32's
own with no host. Marked patches that fall back cleanly: unpatched ReactOS behaves as before.

Already there (0084, 12-08): GetOpenFileName/GetSaveFileName via \\.\NotHost (not/reactos/0002), BKM_FILEDIALOG,
not-x11/not-wl running $NOT_FILE_CHOOSER, zenity, kdialog in turn.

Plan:
1. not-portal (not/not-portal.c, a minimal D-Bus client of its own, no libdbus: it builds static like the other
   helpers): org.freedesktop.portal.FileChooser OpenFile/SaveFile with the chooser contract ($NOT_FILE_CHOOSER's),
   plus "folder". not-x11/not-wl try it after $NOT_FILE_CHOOSER, before zenity. Exit 3 when there is no session
   bus or no portal: the next one. NOT_PORTAL=0 turns it off (not-x11 had turned the portal off on purpose: the
   session's desktop may be on another screen than ours).
2. Folders: SHBrowseForFolder and IFileDialog's FOS_PICKFOLDERS. BKM_FILEDIALOG kind 2; zenity --directory,
   kdialog --getexistingdirectory, the portal's directory option.
3. IFileDialog (comdlg32 itemdlg.c Show): the host first, the same request.
4. ChooseColor: zenity --color-selection, kdialog --getcolor (the portal has no chooser: PickColor picks from the
   screen). Custom colours stay the application's.
5. MessageBox (user32): zenity/kdialog for the standard button sets and icons; the rest (MB_USERICON, help
   button, hooks, owner-drawn) user32's own. Opt-out env.
Font: no host program offers one (zenity, kdialog, the portal: none), so ChooseFont stays comdlg32's.

Done when: each of the above asks the host first and falls back with nothing there, checked on the host with a private bus and a mock portal, with zenity under Xvfb, and in the VM (no host: the own dialogs as before).

## Log

- 2026-12-12: opened.
- 2026-12-12: open -> working. Step 1 done: not/not-portal.c (with not/dbusmini.h: a D-Bus client of its own, so it builds static) asks org.freedesktop.portal.FileChooser OpenFile/SaveFile. It covers open, open-multiple, save and folder, with the filters, the one shown first, the folder, the name, modal, and the owner as x11:XID. It waits for the Request's Response and decodes the file:// URIs to paths. Exit 3 means no bus, no portal or a failed request; NOT_PORTAL=0 turns it off. not-x11 and not-wl try it after $NOT_FILE_CHOOSER, before zenity and kdialog; not-bundle installs it in /usr/lib/not. Checked on the host: tools/not-portal-test.sh (a private bus naming no service directories, so the real portal is never started; a mock portal in python3-dbus): every call and answer, cancel, failed, no portal, no bus. not-x11-test: the portal when the custom chooser declines, then zenity when the portal declines too (that test now has a private bus for all of it: zenity's GTK no longer sees the session's). Not here yet: the Wayland owner (not-wl gives none: an xdg-foreign export would be needed); the portal's window kept over the owner is the portal's job (x11:XID).
- 2026-12-12: Steps 2-3 done (folders; IFileDialog):
- Folders: BKM_FILEDIALOG kind 2 (nt_host's Save 2). The helpers ask for it as the portal's directory option, zenity --directory, kdialog --getexistingdirectory, or 'folder' in the custom contract. not/reactos/0017: shell32's SHBrowseForFolderW asks the host first. The program's callback is asked for its first folder: BFFM_INITIALIZED on a hidden window, its BFFM_SETSELECTION kept. Computers, printers, files, BIF_VALIDATE and non-folder roots get the classic dialog.
- IFileDialog: ReactOS's NT 5.2 comdlg32 had none (itemdlg.c compiled out; its own dialog would also need the shell's explorer browser, which ReactOS lacks). not/reactos/0018 builds it (RAINYDAY_ITEMDLG). Show asks the host first, with the folder, name, filters, the one shown, multiple, must-exist and overwrite; the results are shell items, the default extension added when saving, and the program's OnFileOk asked. Without a host answer it uses the classic GetOpenFileName, GetSaveFileName or SHBrowseForFolder. Custom controls (IFileDialogCustomize) also get the classic path.
- 0019: shell32 exports Vista's shell item calls (built, not exported: as 0012 did). comdlg32 finds them at run time and offers no IFileDialog without them, so comdlg32 still loads beside the ISO's shell32 and programs fall back as before.
- NOT's registry: the classes ReactOS's build registers from IDL files (add_idl_reg_scripts ... registry: build outputs, so tools/ros-reg.py never saw them). Now tools/ros-reg.py reads them from each module's CMakeLists and IDL; 367 keys merged into not/registry/machine.reg (only new keys; the file's hand-made additions kept). That covers FileOpenDialog and FileSaveDialog, plus jscript, vbscript, urlmon, msi, windowscodecs and others, as ReactOS's setup has them.
- Checked: tools/cdlg-check.sh (VM, APPWINRT=1: user/ntcdlg.c asks folder chosen, cancelled, IFileDialog open, save with its extension, folder; each question as not-ppm logs it and each answer right): PASS. not-x11-test: folder kind PASS. Plain suite PASS.
- 2026-12-12: Steps 4-5 done (colour; message box). BKM_FILEDIALOG kinds 3 and 4, nt_host passing their strings as they are; not/hostdlg.h (not-x11, not-wl) runs $NOT_FILE_CHOOSER ('color TITLE #rrggbb' / 'message CAPTION TEXT STYLE', the colour or button ID on stdout), then zenity (--color-selection; --info/--warning/--error/--question with the buttons' labels, the third an --extra-button), then kdialog (--getcolor; --msgbox/--yesno/--yesnocancel with labels). The portal has neither. A box closed answers Cancel if it has one, else its last button. not/reactos/0020: comdlg32's ChooseColorW asks first (CC_RGBINIT's colour shown; hooks and templates the classic dialog; custom colours stay the program's). not/reactos/0021: user32's MessageBoxTimeoutIndirectW asks first; MB_USERICON, MB_HELP, a time limit and resource-ID strings get user32's own box; NOT_HOST_MESSAGEBOX=0 in NOT's environment turns it off. Checked: tools/hostdlg-test.c (the programs' arguments and answers, all button sets) PASS; not-x11-test (custom colour and box, closed box, zenity's box under Xvfb) PASS; tools/cdlg-check.sh (VM: ChooseColor, MessageBox answered No and closed, beside steps 1-3) PASS; plain suite PASS (every MessageBox now asks first: not-ppm answers none, user32's own as before).
- 2026-12-12: working -> done. All five steps; font stays comdlg32's (no host program has one). Follow-up: the Wayland owner for the portal (new ticket).
