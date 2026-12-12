#!/usr/bin/env python3
"""NOT's first registry (ticket 0084): ReactOS's hive sources (its
boot/bootdata/hive*.inf, the text its mkhive builds the binary hives
from) to NOT's registry files, in Wine's text format (REGEDIT-like:
[key] lines, "name"=data lines). NOT keeps its registry in these
(not/nt_reg.c): machine.reg (\\Registry\\Machine) and user.reg
(\\Registry\\User).

  tools/ros-reg.py REACTOS_SRC OUTDIR

hivesys.inf and hivesft.inf: HKLM; hivecls.inf: HKCR (Machine's
SOFTWARE\\Classes); hivedef.inf: HKCU (User\\.DEFAULT). As mkhive."""
import os
import re
import sys

REG_SZ, REG_EXPAND_SZ, REG_BINARY, REG_DWORD, REG_MULTI_SZ = 1, 2, 3, 4, 7
FLG_BINVALUETYPE, FLG_DELVAL, FLG_KEYONLY = 0x1, 0x4, 0x10


def inf_lines(path):
    """an INF's lines, continuations joined, comments dropped; [section] kept"""
    with open(path, encoding="utf-8-sig", errors="replace") as f:
        raw = f.read().splitlines()
    out, cur = [], ""
    for line in raw:
        # a comment: a ';' outside quotes
        q, cut = False, len(line)
        for i, ch in enumerate(line):
            if ch == '"':
                q = not q
            elif ch == ";" and not q:
                cut = i
                break
        line = line[:cut].rstrip()
        if line.endswith("\\") and not line.endswith("\\\\"):
            cur += line[:-1]
            continue
        cur += line
        if cur.strip():
            out.append(cur.strip())
        cur = ""
    return out


def fields(line):
    """comma separated fields; quoted ones unquoted ("" a quote); None: absent"""
    res, i, n = [], 0, len(line)
    while i <= n:
        while i < n and line[i] in " \t":
            i += 1
        if i < n and line[i] == '"':
            i += 1
            s = ""
            while i < n:
                if line[i] == '"':
                    if i + 1 < n and line[i + 1] == '"':
                        s += '"'
                        i += 2
                        continue
                    i += 1
                    break
                s += line[i]
                i += 1
            while i < n and line[i] != ",":       # (anything after the quote, to the comma)
                i += 1
            res.append(s)
        else:
            j = line.find(",", i)
            j = n if j < 0 else j
            v = line[i:j].strip()
            res.append(v if v else None)
            i = j
        i += 1
    return res


def parse(path, strings, sections=("addreg",)):
    """(root, key, name, type, data) of each AddReg line ([Strings], the English ones, wherever they stand);
    sections: the AddReg sections read (lower case)"""
    out, section = [], None
    for line in inf_lines(path):                # (the strings first: the file uses them before it lists them)
        m = re.match(r"^\[(.*)\]$", line)
        if m:
            section = m.group(1).lower()
        elif section == "strings":
            k, _, v = line.partition("=")
            strings[k.strip().lower()] = fields(v)[0] or ""
    section = None
    for line in inf_lines(path):
        m = re.match(r"^\[(.*)\]$", line)
        if m:
            section = m.group(1).lower()
            continue
        if section == "strings":
            k, _, v = line.partition("=")
            strings[k.strip().lower()] = fields(v)[0] or ""
            continue
        if section not in sections:
            continue
        f = fields(line)
        f = [re.sub(r"%([^%]+)%", lambda mm: strings.get(mm.group(1).lower(), mm.group(0)), x)
             if isinstance(x, str) else x for x in f]
        while len(f) < 4:
            f.append(None)
        root, key, name, flags = f[0], f[1] or "", f[2], f[3]
        flags = int(flags, 0) if flags else 0
        data = f[4:]
        if flags & FLG_DELVAL:
            continue
        if flags & FLG_KEYONLY or (name is None and not data):
            out.append((root, key, None, None, None))
            continue
        typ = {0x0: REG_SZ, 0x10000: REG_MULTI_SZ, 0x20000: REG_EXPAND_SZ, 0x1: REG_BINARY,
               0x10001: REG_DWORD, 0x20001: 0}.get(flags & 0xFFFF0001, flags >> 16)   # (as mkhive)
        if flags & FLG_BINVALUETYPE and not (typ == REG_DWORD and len(data) == 1):
            b = bytes(int(x, 16) for x in data if x)           # bytes
        elif typ == REG_DWORD:                                  # one number
            b = (int(data[0] or "0", 0) & 0xFFFFFFFF).to_bytes(4, "little")
        elif typ == REG_MULTI_SZ:
            b = "".join((x or "") + "\0" for x in data).encode("utf-16-le") + b"\0\0"
        else:
            b = ((data[0] if data else "") or "").encode("utf-16-le") + b"\0\0"
        out.append((root, key, name or "", typ, b))
    return out


