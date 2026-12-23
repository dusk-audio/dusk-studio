/* Preloaded into the app by the bb-file-sync-faults leg. While armed, fsync
   fails with EIO on every file whose path matches a glob. The scenarios look
   the three dusk_audiofile_* functions up by name. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fnmatch.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

enum { kFsync = 3 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char armedPattern[PATH_MAX];
static int hitCount;

void dusk_audiofile_arm (int operation, const char* pattern)
{
    pthread_mutex_lock (&lock);
    hitCount = 0;
    armedPattern[0] = '\0';
    if (operation == kFsync)
        snprintf (armedPattern, sizeof armedPattern, "%s", pattern);
    pthread_mutex_unlock (&lock);
}

void dusk_audiofile_disarm (void)
{
    pthread_mutex_lock (&lock);
    armedPattern[0] = '\0';
    pthread_mutex_unlock (&lock);
}

int dusk_audiofile_hits (void)
{
    pthread_mutex_lock (&lock);
    const int hits = hitCount;
    pthread_mutex_unlock (&lock);
    return hits;
}

int fsync (int descriptor)
{
    char link[64], path[PATH_MAX];
    snprintf (link, sizeof link, "/proc/self/fd/%d", descriptor);
    const ssize_t length = readlink (link, path, sizeof path - 1);

    if (length > 0)
    {
        path[length] = '\0';
        pthread_mutex_lock (&lock);
        const int fail = armedPattern[0] != '\0' && fnmatch (armedPattern, path, 0) == 0;
        hitCount += fail;
        pthread_mutex_unlock (&lock);
        if (fail)
        {
            errno = EIO;
            return -1;
        }
    }

    int (*const real) (int) = (int (*) (int)) dlsym (RTLD_NEXT, "fsync");
    return real (descriptor);
}
