/* ntcon: NOT's console (ticket 0084), on a terminal (tools/ptyrun.c in tools/rulswtest.sh): the screen buffer
   (written, read back, filled, scrolled), the title, modes, and the terminal's keys as input: ReadConsoleInput
   (a letter, an arrow, F1), the input handle waited on, ReadConsole's line mode (echo, backspace, Enter).
   Its findings go to the file argv[1] (its screen is the console under test): "ntcon: ... right" lines.
     x86_64-w64-mingw32-gcc -O2 -o ntcon.exe user/ntcon.c */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static FILE *out;
static HANDLE ctrl_seen;
static DWORD ctrl_tid, ctrl_event = 99;

static BOOL WINAPI on_ctrl(DWORD ev)
{
    ctrl_event = ev, ctrl_tid = GetCurrentThreadId();
    SetEvent(ctrl_seen);
    return TRUE;
}

static void say(const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    vfprintf(out, f, ap);
    va_end(ap);
    fflush(out);
}

/* the next key down (its virtual key, its character) */
static int key(HANDLE in, WORD *vk, WCHAR *ch)
{
    for (;;) {
        INPUT_RECORD r;
        DWORD n = 0;
        if (!ReadConsoleInputW(in, &r, 1, &n) || n != 1)
            return 0;
        if (r.EventType == KEY_EVENT && r.Event.KeyEvent.bKeyDown) {
            *vk = r.Event.KeyEvent.wVirtualKeyCode, *ch = r.Event.KeyEvent.uChar.UnicodeChar;
            return 1;
        }
    }
}