def rgs_tokens(text):
    toks, i = [], 0
    while i < len(text):
        c = text[i]
        if c.isspace():
            i += 1
        elif c == "{" and re.match(r"\{[0-9A-Fa-f-]{36}\}", text[i:i + 38]):   # (a GUID: a key's name)
            toks.append(("w", text[i:i + 38]))
            i += 38
        elif c in "{}=":
            toks.append(c)
            i += 1
        elif c == "'":                  # ('' inside: one ')
            j, v = i + 1, []
            while j < len(text):
                if text[j] == "'" and text[j + 1:j + 2] == "'":
                    v.append("'")
                    j += 2
                elif text[j] == "'":
                    break
                else:
                    v.append(text[j])
                    j += 1
            toks.append(("q", "".join(v)))
            i = j + 1
        else:
            j = i
            while j < len(text) and not text[j].isspace() and text[j] not in "{}='":
                j += 1
            toks.append(("w", text[i:j]))
            i = j
    return toks


def parse_rgs(path, module):
    """(root, key, name, type, data) of what ATL's registrar makes of an .rgs script (DllRegisterServer's):
    %MODULE% the DLL's path, %% a %"""
    toks = rgs_tokens(open(path, encoding="utf-8-sig", errors="replace").read())
    out, pos = [], [0]

    def sub(v):
        return v.replace("%MODULE%", module).replace("%%", "%")

    def nxt():
        t = toks[pos[0]]
        pos[0] += 1
        return t

    def peek():
        return toks[pos[0]] if pos[0] < len(toks) else None

    def value():
        typ = nxt()[1].lower()
        v = sub(nxt()[1])
        if typ == "d":
            n = int(v[2:], 16) if v.lower().startswith("&h") else int(v, 0)
            return REG_DWORD, (n & 0xFFFFFFFF).to_bytes(4, "little")
        if typ == "b":
            return REG_BINARY, bytes.fromhex(v)
        if typ == "m":
            return REG_MULTI_SZ, (v + "\0").encode("utf-16-le") + b"\0\0"
        return (REG_EXPAND_SZ if typ == "e" else REG_SZ), v.encode("utf-16-le") + b"\0\0"

    def block(root, key):
        assert nxt() == "{"
        while peek() != "}":
            t = nxt()
            if t[1].lower() in ("noremove", "forceremove", "delete"):
                t = nxt()
            if t[1].lower() == "val":
                name = sub(nxt()[1])
                assert nxt() == "="
                out.append((root, key, name) + value())
                continue
            k = key + "\\" + sub(t[1]) if key else sub(t[1])
            out.append((root, k, None, None, None))
            if peek() == "=":
                nxt()
                out.append((root, k, "") + value())
            if peek() == "{":
                block(root, k)
        nxt()

    while peek():
        root = nxt()[1].upper()
        block(root, "")
    return out


