// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_NATIVE_TEXT_LITERAL_BUDGET (text carrier slice 2, 2027-01-05). PROVISIONAL: the specification defines no budget for the context-free text literal class; every number here
// is an owner-pending proposal (derivation: Claude-temp-directory/2026-12-31-text-carrier/budget-derivation-PROVISIONAL.md; owner decision 2026-12-04 Q4 accepted the numbers as provisional).
// They are independent of the contextual-text V2 limits (raw token 32768, body 32563, carrier 65536), which are UNCHANGED (owner Q10). ONE place: the parser and the engine twin both read these.
#include <cstdint>

namespace scratchbird::engine::sblr {
// bytes of ONE text literal body / ONE text result cell = the typed-result packet ceiling for one query cell (owner decision 2026-12-05/06 (A); OLD: 65,536 = the SBXN per-node body maximum, which two
// existing bounds sit below: the engine refused a 65,245-byte cell RESOURCE.BUDGET_EXCEEDED, and the parser lowering's operand cap, which counts record framing, refused about 65,480 bytes and up with
// the non-specific SBLR.OPERAND_INVALID). 65,244 = 65,536 less the 224-byte batch header and the 16 and 52 bytes of cell framing, the value the engine's cell check already enforced.
inline constexpr std::uint64_t kNativeTextLiteralMaxBytesPerLiteral = 65244;
// bytes of ALL text literal bodies of one statement: eight maximum literals, DERIVED from the per-literal constant (OLD: the literal 524,288 = 8 x 65,536). 8 x 65,244 = 521,952; the structural room of a full
// stateful SBXN table is 643,080 - 32 - 133 x 256 = 609,000 bytes, which leaves 609,000 - 521,952 = 87,048 bytes for the non-text bodies (at most 256 x 24 = 6,144) and slack.
inline constexpr std::uint64_t kNativeTextLiteralMaxBytesPerStatement = 8 * kNativeTextLiteralMaxBytesPerLiteral;
// text literals of one statement: the THIRD literal-slot class (the numeric and boolean classes keep their own 32); 32 = kDescriptorSlotsPerProfile of the statement cohort, within the 16 x 16 table bound
inline constexpr std::uint64_t kNativeTextLiteralSlotsPerStatement = 32;
}  // namespace scratchbird::engine::sblr
