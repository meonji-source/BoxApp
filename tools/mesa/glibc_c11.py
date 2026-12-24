"""glibc 2.42+ declares C23's once_flag/call_once in <stdlib.h>, which clashes with Mesa's bundled C11 threads (src/c11), whose
mtx_t/cnd_t are plain pthread types (so the system <threads.h> cannot stand in). Mesa's three names are renamed in its whole tree instead.
Usage: python3 glibc_c11.py /path/to/mesa-source"""
import sys, os, re

pat = re.compile(r"\b(once_flag|call_once|ONCE_FLAG_INIT)\b")
ren = {"once_flag": "mesa_once_flag", "call_once": "mesa_call_once", "ONCE_FLAG_INIT": "MESA_ONCE_FLAG_INIT"}
n = 0
for top in ("src", "include"):
    for d, _, files in os.walk(os.path.join(sys.argv[1], top)):
        for f in files:
            if not f.endswith((".c", ".h", ".cpp", ".cc", ".hpp", ".inc", ".cxx")):
                continue
            p = os.path.join(d, f)
            try:
                s = open(p, encoding="utf-8").read()
            except UnicodeDecodeError:
                continue
            t = pat.sub(lambda m: ren[m.group(1)], s)
            if t != s:
                open(p, "w", encoding="utf-8").write(t); n += 1
print("renamed once_flag/call_once/ONCE_FLAG_INIT in", n, "files")
