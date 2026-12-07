# LZMA SDK (7z reader)

The C sources of the LZMA SDK needed to read 7z archives (LZMA, LZMA2, BCJ/ARM filters), from Igor Pavlov's
7-Zip repository at tag 24.09 (https://github.com/ip7z/7zip, folder `C/`), unchanged. Used by `runtime/bnp_7z.c` to
unpack BCML mods (`.bnp`).

The LZMA SDK is in the **public domain** (as each file's header says: "Igor Pavlov : Public domain").
