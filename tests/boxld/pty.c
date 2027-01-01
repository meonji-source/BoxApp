#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
/* What foot does to its pty: open the slave, read the attributes, set IUTF8, read them back. glibc 2.42+ does this with TCGETS2/TCSETS2. */
int main(void) {
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0 || grantpt(m) || unlockpt(m)) { perror("openpt"); return 1; }
    char name[64]; if (ptsname_r(m, name, sizeof name)) { perror("ptsname"); return 1; }
    int s = open(name, O_RDWR | O_NOCTTY);
    if (s < 0) { perror("open slave"); return 1; }
    struct termios t;
    if (tcgetattr(s, &t) < 0) { perror("tcgetattr"); return 1; }
    printf("speed %u lflag %#x\n", (unsigned)cfgetospeed(&t), (unsigned)t.c_lflag);
    t.c_iflag |= IUTF8;
    if (tcsetattr(s, TCSANOW, &t) < 0) { perror("tcsetattr"); return 1; }
    struct termios u;
    if (tcgetattr(s, &u) < 0) { perror("tcgetattr 2"); return 1; }
    if (!(u.c_iflag & IUTF8)) { puts("IUTF8 not set"); return 1; }
    puts("pty termios ok");
    return 0;
}
