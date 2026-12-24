"""Collects the license texts of what Yeria ships into licenses/ (run when a component changes version).

Usage: python tools/get_licenses.py <folder for downloads>

- the source archives of Qt are downloaded and checked against the SHA-256 of download.qt.io. Keep them
  beside every release: whoever gives out the Qt libraries has to be able to give their source.
- for each part of others inside the Qt libraries, the text is taken from the file that Qt itself names in
  its qt_attribution.json
- the rest comes from the repository of each project, at the version that is used
"""
import hashlib
import json
import os
import re
import sys
import tarfile
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "licenses")
QT = "6.12.1"
QT_URL = f"https://download.qt.io/archive/qt/{QT.rsplit('.', 1)[0]}/{QT}/submodules/"
GH = "https://raw.githubusercontent.com/"
TEXTS = {
    "qpdf/LICENSE.txt": GH + "qpdf/qpdf/v12.4.3/LICENSE.txt",
    "qpdf/NOTICE.md": GH + "qpdf/qpdf/v12.4.3/NOTICE.md",
    "openssl/LICENSE.txt": GH + "openssl/openssl/openssl-3.5.10/LICENSE.txt",
    "libjpeg-turbo/LICENSE.md": GH + "libjpeg-turbo/libjpeg-turbo/3.2.1/LICENSE.md",
    "libjpeg-turbo/README.ijg": GH + "libjpeg-turbo/libjpeg-turbo/3.2.1/README.ijg",
    "brotli/LICENSE": GH + "google/brotli/v1.2.0/LICENSE",
    "libyuv/LICENSE": "https://chromium.googlesource.com/libyuv/libyuv/+/1e2e3a35993609da1d89ac170b907719d555f4b3/LICENSE?format=TEXT",
    "cppwinrt/LICENSE": GH + "microsoft/cppwinrt/2.0.250303.1/LICENSE",
}


def get(url):
    with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"}), timeout=300) as r:
        return r.read()


def save(name, data):
    path = os.path.join(OUT, name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data.replace(b"\r\n", b"\n"))
    print(f"{name}  {len(data)} bytes")


def archive(module, folder):
    name = f"{module}-everywhere-src-{QT}.tar.xz"
    path = os.path.join(folder, name)
    want = get(QT_URL + name + ".sha256").split()[0].decode()
    if not os.path.exists(path) or hashlib.sha256(open(path, "rb").read()).hexdigest() != want:
        data = get(QT_URL + name)
        if hashlib.sha256(data).hexdigest() != want:
            sys.exit(name + ": does not match its checksum")
        with open(path, "wb") as f:
            f.write(data)
    print(name, "ok")
    return path


def main(folder):
    os.makedirs(folder, exist_ok=True)
    base = archive("qtbase", folder)
    for m in ("qtsvg", "qttranslations"):
        archive(m, folder)
    with tarfile.open(base) as t:
        files = {m.name.split("/", 1)[1]: m for m in t.getmembers() if m.isfile() and "/" in m.name}
        read = lambda n: t.extractfile(files[n]).read()
        for n in ("LGPL-3.0-only", "BSD-3-Clause"):
            save(f"qt/{n}.txt", read(f"LICENSES/{n}.txt"))
        out, seen = [], []
        for n in sorted(files):
            if not re.search(r"qt_attribution[^/]*\.json$", n) or n.startswith(("tests/", "examples/", "util/")):
                continue
            entries = json.loads(read(n).decode("utf-8"), strict=False)
            for e in entries if isinstance(entries, list) else [entries]:
                where = os.path.dirname(n)
                texts = []
                names = e.get("LicenseFiles") or ([e["LicenseFile"]] if e.get("LicenseFile") else [])
                for f in names:
                    p = os.path.normpath(os.path.join(where, f)).replace("\\", "/")
                    texts.append((p, read(p).decode("utf-8", "replace") if p in files else None))
                missing = [p for p, x in texts if x is None]
                if missing or not texts:  # the general text of the license
                    for i in re.findall(r"[A-Za-z0-9.+-]+", e.get("LicenseId", "")):
                        p = f"LICENSES/{i}.txt"
                        if p in files:
                            texts.append((p, read(p).decode("utf-8", "replace")))
                c = e.get("Copyright", "")
                out.append("=" * 100 + f"\n{e.get('Name')}  {e.get('Version', '')}\n{e.get('Description', '')}\n"
                           f"Used in: {e.get('QtUsage', '')}\nLicense: {e.get('License')} ({e.get('LicenseId', '')})\n\n"
                           + ("\n".join(c) if isinstance(c, list) else c) + "\n\n"
                           + "\n\n".join(x.strip() for _, x in texts if x))
                seen.append((e.get("Id"), bool([1 for _, x in texts if x])))
        head = (f"Software of others inside Qt {QT} (qtbase)\n\nMade by tools/get_licenses.py from the qt_attribution.json files of the source of Qt.\n"
                "It lists every part of qtbase; some of them are used only on other systems or by tools, and are not in Yeria.\n\n")
        save("qt/THIRD-PARTY-IN-QT.txt", (head + "\n\n".join(out) + "\n").encode("utf-8"))
        print(len(seen), "parts;", "without a text:", [i for i, ok in seen if not ok])
    for name, url in TEXTS.items():
        data = get(url)
        if url.endswith("format=TEXT"):
            import base64
            data = base64.b64decode(data)
        save(name, data)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
