/* posix_spawn under boxld, on a deliberately small stack: musl runs the spawn child on a 1024+PATH_MAX VLA inside the
 * caller's stack, so the seccomp SIGSYS handler must not need that stack. Built with the guest's own musl (Alpine gcc),
 * this is the realistic version of the vfork/exec path. */
#include <spawn.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/wait.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern char **environ;
static volatile int fails, spawn_err, wait_err;

static void *worker(void *arg) {
    long n = (long)arg;
    for (long i = 0; i < n; i++) {
        pid_t pid;
        char *argv[] = { (char *)"sh", (char *)"-c", (char *)"cat /etc/alpine-release >/dev/null; exit 0", 0 };
        int r = posix_spawn(&pid, "/bin/sh", 0, 0, argv, environ);
        if (r) {
            if (__sync_add_and_fetch(&spawn_err, 1) < 4)
                fprintf(stderr, "posix_spawn: %s\n", strerror(r));
            __sync_add_and_fetch(&fails, 1);
            continue;
        }
        int st = 0;
        if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            if (__sync_add_and_fetch(&wait_err, 1) < 8)
                fprintf(stderr, "wait status 0x%x\n", st);
            __sync_add_and_fetch(&fails, 1);
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    size_t ss = argc > 1 ? (size_t)strtoul(argv[1], 0, 0) : 16384;
    int nt = argc > 2 ? atoi(argv[2]) : 1;
    long loops = argc > 3 ? atol(argv[3]) : 30;

    pthread_attr_t a; pthread_attr_init(&a);
    if (pthread_attr_setstacksize(&a, ss)) { perror("setstacksize"); return 2; }
    pthread_t th[32];
    if (nt > 32) nt = 32;
    for (int i = 0; i < nt; i++)
        if (pthread_create(&th[i], &a, worker, (void *)loops)) { perror("pthread_create"); return 2; }
    for (int i = 0; i < nt; i++) pthread_join(th[i], 0);
    printf("spawn-test stack=%zu threads=%d loops=%ld fails=%d\n", ss, nt, loops, fails);
    return fails ? 1 : 0;
}
