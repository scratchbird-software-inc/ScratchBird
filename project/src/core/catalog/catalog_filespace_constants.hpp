// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "runtime_platform.hpp"
#include <array>
#include <optional>

namespace scratchbird::core::catalog {

// SEARCH_KEY: SB_CATALOG_FILESPACE_ROLE_STATE_CONSTANTS (filespace catalog P1, owner decisions 2026-12-06: Q10 vocabulary).
// A filespace's role and state are u16 CODES in every durable record (page-zero preamble, directory slot, catalog payload) and each code has ONE
// fixed constant UUID, which is the code's identity in the names relation (translations); the code is never stored as text and no engine code
// compares a role or state by text (catalog-constants rule, owner Q51 = 1). Codes 1-14 (roles) and 1-15 (states) are the registry's
// (registries/filespace-page-size-profiles.yaml); role 15 `secondary_shadow` is the one new role; `drop_pending` is a STATE (14).
// The UUID values are PROPOSED BY THE IMPLEMENTATION (minted by a seeded script, Claude-temp-directory/2027-01-31-filespace-p0-p2/p0/mint_uuids.py)
// and are NOT YET CONFIRMED by the owner: they are data in this one table.
enum class CatalogFilespaceRole : core::platform::u16 {
active_primary=1, primary_shadow=2, primary_snapshot=3, primary_candidate=4, secondary_data=5, secondary_index=6, secondary_overflow=7, secondary_history=8, secondary_shard=9, archive_history=10, archive_log=11, archive_detached=12, temporary=13, import_candidate=14, secondary_shadow=15};
enum class CatalogFilespaceState : core::platform::u16 {
online=1, read_only=2, detached=3, archived=4, dropped=5, creating=6, initializing=7, maintenance=8, moving=9, relocating_objects=10, promoting=11, demoting=12, detaching=13, drop_pending=14, quarantine=15};

struct CatalogFilespaceCodeIdentity {
  core::platform::u16 code;
  core::platform::Uuid uuid;
};

inline constexpr std::array<CatalogFilespaceCodeIdentity, 15> kCatalogFilespaceRoleIdentities{{
    {1, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x79,0x63,0xbb,0x98,0x78,0xa9,0xba,0xd5,0xd5,0x11}}}},  // active_primary 01a30a1c-0010-7963-bb98-78a9bad5d511
    {2, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x73,0x52,0x8f,0xfe,0x14,0x94,0xf4,0xc1,0x6d,0x45}}}},  // primary_shadow 01a30a1c-0010-7352-8ffe-1494f4c16d45
    {3, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x74,0x55,0x86,0xa7,0xf8,0x12,0xc0,0xdd,0x6b,0x51}}}},  // primary_snapshot 01a30a1c-0010-7455-86a7-f812c0dd6b51
    {4, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x7c,0x44,0xa4,0x8b,0xdf,0xd1,0x2e,0xcf,0x2b,0xde}}}},  // primary_candidate 01a30a1c-0010-7c44-a48b-dfd12ecf2bde
    {5, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x74,0x10,0xa1,0xe6,0x3f,0x36,0x26,0x59,0x59,0x63}}}},  // secondary_data 01a30a1c-0010-7410-a1e6-3f3626595963
    {6, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x75,0x2b,0xb2,0xbc,0xe3,0xc2,0xc5,0x3e,0xfe,0x05}}}},  // secondary_index 01a30a1c-0010-752b-b2bc-e3c2c53efe05
    {7, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x78,0xd6,0x8a,0x74,0x3e,0x64,0x22,0xa2,0x94,0xd1}}}},  // secondary_overflow 01a30a1c-0010-78d6-8a74-3e6422a294d1
    {8, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x7f,0x4c,0xa1,0x4e,0xfa,0x15,0x0f,0x0f,0x5d,0x77}}}},  // secondary_history 01a30a1c-0010-7f4c-a14e-fa150f0f5d77
    {9, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x73,0x52,0xb3,0x7f,0x5d,0xe1,0x07,0xa4,0x29,0x52}}}},  // secondary_shard 01a30a1c-0010-7352-b37f-5de107a42952
    {10, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x76,0x22,0xbd,0xdb,0xfe,0xc4,0xd8,0xa1,0xba,0xa3}}}},  // archive_history 01a30a1c-0010-7622-bddb-fec4d8a1baa3
    {11, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x77,0xac,0x83,0x26,0x17,0xa1,0x04,0xba,0x13,0x67}}}},  // archive_log 01a30a1c-0010-77ac-8326-17a104ba1367
    {12, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x7b,0xb2,0x8d,0xfc,0x70,0xef,0xd0,0xe6,0x8a,0xf7}}}},  // archive_detached 01a30a1c-0010-7bb2-8dfc-70efd0e68af7
    {13, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x71,0x64,0x96,0xfb,0x40,0x7a,0x71,0xec,0xb9,0xb7}}}},  // temporary 01a30a1c-0010-7164-96fb-407a71ecb9b7
    {14, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x75,0x16,0xb8,0xc9,0xf3,0x76,0xf2,0x81,0xe0,0xd5}}}},  // import_candidate 01a30a1c-0010-7516-b8c9-f376f281e0d5
    {15, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x10,0x75,0xae,0x94,0xb6,0xfe,0x6d,0xce,0xaf,0x6e,0x4f}}}},  // secondary_shadow 01a30a1c-0010-75ae-94b6-fe6dceaf6e4f
}};
inline constexpr std::array<CatalogFilespaceCodeIdentity, 15> kCatalogFilespaceStateIdentities{{
    {1, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x74,0x2f,0xab,0x65,0xe5,0xe6,0x59,0x34,0x06,0x34}}}},  // online 01a30a1c-0011-742f-ab65-e5e659340634
    {2, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x75,0x56,0xa2,0xfa,0x63,0x08,0xbe,0xd8,0x4b,0x2a}}}},  // read_only 01a30a1c-0011-7556-a2fa-6308bed84b2a
    {3, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x7a,0xd0,0xb4,0x13,0xe7,0x93,0x4e,0xb1,0x91,0x44}}}},  // detached 01a30a1c-0011-7ad0-b413-e7934eb19144
    {4, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x70,0xb0,0xb9,0x22,0x3b,0xe3,0x7b,0x63,0x9b,0xac}}}},  // archived 01a30a1c-0011-70b0-b922-3be37b639bac
    {5, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x75,0x2d,0x83,0xa7,0xb1,0xc1,0x76,0x5a,0x86,0x86}}}},  // dropped 01a30a1c-0011-752d-83a7-b1c1765a8686
    {6, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x73,0x6b,0xaa,0x00,0xa0,0x17,0x13,0x7b,0xc0,0xfc}}}},  // creating 01a30a1c-0011-736b-aa00-a017137bc0fc
    {7, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x75,0x9f,0xac,0x05,0x52,0x0e,0x5e,0xbb,0xfb,0xa3}}}},  // initializing 01a30a1c-0011-759f-ac05-520e5ebbfba3
    {8, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x72,0xd0,0x94,0x3a,0xe1,0x2f,0x05,0xf8,0x75,0x2f}}}},  // maintenance 01a30a1c-0011-72d0-943a-e12f05f8752f
    {9, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x75,0xe7,0xa4,0xfe,0xb3,0x95,0xa6,0xfa,0xd4,0x96}}}},  // moving 01a30a1c-0011-75e7-a4fe-b395a6fad496
    {10, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x74,0xfb,0xb7,0x44,0x77,0xcf,0xb1,0xec,0xf5,0x83}}}},  // relocating_objects 01a30a1c-0011-74fb-b744-77cfb1ecf583
    {11, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x77,0xce,0x8c,0x83,0xa9,0x4e,0x0b,0xe3,0x66,0x83}}}},  // promoting 01a30a1c-0011-77ce-8c83-a94e0be36683
    {12, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x7d,0x25,0xb1,0xc0,0xb9,0x37,0x32,0x8b,0x4c,0x32}}}},  // demoting 01a30a1c-0011-7d25-b1c0-b937328b4c32
    {13, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x72,0x1b,0xb5,0xda,0x4b,0x01,0x5e,0x4b,0x3a,0xb6}}}},  // detaching 01a30a1c-0011-721b-b5da-4b015e4b3ab6
    {14, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x73,0xaf,0xac,0xbc,0x26,0xac,0x7d,0xfc,0x17,0xa5}}}},  // drop_pending 01a30a1c-0011-73af-acbc-26ac7dfc17a5
    {15, core::platform::Uuid{std::array<core::platform::byte, 16>{{0x01,0xa3,0x0a,0x1c,0x00,0x11,0x70,0x31,0xae,0x86,0xea,0x4b,0x85,0xaa,0x1c,0xf3}}}},  // quarantine 01a30a1c-0011-7031-ae86-ea4b85aa1cf3
}};

