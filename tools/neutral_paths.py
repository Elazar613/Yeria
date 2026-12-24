"""Takes the name of the Windows account out of the static libraries.

Usage: python tools/neutral_paths.py third_party/vcpkg/installed/x64-windows-static-md/lib

Libraries built on a personal computer keep the full path of their source files (for their error messages), and with
it the name of the account; from there it goes into yeria.exe. The name is written over with as many other letters.
"""
import glob
import os
import re
import sys


def main(folder):
    name = os.path.basename(os.path.expanduser("~")).encode()
    other = (b"build" + b"_" * len(name))[: len(name)]
    pattern = re.compile(rb"([\\/]Users[\\/]{1,2})" + re.escape(name) + rb"(?=[\\/])", re.I)
    for f in glob.glob(os.path.join(folder, "*.lib")):
        data = open(f, "rb").read()
        new, n = pattern.subn(lambda m: m.group(1) + other, data)
        if n:
            with open(f, "wb") as out:
                out.write(new)
            print(f"{os.path.basename(f)}: {n}")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
