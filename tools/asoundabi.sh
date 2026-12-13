#!/usr/bin/env bash
# tools/asoundabi.sh: include/uapi/sound/asound.h against Linux's own
# <sound/asound.h> (the host's, from its kernel headers package). Every
# constant and ioctl number ours defines (an ioctl number carries its
# argument's size), each structure's size and its fields' offsets, and the
# bit-fields' placing are printed by one program built twice, against each
# header; the two must print the same. Prints "asoundabi: PASS" (or the
# difference), or "asoundabi: skipped" without the host's header.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
ours=$here/../include/uapi/sound/asound.h
[[ -f /usr/include/sound/asound.h ]] || { echo "asoundabi: skipped (no /usr/include/sound/asound.h)"; exit 0; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-asoundabi.XXXXXX")
trap 'chmod -R u+rwX "$work"; rm -rf -- "${work:?}"' EXIT
python3 - "$ours" > "$work/abi.c" <<'E'
import re, sys
h = open(sys.argv[1]).read()
names = [m for m in re.findall(r'^#define (SNDRV_[A-Za-z0-9_]+)\s+\S', h, re.M) if m != 'SNDRV_PROTOCOL_VERSION']
names += re.findall(r'^\s+(SNDRV_[A-Z0-9_]+)\s*(?:=|,)', h, re.M)
print('#include <sys/ioctl.h>\n#include <stdio.h>\n#include <stddef.h>\n#include <string.h>\n#include <sound/asound.h>\n#include <sound/tlv.h>\nint main(void) {')
for n in names:
    print(f'    printf("{n} %lld\\n", (long long)({n}));')
for s, body in re.findall(r'^struct (snd_[a-z0-9_]+) \{(.*?)^\};', h, re.M | re.S):
    print(f'    printf("sizeof {s} %zu\\n", sizeof(struct {s}));')
    depth = 0
    for line in body.split('\n'):
        code = line.split('/*')[0]
        if depth == 0:
            m = re.match(r'\s*[A-Za-z_][\w\s\*]*?[\s\*](\w+)\s*(\[[^\]]*\])?\s*;', code)
            if m and ':' not in code:
                print(f'    printf("{s}.{m.group(1)} %zu\\n", offsetof(struct {s}, {m.group(1)}));')
            m = re.match(r'\s*\}\s*(\w+)\s*;', code)
        depth += code.count('{') - code.count('}')
        m2 = re.match(r'\s*\}\s*(\w+)\s*;', code)
        if m2 and depth == 0:
            print(f'    printf("{s}.{m2.group(1)} %zu\\n", offsetof(struct {s}, {m2.group(1)}));')
print('    struct snd_interval i; memset(&i, 0, sizeof i); i.openmax = 1; i.empty = 1;')
print('    unsigned w; memcpy(&w, (char *)&i + 8, 4); printf("snd_interval bits %#x\\n", w);')
print('    struct snd_ctl_elem_value v; memset(&v, 0, sizeof v); v.indirect = 1;')
print('    memcpy(&w, (char *)&v + sizeof v.id, 4); printf("snd_ctl_elem_value.indirect %#x\\n", w);')
print('    printf("info.value.enumerated.names_ptr %zu\\n", offsetof(struct snd_ctl_elem_info, value.enumerated.names_ptr));')
print('    return 0;\n}')
E
gcc -w -o "$work/linux" "$work/abi.c" || { echo "asoundabi: FAIL (does not build against Linux's header)"; exit 1; }
gcc -w -I "$here/../include/uapi" -o "$work/ours" "$work/abi.c" || { echo "asoundabi: FAIL (does not build against ours)"; exit 1; }
"$work/linux" > "$work/linux.txt" && "$work/ours" > "$work/ours.txt"
if diff "$work/linux.txt" "$work/ours.txt"; then echo "asoundabi: PASS ($(wc -l < "$work/ours.txt") values)"; else echo "asoundabi: FAIL"; exit 1; fi
