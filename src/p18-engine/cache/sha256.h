// SHA-256 for the runtime, on POWER8.
#pragma once
#include "../state.h"

namespace p18 {

struct sha256 { u8 byte[32]; };

sha256 sum_of(const u8 *at, u64 size);

// Of kept_head::sum: of the sums of the pieces, each `piece` bytes but the last.
sha256 sum_of_pieces(const u8 *at, u64 size, u64 piece);

}  // namespace p18
