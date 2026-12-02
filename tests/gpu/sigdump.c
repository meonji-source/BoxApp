/* LD_PRELOAD helper: when a program dies from a crash signal, print where (library + offset)
 * for the faulting instruction and the caller. proot blocks gdb, so this is how we find crashes. */
#define _GNU_SOURCE
#include <signal.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <ucontext.h>
#include <stdint.h>

static void out(const char *s) { write(2, s, strlen(s)); }
static void hex(uint64_t v) { char b[19] = "0x"; int n = 2; for (int i = 60; i >= 0; i -= 4) b[n++] = "0123456789abcdef"[(v >> i) & 15]; b[n] = 0; out(b); }

static void where(const char *what, uint64_t addr) {
    out(what); hex(addr); out(" ");
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) { out("(no maps)\n"); return; }
    static char buf[1 << 16];
    int len = 0, r;
    while (len < (int)sizeof buf - 1 && (r = read(fd, buf + len, sizeof buf - 1 - len)) > 0) len += r;
    close(fd); buf[len] = 0;
    for (char *line = buf; *line;) {
        char *nl = strchr(line, '\n'); if (nl) *nl = 0;
        uint64_t lo = 0, hi = 0, off = 0; char *p = line;
        while (*p && *p != '-') { lo = lo * 16 + (*p <= '9' ? *p - '0' : *p - 'a' + 10); p++; }
        if (*p == '-') p++;
        while (*p && *p != ' ') { hi = hi * 16 + (*p <= '9' ? *p - '0' : *p - 'a' + 10); p++; }
        if (addr >= lo && addr < hi) {
            /* skip perms, then read offset, dev, inode */
            while (*p == ' ') p++; while (*p && *p != ' ') p++; while (*p == ' ') p++;
            while (*p && *p != ' ') { off = off * 16 + (*p <= '9' ? *p - '0' : *p - 'a' + 10); p++; }
            for (int k = 0; k < 2; k++) { while (*p == ' ') p++; while (*p && *p != ' ') p++; }
            while (*p == ' ') p++;
            out("in "); out(*p ? p : "(anonymous)"); out(" offset "); hex(addr - lo + off); out("\n");
            return;
        }
        if (!nl) break; line = nl + 1;
    }
    out("(unmapped)\n");
}

static void handler(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = ctx;
    out("\n*** crash: signal "); hex(sig); out(" code "); hex(si->si_code); out("\n");
#if defined(__aarch64__)
    where("  pc ", uc->uc_mcontext.pc);
    where("  lr ", uc->uc_mcontext.regs[30]);
    where("  fault address ", (uint64_t)si->si_addr);
#endif
    _exit(128 + sig);
}

__attribute__((constructor)) static void init(void) {
    static char stack[1 << 16];
    stack_t ss = { .ss_sp = stack, .ss_size = sizeof stack }; sigaltstack(&ss, 0);
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = handler; sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    int sigs[] = { SIGILL, SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGTRAP };
    for (unsigned i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, 0);
}
