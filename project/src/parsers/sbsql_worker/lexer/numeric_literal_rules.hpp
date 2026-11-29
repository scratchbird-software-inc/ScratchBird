// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#pragma once

// SEARCH_KEY: SB_PARSER_EXACT_DECIMAL_LEXICAL_RULE (2026-12-31, owner 2026-11-29 R1-Q4: unify the twin helper).
// OLD: the same lexical rule existed twice (parser.cpp NumericTokenIsExactDecimal and sbsql_test_wire.cpp IsExactDecimalLiteralSpelling) and the
// twins disagreed on a token with a huge digit prefix and a non-digit tail (`99999999999999999999U`, `..._0`, `...I128`): the parser twin answered
// "exact decimal", the wire twin "not". NEW: ONE function, the wire twin's rule (the wire layer decides the engine literal class; the parser
// twin's answer was stored in BoundedScalarItem::decimal and never consumed, so no observable behaviour changes).

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace scratchbird::parser::sbsql {

// A digits-only spelling (optional sign) whose value lies outside int64.
inline bool DigitsOnlyExceedsInt64(const std::string_view spelling) {
  std::size_t cursor = (!spelling.empty() && (spelling.front() == '-' || spelling.front() == '+')) ? 1 : 0;
  if (cursor >= spelling.size()) return false;
  for (std::size_t index = cursor; index < spelling.size(); ++index)
    if (spelling[index] < '0' || spelling[index] > '9') return false;
  std::int64_t ignored = 0;
  const auto parsed = std::from_chars(spelling.data(), spelling.data() + spelling.size(), ignored);
  return parsed.ec == std::errc::result_out_of_range;
}

// A numeric token the exact-decimal literal profile owns: a `.`, an exponent, a DECIMAL / DEC / D suffix, or a digits-only value outside int64.
inline bool IsExactDecimalNumericSpelling(const std::string_view spelling) {
  if (spelling.find_first_of(".eE") != std::string_view::npos) return true;
  if (DigitsOnlyExceedsInt64(spelling)) return true;
  const auto ends_with_ci = [&](const std::string_view suffix) {
    if (spelling.size() < suffix.size()) return false;
    for (std::size_t i = 0; i < suffix.size(); ++i) {
      const char ch = spelling[spelling.size() - suffix.size() + i];
      const char up = (ch >= 'a' && ch <= 'z') ? static_cast<char>(ch - 'a' + 'A') : ch;
      if (up != suffix[i]) return false;
    }
    return true;
  };
  return ends_with_ci("DECIMAL") || ends_with_ci("DEC") || ends_with_ci("D");
}

}  // namespace scratchbird::parser::sbsql
