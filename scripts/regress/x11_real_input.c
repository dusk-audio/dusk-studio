/* The X client of native_real_input.py's xtest driver: real pointer and key events
 * through the XTest extension of the X server DISPLAY names. One request a line on
 * stdin; each is answered "ok" on stdout once the server has taken it, or with why
 * it was refused.
 *
 *   motion <x> <y>        the core pointer to root x, y
 *   button <n> <1|0>      press or release button n (1 left, 3 right, 4 and 5 the wheel)
 *   key <keysym> <1|0>    press or release the key that carries keysym, in decimal
 */

#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#include <stdio.h>

int main (void)
{
    Display* dpy = XOpenDisplay (NULL);
    if (dpy == NULL)
    {
        fprintf (stderr, "x11_real_input: cannot open the display\n");
        return 1;
    }
    int event, error, major, minor;
    if (! XTestQueryExtension (dpy, &event, &error, &major, &minor))
    {
        fprintf (stderr, "x11_real_input: the X server has no XTest extension\n");
        return 1;
    }

    char line[256];
    while (fgets (line, sizeof line, stdin) != NULL)
    {
        int a = 0, b = 0;
        unsigned long sym = 0;
        const char* refused = NULL;
        if (sscanf (line, "motion %d %d", &a, &b) == 2)
        {
            if (! XTestFakeMotionEvent (dpy, -1, a, b, CurrentTime)) refused = "motion";
        }
        else if (sscanf (line, "button %d %d", &a, &b) == 2)
        {
            if (! XTestFakeButtonEvent (dpy, (unsigned int) a, b != 0, CurrentTime)) refused = "button";
        }
        else if (sscanf (line, "key %lu %d", &sym, &b) == 2)
        {
            const KeyCode code = XKeysymToKeycode (dpy, (KeySym) sym);
            if (code == 0) refused = "no key carries that keysym";
            else if (! XTestFakeKeyEvent (dpy, code, b != 0, CurrentTime)) refused = "key";
        }
        else
        {
            refused = "unknown request";
        }
        XSync (dpy, False);
        printf ("%s\n", refused == NULL ? "ok" : refused);
        fflush (stdout);
    }
    XCloseDisplay (dpy);
    return 0;
}
