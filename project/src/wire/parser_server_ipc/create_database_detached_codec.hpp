// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_CREATE_DETACHED_SBPS_WIRE (owner 2026-12-20, item 1: carry plan-names + detached create over SBPS IPC). The two
// SBPS request/response pairs a parser uses to ask a running server to create a NEW standalone database file (the server writes it,
// closes it and never opens it: SB_CREATE_DETACHED_FILE_NOT_OPENED_BY_CREATOR). They are request types of their own, NOT an SBLR
// opcode and NOT a statement in the session's transaction (the session-statement form, SBLR_LIFECYCLE_CREATE_DATABASE on messages
// 420/421, stays refused: Q125/Q132). Header-only, standard library only: the server (ipc_server.cpp) and the parser's SBPS client
// (parser_server_client.cpp) share these exact layouts and identities.
//   746 / 7759  create_plan_names_request_v1     the create request below; the server returns the engine's planned names; no file
//   747 / 7760  create_plan_names_result_v1      the planned names below
//   748 / 7761  create_database_detached_request_v1  the same request; the server writes and closes the file
//   749 / 7762  create_database_detached_result_v1   the new database's UUID and the path written
// Refusals travel as SBPS error frames with codes and class tokens only (never a name, a path or a credential).
// All integers little-endian; strings are u32 length + bytes; every layout is exact (no trailing byte is accepted).
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace scratchbird::parser::ipc::create_detached {

constexpr std::uint16_t kPlanNamesRequest = 746;
constexpr std::uint16_t kPlanNamesResult = 747;
constexpr std::uint16_t kCreateRequest = 748;
constexpr std::uint16_t kCreateResult = 749;
constexpr std::uint32_t kSchemaPlanNamesRequestV1 = 7759;
constexpr std::uint32_t kSchemaPlanNamesResultV1 = 7760;
constexpr std::uint32_t kSchemaCreateRequestV1 = 7761;
constexpr std::uint32_t kSchemaCreateResultV1 = 7762;

constexpr std::array<std::uint8_t, 4> kRequestMagic{'S', 'B', 'C', 'D'};
constexpr std::array<std::uint8_t, 4> kNamesMagic{'S', 'B', 'C', 'N'};
constexpr std::array<std::uint8_t, 4> kResultMagic{'S', 'B', 'C', 'R'};
constexpr std::uint16_t kVersion = 1;
constexpr std::uint32_t kMaxPathBytes = 4096;
constexpr std::uint32_t kMaxNameBytes = 4096;
constexpr std::uint32_t kMaxFingerprintBytes = 4096;
constexpr std::uint32_t kMaxPlannedNames = 4096;

using Id = std::array<std::uint8_t, 16>;

struct Request {
  std::string target_path;  // the new file's path (data); the server refuses a relative one
  std::string database_name;
  Id database_language{};   // a catalog_language constant
  std::uint32_t page_size_bytes = 0;
  std::uint64_t total_pages = 0;
  std::string bootstrap_principal_name;
  std::string bootstrap_credential_fingerprint;  // the verifier the PARSER derived; the password never crosses the wire
  std::string internal_service_principal_name;
};
struct PlannedName {
  Id object{}, scope{}, language{};
  std::uint16_t object_kind = 0;
  std::string name;
  bool was_quoted = false;
  std::uint8_t quote_style = 0, name_class = 1, origin = 0;
};
struct CreateResult {
  Id database_uuid{};
  std::string path;
};

namespace detail {
inline void PutU16(std::vector<std::uint8_t>* out, std::uint16_t v) {
  out->push_back(static_cast<std::uint8_t>(v));
  out->push_back(static_cast<std::uint8_t>(v >> 8));
}
inline void PutU32(std::vector<std::uint8_t>* out, std::uint32_t v) {
  for (int i = 0; i < 4; ++i) out->push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
inline void PutU64(std::vector<std::uint8_t>* out, std::uint64_t v) {
  for (int i = 0; i < 8; ++i) out->push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
inline void PutBytes(std::vector<std::uint8_t>* out, const std::uint8_t* p, std::size_t n) { out->insert(out->end(), p, p + n); }
inline void PutString(std::vector<std::uint8_t>* out, const std::string& s) {
  PutU32(out, static_cast<std::uint32_t>(s.size()));
  PutBytes(out, reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
}
struct Reader {
  std::span<const std::uint8_t> in;
  std::size_t at = 0;
  bool ok = true;
  bool Need(std::size_t n) {
    if (!ok || in.size() - at < n) ok = false;
    return ok;
  }
  std::uint16_t U16() {
    if (!Need(2)) return 0;
    const auto v = static_cast<std::uint16_t>(in[at] | (in[at + 1] << 8));
    at += 2;
    return v;
  }
  std::uint32_t U32() {
    if (!Need(4)) return 0;
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<std::uint32_t>(in[at + i]) << (8 * i);
    at += 4;
    return v;
  }
  std::uint64_t U64() {
    if (!Need(8)) return 0;
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(in[at + i]) << (8 * i);
    at += 8;
    return v;
  }
  std::uint8_t U8() {
    if (!Need(1)) return 0;
    return in[at++];
  }
  void Bytes(std::uint8_t* out, std::size_t n) {
    if (!Need(n)) return;
    for (std::size_t i = 0; i < n; ++i) out[i] = in[at + i];
    at += n;
  }
  std::string String(std::uint32_t max) {
    const auto n = U32();
    if (!ok || n > max || !Need(n)) {
      ok = false;
      return {};
    }
    std::string s(reinterpret_cast<const char*>(in.data() + at), n);
    at += n;
    return s;
  }
  bool Magic(const std::array<std::uint8_t, 4>& m) {
    if (!Need(4)) return false;
    for (int i = 0; i < 4; ++i)
      if (in[at + i] != m[i]) ok = false;
    at += 4;
    if (U16() != kVersion) ok = false;
    return ok;
  }
  bool Done() const { return ok && at == in.size(); }
};
}  // namespace detail

inline std::vector<std::uint8_t> EncodeRequest(const Request& r) {
  std::vector<std::uint8_t> out;
  detail::PutBytes(&out, kRequestMagic.data(), 4);
  detail::PutU16(&out, kVersion);
  detail::PutU32(&out, r.page_size_bytes);
  detail::PutU64(&out, r.total_pages);
  detail::PutBytes(&out, r.database_language.data(), 16);
  detail::PutString(&out, r.target_path);
  detail::PutString(&out, r.database_name);
  detail::PutString(&out, r.bootstrap_principal_name);
  detail::PutString(&out, r.bootstrap_credential_fingerprint);
  detail::PutString(&out, r.internal_service_principal_name);
  return out;
}
inline bool DecodeRequest(std::span<const std::uint8_t> in, Request* r) {
  detail::Reader rd{in};
  if (!rd.Magic(kRequestMagic)) return false;
  r->page_size_bytes = rd.U32();
  r->total_pages = rd.U64();
  rd.Bytes(r->database_language.data(), 16);
  r->target_path = rd.String(kMaxPathBytes);
  r->database_name = rd.String(kMaxNameBytes);
  r->bootstrap_principal_name = rd.String(kMaxNameBytes);
  r->bootstrap_credential_fingerprint = rd.String(kMaxFingerprintBytes);
  r->internal_service_principal_name = rd.String(kMaxNameBytes);
  return rd.Done();
}

inline std::vector<std::uint8_t> EncodePlannedNames(const std::vector<PlannedName>& names) {
  std::vector<std::uint8_t> out;
  detail::PutBytes(&out, kNamesMagic.data(), 4);
  detail::PutU16(&out, kVersion);
  detail::PutU32(&out, static_cast<std::uint32_t>(names.size()));
  for (const auto& n : names) {
    detail::PutBytes(&out, n.object.data(), 16);
    detail::PutBytes(&out, n.scope.data(), 16);
    detail::PutBytes(&out, n.language.data(), 16);
    detail::PutU16(&out, n.object_kind);
    out.push_back(n.was_quoted ? 1 : 0);
    out.push_back(n.quote_style);
    out.push_back(n.name_class);
    out.push_back(n.origin);
    detail::PutString(&out, n.name);
  }
  return out;
}
inline bool DecodePlannedNames(std::span<const std::uint8_t> in, std::vector<PlannedName>* names) {
  detail::Reader rd{in};
  if (!rd.Magic(kNamesMagic)) return false;
  const auto count = rd.U32();
  if (!rd.ok || count > kMaxPlannedNames) return false;
  names->clear();
  for (std::uint32_t i = 0; i < count && rd.ok; ++i) {
    PlannedName n;
    rd.Bytes(n.object.data(), 16);
    rd.Bytes(n.scope.data(), 16);
    rd.Bytes(n.language.data(), 16);
    n.object_kind = rd.U16();
    const auto quoted = rd.U8();
    if (quoted > 1) return false;
    n.was_quoted = quoted == 1;
    n.quote_style = rd.U8();
    n.name_class = rd.U8();
    n.origin = rd.U8();
    n.name = rd.String(kMaxNameBytes);
    names->push_back(std::move(n));
  }
  return rd.Done();
}

inline std::vector<std::uint8_t> EncodeCreateResult(const CreateResult& r) {
  std::vector<std::uint8_t> out;
  detail::PutBytes(&out, kResultMagic.data(), 4);
  detail::PutU16(&out, kVersion);
  detail::PutBytes(&out, r.database_uuid.data(), 16);
  detail::PutString(&out, r.path);
  return out;
}
inline bool DecodeCreateResult(std::span<const std::uint8_t> in, CreateResult* r) {
  detail::Reader rd{in};
  if (!rd.Magic(kResultMagic)) return false;
  rd.Bytes(r->database_uuid.data(), 16);
  r->path = rd.String(kMaxPathBytes);
  return rd.Done();
}

}  // namespace scratchbird::parser::ipc::create_detached
