"""glibc 2.42+ declares C23's once_flag/call_once in <stdlib.h>, which clashes with Mesa's bundled C11 threads (src/c11).
On such a glibc the system <threads.h> already has everything Mesa's copy provides, so the copy steps aside.
Usage: python3 glibc_c11.py /path/to/mesa-source"""
import sys, os

root = sys.argv[1] + "/src/c11"
pre = "#include <features.h>\n#if __GLIBC_PREREQ(2, 42)\n#include <pthread.h>\n#include <time.h>\n#include <errno.h>\n#include_next <threads.h>\n#else\n"
pre_c = "#include <features.h>\n#if !__GLIBC_PREREQ(2, 42)\n"
for path, head in ((root + "/threads.h", pre), (root + "/impl/threads_posix.c", pre_c)):
    if not os.path.exists(path):
        print("note: missing", path); continue
    s = open(path).read()
    if "__GLIBC_PREREQ(2, 42)" in s:
        continue
    open(path, "w").write(head + s + "\n#endif\n")
    print("patched", path)
