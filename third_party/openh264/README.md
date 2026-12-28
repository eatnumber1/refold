# OpenH264

refold itself uses none of its files. Some tables of the standard (ITU-T H.264)
were taken from Cisco's [OpenH264](https://github.com/cisco/openh264), because there
they could be read by a program: how likely each decision of CABAC is at the
start of a slice (`refold/h264_contexts.cc`), how the range is divided
(`refold/h264_cabac_step.h`), and the codes of CAVLC (`refold/h264_cavlc_step.h`
and `refold/h264_cavlc.h`), but for those of the DC coefficients of 4:2:2, which
it does not have. Its licence is in `LICENSE`: BSD with two clauses.

On 2026-12-27 refold read 1,936 slices of ten streams with them, and wrote each
again byte for byte. A wrong number would have shown there.

A test (`refold/h264_decoder_test.cc`) links OpenH264's decoder, and has it read
slices of random elements that refold wrote. A wrong context or order of
elements shows there, which refold's own reader would share. It is of version
2.6.0, pinned by hash, and built as `BUILD.openh264` says, without assembly.
