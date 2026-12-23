# Omadoc

![Omadoc showing a sample PDF](share/omadoc-preview.png)

Omadoc is Omarchy's C++ and Qt Quick PDF reader. It opens PDFs, prompts for passwords on protected documents, searches their text, lets you fill AcroForm text, choice, and button fields, and lets you select text: drag over the page (or use the keyboard: Ctrl+C copies the selection, H highlights it, U underlines it), then copy it or mark it up. Markup annotations land in the PDF and are saved with the filled copy, so the source file stays unchanged. Digital signatures remain the job of Signed.

Omadoc uses Poppler's Qt 6 interface. XFA forms are not supported by Poppler; Omadoc leaves those documents readable but does not offer form editing for them.

Build and test from this repository's root:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
```

It follows the active Omarchy theme and language.

The Poppler Qt 6 interface is licensed under GPL-2.0-or-later. The theme and translation files copied from other Omarchy apps retain their MIT attribution in the source files.
