#define _GNU_SOURCE
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#define T(n, e) do { errno = 0; long r = (long)(e); printf("%-44s %s\n", n, r < 0 ? strerror(errno) : "ok"); } while (0)
int main(void) {
  mkdir("/d", 0755); mkdir("/d/bin", 0755);
  int fd = open("/d/bin/.apk.tmp1", O_CREAT | O_WRONLY, 0755); write(fd, "x", 1); close(fd);
  int root = open("/", O_RDONLY | O_DIRECTORY);
  T("link abs: tmp -> hard1", link("/d/bin/.apk.tmp1", "/d/bin/hard1"));
  T("linkat dirfd rel: tmp -> hard2", linkat(root, "d/bin/.apk.tmp1", root, "d/bin/hard2", 0));
  T("rename tmp -> final (rel, dirfd)", renameat(root, "d/bin/.apk.tmp1", root, "d/bin/final"));
  T("linkat dirfd rel: final -> hard3", linkat(root, "d/bin/final", root, "d/bin/hard3", 0));
  T("link to a name already a l2s symlink", link("/d/bin/hard1", "/d/bin/hard4"));
  int fd2 = open("/d/bin/.apk.tmp2", O_CREAT | O_WRONLY, 0755); close(fd2);
  T("rename tmp2 over hard1 (a link2symlink)", rename("/d/bin/.apk.tmp2", "/d/bin/hard1"));
  T("rename tmp over existing final", renameat(root, "d/bin/hard3", root, "d/bin/final"));
  return 0;
}
