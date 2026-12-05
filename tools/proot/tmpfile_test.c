#define _GNU_SOURCE
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
int main(void) {
  mkdir("/e", 0755);
  int tf = open("/e", O_TMPFILE | O_RDWR, 0600);
  printf("open O_TMPFILE: %s\n", tf < 0 ? strerror(errno) : "ok");
  if (tf >= 0) { char p[64]; sprintf(p, "/proc/self/fd/%d", tf); errno = 0;
    int r = linkat(AT_FDCWD, p, AT_FDCWD, "/e/viatmp", AT_SYMLINK_FOLLOW);
    printf("linkat from /proc/self/fd: %s\n", r < 0 ? strerror(errno) : "ok"); }
  return 0;
}
