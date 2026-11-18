#!/usr/bin/env python3
"""Rainyday's tickets: docs/tickets/<status>/NNNN-slug.md (docs/tickets/README.md).

  tools/tickets.py ls [STATUS...] [-a AREA] [--all]   the board (default: open, working, blocked)
  tools/tickets.py next [N]                           what to pick up: open and working, by prio
  tools/tickets.py tree [ID]                          umbrellas and their children
  tools/tickets.py show ID | path ID
  tools/tickets.py new -t TYPE -a AREA [-p PRIO] [-u PARENT] TITLE
  tools/tickets.py move ID STATUS [NOTE]              git mv, and a line in its log
  tools/tickets.py log ID TEXT                        a dated line in its log
  tools/tickets.py check                              the rules, for the regression
"""
import argparse, datetime, os, re, subprocess, sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
TDIR = os.path.join(ROOT, "docs", "tickets")
STATUSES = ["open", "working", "blocked", "done", "rejected"]
LIVE = ["open", "working", "blocked"]
TYPES = ["umbrella", "bug", "feature", "chore", "hardening", "research"]
AREAS = ["arch", "boot", "mm", "proc", "fs", "net", "dev", "gate", "tty", "acpi",
         "security", "esp32", "build", "docs"]
FIELDS = ["id", "type", "area", "prio", "parent", "blocked-by", "owner", "created", "summary"]
NAME = re.compile(r"^(\d{4})-[a-z0-9-]+\.md$")


def today():
    return datetime.date.today().isoformat()


class Ticket:
    def __init__(self, path, status):
        self.path, self.status = path, status
        self.meta, self.title, self.problems = {}, "", []
        text = open(path, encoding="utf-8").read()
        m = re.match(r"---\n(.*?)\n---\n", text, re.S)
        if not m:
            self.problems.append("no frontmatter")
            body = text
        else:
            for line in m.group(1).splitlines():
                if not line.strip():
                    continue
                k, sep, v = line.partition(":")
                if not sep:
                    self.problems.append("bad frontmatter line: " + line)
                    continue
                self.meta[k.strip()] = v.strip()
            body = text[m.end():]
        t = re.search(r"^# (.*)$", body, re.M)
        self.title = t.group(1).strip() if t else "(no title)"
        self.title = re.sub(r"^\d{4}\s+", "", self.title)

    @property
    def id(self):
        return self.meta.get("id", "")

    @property
    def prio(self):
        try:
            return int(self.meta.get("prio", "50"))
        except ValueError:
            return 50

    def get(self, k):
        return self.meta.get(k, "")


def load():
    out = []
    for st in STATUSES:
        d = os.path.join(TDIR, st)
        if not os.path.isdir(d):
            continue
        for f in sorted(os.listdir(d)):
            if f.endswith(".md"):
                out.append(Ticket(os.path.join(d, f), st))
    return out


def norm(i):
    """a ticket number from 16, 0016, or a path or name starting with it"""
    m = re.match(r"(\d+)", os.path.basename(str(i)))
    if not m:
        sys.exit("tickets: not a ticket number: %s" % i)
    return "%04d" % int(m.group(1))


def find(tickets, i):
    i = norm(i)
    for t in tickets:
        if t.id == i:
            return t
    sys.exit("tickets: no ticket %s" % i)


def row(t):
    par = (" ^" + t.get("parent")) if t.get("parent") else ""
    own = (" @" + t.get("owner")) if t.get("owner") else ""
    return "%s %-8s %3d %-9s %-8s %s%s%s" % (t.id, t.status, t.prio, t.get("type"),
                                           t.get("area"), t.title, par, own)


def order(ts):
    return sorted(ts, key=lambda t: (-t.prio, t.id))


def cmd_ls(a):
    ts = load()
    sts = a.status or (STATUSES if a.all else LIVE)
    ts = [t for t in ts if t.status in sts and (not a.area or t.get("area") == a.area)]
    for t in order(ts):
        print(row(t))