def module_idl(d, module):
    """the classes a module's DllRegisterServer registers from its IDL files (those its CMakeLists names in
    add_idl_reg_scripts(... registry ...): scripts the build makes, so not in the source as .rgs; comdlg32's
    FileOpenDialog and FileSaveDialog, jscript's, urlmon's, ...): each coclass's CLSID (its helpstring), InprocServer32
    (the module, its threading model), its ProgID and VersionIndependentProgID when it has them (ticket 0122)"""
    lines = []
    models = {"apartment": "Apartment", "both": "Both", "free": "Free", "neutral": "Neutral"}
    sz = lambda t: (t + "\0").encode("utf-16-le")
    cm = os.path.join(d, "CMakeLists.txt")
    files = []
    if os.path.exists(cm):              # (those its build registers: add_idl_reg_scripts(NAME registry FILES))
        text = open(cm, errors="replace").read()
        for m in re.finditer(r"add_idl_reg_scripts\(\s*\w+\s+registry\s+([^)]*)\)", text):
            before = text[:m.start()]
            cond = before.rfind("if(DLL_EXPORT_VERSION") > before.rfind("endif()")
            if cond and os.path.basename(d) != "comdlg32":
                continue                # (Vista's and later: not built so; comdlg32's IFileDialog is, Rainyday's 0018)
            files += m.group(1).split()
    for f in files:
        if not os.path.exists(os.path.join(d, f)):
            continue
        text = open(os.path.join(d, f), errors="replace").read()
        text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
        for m in re.finditer(r"\[([^\[\]]*)\]\s*coclass\s+(\w+)", text):
            attrs = m.group(1)
            u = re.search(r"uuid\(\s*([0-9a-fA-F-]{36})\s*\)", attrs)
            if not u:
                continue
            clsid = "CLSID\\{%s}" % u.group(1).upper()
            hs = re.search(r'helpstring\(\s*"([^"]*)"\s*\)', attrs)
            th = re.search(r"threading\(\s*(\w+)\s*\)", attrs)
            pid = re.search(r'progid\(\s*"([^"]*)"\s*\)', attrs)
            vpid = re.search(r'vi_progid\(\s*"([^"]*)"\s*\)', attrs)
            lines.append(("HKCR", clsid, "", REG_SZ, sz(hs.group(1) if hs else m.group(2))))
            lines.append(("HKCR", clsid + "\\InprocServer32", "", REG_SZ, sz(module)))
            if th and th.group(1).lower() in models:
                lines.append(("HKCR", clsid + "\\InprocServer32", "ThreadingModel", REG_SZ, sz(models[th.group(1).lower()])))
            for key, val in (("ProgID", pid), ("VersionIndependentProgID", vpid)):
                if val:
                    lines.append(("HKCR", clsid + "\\" + key, "", REG_SZ, sz(val.group(1))))
                    lines.append(("HKCR", val.group(1) + "\\CLSID", "", REG_SZ, sz("{%s}" % u.group(1).upper())))
    return lines


def module_rgs(d):
    """the .rgs scripts a module's DllRegisterServer runs: an ATL module's (OBJECT_ENTRY classes, each its
    DECLARE_REGISTRY_RESOURCEID's script), else Wine's __wine_register_resources (every REGISTRY resource)"""
    res, code = {}, ""
    for dp, _, fs in os.walk(d):
        for f in sorted(fs):
            p = os.path.join(dp, f)
            if f.endswith(".rc"):
                for m in re.finditer(r'^\s*(\w+)\s+REGISTRY\s+"([^"]+)"', open(p, errors="replace").read(), re.M):
                    q = os.path.normpath(os.path.join(dp, m.group(2)))
                    if os.path.exists(q):
                        res[m.group(1)] = q
            elif f.endswith((".cpp", ".h", ".hpp", ".c")):
                code += "\n" + re.sub(r"//[^\n]*", "", open(p, errors="replace").read())
    entries = re.findall(r"OBJECT_ENTRY\s*\(\s*\w+\s*,\s*(\w+)\s*\)", code)
    if not entries:
        return sorted(set(res.values()))
    out = []
    for m in re.finditer(r"UpdateRegistryFromResource\s*\(", code):     # (DllRegisterServer's own: by name, or a list)
        if code[max(0, m.start() - 40):m.start()].rstrip().endswith(("DECLARE", "virtual")):
            continue
        for idr in re.findall(r"\b(IDR_\w+)\b", code[max(0, m.start() - 400):m.end() + 80]):
            if idr in res and res[idr] not in out:
                out.append(res[idr])
    for cls in entries:
        m = re.search(r"\bclass\s+(?:DECLSPEC_\w+\s+)?" + cls + r"\b[^;{]*\{", code)
        if not m:
            continue
        nxt = re.search(r"\n\s*class\s+\w", code[m.end():])
        body = code[m.end():m.end() + (nxt.start() if nxt else len(code))]
        r = re.search(r"DECLARE_REGISTRY_RESOURCEID\s*\(\s*(\w+)\s*\)", body)
        if r and r.group(1) in res and res[r.group(1)] not in out:
            out.append(res[r.group(1)])
    return out


