// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_FILESPACE_ADD_REQUEST_V2 (filespace catalog P4a, owner 2026-12-10: careful write in ONE snapshot transaction).
// The typed request of ADD FILESPACE (`filespace_operation_request.v2`) and the FILESPACE.* result codes. The request carries NO text identifier: every
// identity is a binary UUID; the locator bytes and the names are DATA (a name is (language UUID, bytes), stored as given; folding/comparison are parser rules).
// The engine mints the filespace UUID and returns it. The result is a MESSAGE VECTOR (code + UUIDs + numbers); the parser renders any text.
// Codes are code constants; their registry rows with UUIDs wait for the owner's UUID allocation convention (recorded, not invented here).
#include "uuid.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace scratchbird::storage::database {

// One code per cause (owner rule: specific error codes). Stable numeric values: append only.
enum class FilespaceAddCode : std::uint16_t {
  none = 0,
  // admission (before any effect)
  request_invalid = 1,
  request_retry_conflict = 2,
  page_profile_unsupported = 3,
  page_size_immutable = 4,
  role_invalid_for_add = 5,
  locator_kind_unsupported = 6,
  locator_policy_refused = 7,
  locator_in_use = 8,
  locator_unresolvable = 9,
  name_conflict = 10,
  operation_in_progress = 11,
  count_exceeded = 12,
  initial_size_invalid = 13,
  permission_denied = 14,
  not_found = 15,
  // physical
  create_file_failed = 16,
  ownership_denied = 17,
  reservation_failed = 18,
  format_failed = 19,
  verify_failed = 20,
  directory_full = 21,
  // run
  commit_failed = 22,
  cancelled = 23,
  evidence_append_failed = 24,
  operation_not_built = 25,
  transaction_ended_by_policy = 26,
  catalog_write_failed = 27,
  directory_write_failed = 28,
  database_unavailable = 29,
  name_required = 30,  // NEW (batch 2): an ADD with no name (every object is named; an unnamed definition is refused by the open's name verification)
  // outcomes
  add_completed = 64,
  orphan_reclaimed = 65,
  orphan_retained = 66,
};
constexpr std::string_view FilespaceAddCodeName(FilespaceAddCode c) noexcept {
  switch (c) {
    case FilespaceAddCode::none: return "";
    case FilespaceAddCode::request_invalid: return "FILESPACE.REQUEST_INVALID";
    case FilespaceAddCode::request_retry_conflict: return "FILESPACE.REQUEST_RETRY_CONFLICT";
    case FilespaceAddCode::page_profile_unsupported: return "FILESPACE.PAGE_PROFILE_UNSUPPORTED";
    case FilespaceAddCode::page_size_immutable: return "FILESPACE.PAGE_SIZE_IMMUTABLE";
    case FilespaceAddCode::role_invalid_for_add: return "FILESPACE.ROLE_INVALID_FOR_ADD";
    case FilespaceAddCode::locator_kind_unsupported: return "FILESPACE.LOCATOR_KIND_UNSUPPORTED";
    case FilespaceAddCode::locator_policy_refused: return "FILESPACE.LOCATOR_POLICY_REFUSED";
    case FilespaceAddCode::locator_in_use: return "FILESPACE.LOCATOR_IN_USE";
    case FilespaceAddCode::locator_unresolvable: return "FILESPACE.LOCATOR_UNRESOLVABLE";
    case FilespaceAddCode::name_conflict: return "FILESPACE.NAME_CONFLICT";
    case FilespaceAddCode::operation_in_progress: return "FILESPACE.OPERATION_IN_PROGRESS";
    case FilespaceAddCode::count_exceeded: return "FILESPACE.COUNT_EXCEEDED";
    case FilespaceAddCode::initial_size_invalid: return "FILESPACE.INITIAL_SIZE_INVALID";
    case FilespaceAddCode::permission_denied: return "FILESPACE.PERMISSION_DENIED";
    case FilespaceAddCode::not_found: return "FILESPACE.NOT_FOUND";
    case FilespaceAddCode::create_file_failed: return "FILESPACE.CREATE_FILE_FAILED";
    case FilespaceAddCode::ownership_denied: return "FILESPACE.OWNERSHIP_DENIED";
    case FilespaceAddCode::reservation_failed: return "FILESPACE.RESERVATION_FAILED";
    case FilespaceAddCode::format_failed: return "FILESPACE.FORMAT_FAILED";
    case FilespaceAddCode::verify_failed: return "FILESPACE.VERIFY_FAILED";
    case FilespaceAddCode::directory_full: return "FILESPACE.DIRECTORY_FULL";
    case FilespaceAddCode::commit_failed: return "FILESPACE.COMMIT_FAILED";
    case FilespaceAddCode::cancelled: return "FILESPACE.CANCELLED";
    case FilespaceAddCode::evidence_append_failed: return "FILESPACE.EVIDENCE_APPEND_FAILED";
    case FilespaceAddCode::operation_not_built: return "FILESPACE.OPERATION_NOT_BUILT";
    case FilespaceAddCode::transaction_ended_by_policy: return "FILESPACE.ADD_TRANSACTION_ENDED_BY_POLICY";
    case FilespaceAddCode::catalog_write_failed: return "FILESPACE.CATALOG_WRITE_FAILED";
    case FilespaceAddCode::directory_write_failed: return "FILESPACE.DIRECTORY_WRITE_FAILED";
    case FilespaceAddCode::database_unavailable: return "FILESPACE.DATABASE_UNAVAILABLE";
    case FilespaceAddCode::name_required: return "FILESPACE.NAME_REQUIRED";
    case FilespaceAddCode::add_completed: return "FILESPACE.ADD_COMPLETED";
    case FilespaceAddCode::orphan_reclaimed: return "FILESPACE.ORPHAN_RECLAIMED";
    case FilespaceAddCode::orphan_retained: return "FILESPACE.ORPHAN_RETAINED";
  }
  return "FILESPACE.UNKNOWN";
}
// Every code above, in declaration order (the distinctness test walks it).
inline constexpr std::array<FilespaceAddCode, 33> kAllFilespaceAddCodes{
    FilespaceAddCode::request_invalid, FilespaceAddCode::request_retry_conflict, FilespaceAddCode::page_profile_unsupported,
    FilespaceAddCode::page_size_immutable, FilespaceAddCode::role_invalid_for_add, FilespaceAddCode::locator_kind_unsupported,
    FilespaceAddCode::locator_policy_refused, FilespaceAddCode::locator_in_use, FilespaceAddCode::locator_unresolvable,
    FilespaceAddCode::name_conflict, FilespaceAddCode::operation_in_progress, FilespaceAddCode::count_exceeded,
    FilespaceAddCode::initial_size_invalid, FilespaceAddCode::permission_denied, FilespaceAddCode::not_found,
    FilespaceAddCode::create_file_failed, FilespaceAddCode::ownership_denied, FilespaceAddCode::reservation_failed,
    FilespaceAddCode::format_failed, FilespaceAddCode::verify_failed, FilespaceAddCode::directory_full, FilespaceAddCode::commit_failed,
    FilespaceAddCode::cancelled, FilespaceAddCode::evidence_append_failed, FilespaceAddCode::operation_not_built,
    FilespaceAddCode::transaction_ended_by_policy, FilespaceAddCode::catalog_write_failed, FilespaceAddCode::directory_write_failed,
    FilespaceAddCode::database_unavailable, FilespaceAddCode::name_required, FilespaceAddCode::add_completed, FilespaceAddCode::orphan_reclaimed,
    FilespaceAddCode::orphan_retained};

