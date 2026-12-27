# rardecode

refold uses none of its files. `refold/rar3_decoder.cc` and
`refold/rar3_filters.cc` read the format of RAR 3 and 4 as
[rardecode](https://github.com/nwaples/rardecode) 2.4.6 does, a decoder in Go,
because RAR's authors describe no format. Its licence is in `LICENSE`: BSD with
two clauses. They are written from rardecode, not from UnRAR, whose licence
forbids to make a packer from it.

On 2026-12-27, two other decoders unpacked 400 archives of
`refold/testonly/rar3_files.cc`: those of 200 seeds, each as one file and as
volumes, with headers that say 4 MiB of dictionary. 7-Zip 26.03 gave the contents
of all, rardecode those of 394. The other 6 have files of more than 4 MiB, with
filters that rardecode puts in a wrong place: `queueFilter` takes their offset
modulo the window, and forgets the bytes that a filter before took already. It
gave the contents of these too, once both were changed.
