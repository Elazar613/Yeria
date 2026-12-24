"""Is what Yeria reads from a PDF what a person sees on the page?

A picture of each page is read by OCR, and its numbers are compared with those of the text that Yeria
reads from the file. The two ways have nothing in common, so a mistake of one shows: a file whose "4" says
it is a "1", numbers that are turned around, fonts without readable letters. OCR makes mistakes of its own,
so a few differences are normal; look at the files with many.

Usage: python tests/seen_vs_read.py <folder with yeria-cli.exe> <folder of PDFs> [pages of each, 2]
Every file is also converted twice, and the two results must be the same.
"""
import collections
import glob
import os
import re
import subprocess
import sys
import tempfile


def main(program, folder, pages=2):
    exe = os.path.join(program, "yeria-cli.exe")

    def cli(*args):
        r = subprocess.run([exe, *args], capture_output=True, timeout=600)
        return (r.stdout + r.stderr).decode("utf-8", "replace")

    def numbers(text):
        return collections.Counter(re.findall(r"\d{2,}", text))

    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as d:
        for f in sorted(glob.glob(os.path.join(folder, "**", "*.pdf"), recursive=True)):
            name = os.path.relpath(f, folder)
            text = cli("pdf_extract_text", "--path", f)
            if text != cli("pdf_extract_text", "--path", f):
                print(f"{name}: read twice, two different results")
            seen = missing = 0
            examples = []
            for i, page in enumerate(re.split(r"--- page \d+ ---", text)[1:pages + 1]):
                if len(page.strip()) < 200:
                    continue  # a picture: nothing is read from it
                png, pdf, ocr = (os.path.join(d, f"{i}{x}") for x in (".png", ".pdf", "-ocr.pdf"))
                cli("pdf_render_page", "--path", f, "--page", str(i + 1), "--dpi", "250", "--output", png, "--overwrite", "true")
                cli("images_to_pdf", "--images", png, "--output", pdf, "--overwrite", "true")
                cli("pdf_ocr", "--path", pdf, "--output", ocr, "--overwrite", "true")
                if not os.path.exists(ocr):
                    continue
                there = numbers(cli("pdf_extract_text", "--path", ocr))
                lost = there - numbers(page)
                seen += sum(there.values())
                missing += sum(lost.values())
                examples += [f"p{i + 1}: {n}" for n in lost]
            if seen:
                mark = "LOOK " if missing > max(3, seen * 0.2) else "     "
                print(f"{mark}{name}: {missing} of {seen} numbers seen are not in the text  {', '.join(examples[:8])}", flush=True)


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 2)