int main(int argc, char **argv)
{
    out = fopen(argc > 1 ? argv[1] : "ntcon.log", "w");
    if (!out)
        return 1;
    if (argc > 2 && !strcmp(argv[2], "close")) {    /* the terminal closed under it: CTRL_CLOSE_EVENT */
        ctrl_seen = CreateEventW(0, TRUE, FALSE, 0);
        SetConsoleCtrlHandler(on_ctrl, TRUE);
        DWORD w;
        WriteConsoleW(GetStdHandle(STD_OUTPUT_HANDLE), L"waiting for close\r\n", 19, &w, 0);
        DWORD cw = WaitForSingleObject(ctrl_seen, 15000);
        say("ntcon: close wait %lu, event %lu\n", cw, ctrl_event);
        if (cw == WAIT_OBJECT_0 && ctrl_event == CTRL_CLOSE_EVENT)
            say("ntcon: close event right\n");
        if (cw == WAIT_OBJECT_0 && ctrl_event == CTRL_SHUTDOWN_EVENT) {
            say("ntcon: shutdown event right\n");
            return 0;                   /* (as a program does: it goes) */
        }
        Sleep(15000);                   /* (ended by its handler's return or by the console, not by itself) */
        say("ntcon: still here after close\n");
        return 0;
    }
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE), o = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mi = 0, mo = 0, n;
    CONSOLE_SCREEN_BUFFER_INFO bi;
    BOOL gi = GetConsoleMode(in, &mi), go = GetConsoleMode(o, &mo), gb = GetConsoleScreenBufferInfo(o, &bi);
    say("ntcon: modes %d %lx %d %lx, buffer %d %dx%d cursor %d,%d\n", gi, mi, go, mo, gb, bi.dwSize.X, bi.dwSize.Y,
        bi.dwCursorPosition.X, bi.dwCursorPosition.Y);
    if (gi && go && gb && bi.dwSize.X == 80 && bi.dwSize.Y == 25 && bi.dwCursorPosition.Y == 2 && (mi & ENABLE_LINE_INPUT))
        say("ntcon: a console, the terminal's size and cursor right\n");

    /* written with an attribute, read back */
    COORD at = bi.dwCursorPosition;
    SetConsoleTextAttribute(o, 0x1E);
    WriteConsoleW(o, L"hello-con", 9, &n, 0);
    SetConsoleTextAttribute(o, 0x07);
    WCHAR got[16] = L"";
    WORD attr[2] = { 0 };
    ReadConsoleOutputCharacterW(o, got, 9, at, &n);
    ReadConsoleOutputAttribute(o, attr, 1, at, &n);
    if (!wcscmp(got, L"hello-con") && attr[0] == 0x1E)
        say("ntcon: written, read back with its attribute right\n");

    /* filled; a block written, read; scrolled */
    COORD f = { 0, 10 };
    FillConsoleOutputCharacterW(o, L'#', 5, f, &n);
    memset(got, 0, sizeof got);
    ReadConsoleOutputCharacterW(o, got, 6, f, &n);
    CHAR_INFO blk[6], back[6];
    for (int i = 0; i < 6; i++)
        blk[i].Char.UnicodeChar = (WCHAR)(L'A' + i), blk[i].Attributes = (WORD)(0x20 + i);
    COORD bs = { 3, 2 }, b0 = { 0, 0 };
    SMALL_RECT wr = { 10, 12, 12, 13 }, rr = wr;
    WriteConsoleOutputW(o, blk, bs, b0, &wr);
    ReadConsoleOutputW(o, back, bs, b0, &rr);
    int same = 1;
    for (int i = 0; i < 6; i++)
        same &= back[i].Char.UnicodeChar == blk[i].Char.UnicodeChar && back[i].Attributes == blk[i].Attributes;
    if (!wcscmp(got, L"##### ") && same)
        say("ntcon: filled, a block written and read right\n");
    CHAR_INFO fill = { { L'.' }, 0x07 };
    COORD dst = { 20, 14 };
    SMALL_RECT src = { 10, 12, 12, 13 };
    ScrollConsoleScreenBufferW(o, &src, 0, dst, &fill);
    WCHAR moved[4] = L"", left[4] = L"";
    COORD d1 = { 20, 15 }, s1 = { 10, 12 };
    ReadConsoleOutputCharacterW(o, moved, 3, d1, &n);
    ReadConsoleOutputCharacterW(o, left, 3, s1, &n);
    say("ntcon: scrolled: %ls, left %ls\n", moved, left);
    if (!wcscmp(moved, L"DEF") && !wcscmp(left, L"..."))
        say("ntcon: scrolled right\n");

    /* the title */
    WCHAR t[64] = L"";
    SetConsoleTitleW(L"ntcon title");
    GetConsoleTitleW(t, 64);
    if (!wcscmp(t, L"ntcon title"))
        say("ntcon: title right\n");

    /* a second screen buffer: written apart, shown, the first shown again (as full-screen programs do) */
    HANDLE sb = CreateConsoleScreenBuffer(GENERIC_READ | GENERIC_WRITE, 0, 0, CONSOLE_TEXTMODE_BUFFER, 0);
    COORD s0 = { 0, 0 };
    WCHAR in2[12] = L"", in1[12] = L"";
    DWORD sbw = 0;
    BOOL sbok = sb != INVALID_HANDLE_VALUE && WriteConsoleW(sb, L"second-buf", 10, &sbw, 0);
    ReadConsoleOutputCharacterW(sb, in2, 10, s0, &n);
    ReadConsoleOutputCharacterW(o, in1, 10, s0, &n);
    BOOL act = SetConsoleActiveScreenBuffer(sb);
    Sleep(300);
    BOOL again = SetConsoleActiveScreenBuffer(o);
    say("ntcon: buffer %p %d: \"%ls\", first's \"%ls\", shown %d, back %d\n", sb, sbok, in2, in1, act, again);
    if (sbok && !wcscmp(in2, L"second-buf") && wcscmp(in1, L"second-buf") && act && again && CloseHandle(sb))
        say("ntcon: a second screen buffer right\n");

    /* a buffer taller than the terminal: lines kept that scrolled off it, the window following the cursor, moved
       back by SetConsoleWindowInfo; then the terminal's size again */
    COORD big = { 80, 100 }, c24 = { 0, 24 };
    BOOL sz = SetConsoleScreenBufferSize(o, big);
    SetConsoleCursorPosition(o, c24);
    for (int i = 0; i < 40; i++) {
        char l[16];
        int ln = sprintf(l, "row-%d\r\n", i);
        WriteConsoleA(o, l, (DWORD)ln, &n, 0);
    }
    CONSOLE_SCREEN_BUFFER_INFO tb, tb2;
    GetConsoleScreenBufferInfo(o, &tb);
    WCHAR r0[8] = L"";
    ReadConsoleOutputCharacterW(o, r0, 5, c24, &n);
    SMALL_RECT top = { 0, 0, 79, 24 };
    BOOL wi = SetConsoleWindowInfo(o, TRUE, &top);
    GetConsoleScreenBufferInfo(o, &tb2);
    say("ntcon: tall buffer %d: %dx%d cursor %d window %d-%d, row 24 \"%ls\"; window set %d: %d-%d\n", sz, tb.dwSize.X,
        tb.dwSize.Y, tb.dwCursorPosition.Y, tb.srWindow.Top, tb.srWindow.Bottom, r0, wi, tb2.srWindow.Top, tb2.srWindow.Bottom);
    if (sz && tb.dwSize.Y == 100 && tb.dwCursorPosition.Y == 64 && tb.srWindow.Top == 40 && tb.srWindow.Bottom == 64 &&
        !wcscmp(r0, L"row-0") && wi && tb2.srWindow.Top == 0 && tb2.srWindow.Bottom == 24)
        say("ntcon: a buffer taller than the window right\n");
    COORD normal = { 80, 25 };
    if (!SetConsoleScreenBufferSize(o, normal))
        say("ntcon: buffer size back: failed\n");

    /* keys: raw input */
    SetConsoleMode(in, 0);
    COORD c0 = { 0, 20 };
    SetConsoleCursorPosition(o, c0);
    WriteConsoleW(o, L"ready for keys", 14, &n, 0);
    DWORD w = WaitForSingleObject(in, 10000);
    WORD vk[3] = { 0 };
    WCHAR ch[3] = { 0 };
    int k = key(in, &vk[0], &ch[0]) && key(in, &vk[1], &ch[1]) && key(in, &vk[2], &ch[2]);
    say("ntcon: wait %lu, keys %d: %x %x, %x %x, %x %x\n", w, k, vk[0], ch[0], vk[1], ch[1], vk[2], ch[2]);
    if (w == WAIT_OBJECT_0 && k && vk[0] == 'X' && ch[0] == 'x' && vk[1] == VK_UP && !ch[1] && vk[2] == VK_F1)
        say("ntcon: keys right (a letter, an arrow, F1), the input waited on\n");

    /* line mode: echo, backspace, Enter */
    SetConsoleMode(in, ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT);
    COORD c1 = { 0, 21 };
    SetConsoleCursorPosition(o, c1);
    WriteConsoleW(o, L"line: ", 6, &n, 0);
    char buf[64] = "";
    DWORD r = 0;
    ReadConsoleA(in, buf, sizeof buf - 1, &r, 0);
    buf[r] = 0;
    WCHAR echoed[8] = L"";
    COORD e0 = { 6, 21 };
    ReadConsoleOutputCharacterW(o, echoed, 4, e0, &n);
    say("ntcon: line read %lu \"%.*s\", echoed \"%ls\"\n", r, (int)strcspn(buf, "\r\n"), buf, echoed);
    if (!strcmp(buf, "abc\r\n") && !wcscmp(echoed, L"abc "))
        say("ntcon: a line read right (echoed, backspace taken)\n");

    /* Ctrl+C: a handler of its own runs (on a thread of its own), then the default: the process ends */
    ctrl_seen = CreateEventW(0, TRUE, FALSE, 0);
    SetConsoleCtrlHandler(on_ctrl, TRUE);
    SetConsoleMode(in, ENABLE_PROCESSED_INPUT);
    WriteConsoleW(o, L"ctrl-c now\r\n", 12, &n, 0);
    DWORD cw = WaitForSingleObject(ctrl_seen, 10000);
    say("ntcon: ctrl wait %lu, event %lu, thread %lu (main %lu)\n", cw, ctrl_event, ctrl_tid, GetCurrentThreadId());
    if (cw == WAIT_OBJECT_0 && ctrl_event == CTRL_C_EVENT && ctrl_tid && ctrl_tid != GetCurrentThreadId())
        say("ntcon: Ctrl+C handler ran right\n");
    ResetEvent(ctrl_seen);
    GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, 0);
    cw = WaitForSingleObject(ctrl_seen, 10000);
    if (cw == WAIT_OBJECT_0 && ctrl_event == CTRL_BREAK_EVENT)
        say("ntcon: GenerateConsoleCtrlEvent's Ctrl+Break handled right\n");
    /* process groups: ours (the console's first: its own id) gets it, another's not */
    ResetEvent(ctrl_seen);
    GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, GetCurrentProcessId());
    DWORD own = WaitForSingleObject(ctrl_seen, 5000);
    ResetEvent(ctrl_seen);
    GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, GetCurrentProcessId() + 4);
    DWORD other = WaitForSingleObject(ctrl_seen, 1000);
    say("ntcon: group event: own %lu, another's %lu\n", own, other);
    if (own == WAIT_OBJECT_0 && other == WAIT_TIMEOUT)
        say("ntcon: process groups right\n");
    SetConsoleCtrlHandler(on_ctrl, FALSE);
    say("ntcon: done\n");
    WriteConsoleW(o, L"done\r\n", 6, &n, 0);
    Sleep(10000);                       /* (the next Ctrl+C: the default handler ends it, CONTROL_C_EXIT) */
    say("ntcon: still here\n");
    return 0;
}
