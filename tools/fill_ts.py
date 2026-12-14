"""Fill Qt .ts translation files from the dictionaries in i18n_*.py.

Usage: python tools/fill_ts.py
Run after `cmake --build <dir> --target update_translations` has refreshed the .ts files.
Prints strings that still have no translation.
"""
import os
import sys
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from i18n_he import HE  # noqa: E402
from i18n_ru import RU  # noqa: E402
from i18n_he_one import HE_ONE  # noqa: E402

ROOT = os.path.dirname(HERE)


def fill(ts_path, table, one=None):
    tree = ET.parse(ts_path)
    missing = []
    for msg in tree.iter("message"):
        src = msg.find("source").text or ""
        tr = msg.find("translation")
        value = table.get(src)
        if value is None:
            missing.append(src)
            continue
        if msg.get("numerus") == "yes":
            forms = tr.findall("numerusform")
            for form in forms:
                form.text = value
            # a count of one ("one file") has its own words where the language needs them
            if one and src in one and len(forms) > 1:
                forms[0].text = one[src]
        else:
            tr.text = value
        tr.attrib.pop("type", None)
    tree.write(ts_path, encoding="utf-8", xml_declaration=True)
    return missing


for lang, table, one in (("he", HE, HE_ONE), ("ru", RU, None)):
    path = os.path.join(ROOT, "translations", f"yeria_{lang}.ts")
    missing = fill(path, table, one)
    print(f"{lang}: {len(missing)} missing")
    for m in missing:
        print("   ", repr(m))
