"""Downloads the parts of Qt that Yeria needs from Qt's own repository into third_party/Qt.

Usage: python tools/get_qt.py 6.12.1 [only these parts]        (needs: pip install py7zr)
Updating the translations (lupdate) also needs the part qtdeclarative.

aqtinstall does not know how the newer versions are laid out there (a folder for each compiler).
Every archive is checked against the SHA-256 that download.qt.io itself gives.
"""
import hashlib
import os
import re
import sys
import urllib.request
import xml.etree.ElementTree as ET

import py7zr

ROOT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "third_party")
HOST = "https://download.qt.io/online/qtsdkrepository/windows_x86/desktop"
ARCH = "msvc2022_64"
PARTS = ("qtbase", "qtsvg", "qttools", "qttranslations", "d3dcompiler", "opengl32sw")


def get(url):
    with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"}), timeout=120) as r:
        return r.read()


def main(version, more=()):
    short = "qt6_" + version.replace(".", "")
    base = f"{HOST}/{short}/{short}_{ARCH}"
    xml = get(base + "/Updates.xml")
    if hashlib.sha256(xml).hexdigest() != get(base + "/Updates.xml.sha256").split()[0].decode():
        sys.exit("the list of packages does not match its checksum")
    os.makedirs(os.path.join(ROOT, "Qt"), exist_ok=True)
    for p in ET.fromstring(xml).iter("PackageUpdate"):
        name, ver, archives = p.findtext("Name"), p.findtext("Version"), p.findtext("DownloadableArchives") or ""
        if not name.endswith("win64_" + ARCH) or "addons" in name or "debug" in name:
            continue
        for a in filter(None, (x.strip() for x in archives.split(","))):
            if not a.startswith(tuple(more) or PARTS):
                continue
            url = f"{base}/{name}/{ver}{a}"
            want = get(url + ".sha256").split()[0].decode()
            data = get(url)
            if hashlib.sha256(data).hexdigest() != want:
                sys.exit(f"{a}: does not match its checksum")
            tmp = os.path.join(ROOT, a)
            with open(tmp, "wb") as f:
                f.write(data)
            with py7zr.SevenZipFile(tmp) as z:
                names = z.getnames()
                # some archives begin at the version folder, others at the compiler's or at its bin
                into = os.path.join(ROOT, "Qt")
                if not names[0].startswith(version):
                    into = os.path.join(into, version)
                    if not names[0].startswith(ARCH):
                        into = os.path.join(into, ARCH) if "/" in names[0] or names[0] in ("bin", "lib") else os.path.join(into, ARCH, "bin")
                if any(re.match(r"([A-Za-z]:|[/\\])|(.*[/\\])?\.\.([/\\]|$)", n) for n in names):
                    sys.exit(f"{a}: a path leads outside the folder")
                z.extractall(into)
            os.remove(tmp)
            print(f"{a}  {len(data) / 1e6:.0f} MB  ok")
    # where the libraries are, for programs run from this folder
    with open(os.path.join(ROOT, "Qt", version, ARCH, "bin", "qt.conf"), "w") as f:
        f.write("[Paths]\nPrefix=..\n")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2:])