def esc(s):
    o = []
    for ch in s:
        c = ord(ch)
        if ch == "\\":
            o.append("\\\\")
        elif ch == '"':
            o.append('\\"')
        elif ch == "\n":
            o.append("\\n")
        elif ch == "\r":
            o.append("\\r")
        elif ch == "\t":
            o.append("\\t")
        elif ch == "\0":
            o.append("\\0")
        elif 0x20 <= c < 0x7F:
            o.append(ch)
        else:
            o.append("\\x%04x" % c)
    return "".join(o)


def value_text(typ, b):
    if typ in (REG_SZ, REG_EXPAND_SZ, REG_MULTI_SZ) and len(b) % 2 == 0:
        s = b.decode("utf-16-le", errors="surrogatepass")
        if typ == REG_SZ and s.endswith("\0") and "\0" not in s[:-1]:
            return '"%s"' % esc(s[:-1])
        if typ == REG_EXPAND_SZ and s.endswith("\0"):
            return 'str(2):"%s"' % esc(s[:-1])
        if typ == REG_MULTI_SZ and s.endswith("\0"):       # (the content without the final null, as Wine)
            return 'str(7):"%s"' % esc(s[:-1])
    if typ == REG_DWORD and len(b) == 4:
        return "dword:%08x" % int.from_bytes(b, "little")
    pre = "hex:" if typ == REG_BINARY else "hex(%x):" % typ
    return pre + ",".join("%02x" % x for x in b)


def write(path, title, keys):
    with open(path, "w", encoding="ascii") as f:
        f.write("WINE REGISTRY Version 2\n;; All keys relative to %s\n\n#arch=win64\n" % esc(title))
        for k in sorted(keys, key=lambda x: x.lower()):
            f.write("\n[%s] 0\n" % esc(k))
            for name, (typ, b) in keys[k].items():
                n = "@" if name == "" else '"%s"' % esc(name)
                f.write("%s=%s\n" % (n, value_text(typ, b)))


