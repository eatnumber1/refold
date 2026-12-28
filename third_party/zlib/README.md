# zlib

refold makes Deflate streams again with [zlib](https://zlib.net/), so what zlib
gives may never change. The version that refold uses comes from the Bazel
registry (`MODULE.bazel`). The one before it is here too, and
`update_test` proves that the two do the same.

## Pin

- Version before: 1.3.1. It is compared, and nothing links it.
- URL:
  <https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz>
- sha256: `9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23`,
  measured on the download on 2026-12-28. The Bazel Central Registry has the
  same.
- Licence: zlib's (`LICENSE` in the archive).

## What is proven of 1.3.1 and 1.3.2

With what is taken for granted below, for every input, state of a stream, level
and size of buffer, the functions that refold calls (`entry` in `update.txt`)
return the same, write the same bytes and leave the stream in the same state.
They are all that packs and unpacks Deflate, Adler-32 and CRC-32, with what they
call. [The tool's
page](https://github.com/eatnumber1/bedrock/blob/main/bedrock/equivalence/README.md)
says how, and what no such proof covers.

What differs, by the report (`bazel build //third_party/zlib:update_test_report`):

- `data_type` of a new stream, which only 1.3.2 sets, also after an `inflate`
  that returns -2, -4 or 2. refold reads it after `inflate` to find where a run
  of blocks ends (`refold/deflate_run.cc`), but after none of these three. After
  any other result it is proven the same.
- Inside of the state: two numbers that mark codes that no stream may have, an
  offset that 1.3.2 sets earlier as well, before anything reads it, and two new
  members. The state that packs is 16 bytes larger for them, so the allocator is
  asked for more.

What it takes for granted:

- refold asks `deflateBound` only of streams that `deflateInit` or
  `deflateReset` made ready and `deflate` has not touched since, without gzip's
  header, for no more than 4 GiB.
- refold calls no function of zlib that is not an `entry`. `compress2` and
  `uncompress2` are such, and 1.3.2 has them in another form: nothing in refold
  calls them but tests.
- What 1.3.1 gives does not depend on memory that it never set. The proof gives
  both versions memory that is full of zeros. In refold it comes from `malloc`,
  and 1.3.2 clears its state itself, which 1.3.1 did not: that difference is not
  proven to be harmless. A trial of 2500 streams with memory full of zeros and
  of garbage gave the same bytes in both versions.
- The functions that a stream gets for memory do not look into the stream.

The tests that end in `_mutants_test` make small wrong changes in some of
1.3.2's functions, and the proof has to fail for each. The few that do no harm
are listed in `BUILD.bazel`.

## A new version of zlib

1. Make the version that refold has the one before: its URL and sha256 in
   `MODULE.bazel` and above, and its files in `BUILD.zlib_before`. Take the new
   one in `MODULE.bazel`.
2. Run `bazel test //third_party/zlib:all`. The report says which function is
   not proven, and at which place. `update.txt` and `predicates.c` name members,
   blocks and variables of the older version, and may need others now.
3. If the two really differ in a byte that they write, the older one stays, and
   the new one is another version of refold's functions
   ([the design](/DESIGN.md), section 6.8).