constexpr bool IsRegisteredCatalogFilespaceRole(core::platform::u64 code) noexcept {
  return code >= 1 && code <= kCatalogFilespaceRoleIdentities.size();
}
constexpr bool IsRegisteredCatalogFilespaceState(core::platform::u64 code) noexcept {
  return code >= 1 && code <= kCatalogFilespaceStateIdentities.size();
}
// code -> fixed UUID; nullopt for an unregistered code (typed refusal, never a default).
constexpr std::optional<core::platform::Uuid> CatalogFilespaceRoleUuid(core::platform::u64 code) noexcept {
  for (const auto& i : kCatalogFilespaceRoleIdentities) if (i.code == code) return i.uuid;
  return std::nullopt;
}
constexpr std::optional<core::platform::Uuid> CatalogFilespaceStateUuid(core::platform::u64 code) noexcept {
  for (const auto& i : kCatalogFilespaceStateIdentities) if (i.code == code) return i.uuid;
  return std::nullopt;
}
// fixed UUID -> code; nullopt for a UUID that names no registered code.
constexpr std::optional<core::platform::u16> CatalogFilespaceRoleCode(const core::platform::Uuid& id) noexcept {
  for (const auto& i : kCatalogFilespaceRoleIdentities) if (i.uuid == id) return i.code;
  return std::nullopt;
}
constexpr std::optional<core::platform::u16> CatalogFilespaceStateCode(const core::platform::Uuid& id) noexcept {
  for (const auto& i : kCatalogFilespaceStateIdentities) if (i.uuid == id) return i.code;
  return std::nullopt;
}
}  // namespace scratchbird::core::catalog
