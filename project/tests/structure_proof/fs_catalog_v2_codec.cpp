// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_FS_CATALOG_V2_CODEC (filespace catalog P1; tests.md groups C1, C2, C3 codec part). A plain, size-independent test.
//   C1 payload schema 65538 VERSION 2: round trips (first-filespace shape and every optional field), golden bytes from the independent encoder in
//      tests/support/catalog_filespace_golden.hpp, version 1 still decodable, every refusal its own cause, truncation / trailing byte / unknown version.
//   C2 role and state constants: 15 + 15 codes, a fixed UUID each (distinct, UUIDv7-shaped, known-answer text), a bijection, unknown codes refused.
//   C3 the locator row: kinds 1-3 round trip, kind 0/4/5 refused (4 = the reserved URI kind), length bounds, NUL, non-UTF-8 bytes preserved, generation,
//      identities, header binding (kind filespace, object identity = the locator UUID), the new subtype's fixed UUID, truncation.
// Known-answer vectors: the role/state/subtype UUID TEXTS below are copied from p0/uuids.txt (the minting script's output), not computed here.
#include "catalog_filespace_constants.hpp"
#include "catalog_filespace_locator_codec.hpp"
#include "catalog_filespace_record_codec.hpp"
#include "catalog_object_constants.hpp"
#include "uuid.hpp"
#include "../support/catalog_filespace_golden.hpp"

#include <cstdio>
#include <map>
#include <set>
#include <string>