def cmd_next(a):
    ts = [t for t in load() if t.status in ("open", "working") and t.get("type") != "umbrella"]
    by = {t.id: t for t in load()}
    ready = [t for t in ts if not any(by.get(norm(b)) and by[norm(b)].status not in ("done", "rejected")
                                      for b in split(t.get("blocked-by")))]
    for t in order(ready)[:a.n]:
        print(row(t))


def split(v):
    return [x for x in re.split(r"[\s,\[\]]+", v or "") if x]


def cmd_tree(a):
    ts = load()
    kids = {}
    for t in ts:
        if t.get("parent"):
            kids.setdefault(norm(t.get("parent")), []).append(t)
    roots = [find(ts, a.id)] if a.id else [t for t in ts if t.get("type") == "umbrella" and not t.get("parent")]

    def show(t, depth):
        print("  " * depth + row(t))
        for k in order(kids.get(t.id, [])):
            show(k, depth + 1)
    for r in order(roots):
        show(r, 0)


def cmd_show(a):
    t = find(load(), a.id)
    print(os.path.relpath(t.path, ROOT))
    print(open(t.path, encoding="utf-8").read(), end="")


def cmd_path(a):
    print(os.path.relpath(find(load(), a.id).path, ROOT))


def slug(title):
    s = re.sub(r"[^a-z0-9]+", "-", title.lower()).strip("-")
    if len(s) > 50:
        s = s[:51].rsplit("-", 1)[0]    # (at a word's end)
    return s or "ticket"


def cmd_new(a):
    if a.type not in TYPES:
        sys.exit("tickets: type is one of " + ", ".join(TYPES))
    if a.area not in AREAS:
        sys.exit("tickets: area is one of " + ", ".join(AREAS))
    ts = load()
    if a.parent:
        find(ts, a.parent)
    n = norm(max([int(t.id) for t in ts if t.id.isdigit()] + [0]) + 1)
    path = os.path.join(TDIR, "open", "%s-%s.md" % (n, slug(a.title)))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write("---\nid: %s\ntype: %s\narea: %s\nprio: %d\nparent: %s\nblocked-by:\nowner:\n"
                "created: %s\nsummary: %s\n---\n\n# %s %s\n\n"
                "What and why.\n\nDone when: \n\n## Log\n\n- %s: opened.\n"
                % (n, a.type, a.area, a.prio, norm(a.parent) if a.parent else "", today(),
                   a.summary or "", n, a.title, today()))
    print(os.path.relpath(path, ROOT))


def append_log(path, text):
    s = open(path, encoding="utf-8").read()
    if "\n## Log" not in s:
        s = s.rstrip("\n") + "\n\n## Log\n"
    s = s.rstrip("\n") + "\n- %s: %s\n" % (today(), text)
    open(path, "w", encoding="utf-8").write(s)


def cmd_move(a):
    if a.status not in STATUSES:
        sys.exit("tickets: status is one of " + ", ".join(STATUSES))
    t = find(load(), a.id)
    if t.status == a.status:
        sys.exit("tickets: %s is already %s" % (t.id, a.status))
    dst = os.path.join(TDIR, a.status, os.path.basename(t.path))
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    tracked = subprocess.call(["git", "-C", ROOT, "ls-files", "--error-unmatch", t.path],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) == 0
    if not tracked or subprocess.call(["git", "-C", ROOT, "mv", t.path, dst]) != 0:
        os.rename(t.path, dst)          # (not yet in git)
    append_log(dst, "%s -> %s.%s" % (t.status, a.status, (" " + a.note) if a.note else ""))
    print(os.path.relpath(dst, ROOT))


def cmd_log(a):
    t = find(load(), a.id)
    append_log(t.path, a.text)
    print(os.path.relpath(t.path, ROOT))


