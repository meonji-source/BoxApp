/* What Qt asks the system to find its install prefix: dladdr of a library function, realpath, /proc/self/exe, cwd, auxv. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
int main(int argc, char **argv) {
    char b[PATH_MAX]; ssize_t n;
    printf("argv0=%s execfn=%s\n", argv[0], (const char *)getauxval(AT_EXECFN));
    n = readlink("/proc/self/exe", b, sizeof b - 1); if (n >= 0) b[n] = 0; printf("readlink(/proc/self/exe)=%s\n", n >= 0 ? b : "(failed)");
    char pid[64]; snprintf(pid, sizeof pid, "/proc/%d/exe", getpid());
    n = readlink(pid, b, sizeof b - 1); if (n >= 0) b[n] = 0; printf("readlink(/proc/<pid>/exe)=%s\n", n >= 0 ? b : "(failed)");
    printf("getcwd=%s\n", getcwd(b, sizeof b) ? b : "(failed)");
    void *h = dlopen("libQt6Core.so.6", RTLD_LAZY);
    printf("dlopen QtCore: %s\n", h ? "ok" : dlerror());
    if (h) {
        void *f = dlsym(h, "qVersion"); Dl_info i;
        if (f && dladdr(f, &i)) {
            printf("dladdr dli_fname=%s\n", i.dli_fname ? i.dli_fname : "(null)");
            char *r = realpath(i.dli_fname, NULL); printf("realpath(dli_fname)=%s\n", r ? r : "(failed)");
        }
    }
    char *r = realpath("/usr/lib/libQt6Core.so.6", NULL); printf("realpath(/usr/lib/libQt6Core.so.6)=%s\n", r ? r : "(failed)");
    r = realpath("/usr/bin/kwin_wayland", NULL); printf("realpath(kwin_wayland)=%s\n", r ? r : "(failed)");
    r = realpath(".", NULL); printf("realpath(.)=%s\n", r ? r : "(failed)");
    const char *ps[] = { "/usr", "/usr/lib", "/usr/lib/libQt6Core.so.6", "/usr/lib/libQt6Core.so.6.8.3", "/bin/sh", 0 };
    for (int k = 0; ps[k]; k++) {
        struct stat st; errno = 0; ssize_t rl = readlink(ps[k], b, sizeof b); int e1 = errno;
        errno = 0; int ls = lstat(ps[k], &st); int e2 = errno;
        errno = 0; int fd = open(ps[k], O_PATH | O_NONBLOCK | O_CLOEXEC); int e3 = errno;
        char fp[64] = ""; ssize_t fl = -1; int e4 = 0;
        if (fd >= 0) { snprintf(fp, sizeof fp, "/proc/self/fd/%d", fd); errno = 0; fl = readlink(fp, b, sizeof b - 1); e4 = errno; if (fl >= 0) b[fl] = 0; }
        printf("%s: readlink=%zd(errno %d) lstat=%d(errno %d) open_O_PATH=%d(errno %d) readlink(fd)=%zd(errno %d) -> %s\n", ps[k], rl, e1, ls, e2, fd, e3, fl, e4, fl >= 0 ? b : "");
        if (fd >= 0) close(fd);
    }
    return 0;
}
