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


def parse(path, strings):
    """(root, key, name, type, data) of each AddReg line"""
    out, section = [], None
    for line in inf_lines(path):
        m = re.match(r"^\[(.*)\]$", line)
        if m:
            section = m.group(1).lower()
            continue
        if section == "strings":
            k, _, v = line.partition("=")
            strings[k.strip().lower()] = fields(v)[0] or ""
            continue
        if section != "addreg":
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
    # shell32's DllRegisterServer (setup runs it): its .rgs scripts, the shell's namespace (My Computer, ...)
    rgs = os.path.join(src, "dll", "win32", "shell32", "res", "rgs")
    for r in sorted(os.listdir(rgs)):
        if r.endswith(".rgs"):
            lines += parse_rgs(os.path.join(rgs, r), "C:\\ReactOS\\system32\\shell32.dll")
    # NOT's own: the profiles' folder names (userenv's, as setup writes them)
    pl = "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList"
    lines += [("HKLM", pl, "AllUsersProfile", REG_SZ, "All Users\0".encode("utf-16-le")),
              ("HKLM", pl, "DefaultUserProfile", REG_SZ, "Default\0".encode("utf-16-le"))]
    for root, key, name, typ, b in lines:
            if root not in roots:
                continue
            h, pre = roots[root]
            full = "\\".join(x for x in (pre, key.strip("\\")) if x)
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
