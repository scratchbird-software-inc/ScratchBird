// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_FS_ADD_REQUEST_CODEC_TEST (filespace catalog P4a). The ADD request descriptor filespace_operation_request.v2 (magic "SBFSOR02"): binary UUIDs,
// the locator and the names as DATA, no text identifier. Proves: a round trip (with 0, 1 and 64 names, the bounds at exactly the limit), the decoder refuses
// every truncation, a trailing byte, a wrong magic / version, a name or locator one byte over its bound, 65 names; and the shape check gives each cause its
// own code (one distinct code per cause, owner Q193).

#include "native_filespace_add_request.hpp"
#include "filespace_bootstrap.hpp"
#include "uuid.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace {
namespace db = scratchbird::storage::database;
namespace dk = scratchbird::storage::disk;
using scratchbird::core::platform::Uuid;
using C = db::FilespaceAddCode;

int failures = 0;
void Check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok) ++failures;
}
Uuid V7() {
  const auto v = scratchbird::core::uuid::IssueRuntimeIdentityV7();
  return v ? *v : Uuid{};
}
std::vector<std::uint8_t> Bytes(const std::string& s) { return {s.begin(), s.end()}; }

db::FilespaceAddRequest Valid(const Uuid& database) {
  db::FilespaceAddRequest r;
  r.request_uuid = V7();
  r.database_uuid = database;
  r.page_size_profile_uuid = dk::FindCanonicalFilespacePageProfileForSize(8192)->uuid;
  r.role = 5;
  r.initial_pages = 64;
  r.locator_kind = 1;
  r.locator_bytes = Bytes("member.sbfs");
  Uuid language = V7();
  r.names.push_back({language, Bytes("member")});
  return r;
}
}  // namespace

