// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "native_filespace_add_request.hpp"

#include <cstring>

namespace scratchbird::storage::database {
namespace {
constexpr std::array<std::uint8_t, 8> kMagic{'S', 'B', 'F', 'S', 'O', 'R', '0', '2'};
constexpr std::uint16_t kVersion = 2;

void Put16(std::vector<std::uint8_t>& out, std::uint16_t v) { for (int i = 0; i < 2; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i))); }
void Put32(std::vector<std::uint8_t>& out, std::uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i))); }
void Put64(std::vector<std::uint8_t>& out, std::uint64_t v) { for (int i = 0; i < 8; ++i) out.push_back(static_cast<std::uint8_t>(v >> (8 * i))); }
void PutUuid(std::vector<std::uint8_t>& out, const core::platform::Uuid& u) { for (const auto b : u.bytes) out.push_back(static_cast<std::uint8_t>(b)); }
void PutBytes(std::vector<std::uint8_t>& out, const std::vector<std::uint8_t>& b) {
  Put32(out, static_cast<std::uint32_t>(b.size()));
  out.insert(out.end(), b.begin(), b.end());
}

struct Reader {
  std::span<const std::uint8_t> in;
  std::size_t at = 0;
  bool ok = true;
  bool Need(std::size_t n) {
    if (!ok || in.size() - at < n) ok = false;
    return ok;
  }
  std::uint64_t Get(int bytes) {
    if (!Need(static_cast<std::size_t>(bytes))) return 0;
    std::uint64_t v = 0;
    for (int i = 0; i < bytes; ++i) v |= static_cast<std::uint64_t>(in[at + static_cast<std::size_t>(i)]) << (8 * i);
    at += static_cast<std::size_t>(bytes);
    return v;
  }
  core::platform::Uuid GetUuid() {
    core::platform::Uuid u{};
    if (!Need(16)) return u;
    for (std::size_t i = 0; i < 16; ++i) u.bytes[i] = static_cast<core::platform::byte>(in[at + i]);
    at += 16;
    return u;
  }
  std::vector<std::uint8_t> GetBytes(std::size_t limit) {
    const auto n = static_cast<std::size_t>(Get(4));
    if (!ok || n > limit || !Need(n)) { ok = false; return {}; }
    std::vector<std::uint8_t> out(in.begin() + static_cast<std::ptrdiff_t>(at), in.begin() + static_cast<std::ptrdiff_t>(at + n));
    at += n;
    return out;
  }
};
bool V7(const core::platform::Uuid& u) noexcept { return core::uuid::IsEngineIdentityUuid(u); }
}  // namespace

std::vector<std::uint8_t> EncodeFilespaceAddRequest(const FilespaceAddRequest& r) {
  std::vector<std::uint8_t> out(kMagic.begin(), kMagic.end());
  Put16(out, kVersion);
  PutUuid(out, r.request_uuid);
  PutUuid(out, r.database_uuid);
  PutUuid(out, r.page_size_profile_uuid);
  Put16(out, r.role);
  Put64(out, r.initial_pages);
  Put64(out, r.initial_bytes);
  Put16(out, r.locator_kind);
  PutBytes(out, r.locator_bytes);
  Put32(out, static_cast<std::uint32_t>(r.names.size()));
  for (const auto& n : r.names) {
    PutUuid(out, n.language_uuid);
    PutBytes(out, n.name);
  }
  PutUuid(out, r.policy_attachment_uuid);
  PutUuid(out, r.shadow_of_uuid);
  Put32(out, r.flags);
  return out;
}

std::optional<FilespaceAddRequest> DecodeFilespaceAddRequest(std::span<const std::uint8_t> in) noexcept {
  try {
    Reader rd{in};
    if (!rd.Need(kMagic.size()) || std::memcmp(in.data(), kMagic.data(), kMagic.size()) != 0) return std::nullopt;
    rd.at = kMagic.size();
    if (rd.Get(2) != kVersion) return std::nullopt;
    FilespaceAddRequest r;
    r.request_uuid = rd.GetUuid();
    r.database_uuid = rd.GetUuid();
    r.page_size_profile_uuid = rd.GetUuid();
    r.role = static_cast<std::uint16_t>(rd.Get(2));
    r.initial_pages = rd.Get(8);
    r.initial_bytes = rd.Get(8);
    r.locator_kind = static_cast<std::uint16_t>(rd.Get(2));
    r.locator_bytes = rd.GetBytes(kFilespaceAddMaxLocatorBytes);
    const auto count = rd.Get(4);
    if (!rd.ok || count > kFilespaceAddMaxNames) return std::nullopt;
    for (std::uint64_t i = 0; i < count; ++i) {
      FilespaceAddName n;
      n.language_uuid = rd.GetUuid();
      n.name = rd.GetBytes(kFilespaceAddMaxNameBytes);
      r.names.push_back(std::move(n));
    }
    r.policy_attachment_uuid = rd.GetUuid();
    r.shadow_of_uuid = rd.GetUuid();
    r.flags = static_cast<std::uint32_t>(rd.Get(4));
    if (!rd.ok || rd.at != in.size()) return std::nullopt;
    return r;
  } catch (...) {
    return std::nullopt;
  }
}

FilespaceAddCode CheckFilespaceAddRequestShape(const FilespaceAddRequest& r, const core::platform::Uuid& database_uuid) noexcept {
  using C = FilespaceAddCode;
  if (!V7(r.request_uuid) || !V7(r.database_uuid) || r.page_size_profile_uuid.is_nil() || r.flags != 0) return C::request_invalid;
  if (r.database_uuid != database_uuid) return C::request_invalid;
  if (!r.shadow_of_uuid.is_nil()) return C::role_invalid_for_add;  // a shadow operand on a data role (A3 r): shadows are SHADOW_ADD
  if (!IsFilespaceRoleAllowedForAdd(r.role)) return C::role_invalid_for_add;
  if (r.locator_kind < 1 || r.locator_kind > 3) return C::locator_kind_unsupported;
  if (r.locator_bytes.empty() || r.locator_bytes.size() > kFilespaceAddMaxLocatorBytes) return C::request_invalid;
  if (r.names.size() > kFilespaceAddMaxNames) return C::request_invalid;
  if (r.names.empty()) return C::name_required;  // NEW (batch 2): OLD accepted an unnamed ADD, which would commit an object the open refuses
  // OLD: V7(language_uuid). NEW (batch 2): a language identity is a catalog CONSTANT (SB_CATALOG_LANGUAGE_CONSTANTS), not a minted UUIDv7: non-nil only here;
  // the catalog writer checks the constant.
  for (const auto& n : r.names)
    if (n.language_uuid.is_nil() || n.name.size() > kFilespaceAddMaxNameBytes) return C::request_invalid;
  if (!r.initial_pages && !r.initial_bytes) return C::initial_size_invalid;
  return C::none;
}

}  // namespace scratchbird::storage::database
