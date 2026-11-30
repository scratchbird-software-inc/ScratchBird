// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_NATIVE_TEXT_LITERAL_BUDGET (text carrier slice 2, 2027-01-05). PROVISIONAL: the specification defines no budget for the context-free text literal class; every number here
// is an owner-pending proposal (derivation: Claude-temp-directory/2026-12-31-text-carrier/budget-derivation-PROVISIONAL.md; owner decision 2026-12-04 Q4 accepted the numbers as provisional).
// They are independent of the contextual-text V2 limits (raw token 32768, body 32563, carrier 65536), which are UNCHANGED (owner Q10). ONE place: the parser and the engine twin both read these.
#include <cstdint>

namespace scratchbird::engine::sblr {
// bytes of ONE text literal body / ONE text result cell = the SBXN per-node body maximum (the node format cannot carry more)
inline constexpr std::uint64_t kNativeTextLiteralMaxBytesPerLiteral = 65536;
// bytes of ALL text literal bodies of one statement (eight maximum literals; inside the structural room of a 256-cell stateful table)
inline constexpr std::uint64_t kNativeTextLiteralMaxBytesPerStatement = 524288;
// text literals of one statement: the THIRD literal-slot class (the numeric and boolean classes keep their own 32); 32 = kDescriptorSlotsPerProfile of the statement cohort, within the 16 x 16 table bound
inline constexpr std::uint64_t kNativeTextLiteralSlotsPerStatement = 32;
}  // namespace scratchbird::engine::sblr
