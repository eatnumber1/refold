# LZMA SDK

The C decoders (LZMA, LZMA2, PPMd, BCJ2, Delta and the branch filters) and the
7z header parser that `//refold` uses, with the LZMA encoder, SHA-1 and
SHA-256 for CHD. `ppmd7a_encoder.patch` changes `Ppmd7Enc.c` alone: the encoder
of 7z's PPMd becomes that of RAR's, whose range coder differs, so that refold
can write what RAR 3 and 4 packed again. `unaligned.patch` selects the SDK's
byte loads and stores. The CPU accepts an unaligned word but C does not.

## Pin

- Version: 26.03, as `C/` of 7-Zip's source release. The separate LZMA SDK
  package is on 7-zip.org alone.
- URL: <https://github.com/ip7z/7zip/releases/download/26.03/7z2603-src.tar.xz>
- sha256: `9cbde5099c6deb73691b0579063da5827522ccbbcba3f0020fd04e8c8c16c0d4`,
  measured on the download on 2026-12-27.

## Licence

7-Zip as a whole is under the GNU LGPL and other licences (its
`DOC/License.txt`), but a file that says "Public domain" in its first lines is
in the public domain. `BUILD.lzma_sdk` lists only such files.

## What refold relies on

`lzma_source.cc` reads fields of `CLzmaDec` and `CLzma2Dec` between calls to
see which bytes of the dictionary each symbol read, so that the decoder needs
no patch. It relies on constants of `LzmaDec.c` that no header has
(`kNumLitStates`, `kMatchSpecLenStart`). `lzma_source_test` fails if they
change: it decodes from every checkpoint with only the bytes that were found.

## Updating the pin

1. Change the URL and the sha256 in `MODULE.bazel` and above.
2. Check that every listed file still says "Public domain":
   `head -2 C/FILE`.
3. Compare the constants above with the new `C/LzmaDec.c`.
4. If `ppmd7a_encoder.patch` no longer applies, make it again.
5. Run `bazel test //...`.