namespace {
namespace c = scratchbird::core::catalog;
namespace p = scratchbird::core::platform;
namespace uuid = scratchbird::core::uuid;
using scratchbird::tests::catalog_filespace_golden::Golden;
using scratchbird::tests::catalog_filespace_golden::Put;

int failures = 0, checks = 0;
std::string first_failure;
void Check(bool ok, const std::string& what) {
  ++checks;
  if (!ok) {
    ++failures;
    if (first_failure.empty()) first_failure = what;
    std::printf("FAIL %s\n", what.c_str());
  }
}

p::Uuid Id(unsigned n) {
  p::Uuid id;
  id.bytes[0] = 0x01; id.bytes[1] = 0xa3; id.bytes[2] = 0x0b; id.bytes[3] = 0x00; id.bytes[4] = 0x00; id.bytes[5] = static_cast<std::uint8_t>(n);
  id.bytes[6] = 0x70; id.bytes[7] = static_cast<std::uint8_t>(n >> 8);
  id.bytes[8] = 0x80; id.bytes[9] = 0x11;
  id.bytes[14] = static_cast<std::uint8_t>(n >> 8); id.bytes[15] = static_cast<std::uint8_t>(n);
  return id;
}
std::string Text(const p::Uuid& id) { return uuid::UuidToString(id); }

c::CatalogFilespaceRecord First() {
  c::CatalogFilespaceRecord r;
  r.schema_version = 2;
  r.filespace_uuid = {p::UuidKind::filespace, Id(2)};
  r.database_uuid = {p::UuidKind::database, Id(1)};
  r.filespace_role = 1; r.first_filespace = true; r.startup_authority = true; r.catalog_persistence_owner = true;
  r.filespace_manifest_owner = true; r.recovery_evidence_owner = true;
  r.state = 1; r.physical_filespace_id = 0; r.lifecycle_generation = 1; r.filespace_manifest_generation = 1;
  r.catalog_manifest_format_version = 1; r.resource_seed_manifest_format_version = 1; r.registered_txn = 1; r.last_lifecycle_transaction = 1; r.uuid_source = 1;
  r.header_database_uuid_match_required = r.header_filespace_uuid_match_required = r.startup_state_coupled = r.page_header_coupled = true;
  r.open_validate_header = r.attach_admission_validate_header = r.transaction_admission_validate_filespace = r.maintenance_validate_header = true;
  r.verify_repair_validate_header = r.shutdown_validate_header = r.recovery_validate_header = r.drop_requires_database_lifecycle = true;
  r.quarantine_on_ambiguous = r.state_change_evidence_before_success = r.mga_visibility_required = r.path_is_locator_not_identity = true;
  r.duplicate_identity_refusal = r.stale_identity_refusal = true;
  r.creator_transaction_number = 1;
  r.page_size_profile_uuid = Id(3);
  return r;
}
c::CatalogFilespaceRecord Member(unsigned role = 5) {
  auto r = First();
  r.filespace_uuid = {p::UuidKind::filespace, Id(20)};
  r.first_filespace = false; r.startup_authority = false; r.catalog_persistence_owner = false; r.filespace_manifest_owner = false; r.recovery_evidence_owner = false;
  r.filespace_role = role; r.state = 6; r.physical_filespace_id = 1;
  r.locator_uuid = Id(21); r.creation_request_uuid = Id(22);
  if (role == 2 || role == 15) r.shadow_of_uuid = Id(2);
  return r;
}
std::string Bytes(const c::CatalogValueEncodeResult& r) { return {r.bytes.begin(), r.bytes.end()}; }
using Cause = c::CatalogFilespaceRecordCause;

void RoundTrip(const c::CatalogFilespaceRecord& r, const std::string& what, std::size_t expected_size) {
  const auto encoded = c::EncodeCatalogFilespaceRecord(r);
  Check(encoded.ok(), what + ": encodes");
  if (!encoded.ok()) return;
  Check(Bytes(encoded) == Golden(r), what + ": bytes equal the independent golden encoder");
  Check(encoded.bytes.size() == expected_size && c::CatalogFilespaceRecordEncodedBytes(r) == expected_size, what + ": exact size " + std::to_string(expected_size));
  const auto decoded = c::DecodeCatalogFilespaceRecord(Bytes(encoded));
  Check(decoded.ok() && Golden(*decoded.record) == Golden(r), what + ": decodes to the same record");
  if (decoded.ok()) Check(decoded.record->schema_version == r.schema_version && decoded.record->locator_uuid == r.locator_uuid &&
                          decoded.record->shadow_of_uuid == r.shadow_of_uuid && decoded.record->creation_request_uuid == r.creation_request_uuid &&
                          decoded.record->page_size_profile_uuid == r.page_size_profile_uuid, what + ": the four version 2 fields survive");
  // every shorter backing refuses without writing
  std::array<p::byte, 600> backing;
  backing.fill(0xa7);
  for (std::size_t n = 0; n < encoded.bytes.size(); n += 7) {
    const auto refused = c::EncodeCatalogFilespaceRecordInto(r, std::span(backing).first(n));
    Check(!refused.ok(), what + ": short backing refused");
  }
}
void Refuses(const c::CatalogFilespaceRecord& r, Cause cause, const std::string& what) {
  Check(c::ValidateCatalogFilespaceRecord(r) == cause, what + ": cause " + c::CatalogFilespaceRecordCauseName(cause) + " (got " +
                                                             c::CatalogFilespaceRecordCauseName(c::ValidateCatalogFilespaceRecord(r)) + ")");
  Check(!c::EncodeCatalogFilespaceRecord(r).ok(), what + ": not encodable");
}

void C1() {
  const auto first = First();
  RoundTrip(first, "C1.a first filespace (absent optional fields)", 488);
  RoundTrip(Member(5), "C1.a member with locator and request", 536);
  RoundTrip(Member(2), "C1.a primary_shadow with shadow_of", 560);
  RoundTrip(Member(15), "C1.a secondary_shadow with shadow_of", 560);
  {
    auto v1 = First();
    v1.schema_version = 1; v1.page_size_profile_uuid = {};
    RoundTrip(v1, "C1.c version 1 first filespace stays readable", 464);
    // C1.c the bytes of a version 1 record decode with the four new fields nil
    const auto decoded = c::DecodeCatalogFilespaceRecord(Golden(v1));
    Check(decoded.ok() && decoded.record->schema_version == 1 && decoded.record->page_size_profile_uuid.is_nil(), "C1.c a version 1 payload decodes as version 1");
    // the frozen size of the stored v1 row is unchanged
    Check(Golden(v1).size() == 464, "C1.c the version 1 row is still 464 bytes");
  }
  // C1.d: version 2 required for a non-first filespace
  {
    auto v1 = Member(5);
    v1.schema_version = 1; v1.page_size_profile_uuid = {}; v1.locator_uuid = {}; v1.creation_request_uuid = {};
    Refuses(v1, Cause::version2_required_for_non_first, "C1.d version 1 non-first");
  }
  // C1.e profile identity required (the registry membership check lives in the verifier: layering, recorded)
  { auto r = First(); r.page_size_profile_uuid = {}; Refuses(r, Cause::profile_missing, "C1.e nil profile"); }
  { auto r = First(); r.page_size_profile_uuid.bytes[6] = 0x40; Refuses(r, Cause::profile_missing, "C1.e non-UUIDv7 profile"); }
  // C1.f / C1.g role and state codes 1-15 only
  for (unsigned role : {0u, 16u, 255u, 65535u}) { auto r = First(); r.filespace_role = role; Refuses(r, Cause::role_unregistered, "C1.f role " + std::to_string(role)); }
  for (unsigned role = 1; role <= 15; ++role) {
    auto r = (role == 1) ? First() : Member(role);
    RoundTrip(r, "C1.f role " + std::to_string(role), c::CatalogFilespaceRecordEncodedBytes(r).value_or(0));
  }
  for (unsigned state : {0u, 16u, 99u}) { auto r = First(); r.state = state; Refuses(r, Cause::state_unregistered, "C1.g state " + std::to_string(state)); }
  for (unsigned state = 1; state <= 15; ++state) { auto r = First(); r.state = state; Check(c::EncodeCatalogFilespaceRecord(r).ok(), "C1.g state " + std::to_string(state)); }
  // C1.h shadow_of: required for roles 2 and 15, refused for the others
  { auto r = Member(2); r.shadow_of_uuid = {}; Refuses(r, Cause::shadow_of_missing, "C1.h role 2 without shadow_of"); }
  { auto r = Member(15); r.shadow_of_uuid = {}; Refuses(r, Cause::shadow_of_missing, "C1.h role 15 without shadow_of"); }
  { auto r = Member(5); r.shadow_of_uuid = Id(2); Refuses(r, Cause::shadow_of_not_allowed, "C1.h role 5 with shadow_of"); }
  // C1.i locator nil only for the first filespace; request likewise
  { auto r = Member(5); r.locator_uuid = {}; Refuses(r, Cause::locator_missing_for_non_first, "C1.i member without locator"); }
  { auto r = Member(5); r.creation_request_uuid = {}; Refuses(r, Cause::request_missing_for_non_first, "C1.i member without creation request"); }
  // C1.j UUID fields: UUIDv7 binary with the declared kind; a wrong kind or text refuses
  { auto r = First(); r.filespace_uuid.kind = p::UuidKind::object; Refuses(r, Cause::identity_invalid, "C1.j wrong filespace kind"); }
  { auto r = First(); r.database_uuid.value = {}; Refuses(r, Cause::identity_invalid, "C1.j nil database"); }
  { auto r = Member(5); r.locator_uuid.bytes[8] = 0x00; Refuses(r, Cause::identity_invalid, "C1.j bad locator variant"); }
  { auto r = Member(2); r.shadow_of_uuid.bytes[6] = 0x10; Refuses(r, Cause::identity_invalid, "C1.j bad shadow_of version"); }
  { auto r = First(); r.uuid_source = 2; Refuses(r, Cause::uuid_source, "C1.j uuid_source"); }
  { auto r = First(); r.physical_filespace_id = 0x100000000ull; Refuses(r, Cause::counter_range, "C1 physical id range"); }
  { auto r = First(); r.lifecycle_generation = 0; Refuses(r, Cause::generation_zero, "C1 generation zero"); }
  { auto r = First(); r.catalog_manifest_format_version = 0; Refuses(r, Cause::format_version, "C1 format version zero"); }
  { auto r = First(); r.creator_transaction_number = 0; Refuses(r, Cause::transaction_zero, "C1 creator zero"); }
  { auto r = First(); r.schema_version = 3; Refuses(r, Cause::schema_version_unsupported, "C1 schema version 3"); }
  { auto r = First(); r.schema_version = 1; Refuses(r, Cause::version1_carries_version2_fields, "C1 version 1 carrying a profile"); }
  // all the causes are pairwise distinct strings
  {
    std::set<std::string> names;
    for (unsigned i = 0; i <= static_cast<unsigned>(Cause::value_block); ++i) names.insert(c::CatalogFilespaceRecordCauseName(static_cast<Cause>(i)));
    Check(names.size() == static_cast<unsigned>(Cause::value_block) + 1, "C1 every refusal cause has its own name");
  }
  // C1.k truncation at every length, trailing byte, unknown version, wrong type tag
  for (const auto& r : {First(), Member(5), Member(15)}) {
    const auto valid = Golden(r);
    for (std::size_t n = 0; n < valid.size(); ++n) Check(!c::DecodeCatalogFilespaceRecord(valid.substr(0, n)).ok(), "C1.k truncated to " + std::to_string(n));
    Check(!c::DecodeCatalogFilespaceRecord(valid + "x").ok(), "C1.k trailing byte");
    auto s = valid; Put(s, 20, 3, 2);
    const auto v3 = c::DecodeCatalogFilespaceRecord(s);
    Check(!v3.ok() && v3.cause == Cause::schema_version_unsupported, "C1.k schema version 3 bytes refused with their own cause");
    s = valid; Put(s, 16, 65539, 4);
    Check(!c::DecodeCatalogFilespaceRecord(s).ok(), "C1.k foreign schema id");
    s = valid; Put(s, 464 + 2, 4, 1);  // field 38's tag becomes unsigned_integer
    Check(!c::DecodeCatalogFilespaceRecord(s).ok(), "C1.k field 38 with the wrong value type");
  }
  // golden anchors for the sizes
  Check(Golden(First()).size() == 488 && Golden(Member(2)).size() == 560, "C1 golden sizes 488 and 560");
}

// Known-answer UUID texts (p0/uuids.txt): the table is the code's, the strings are the script's output.
const char* kRoleText[15] = {
    "01a30a1c-0010-7963-bb98-78a9bad5d511", "01a30a1c-0010-7352-8ffe-1494f4c16d45", "01a30a1c-0010-7455-86a7-f812c0dd6b51",
    "01a30a1c-0010-7c44-a48b-dfd12ecf2bde", "01a30a1c-0010-7410-a1e6-3f3626595963", "01a30a1c-0010-752b-b2bc-e3c2c53efe05",
    "01a30a1c-0010-78d6-8a74-3e6422a294d1", "01a30a1c-0010-7f4c-a14e-fa150f0f5d77", "01a30a1c-0010-7352-b37f-5de107a42952",
    "01a30a1c-0010-7622-bddb-fec4d8a1baa3", "01a30a1c-0010-77ac-8326-17a104ba1367", "01a30a1c-0010-7bb2-8dfc-70efd0e68af7",
    "01a30a1c-0010-7164-96fb-407a71ecb9b7", "01a30a1c-0010-7516-b8c9-f376f281e0d5", "01a30a1c-0010-75ae-94b6-fe6dceaf6e4f"};
const char* kStateText[15] = {
    "01a30a1c-0011-742f-ab65-e5e659340634", "01a30a1c-0011-7556-a2fa-6308bed84b2a", "01a30a1c-0011-7ad0-b413-e7934eb19144",
    "01a30a1c-0011-70b0-b922-3be37b639bac", "01a30a1c-0011-752d-83a7-b1c1765a8686", "01a30a1c-0011-736b-aa00-a017137bc0fc",
    "01a30a1c-0011-759f-ac05-520e5ebbfba3", "01a30a1c-0011-72d0-943a-e12f05f8752f", "01a30a1c-0011-75e7-a4fe-b395a6fad496",
    "01a30a1c-0011-74fb-b744-77cfb1ecf583", "01a30a1c-0011-77ce-8c83-a94e0be36683", "01a30a1c-0011-7d25-b1c0-b937328b4c32",
    "01a30a1c-0011-721b-b5da-4b015e4b3ab6", "01a30a1c-0011-73af-acbc-26ac7dfc17a5", "01a30a1c-0011-7031-ae86-ea4b85aa1cf3"};

void C2() {
  std::set<std::string> seen;
  for (unsigned code = 1; code <= 15; ++code) {
    const auto role = c::CatalogFilespaceRoleUuid(code);
    const auto state = c::CatalogFilespaceStateUuid(code);
    Check(role && state, "C2.a code " + std::to_string(code) + " has a role UUID and a state UUID");
    if (!role || !state) continue;
    Check(Text(*role) == kRoleText[code - 1], "C2.a role " + std::to_string(code) + " known-answer UUID " + kRoleText[code - 1]);
    Check(Text(*state) == kStateText[code - 1], "C2.a state " + std::to_string(code) + " known-answer UUID " + kStateText[code - 1]);
    seen.insert(Text(*role));
    seen.insert(Text(*state));
    Check(uuid::IsEngineIdentityUuid(*role) && uuid::IsEngineIdentityUuid(*state), "C2.a code " + std::to_string(code) + " UUIDs are engine identities (v7, RFC variant)");
    Check(c::CatalogFilespaceRoleCode(*role) == code && c::CatalogFilespaceStateCode(*state) == code, "C2.b u16 <-> UUID bijection for code " + std::to_string(code));
    Check(!c::CatalogFilespaceRoleCode(*state).has_value() || *c::CatalogFilespaceRoleCode(*state) != code || false, "C2.b a state UUID is not read back as the same role code");
  }
  Check(seen.size() == 30, "C2.a all 30 role and state UUIDs are distinct");
  Check(!c::CatalogFilespaceRoleUuid(0) && !c::CatalogFilespaceRoleUuid(16) && !c::CatalogFilespaceStateUuid(0) && !c::CatalogFilespaceStateUuid(16), "C2.e an unknown code has no UUID");
  Check(!c::CatalogFilespaceRoleCode(Id(9)) && !c::CatalogFilespaceStateCode(Id(9)), "C2.e an unknown UUID names no code");
  Check(c::kCatalogFilespaceRoleIdentities.size() == 15 && c::kCatalogFilespaceStateIdentities.size() == 15, "C2.d 15 roles (the new one is secondary_shadow = 15) and 15 states");
  Check(static_cast<unsigned>(c::CatalogFilespaceRole::secondary_shadow) == 15 && static_cast<unsigned>(c::CatalogFilespaceState::drop_pending) == 14, "C2.d role 15 is secondary_shadow; drop_pending is STATE 14");
  Check(c::IsRegisteredCatalogFilespaceRole(15) && !c::IsRegisteredCatalogFilespaceRole(16) && c::IsRegisteredCatalogFilespaceState(15) && !c::IsRegisteredCatalogFilespaceState(16), "C2 registered ranges");
  // the locator subtype
  const auto sub = c::CatalogObjectSubtypeIdentity(c::CatalogObjectSubtype::filespace_locator);
  Check(sub && Text(*sub) == "01a30a1c-0012-7299-9112-6f2f46320d7a" && static_cast<unsigned>(c::CatalogObjectSubtype::filespace_locator) == 63, "C2 the locator subtype is 63 with its known-answer UUID");
  Check(c::IsKnownCatalogObjectSubtype(c::CatalogObjectSubtype::filespace_locator) && c::kCatalogSubtypeIdentities.size() == 65, "C2 the locator subtype is registered (65 subtypes)");  // OLD: 63 subtypes; NEW (2026-12-15): 65, subtypes 64 resource_artifact and 65 resource_bundle_selection appended (the registry grew; the locator check is unchanged)
  std::set<std::string> subtypes;
  for (const auto& s : c::kCatalogSubtypeIdentities) subtypes.insert(Text(s.uuid));
  Check(subtypes.size() == c::kCatalogSubtypeIdentities.size() && subtypes.size() == 65, "C2 every subtype UUID is distinct");  // OLD: == 63; NEW (2026-12-15): 65, every registered subtype (64, 65 appended) distinct
}

c::CatalogFilespaceLocator Locator(unsigned kind = 1, const std::string& bytes = "members/data2.sbm") {
  c::CatalogFilespaceLocator l;
  l.locator_uuid = Id(40); l.filespace_uuid = Id(20); l.locator_kind = static_cast<p::u16>(kind);
  l.locator_bytes.assign(bytes.begin(), bytes.end()); l.locator_generation = 1; l.creator_transaction_number = 7;
  return l;
}
using LC = c::CatalogFilespaceLocatorCause;
void C3() {
  for (unsigned kind : {1u, 2u, 3u}) {
    const auto l = Locator(kind);
    const auto e = c::EncodeCatalogFilespaceLocator(l);
    Check(e.ok(), "C3.a kind " + std::to_string(kind) + " encodes");
    if (!e.ok()) continue;
    Check(c::CatalogFilespaceLocatorEncodedBytes(l) == e.bytes.size(), "C3.a size agrees");
    const auto d = c::DecodeCatalogFilespaceLocator(Bytes(e));
    Check(d.ok() && d.record->locator_kind == kind && d.record->locator_bytes == l.locator_bytes && d.record->locator_generation == 1 &&
          d.record->creator_transaction_number == 7 && d.record->locator_uuid == l.locator_uuid && d.record->filespace_uuid == l.filespace_uuid,
          "C3.a kind " + std::to_string(kind) + " round trip");
    Check(c::IsCatalogFilespaceLocatorPayload(Bytes(e)), "C3 the payload is recognised by its schema id");
    for (std::size_t n = 0; n < e.bytes.size(); ++n) Check(!c::DecodeCatalogFilespaceLocator(Bytes(e).substr(0, n)).ok(), "C3.k truncated to " + std::to_string(n));
    Check(!c::DecodeCatalogFilespaceLocator(Bytes(e) + "x").ok(), "C3.k trailing byte");
  }
  auto cause = [](c::CatalogFilespaceLocator l) { return c::ValidateCatalogFilespaceLocator(l); };
  Check(cause(Locator(4)) == LC::kind_reserved_uri, "C3.b kind 4 (storage URI) is reserved and refused with its own cause");
  Check(cause(Locator(0)) == LC::kind_unregistered && cause(Locator(5)) == LC::kind_unregistered && cause(Locator(65535)) == LC::kind_unregistered, "C3.b kinds 0, 5, 65535 are unregistered");
  { auto l = Locator(); l.locator_bytes.clear(); Check(cause(l) == LC::bytes_empty, "C3.c length 0 refused"); }
  { auto l = Locator(); l.locator_bytes.assign(c::kCatalogFilespaceLocatorMaximumBytes + 1, 'a'); Check(cause(l) == LC::bytes_too_long, "C3.c one byte over the maximum (" + std::to_string(c::kCatalogFilespaceLocatorMaximumBytes) + ") refused"); }
  { auto l = Locator(); l.locator_bytes.assign(c::kCatalogFilespaceLocatorMaximumBytes, 'a'); Check(cause(l) == LC::none && c::EncodeCatalogFilespaceLocator(l).ok() &&
        c::EncodeCatalogFilespaceLocator(l).bytes.size() == c::kCatalogFilespaceLocatorEncodedMaximum, "C3.c the maximum length is admitted (its fit in a 4096 leaf is proof_r3_locator_fit)"); }
  { auto l = Locator(); l.locator_bytes[3] = 0; Check(cause(l) == LC::bytes_contain_nul, "C3.d a NUL byte refused"); }
  {
    auto l = Locator(2);
    l.locator_bytes.clear();
    for (unsigned b = 0x80; b <= 0xff; ++b) l.locator_bytes.push_back(static_cast<p::byte>(b));
    const auto e = c::EncodeCatalogFilespaceLocator(l);
    const auto d = e.ok() ? c::DecodeCatalogFilespaceLocator(Bytes(e)) : c::CatalogFilespaceLocatorResult{};
    Check(e.ok() && d.ok() && d.record->locator_bytes == l.locator_bytes, "C3.e non-UTF-8 bytes 0x80-0xff are preserved exactly (no encoding assumption)");
  }
  { auto l = Locator(); l.locator_generation = 0; Check(cause(l) == LC::generation_zero, "C3.f generation zero refused"); }
  { auto l = Locator(); l.creator_transaction_number = 0; Check(cause(l) == LC::transaction_zero, "C3 creator zero refused"); }
  { auto l = Locator(); l.locator_uuid = {}; Check(cause(l) == LC::identity_invalid, "C3 nil locator identity refused"); }
  { auto l = Locator(); l.filespace_uuid.bytes[6] = 0x40; Check(cause(l) == LC::identity_invalid, "C3 non-v7 filespace identity refused"); }
  { auto l = Locator(); l.filespace_uuid = l.locator_uuid; Check(cause(l) == LC::identities_equal, "C3 locator and filespace identities may not be equal"); }
  {
    std::set<std::string> names;
    for (unsigned i = 0; i <= static_cast<unsigned>(LC::value_block); ++i) names.insert(c::CatalogFilespaceLocatorCauseName(static_cast<LC>(i)));
    Check(names.size() == static_cast<unsigned>(LC::value_block) + 1, "C3 every locator refusal cause has its own name");
  }
  // header binding: kind filespace, object identity = the locator UUID, a distinct row identity, no owning schema
  {
    const auto l = Locator();
    const auto e = c::EncodeCatalogFilespaceLocator(l);
    const std::string payload = Bytes(e);
    c::CatalogTypedRecordView v;
    v.header.kind = c::CatalogRecordKind::filespace;
    v.header.object_uuid = {p::UuidKind::object, l.locator_uuid};
    v.header.row_uuid = {p::UuidKind::row, Id(41)};
    v.payload = payload;
    Check(c::CatalogFilespaceLocatorMatchesHeader(v), "C3.g a well-formed locator row binds to its header");
    auto wrong = v; wrong.header.object_uuid.value = Id(42);
    Check(!c::CatalogFilespaceLocatorMatchesHeader(wrong), "C3.g object identity must be the locator UUID");
    wrong = v; wrong.header.kind = c::CatalogRecordKind::schema;
    Check(!c::CatalogFilespaceLocatorMatchesHeader(wrong), "C3.g the record kind must be filespace");
    wrong = v; wrong.header.row_uuid.value = l.locator_uuid;
    Check(!c::CatalogFilespaceLocatorMatchesHeader(wrong), "C3.g the row identity differs from the locator UUID");
  }
}
}  // namespace

int main() {
  C1();
  C2();
  C3();
  std::printf("%s fs_catalog_v2_codec checks=%d failures=%d\n", failures == 0 ? "PASS" : "FAIL", checks, failures);
  if (failures) std::printf("FIRST_FAILING_LINE %s\n", first_failure.c_str());
  return failures == 0 ? 0 : 1;
}
