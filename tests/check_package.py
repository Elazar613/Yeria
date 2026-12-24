"""Does the package carry the licenses of everything that is in it?

Usage: python tests/check_package.py <dist folder> [<build folder>]

- every program file in the package must be known here (a new one: add it and its license to licenses/)
- every folder that licenses/THIRD-PARTY-NOTICES.txt names must be there, with a text in it, and the other way round
- with the build folder: every library that is linked into the programs must be known too
"""
import glob
import os
import re
import sys

# file name -> the folder of its license
FILES = [
    (r"yeria(-cli)?\.exe|YeriaWordAddin(32|64)\.dll", None),
    (r"Qt6\w+\.dll|plugins/\w+/q\w+\.dll|qt\.conf", "qt"),
    (r"translations/qtbase_\w+\.qm", "qt"),
    (r"pdfium\.dll", "pdfium"),
    (r"qpdf30\.dll", "qpdf"),
    (r"(concrt|msvcp|vcruntime)140\w*\.dll", "microsoft"),
    (r"tessdata/\w+\.traineddata", "tessdata"),
    (r"LICENSE|README\.md|licenses/.*", None),
]
# a library in the link line -> the folder of its license
LIBRARIES = {"tesseract": "tesseract", "leptonica": "leptonica", "gif": "giflib", "openjp2": "openjpeg", "jpeg": "libjpeg-turbo", "libpng": "libpng",
             "libzs": "zlib", "tiff": "tiff", "lzma": "liblzma", "libwebp": "libwebp", "libsharpyuv": "libwebp", "qpdf": "qpdf", "pdfium": "pdfium", "Qt6": "qt"}


def main(dist, build=None):
    bad = []
    texts = os.path.join(dist, "licenses")
    names = [os.path.relpath(f, dist).replace(os.sep, "/") for f in glob.glob(os.path.join(dist, "**", "*"), recursive=True) if os.path.isfile(f)]
    for n in names:
        folder = [f for r, f in FILES if re.fullmatch(r, n)]
        if not folder:
            bad.append(f"{n}: not known here - whose is it, and where is its license?")
        elif folder[0] and not os.path.isdir(os.path.join(texts, folder[0])):
            bad.append(f"{n}: no licenses/{folder[0]}")
    notices = open(os.path.join(texts, "THIRD-PARTY-NOTICES.txt"), encoding="utf-8").read()
    named = set(re.findall(r"\s([\w-]+)/(?:[\w.-]*)\s*$", notices, re.M))
    there = {d for d in os.listdir(texts) if os.path.isdir(os.path.join(texts, d))}
    bad += [f"licenses/{d}: named in the notices, but not in the package" for d in sorted(named - there)]
    bad += [f"licenses/{d}: in the package, but not named in the notices" for d in sorted(there - named)]
    for d in there:
        if not any(os.path.getsize(f) > 300 for f in glob.glob(os.path.join(texts, d, "*"))):
            bad.append(f"licenses/{d}: no text")
    if "GNU LESSER GENERAL PUBLIC LICENSE" not in open(os.path.join(texts, "qt", "LGPL-3.0-only.txt"), encoding="utf-8").read():
        bad.append("the LGPL is missing")
    if build:
        ninja = open(os.path.join(build, "build.ninja"), encoding="utf-8", errors="replace").read()
        for lib in sorted(set(re.findall(r"third_party[\\/][^ ]*?[\\/]lib[\\/]([\w.-]+?)\.lib", ninja))):
            known = [f for k, f in LIBRARIES.items() if lib.lower().startswith(k.lower())]
            if not known or known[0] not in there:
                bad.append(f"{lib}.lib is linked, and its license is not known here")
    print("\n".join(bad) if bad else f"{len(names)} files, {len(there)} licenses: complete")
    return 1 if bad else 0


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    sys.exit(main(*sys.argv[1:3]))
