/* NNT: the registry (ticket 0084). None yet: every key is not there, so
   callers take their defaults (ReactOS's ntdll and kernel32 read
   Image File Execution Options, NLS and session settings this way and
   go on without them). */
#include <stdio.h>
#include "nnt.h"

/* NtOpenKey(handle*, access, oa), NtOpenKeyEx, NtCreateKey */
void nt_open_key(struct call *c)
{
    if (verbose) {
        char name[512];
        if (!read_oa_name(c, arg(c, 2), name, sizeof name))
            fprintf(stderr, "nnt:   key %s: none\n", name);
    }
    uint64_t zero = 0;
    poke(c->q.pid, arg(c, 0), &zero, 8);
    done(c, STATUS_OBJECT_NAME_NOT_FOUND);
}

void nt_open_key_none(struct call *c)
{
    nt_open_key(c);
}

/* NtQueryValueKey(key, name, class, info, length, retlen): no keys, so no handle is good */
void nt_query_value_key(struct call *c)
{
    done(c, STATUS_INVALID_HANDLE);
}