// Sub-causes carried as DATA beside a code (never a second code for the same cause).
enum class FilespaceAddCause : std::uint16_t {
  none = 0,
  locator_bound = 1,          // LOCATOR_IN_USE: a committed non-dropped filespace's locator names the path
  locator_foreign_file = 2,   // LOCATOR_IN_USE: a non-empty file that is not provably ours
  locator_unproven_file = 3,  // LOCATOR_IN_USE: a file whose identity stamp is torn (owner Q5)
  device_full = 4, quota_exceeded = 5, reservation_unsupported = 6,
  forced_rollback = 7, forced_commit = 8, transaction_unknown = 9,
};

// The roles an ADD may create (owner Q-answers; design 2.3): 5..13. 2 and 15 only through SHADOW_ADD (not built); 1, 3, 4, 14 never.
constexpr bool IsFilespaceRoleAllowedForAdd(std::uint16_t role) noexcept { return role >= 5 && role <= 13; }

struct FilespaceAddName {
  core::platform::Uuid language_uuid;
  std::vector<std::uint8_t> name;  // DATA, stored as given
};
struct FilespaceAddRequest {
  core::platform::Uuid request_uuid;            // the idempotency key (a committed request with this UUID is replayed)
  core::platform::Uuid database_uuid;           // must be the serving database
  core::platform::Uuid page_size_profile_uuid;  // the member's OWN page-size profile (explicit; owner: ADD requires an explicit page size)
  std::uint16_t role = 0;
  std::uint64_t initial_pages = 0;              // 0: from initial_bytes
  std::uint64_t initial_bytes = 0;              // ceil(bytes / page size) when initial_pages is 0
  std::uint16_t locator_kind = 0;               // 1 relative to the root file's directory, 2 absolute, 3 block device
  std::vector<std::uint8_t> locator_bytes;      // DATA
  std::vector<FilespaceAddName> names;
  core::platform::Uuid policy_attachment_uuid;  // nil = none
  core::platform::Uuid shadow_of_uuid;          // must be nil for an ADD (shadows are SHADOW_ADD)
  std::uint32_t flags = 0;                      // must be 0 (no flag is defined)
  bool operator==(const FilespaceAddRequest&) const = default;
};
inline bool operator==(const FilespaceAddName& a, const FilespaceAddName& b) noexcept {
  return a.language_uuid == b.language_uuid && a.name == b.name;
}

