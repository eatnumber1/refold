// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An MPEG program stream (.mpg, .vob as on a DVD, .pmf as on a PSP disc), taken
// apart so that its video lies in one piece, as other parts of refold need it.
//
// A program stream is packs, often of 2048 bytes as the sectors of a disc
// (ISO/IEC 13818-1, 2.5.3, and ISO/IEC 11172-1, which is older). A pack is a
// header with the time at which it is read, and then packets, each with a
// header and up to 64 KiB of one stream.
//
// As a transport stream (refold/transport_pack.h), it is made from the video
// that has the most bytes, the rest, and a record of all headers. What is in
// no packet is in the rest, such as what a .pmf has before its first pack.
#ifndef REFOLD_PROGRAM_STREAM_PACK_H_
#define REFOLD_PROGRAM_STREAM_PACK_H_

#include <cstddef>
#include <cstdint>
#include <memory>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"

namespace refold {

struct ProgramStreamPackOptions {
  // A chunk ends with the first packet that ends after so many bytes. This is
  // no part of how chunks are stored. A read makes a whole chunk, and each
  // begins to learn anew.
  size_t usual_chunk = size_t{1} << 20;
};

// Writes the parts of `file` to three empty files. False if it is no program
// stream, or none with video. Then what is in the files is of no use.
absl::StatusOr<bool> WriteProgramStreamParts(
    const ProgramStreamPackOptions &options, const Bytes &file,
    const bedrock::FileDescriptor &video, const bedrock::FileDescriptor &rest,
    const bedrock::FileDescriptor &record);

// "program-stream": the file, from the video, the rest and the record. It has
// no parameters.
std::shared_ptr<const Function> ProgramStreamFunction();

}  // namespace refold

#endif  // REFOLD_PROGRAM_STREAM_PACK_H_