def main():
    src, out = sys.argv[1], sys.argv[2]
    bd = os.path.join(src, "boot", "bootdata")
    roots = {"HKLM": ("m", ""), "HKCR": ("m", "SOFTWARE\\Classes"), "HKCU": ("u", ".DEFAULT"), "HKU": ("u", "")}
    hives = {"m": {}, "u": {}}
    index = {"m": {}, "u": {}}          # (lower case: the key as first spelled)
    strings = {}
    lines = []
    for inf in ("hivesys.inf", "hivesft.inf", "hivecls.inf", "hivedef.inf"):
        lines += parse(os.path.join(bd, inf), strings)
    # TCP/IP's Winsock (what ReactOS's network setup installs: nettcpip.inf's HKLM lines; HKR's, the adapter's
    # class key, left): the Winsock 2 catalogs (msafd's providers, mswsock's name space) and the Tcpip helper
    lines += parse(os.path.join(src, "media", "inf", "nettcpip.inf"), strings, ("tcpip_addreg_global.nt",))
    # what setup's DllRegisterServer calls make (syssetup.inf's OLE control list): each listed module's .rgs
    # scripts in the source (shell32's namespace, browseui's band site and start menu bits, ...). %MODULE% its path.
    mods = []
    for line in open(os.path.join(src, "media", "inf", "syssetup.inf"), encoding="utf-8-sig", errors="replace"):
        m = re.match(r"\s*11\s*,\s*,\s*([A-Za-z0-9_.]+\.(?:dll|ocx))\s*,", line, re.I)
        if m and m.group(1).lower() not in mods:
            mods.append(m.group(1).lower())
    for mod in mods:
        base = mod.rsplit(".", 1)[0]
        for top in ("win32", "shellext"):
            d = os.path.join(src, "dll", top, base)
            if os.path.isdir(d):
                lines += module_idl(d, "C:\\ReactOS\\system32\\" + mod)   # (its IDL's classes: 0122)
                for path in module_rgs(d):
                    try:
                        lines += parse_rgs(path, "C:\\ReactOS\\system32\\" + mod)
                    except (AssertionError, IndexError, ValueError) as e:
                        print("ros-reg: %s: not taken (%r)" % (path, e), file=sys.stderr)
    # the SAM and SECURITY hives' roots (setup makes them empty; samsrv and lsass fill them on their first start)
    lines += [("HKLM", "SAM", None, None, None), ("HKLM", "SECURITY", None, None, None)]
    # the live CD's own: CLSID_Internet (not implemented, CORE-18625) named and its desktop icon hidden
    ie = "{871C5380-42A0-1069-A2EA-08002B30309D}"
    hdi = "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\HideDesktopIcons\\"
    lines += [("HKCR", "CLSID\\" + ie, "", REG_SZ, "Internet Browser\0".encode("utf-16-le")),
              ("HKLM", hdi + "ClassicStartMenu", ie, REG_DWORD, (1).to_bytes(4, "little")),
              ("HKLM", hdi + "NewStartPanel", ie, REG_DWORD, (1).to_bytes(4, "little"))]
    # setup over (as syssetup leaves it: services.exe then starts the services, not setup's own way)
    lines += [("HKLM", "SYSTEM\\Setup", "SetupType", REG_DWORD, (0).to_bytes(4, "little")),
              ("HKLM", "SYSTEM\\Setup", "SystemSetupInProgress", REG_DWORD, (0).to_bytes(4, "little"))]
    # NOT's own: the profiles' folder names (userenv's, as setup writes them)
    pl = "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList"
    lines += [("HKLM", pl, "AllUsersProfile", REG_SZ, "All Users\0".encode("utf-16-le")),
              ("HKLM", pl, "DefaultUserProfile", REG_SZ, "Default\0".encode("utf-16-le"))]
    # Windows' too: Winsock's database folder (hosts, services, protocol, networks); mswsock reads it, and
    # without the value (the key there) reads a path of nothing
    lines += [("HKLM", "SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters", "DatabasePath", REG_EXPAND_SZ,
               "%SystemRoot%\\System32\\drivers\\etc\0".encode("utf-16-le"))]
    for root, key, name, typ, b in lines:
            if root not in roots:
                continue
            h, pre = roots[root]
            full = "\\".join(x for x in (pre, key.strip("\\")) if x)
            if root == "HKLM" and (full.lower() + "\\").startswith("system\\currentcontrolset\\"):
                full = "SYSTEM\\ControlSet001" + full[len("SYSTEM\\CurrentControlSet"):]   # (NOT links CurrentControlSet there)
            if not full:
                continue
            # (each parent a key too)
            parts = full.split("\\")
            for i in range(1, len(parts) + 1):
                p = "\\".join(parts[:i])
                if p.lower() not in index[h]:
                    index[h][p.lower()] = p
                    hives[h][p] = {}
            kk = index[h][full.lower()]
            if name is not None:
                hives[h][kk][name] = (typ, b)
    os.makedirs(out, exist_ok=True)
    write(os.path.join(out, "machine.reg"), "\\Registry\\Machine", hives["m"])
    write(os.path.join(out, "user.reg"), "\\Registry\\User", hives["u"])
    print("ros-reg: %d machine keys, %d user keys" % (len(hives["m"]), len(hives["u"])))


if __name__ == "__main__":
    main()
