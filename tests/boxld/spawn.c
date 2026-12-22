#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;
static int wst(const char *n, pid_t p) {
    int st = 0; waitpid(p, &st, 0);
    if (WIFSIGNALED(st)) printf("%s: killed by signal %d\n", n, WTERMSIG(st));
    else printf("%s: exit %d\n", n, WEXITSTATUS(st));
    return st != 0;
}
int main(int c, char **v) {
    char *av[] = { "/bin/sh", "-c", "exit 0", 0 };
    int bad = 0; pid_t p;
    if (!(p = fork())) { execv("/bin/sh", av); _exit(127); } bad |= wst("fork+execv", p);
    if (!(p = vfork())) { execv("/bin/sh", av); _exit(127); } bad |= wst("vfork+execv", p);
    if (!posix_spawn(&p, "/bin/sh", 0, 0, av, environ)) bad |= wst("posix_spawn", p);
    if (!(p = fork())) { signal(13, SIG_DFL); setsid(); execv("/bin/sh", av); _exit(127); } bad |= wst("fork+setsid+execv", p);
    return bad;
}
