#!/usr/bin/env python3
# The MASM left in a GNU-form asm file (0142): ReactOS's MSVC-only .s files (msvcrt's cpp_alias.s and
# cpp_vtables.s, msvcrtex's __CxxFrameHandler3.s, alias.inc's CREATE_ALIAS for oldnames and the like) define MACROs with MASM's & substitution and use ALIAS,
# EXTERN, PUBLIC and .const, which asm.inc's GNU form passes through as they are. This expands those macros
# and writes plain GNU directives, MSVC's decorated names (? @ $) quoted. Other lines are kept.
#   masm2gas.py IN OUT
import re, sys

lines = open(sys.argv[1]).read().split('\n')
macros, out, i = {}, [], 0
sym = re.compile(r'[A-Za-z_?@$.][\w?@$.]*')

def q(s):  # a symbol GNU as takes
    return '"%s"' % s if re.search(r'[?@$]', s) else s

def expand(body, params, args):
    res = []
    for l in body:
        for p, a in zip(params, args):
            l = re.sub(r'&?\b%s\b&?' % re.escape(p), lambda m: a, l)
        res.append(l)
    return res

def emit(l):
    s = l.split(';', 1)[0].rstrip() if not l.lstrip().startswith('#') else l
    t = s.strip()
    if not t:
        return
    w = t.split(None, 1)
    if w[0] in macros:
        params, body = macros[w[0]]
        args = [a.strip() for a in w[1].split(',')] if len(w) > 1 else []
        for b in expand(body, params, args):
            emit(b)
        return
    m = re.match(r'ALIAS\s*<([^>]*)>\s*=\s*<([^>]*)>$', t, re.I)
    if m:
        out.extend(['.weak %s' % q(m[1]), '.set %s, %s' % (q(m[1]), q(m[2]))]); return
    m = re.match(r'\.weakref\s+([^,\s]+)\s*,\s*(\S+)$', t)   # (alias.inc's GNU form)
    if m:
        out.extend(['.weak %s' % q(m[1]), '.set %s, %s' % (q(m[1]), q(m[2]))]); return
    m = re.match(r'EXTERN\s+([^:\s]+)\s*:\s*\w+$', t, re.I)
    if m:
        out.append('.extern %s' % q(m[1])); return
    m = re.match(r'PUBLIC\s+(\S+)$', t, re.I)
    if m:
        out.append('.globl %s' % q(m[1])); return
    if re.match(r'END$', t, re.I):
        return
    if t == '.const':
        out.append('.section .rdata,"dr"'); return
    m = re.match(r'([^\s:]+):$', t)
    if m:
        out.append('%s:' % q(m[1])); return
    m = re.match(r'(\.quad|\.long)\s+(\S+)$', t)
    if m:
        out.append('%s %s' % (m[1], q(m[2]))); return
    out.append(s)

while i < len(lines):
    t = lines[i].strip()
    m = re.match(r'\.macro\s+(\w+)\s*,?\s*(.*)$', t)
    if m and not t.startswith('.macro .'):
        name, params = m[1], [p.strip() for p in m[2].split(',') if p.strip()]
        body, i = [], i + 1
        while lines[i].strip() != '.endm':
            body.append(lines[i]); i += 1
        if any('&' in b or re.match(r'\s*(ALIAS|EXTERN|PUBLIC|\.weakref)\b', b, re.I) for b in body):
            macros[name] = (params, body)
        else:   # a GNU macro (asm.inc's own): kept
            out.extend(lines[i - len(body) - 1:i + 1])
        i += 1
        continue
    emit(lines[i])
    i += 1
open(sys.argv[2], 'w').write('\n'.join(out) + '\n')
