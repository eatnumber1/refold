# Berkeley SoftFloat

[SoftFloat](https://github.com/ucb-bar/berkeley-softfloat-3), release 3e, does the
operations of IEEE 754 with integers alone. For refold it says what an
operation on floating point has to give, of 32 bits and of 64: `refold/exact_float.h`
has numbers that use it, beside those that use the processor, and `refold/exact_float_test.cc`
compares the two (DESIGN.md, section 6.8).

It is commit `c7108fe3ed41`, pinned by hash, and built as `BUILD.softfloat` says. Its
licence is BSD with three clauses (`COPYING.txt` in its archive).
