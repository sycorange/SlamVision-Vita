# Third-party notices

SlamVision for PS Vita includes or links the following work by others. Full
licence texts that ship with this release are in `licenses/`; for the rest the
project address is given, where the licence can be read in full.

## Built into the app

| Project | Used for | Licence |
|---|---|---|
| curl (libcurl 8.17.0), https://curl.se | Network requests | curl licence, see `licenses/curl.txt` |
| OpenSSL 1.1.1t, https://www.openssl.org | Encrypted connections | OpenSSL licence and SSLeay licence (dual) |
| zlib, https://zlib.net | Decompression | zlib licence, see `licenses/zlib.txt` |
| Zstandard 1.5.7, https://github.com/facebook/zstd | Decompression | BSD 3-Clause |
| cJSON, https://github.com/DaveGamble/cJSON | Reading the site's answers | MIT, see `licenses/cJSON-MIT.txt` |
| vita2d, https://github.com/xerpi/libvita2d | Drawing | MIT, see `licenses/vita2d-MIT.txt` |
| libpng, http://www.libpng.org | Reading pictures | libpng licence |
| FreeType, https://freetype.org | Linked by vita2d | FreeType Licence |
| libjpeg-turbo, https://libjpeg-turbo.org | Linked by vita2d | IJG and BSD 3-Clause |
| bzip2, https://sourceware.org/bzip2 | Linked by FreeType | bzip2 licence |
| taiHEN, https://github.com/yifanlu/taiHEN | Decoder hooks for 1080p | MIT |
| VitaSDK and newlib, https://vitasdk.org | Toolchain and C library | MIT, BSD and others |

This product includes software developed by the OpenSSL Project for use in the
OpenSSL Toolkit (http://www.openssl.org/), and cryptographic software written
by Eric Young (eay@cryptsoft.com).

## Fonts used in the artwork

| Font | Licence |
|---|---|
| Anton, Copyright 2020 The Anton Project Authors (https://github.com/googlefonts/AntonFont.git) | SIL Open Font License 1.1, see `licenses/OFL-1.1-Anton.txt` |
| Poppins, Copyright 2020 The Poppins Project Authors (https://github.com/itfoundry/Poppins) | SIL Open Font License 1.1 (same text as the Anton file) |

The fonts are not shipped as font files; their letters appear in the app's
pictures.

## Certificate data

The root certificates in `certs/` come from the Mozilla CA certificate list as
packaged by the curl project (https://curl.se/docs/caextract.html), under the
Mozilla Public License 2.0.

## Projects the 1080p mode learned from

The 1080p mode follows methods shown by these open-source Vita projects, with
thanks to their authors:

| Project | Licence |
|---|---|
| VitaIPTV, by emrhky | MIT, see `licenses/VitaIPTV-MIT.txt` |
| ReAvPlayer, by Jaylon Gowie | MIT, see `licenses/ReAvPlayer-MIT.txt` |
| Vita-Media-Player | No licence file in the copy consulted; used as a reference for how frame memory is set up |
| vita-headers, by vitasdk (function names and numbers) | MIT, see `licenses/vita-headers-MIT.txt` |
