// own-app <program> [arguments]: becomes the program, as exec would, except that
// macOS asks for and remembers its permissions under its own name. A program that a
// script starts over ssh otherwise counts as part of sshd, which may not use the
// microphone, and the cases that record then find no input.
//   clang -O1 scripts/regress/mac/own-app.c -o own-app
#include <spawn.h>
#include <stdio.h>
#include <string.h>

extern char** environ;
// In libSystem since macOS 10.14, in no public header.
int responsibility_spawnattrs_setdisclaim (posix_spawnattr_t*, int);

int main (int argc, char** argv)
{
    if (argc < 2) return fprintf (stderr, "usage: own-app <program> [arguments]\n"), 2;
    posix_spawnattr_t attributes;
    int error = posix_spawnattr_init (&attributes);
    if (error == 0) error = posix_spawnattr_setflags (&attributes, POSIX_SPAWN_SETEXEC);
    if (error == 0) error = responsibility_spawnattrs_setdisclaim (&attributes, 1);
    if (error == 0) error = posix_spawn (NULL, argv[1], NULL, &attributes, argv + 1, environ);
    fprintf (stderr, "own-app: %s: %s\n", argv[1], strerror (error));
    return 126;
}