int main() {
  const Uuid database = V7();
  // ---- round trips
  {
    auto r = Valid(database);
    const auto bytes = db::EncodeFilespaceAddRequest(r);
    const auto back = db::DecodeFilespaceAddRequest(bytes);
    Check(back.has_value() && *back == r, "C.1 a valid request round-trips exactly");
    Check(bytes.size() >= 10 && std::string(bytes.begin(), bytes.begin() + 8) == "SBFSOR02" && bytes[8] == 2 && bytes[9] == 0,
          "C.1 the encoding begins with magic SBFSOR02 and version 2 (little-endian)");
    r.names.clear();
    const auto none = db::DecodeFilespaceAddRequest(db::EncodeFilespaceAddRequest(r));
    Check(none.has_value() && none->names.empty(), "C.2 zero names round-trip (the decoder is not the shape check)");
    auto big = Valid(database);
    big.names.clear();
    for (std::size_t i = 0; i < db::kFilespaceAddMaxNames; ++i) big.names.push_back({V7(), std::vector<std::uint8_t>(db::kFilespaceAddMaxNameBytes, 'n')});
    big.locator_bytes.assign(db::kFilespaceAddMaxLocatorBytes, 'l');
    big.policy_attachment_uuid = V7();
    const auto max = db::DecodeFilespaceAddRequest(db::EncodeFilespaceAddRequest(big));
    Check(max.has_value() && *max == big, "C.3 64 names of 4096 bytes and a 4096-byte locator (the bounds exactly) round-trip");
    big.names.push_back({V7(), Bytes("x")});
    Check(!db::DecodeFilespaceAddRequest(db::EncodeFilespaceAddRequest(big)).has_value(), "C.4 65 names are refused by the decoder");
    auto longname = Valid(database);
    longname.names[0].name.assign(db::kFilespaceAddMaxNameBytes + 1, 'n');
    Check(!db::DecodeFilespaceAddRequest(db::EncodeFilespaceAddRequest(longname)).has_value(), "C.4 a name of 4097 bytes is refused");
    auto longloc = Valid(database);
    longloc.locator_bytes.assign(db::kFilespaceAddMaxLocatorBytes + 1, 'l');
    Check(!db::DecodeFilespaceAddRequest(db::EncodeFilespaceAddRequest(longloc)).has_value(), "C.4 a locator of 4097 bytes is refused");
  }
  // ---- every truncation, a trailing byte, magic and version
  {
    const auto bytes = db::EncodeFilespaceAddRequest(Valid(database));
    bool all_refused = true;
    for (std::size_t n = 0; n < bytes.size(); ++n)
      if (db::DecodeFilespaceAddRequest(std::span<const std::uint8_t>(bytes.data(), n)).has_value()) all_refused = false;
    Check(all_refused, "C.5 every truncation (" + std::to_string(bytes.size()) + " prefixes) is refused");
    auto longer = bytes;
    longer.push_back(0);
    Check(!db::DecodeFilespaceAddRequest(longer).has_value(), "C.5 a trailing byte is refused");
    auto magic = bytes;
    magic[7] = '1';
    Check(!db::DecodeFilespaceAddRequest(magic).has_value(), "C.5 magic SBFSOR01 is refused");
    auto version = bytes;
    version[8] = 3;
    Check(!db::DecodeFilespaceAddRequest(version).has_value(), "C.5 version 3 is refused");
  }
  // ---- the shape check: one code per cause
  {
    const auto shape = [&](const db::FilespaceAddRequest& r) { return db::CheckFilespaceAddRequestShape(r, database); };
    Check(shape(Valid(database)) == C::none, "S.1 a valid request passes the shape check");
    auto r = Valid(database);
    r.request_uuid = Uuid{};
    Check(shape(r) == C::request_invalid, "S.2 a nil request UUID: REQUEST_INVALID");
    r = Valid(database);
    r.database_uuid = V7();
    Check(shape(r) == C::request_invalid, "S.2 another database's UUID: REQUEST_INVALID");
    r = Valid(database);
    r.flags = 1;
    Check(shape(r) == C::request_invalid, "S.2 an undefined flag: REQUEST_INVALID");
    r = Valid(database);
    r.shadow_of_uuid = V7();
    Check(shape(r) == C::role_invalid_for_add, "S.3 a shadow operand: ROLE_INVALID_FOR_ADD (shadows are SHADOW_ADD)");
    bool roles = true;
    for (unsigned role = 0; role < 20; ++role) {
      r = Valid(database);
      r.role = static_cast<std::uint16_t>(role);
      const bool allowed = role >= 5 && role <= 13;
      roles = roles && (shape(r) == (allowed ? C::none : C::role_invalid_for_add));
    }
    Check(roles, "S.3 roles 5..13 pass; 0..4 and 14..19 are ROLE_INVALID_FOR_ADD");
    r = Valid(database);
    r.locator_kind = 4;
    Check(shape(r) == C::locator_kind_unsupported, "S.4 locator kind 4: LOCATOR_KIND_UNSUPPORTED");
    r = Valid(database);
    r.locator_bytes.clear();
    Check(shape(r) == C::request_invalid, "S.4 an empty locator: REQUEST_INVALID");
    r = Valid(database);
    r.names.clear();
    Check(shape(r) == C::name_required, "S.5 no name: NAME_REQUIRED");
    r = Valid(database);
    r.names[0].language_uuid = Uuid{};
    Check(shape(r) == C::request_invalid, "S.5 a nil language: REQUEST_INVALID");
    r = Valid(database);
    r.initial_pages = 0;
    r.initial_bytes = 0;
    Check(shape(r) == C::initial_size_invalid, "S.6 no initial size: INITIAL_SIZE_INVALID");
    r = Valid(database);
    r.page_size_profile_uuid = Uuid{};
    Check(shape(r) == C::request_invalid, "S.6 no page-size profile (an ADD requires an explicit page size): REQUEST_INVALID");
  }
  std::printf("FS_ADD_REQUEST_CODEC %s failures=%d\n", failures == 0 ? "GREEN" : "RED", failures);
  return failures == 0 ? 0 : 1;
}
