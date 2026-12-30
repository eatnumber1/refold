# Adobe's DNG SDK

Adobe's own code writes the DNG files that the tests read
(`refold/testonly/make_dng_main.cc`). refold itself links none of it. Most DNG files
come from Adobe's programs, whose code for lossless JPEG is most likely the same.

It is version 1.4 of 2012, with version 8d of the Independent JPEG Group's libjpeg,
pinned by hash. Adobe offers it only behind a page that needs a click, so it comes
from a [copy on GitHub](https://github.com/yanburman/dng_sdk). Later versions need
JPEG XL too. Adobe's licence lets anyone use, change and pass on the SDK for any
purpose, if its notices stay.

That libjpeg alone also writes the JPEG files that the tests read
(`refold/testonly/fake_jpeg.cc`).

Adobe's library for XMP is left out: `no_xmp.cc` stands in for it.
`signed_dct.patch` avoids signed left-shift UB in libjpeg's `jfdctint.c` and
`jchuff.c`.
