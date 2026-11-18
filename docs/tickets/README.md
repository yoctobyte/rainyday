# Tickets

One Markdown file per piece of work: what, why, and when it is done. A
small version of pxx's board (`~/pxx/devdocs/progress/README.md`). Plan
and reasons: `docs/design.md`.

    tools/tickets.py next         what to pick up (open and working, by prio, unblocked)
    tools/tickets.py ls           the board: open, working, blocked (--all: everything)
    tools/tickets.py tree         umbrellas and their children
    tools/tickets.py new -t bug -a mm -p 80 -u 0015 "mprotect respects the file's mode"
    tools/tickets.py move 16 working "claimed by rainyday"
    tools/tickets.py log 16 "fixed in abc1234; user/mprottest.c"
    tools/tickets.py check        the rules below (for the regression)

## Status is the folder

| Folder | Meaning |
|---|---|
| `open/` | To do, or started and parked: its log says how far it got. Pick it up rather than filing a new one |
| `working/` | Claimed: `owner:` names the session or person, so two don't collide |
| `blocked/` | Waits on a decision (the owner's), on pxx, or on hardware: the log says which |
| `done/` | Finished: the log names the commit and the test that shows it |
| `rejected/` | Not doing it: the log says why |

`tools/tickets.py move` (a `git mv`) is the only way the status changes,
and it adds a line to the log.

## The file

`docs/tickets/<status>/NNNN-slug.md`: four digits, numbered in order
(`new` takes the next).

    ---
    id: 0016
    type: bug               umbrella, bug, feature, chore, hardening, research
    area: mm                arch boot mm proc fs net dev gate tty acpi security esp32 build docs
    prio: 95                0-100, higher first; 50 when nobody has said
    parent: 0015            the umbrella it belongs to, if any
    blocked-by: 0024        tickets that must be done first, if any
    owner:                  who has it (needed in working/)
    created: 2026-11-18
    summary: one line, enough to decide whether to open the file
    ---

    # 0016 Title

    What and why. Where in the code.

    Done when: a test that can be run (a program in user/, on Linux first,
    then on the gcc and pxx kernels), or a document.

    ## Log

    - 2026-11-18: opened.

The log is appended to, never rewritten: each line has a date and says
what happened (claimed, a finding, a commit, a move).

An **umbrella** groups tickets under one goal (`security`). It is done
when its children are, and it is never picked up itself (`next` skips it).
Umbrellas may nest. A finding that turns up while working a ticket is a
new ticket (with the same parent), not a longer one.

## Rules

- File freely. A small ticket is cheaper than a finding rediscovered.
- `prio` is the owner's knob. Sessions set 50 unless told otherwise, or
  follow what an umbrella says about its children.
- Rainyday carries no workarounds for pxx: what pxx lacks is filed in pxx
  (`~/pxx`, `tools/file-ticket.sh`), and the Rainyday ticket is `blocked/`
  with the pxx ticket's name in its log.
- Commits that close or advance a ticket name it: `ticket 0016: ...`.
