# Building Yeria on Windows

## Requirements
- Visual Studio 2022 or newer with the **Desktop development with C++** workload (includes CMake and Ninja).
- Python 3 (only to download Qt with `aqtinstall`).

## 1. Third-party binaries (into `third_party/`)
```powershell
mkdir third_party; cd third_party
python -m pip install aqtinstall
python -m aqt install-qt windows desktop 6.8.3 win64_msvc2022_64 -O Qt

# PDFium (https://github.com/bblanchon/pdfium-binaries)
curl -L -o pdfium.tgz https://github.com/bblanchon/pdfium-binaries/releases/latest/download/pdfium-win-x64.tgz
mkdir pdfium; tar -xzf pdfium.tgz -C pdfium

# qpdf (https://github.com/qpdf/qpdf/releases) - the msvc64 zip
curl -L -o qpdf.zip https://github.com/qpdf/qpdf/releases/download/v12.4.3/qpdf-12.4.3-msvc64.zip
tar -xf qpdf.zip; ren qpdf-12.4.3-msvc64 qpdf
```

## 2. Build
```
build.bat Release           # build into build\Release
build.bat Release deploy    # also create a self-contained folder in dist\Yeria
```

## 3. Translations
User-visible strings are wrapped in `tr()`. After changing strings:
```
tools\env.bat cmake --build build\Release --target update_translations
python tools\fill_ts.py     # fills he/ru from tools\i18n_he.py / i18n_ru.py and lists missing strings
```

## Layout
- `src/core` — PDF engine wrappers (no widgets): document model, rendering thread, page operations, stamping, qpdf tools, signatures, OCR, redaction, export, MCP server.
- `src/ui` — Qt Widgets user interface.
- `src/cli` — `yeria-cli` (command line + MCP server).
- `translations` — Qt Linguist files.
