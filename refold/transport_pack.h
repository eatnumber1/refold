// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An MPEG-2 transport stream (.ts, or .m2ts as on a Blu-ray disc), taken apart
// so that its video lies in one piece, as other parts of refold need it.
//
// A transport stream is packets of 188 bytes, each of one stream: a header, and
// up to 184 bytes of the stream (ISO/IEC 13818-1, 2.4.3). A Blu-ray disc has 4
// bytes before each packet that say when it arrives. The headers take about 4%
// of the file, and nearly all that they say can be foreseen from those before.
//
// So a file is made from three parts:
// - the video: the bytes of the stream that has the most, without the headers
//   of its own packets (PES, 2.4.3.6);
// - the rest: the bytes of all other streams, in the order of the file, and
//   what is no packet;
// - the record: all headers, and which bytes come from where. It is cut into
//   chunks, so that a read makes only those that it touches.
#ifndef REFOLD_TRANSPORT_PACK_H_
#define REFOLD_TRANSPORT_PACK_H_

#include <cstddef>
#include <cstdint>
#include <memory>

#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "refold/core/bytes.h"
#include "refold/core/pieces.h"

namespace refold {

struct TransportPackOptions {
  // How many packets a chunk has. This is no part of how chunks are stored. A
  // read makes a whole chunk, and each begins to learn anew.
  size_t chunk_packets = 4096;
};

// Whether the file begins as a transport stream does.
absl::StatusOr<bool> IsTransportStream(const Bytes &file);

// Writes the parts of `file` to three empty files. False if it is no transport
// stream, or none with video. Then what is in the files is of no use.
absl::StatusOr<bool> WriteTransportParts(const TransportPackOptions &options,
                                         const Bytes &file,
                                         const bedrock::FileDescriptor &video,
                                         const bedrock::FileDescriptor &rest,
                                         const bedrock::FileDescriptor &record);

// "transport-stream": the file, from the video, the rest and the record. It has
// no parameters.
std::unique_ptr<const Function> TransportStreamFunction();

}  // namespace refold

#endif  // REFOLD_TRANSPORT_PACK_H_