// The message vector of an ADD: what the caller (and the parser) receives.
// OLD (P4a): { none = 0, at_next_open = 1 } (every ADD was admitted by the next open).
// NEW (P4b, SB_FILESPACE_LIVE_ADMISSION): `live` = the committed member serves in THIS process from the ADD's own step. The ADD's commit is the
// authority: a member that could not be admitted live is still committed and the next open admits it; the value says WHY it was deferred (one value per
// cause, `admission_detail` carries the sub-enum value as data). `at_next_open` stays for a caller that states no cause (none is emitted by P4b).
// Stable numeric values: append only.
enum class FilespaceAdmission : std::uint16_t {
  none = 0,
  at_next_open = 1,
  live = 2,
  deferred_member_ownership_denied = 16,  // the member file's exclusive native ownership (flock) was held by another owner
  deferred_member_open_failed = 17,       // the member file could not be resolved or opened (admission_detail: errno, os_error)
  deferred_budget_refused = 18,           // the grown cohort's memory budget is not computable (admission_detail: OpenBudgetError)
                                          // NEW (P5a, owner rule: one code per cause): never the ceiling; an over-ceiling cohort is deferred_budget_ceiling (25)
  deferred_memory_refused = 19,           // the governed memory did not admit the grown workspaces
  deferred_cohort_capacity = 20,          // the writer cohort's device table has no room for one more member
  deferred_cohort_refused = 21,           // the writer refused to stage the member (admission_detail: CohortSupplyError)
  deferred_cohort_verify_refused = 22,    // the fixed-root read over the candidate cohort refused (admission_detail: NativeOwnedSourceError)
  deferred_member_chain_refused = 23,     // the member's allocation chain did not read (admission_detail: NativeAllocationLeaseError)
  deferred_not_supplied_at_replay = 24,   // a replayed ADD whose member this process does not supply: no retry (owner Q4), the next open admits it
  // NEW (filespace catalog P5a, Q-P5a-3 = a): over the ceiling. OLD meaning (round 1): the grown cohort's governed bytes exceed the page-buffer pool
  // limit. NEW meaning (P5a-1, SB_OPEN_STAGE_MODEL): the admission's own native-storage need (the grown credential workspace + the member chain's grant +
  // the reader when not held) exceeds the process's headroom, checked before the first grant. admission_detail: OpenBudgetError::ceiling_exceeded (4);
  // the two figures in admission_requested_bytes / admission_available_bytes.
  deferred_budget_ceiling = 25,
};
constexpr std::string_view FilespaceAdmissionName(FilespaceAdmission a) noexcept {
  switch (a) {
    case FilespaceAdmission::none: return "";
    case FilespaceAdmission::at_next_open: return "FILESPACE.ADMISSION_AT_NEXT_OPEN";
    case FilespaceAdmission::live: return "FILESPACE.ADMISSION_LIVE";
    case FilespaceAdmission::deferred_member_ownership_denied: return "FILESPACE.ADMISSION_DEFERRED_MEMBER_OWNERSHIP_DENIED";
    case FilespaceAdmission::deferred_member_open_failed: return "FILESPACE.ADMISSION_DEFERRED_MEMBER_OPEN_FAILED";
    case FilespaceAdmission::deferred_budget_refused: return "FILESPACE.ADMISSION_DEFERRED_BUDGET_REFUSED";
    case FilespaceAdmission::deferred_memory_refused: return "FILESPACE.ADMISSION_DEFERRED_MEMORY_REFUSED";
    case FilespaceAdmission::deferred_cohort_capacity: return "FILESPACE.ADMISSION_DEFERRED_COHORT_CAPACITY";
    case FilespaceAdmission::deferred_cohort_refused: return "FILESPACE.ADMISSION_DEFERRED_COHORT_REFUSED";
    case FilespaceAdmission::deferred_cohort_verify_refused: return "FILESPACE.ADMISSION_DEFERRED_COHORT_VERIFY_REFUSED";
    case FilespaceAdmission::deferred_member_chain_refused: return "FILESPACE.ADMISSION_DEFERRED_MEMBER_CHAIN_REFUSED";
    case FilespaceAdmission::deferred_not_supplied_at_replay: return "FILESPACE.ADMISSION_DEFERRED_NOT_SUPPLIED_AT_REPLAY";
    case FilespaceAdmission::deferred_budget_ceiling: return "FILESPACE.ADMISSION_DEFERRED_BUDGET_CEILING";
  }
  return "FILESPACE.ADMISSION_UNKNOWN";
}
struct FilespaceAddResult {
  FilespaceAddCode code = FilespaceAddCode::request_invalid;
  FilespaceAddCause cause = FilespaceAddCause::none;
  core::platform::Uuid request_uuid, filespace_uuid, page_size_profile_uuid, transaction_uuid;
  std::uint16_t state = 0;  // the committed catalog state (1 online) when code == add_completed
  FilespaceAdmission admission = FilespaceAdmission::none;
  std::uint16_t admission_detail = 0;  // NEW (P4b): the deferral's sub-enum value as data (0 when live)
  // NEW (P5a-1, SB_OPEN_STAGE_MODEL): the live admission's native-storage need and the headroom it was checked against (0 when the check was not reached).
  std::uint64_t admission_requested_bytes = 0, admission_available_bytes = 0;
  std::uint64_t total_pages = 0;
  std::int32_t os_error = 0;        // errno as data where a system call refused
  std::uint16_t detail = 0;         // a sub-enum value as data (resolver error, writer error, chain code, ...)
  bool replayed = false;            // true: the outcome of an earlier COMMITTED request with this request UUID
  bool ok() const noexcept { return code == FilespaceAddCode::add_completed; }
};

// Binary encoding of the request (little-endian, magic "SBFSOR02", version 2). Bounded: at most 64 names, each at most 4096 bytes; locator at most 4096 bytes.
inline constexpr std::size_t kFilespaceAddMaxNames = 64, kFilespaceAddMaxNameBytes = 4096, kFilespaceAddMaxLocatorBytes = 4096;
std::vector<std::uint8_t> EncodeFilespaceAddRequest(const FilespaceAddRequest&);
std::optional<FilespaceAddRequest> DecodeFilespaceAddRequest(std::span<const std::uint8_t>) noexcept;

// Shape checks only (no I/O, no catalog): the request is refused with the first failing cause. `database_uuid` is the serving database's.
// Page-profile resolution, the locator policy and everything that reads state happen later, in the run.
FilespaceAddCode CheckFilespaceAddRequestShape(const FilespaceAddRequest&, const core::platform::Uuid& database_uuid) noexcept;

}  // namespace scratchbird::storage::database
