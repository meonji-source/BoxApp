/* What Qt asks the system to find its install prefix: dladdr of a library function, realpath, /proc/self/exe, cwd, auxv. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <sys/auxv.h>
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
    return 0;
}