def cmd_check(a):
    bad = []
    for f in os.listdir(TDIR):
        p = os.path.join(TDIR, f)
        if os.path.isfile(p) and f != "README.md":
            bad.append("%s: tickets live in a status folder" % f)
        if os.path.isdir(p) and f not in STATUSES:
            bad.append("%s/: not a status (%s)" % (f, ", ".join(STATUSES)))
    ts = load()
    seen = {}
    for t in ts:
        rel = os.path.relpath(t.path, TDIR)
        for p in t.problems:
            bad.append("%s: %s" % (rel, p))
        m = NAME.match(os.path.basename(t.path))
        if not m:
            bad.append("%s: name is NNNN-slug.md" % rel)
        elif m.group(1) != t.id:
            bad.append("%s: id %r does not match the name" % (rel, t.id))
        if t.id in seen:
            bad.append("%s: id %s also in %s" % (rel, t.id, seen[t.id]))
        seen[t.id] = rel
        for k in FIELDS:
            if k not in t.meta:
                bad.append("%s: no %s:" % (rel, k))
        if t.get("type") not in TYPES:
            bad.append("%s: type %r (%s)" % (rel, t.get("type"), ", ".join(TYPES)))
        if t.get("area") not in AREAS:
            bad.append("%s: area %r (%s)" % (rel, t.get("area"), ", ".join(AREAS)))
        if not re.fullmatch(r"\d{1,3}", t.get("prio")) or t.prio > 100:
            bad.append("%s: prio is 0-100" % rel)
        if not t.get("summary"):
            bad.append("%s: empty summary" % rel)
        if t.status == "working" and not t.get("owner"):
            bad.append("%s: working, but no owner" % rel)
    ids = {t.id: t for t in ts}
    for t in ts:
        rel = os.path.relpath(t.path, TDIR)
        par = t.get("parent")
        if par:
            if norm(par) not in ids:
                bad.append("%s: parent %s does not exist" % (rel, par))
            elif ids[norm(par)].get("type") != "umbrella":
                bad.append("%s: parent %s is not an umbrella" % (rel, par))
        for b in split(t.get("blocked-by")):
            if norm(b) not in ids:
                bad.append("%s: blocked-by %s does not exist" % (rel, b))
    for b in bad:
        print("tickets: " + b)
    print("tickets: %d tickets, %s" % (len(ts), "%d problems" % len(bad) if bad else "ok"))
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(prog="tickets.py", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("ls"); p.add_argument("status", nargs="*")
    p.add_argument("-a", "--area"); p.add_argument("--all", action="store_true"); p.set_defaults(f=cmd_ls)
    p = sub.add_parser("next"); p.add_argument("n", nargs="?", type=int, default=10); p.set_defaults(f=cmd_next)
    p = sub.add_parser("tree"); p.add_argument("id", nargs="?"); p.set_defaults(f=cmd_tree)
    p = sub.add_parser("show"); p.add_argument("id"); p.set_defaults(f=cmd_show)
    p = sub.add_parser("path"); p.add_argument("id"); p.set_defaults(f=cmd_path)
    p = sub.add_parser("new"); p.add_argument("-t", "--type", required=True)
    p.add_argument("-a", "--area", required=True); p.add_argument("-p", "--prio", type=int, default=50)
    p.add_argument("-u", "--parent"); p.add_argument("-s", "--summary"); p.add_argument("title")
    p.set_defaults(f=cmd_new)
    p = sub.add_parser("move"); p.add_argument("id"); p.add_argument("status"); p.add_argument("note", nargs="?")
    p.set_defaults(f=cmd_move)
    p = sub.add_parser("log"); p.add_argument("id"); p.add_argument("text"); p.set_defaults(f=cmd_log)
    p = sub.add_parser("check"); p.set_defaults(f=cmd_check)
    a = ap.parse_args()
    if a.cmd == "ls":
        for s in a.status:
            if s not in STATUSES:
                sys.exit("tickets: status is one of " + ", ".join(STATUSES))
    sys.exit(a.f(a) or 0)


if __name__ == "__main__":
    main()
