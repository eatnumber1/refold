# Kvazaar

refold itself uses none of its files. One table of the standard (ITU-T H.265) was
taken from Tampere University's [Kvazaar](https://github.com/ultravideo/kvazaar)
2.3.1, because there it could be read by a program: how likely each decision of
CABAC is at the start of a slice (`refold/h265_contexts.cc`). Its licence is in
`LICENSE`: BSD with three clauses.

On 2026-12-28 refold read the slices of 194 files with it, from four encoders, and
wrote each again byte for byte. A wrong number would have shown there.
