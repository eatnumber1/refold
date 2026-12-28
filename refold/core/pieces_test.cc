// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "refold/core/pieces.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "refold/core/bytes.h"
#include "refold/core/testonly/memory_bytes.h"

namespace refold {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;

constexpr size_t kRoom = 4;

// Gives its parameters as the bytes, or an error for "!".
class Literal : public Function {
 public:
  std::string_view name() const override { return "literal"; }
  uint32_t version() const override { return 1; }
  absl::StatusOr<std::unique_ptr<const Bytes>> Open(
      std::string_view parameters, Inputs /*inputs*/) const override {
    if (parameters == "!") return absl::UnimplementedError("cannot open");
    return InMemory(parameters);
  }
};

Piece Derived(uint64_t size, std::string_view rebuilt) {
  return {.size = size,
          .derivation = Derivation{.function = std::make_unique<Literal>(),
                                   .parameters = std::string(rebuilt),
                                   .inputs = {}},
          .reason = absl::OkStatus()};
}
Piece Raw(uint64_t size, absl::Status reason = absl::OkStatus()) {
  return {.size = size, .derivation = {}, .reason = std::move(reason)};
}

// A list of them, which braces cannot make.
template <class... P>
std::vector<Piece> Pieces(P... pieces) {
  std::vector<Piece> all;
  (all.push_back(std::move(pieces)), ...);
  return all;
}

absl::StatusOr<std::vector<Piece>> Check(std::string_view container,
                                         std::vector<Piece> proposed) {
  std::vector<uint8_t> room(kRoom);
  return CheckPieces(*InMemory(container), std::move(proposed), room);
}

// Each piece as "d3" or "r3", with the code of the reason of a raw one.
std::vector<std::string> Summary(const std::vector<Piece> &pieces) {
  std::vector<std::string> summary;
  for (const Piece &piece : pieces) {
    summary.push_back(
        piece.derivation.has_value()
            ? absl::StrCat("d", piece.size)
            : absl::StrCat("r", piece.size, " ",
                           absl::StatusCodeToString(piece.reason.code())));
  }
  return summary;
}

TEST(CheckPiecesTest, KeepsWhatIsTheContainersOwnBytes) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<Piece> pieces,
      Check("abcdefgh", Pieces(Derived(3, "abc"), Raw(2), Derived(3, "fgh"))));
  EXPECT_THAT(Summary(pieces), ElementsAre("d3", "r2 OK", "d3"));
}

TEST(CheckPiecesTest, APieceThatComesBackWrongIsRawAndTheOthersStay) {
  for (std::string_view wrong : {"dxf", "de", "defg", ""}) {
    ASSERT_OK_AND_ASSIGN(
        std::vector<Piece> pieces,
        Check("abcdefgh",
              Pieces(Derived(3, "abc"), Derived(3, wrong), Derived(2, "gh"))));
    EXPECT_THAT(Summary(pieces), ElementsAre("d3", "r3 DATA_LOSS", "d2"))
        << wrong;
  }
}

TEST(CheckPiecesTest, APieceThatDoesNotOpenIsRaw) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<Piece> pieces,
      Check("abcd", Pieces(Derived(1, "!"), Derived(3, "bcd"))));
  EXPECT_THAT(Summary(pieces), ElementsAre("r1 UNIMPLEMENTED", "d3"));
}

TEST(CheckPiecesTest, WhatNoPieceCoversIsRaw) {
  ASSERT_OK_AND_ASSIGN(std::vector<Piece> pieces,
                       Check("abcdefgh", Pieces(Derived(3, "abc"))));
  EXPECT_THAT(Summary(pieces), ElementsAre("d3", "r5 DATA_LOSS"));
  ASSERT_OK_AND_ASSIGN(pieces, Check("abc", {}));
  EXPECT_THAT(Summary(pieces), ElementsAre("r3 DATA_LOSS"));
  ASSERT_OK_AND_ASSIGN(pieces, Check("", {}));
  EXPECT_THAT(Summary(pieces), ElementsAre());
}

TEST(CheckPiecesTest, RawNeighboursWithOneReasonAreOnePiece) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<Piece> pieces,
      Check("abcdefgh",
            Pieces(Raw(1), Raw(2), Raw(1, absl::DataLossError("cut")),
                   Raw(1, absl::DataLossError("cut")), Raw(3))));
  EXPECT_THAT(Summary(pieces), ElementsAre("r3 OK", "r2 DATA_LOSS", "r3 OK"));
}

TEST(CheckPiecesTest, APieceThatCannotBeInTheContainerIsAnError) {
  EXPECT_THAT(Check("abc", Pieces(Raw(0))),
              StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(Check("", Pieces(Raw(1))), StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(Check("abc", Pieces(Raw(2), Raw(2))),
              StatusIs(absl::StatusCode::kInternal));
}

TEST(CheckPiecesTest, AContainerThatCannotBeReadIsAnErrorAndNotARawPiece) {
  std::vector<uint8_t> room(kRoom);
  EXPECT_THAT(CheckPieces(MemoryBytes("abc", /*bad=*/1),
                          Pieces(Derived(3, "abc")), room),
              StatusIs(absl::StatusCode::kUnavailable));
}

}  // namespace
}  // namespace refold
