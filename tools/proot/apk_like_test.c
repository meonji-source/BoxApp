// The sequence apk uses to extract hard-linked files (usr/bin/ar and usr/bin/aarch64-...-ar are one file):
// write the first name via a temp file and rename; for each further name, linkat() the first name to a
// temp file and rename that over the real name.
#define _GNU_SOURCE
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#define T(n, e) do { errno = 0; long r = (long)(e); printf("%-46s %s\n", n, r < 0 ? strerror(errno) : "ok"); } while (0)
int main(void) {
  mkdir("/d", 0755); mkdir("/d/bin", 0755);
  int dir = open("/d", O_RDONLY | O_DIRECTORY);
  int fd = openat(dir, "bin/.apk.first", O_CREAT | O_WRONLY, 0755); if (write(fd, "x", 1) < 0) return 1; close(fd);
  T("rename .apk.first -> tool-ar", renameat(dir, "bin/.apk.first", dir, "bin/tool-ar"));
  T("linkat tool-ar -> .apk.second", linkat(dir, "bin/tool-ar", dir, "bin/.apk.second", 0));
  T("rename .apk.second -> ar", renameat(dir, "bin/.apk.second", dir, "bin/ar"));
  T("linkat tool-ar -> .apk.third", linkat(dir, "bin/tool-ar", dir, "bin/.apk.third", 0));
  T("rename .apk.third -> as", renameat(dir, "bin/.apk.third", dir, "bin/as"));
  T("linkat first/ar -> .apk.fourth (link of a link)", linkat(dir, "bin/ar", dir, "bin/.apk.fourth", 0));
  T("rename .apk.fourth -> nm", renameat(dir, "bin/.apk.fourth", dir, "bin/nm"));
  struct stat st; T("stat ar", stat("/d/bin/ar", &st)); printf("   nlink of ar = %d\n", (int)st.st_nlink);
  T("unlink ar", unlink("/d/bin/ar"));
  T("stat as still there", stat("/d/bin/as", &st));
  return 0;
}
