/* xkeymini: the keyboard's part of tools/not-x11-test.sh, a host's keyboard on Xvfb: XKB's group locked (the
   host's layout switch), keys pressed by keycode (XTest: the key's place, whatever the layout), the pointer put.
     xkeymini group N | key KEYCODE... | at X Y      (on $DISPLAY; several keys: held in order, let go last first)
     cc -O2 -o xkeymini tools/xkeymini.c -lXtst -lX11 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <X11/XKBlib.h>
#include <X11/extensions/XTest.h>

int main(int argc, char **argv)
{
    Display *d = XOpenDisplay(0);
    if (!d || argc < 3)
        return 2;
    if (!strcmp(argv[1], "group"))
        XkbLockGroup(d, XkbUseCoreKbd, (unsigned)atoi(argv[2]));
    else if (!strcmp(argv[1], "key")) {
        for (int i = 2; i < argc; i++)
            XTestFakeKeyEvent(d, (unsigned)atoi(argv[i]), True, 0);
        for (int i = argc - 1; i >= 2; i--)
            XTestFakeKeyEvent(d, (unsigned)atoi(argv[i]), False, 0);
    } else if (!strcmp(argv[1], "at") && argc > 3)
        XTestFakeMotionEvent(d, -1, atoi(argv[2]), atoi(argv[3]), 0);
    else
        return 2;
    XSync(d, False);
    XCloseDisplay(d);
    return 0;
}
