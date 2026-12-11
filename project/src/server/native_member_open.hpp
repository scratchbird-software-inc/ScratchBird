// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
#include "database_ownership.hpp"
#include "engine/internal_api/catalog/native_catalog_filespace_verification.hpp"
#include "native_catalog_visibility_lease_reader.hpp"
#include "native_fixed_root_memory_lease.hpp"
#include "native_locator_resolver.hpp"
#include "native_open_plan_generations.hpp"
#include "process_crypto_owner.hpp"
#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace scratchbird::server {
// SEARCH_KEY: SB_FILESPACE_MEMBER_OPEN (filespace catalog P3; owner decisions 2026-12-06 Q23-Q25, Q4/Q36/Q37). Stage 2 of a multi-slot open: every member the
// plan says must be opened is resolved (locator row bytes -> path, inside the root file's directory by default), checked for duplicate files BEFORE any lock,
// opened with its OWN exclusive native ownership (flock on its descriptor; one owner process per member, like the root), and verified against its directory
// slot (identity exact: database, filespace, profile, page size; capacity floor; file length). Read-only: nothing is written, no file is created. A refusal
// is a MESSAGE VECTOR: one distinct code per cause, UUID fields as raw 16-byte values, numbers as values. The result's `supplied` devices are handed to the
// full adoption; `unsupplied` is the exact complement (directory slots this open does not supply).
// SEARCH_KEY: SB_FILESPACE_PLAN_READ (filespace catalog P3). The PRE-ADOPTION read of the directory and the filespace catalog rows (kind filespace, relation
// role 1: manifests and locator rows) from the ROOT alone: a read-only duplicate of the descriptor the caller's ownership already holds (OpenServed, no new
// lock, no new open of the path), a fixed-root lease over that one device (a directory record without a device is data), and the committed-visibility reader.
// It runs BEFORE any adoption: a process adopts a database once, so the plan cannot come from an adopted-and-closed runtime. Writes nothing.
struct NativeFilespacePlanResult {
  bool ok = false;
  std::string error;                                             // which step failed (data)
  int source_error = 0;
  std::vector<storage::page::NativeFilespaceDirectoryRecord> directory;
  engine::internal_api::FilespacePlan plan;
  std::uint64_t source_generation = 0, root_set_generation = 0;  // the root's page-zero generations the read was made at
  // SB_FILESPACE_OPEN_PLAN_GENERATIONS (step 1): every generation the plan was built from (page zero, root set, the catalog root page, the directory chain and
  // its records, the TIP counters); compared after the adoption (native_open_plan_generations.hpp).
  NativeOpenPlanGenerations generations;
  std::uint64_t directory_root_page = 0;  // where the kind-5 root (the directory) is, for a test seam that edits a slot in place
};
NativeFilespacePlanResult ReadFilespacePlanPreAdoption(ServerProcessCryptoOwner& crypto,const std::shared_ptr<DatabaseOwnershipLock>& ownership,
    const std::string& root_path,const core::platform::Uuid& database,const core::platform::Uuid& root_filespace,std::uint32_t root_page_size,
    const storage::database::NativeFixedRootMemoryLimits& limits,const storage::database::NativeCatalogRelationMemoryLimits& catalog_limits,
    std::span<const core::platform::Uuid> accepted) noexcept;
struct MemberRefusal {
  std::string code;
  std::vector<std::pair<std::string,std::string>> fields;                       // values (numbers, enum names), never names of objects
  std::vector<std::pair<std::string,std::array<unsigned char,16>>> uuid_fields;  // UUIDs as 16 bytes
};
struct MemberStamp {  // what a member's own page zero says (informational, Q2)
  core::platform::Uuid filespace_uuid;
  unsigned stamped_role = 0, stamped_state = 0;
  std::uint64_t page_zero_total_pages = 0, file_bytes = 0;
};
// SB_FILESPACE_MEMBER_OPEN_ONE (P4b): one member, shared by the open and the live admission. `seen` = files already opened (device, inode, member).
struct MemberSeen {std::uint64_t device=0,inode=0;core::platform::Uuid member;};
struct MemberOpenResult {
  bool ok = false;
  MemberRefusal refusal;
  std::vector<std::unique_ptr<storage::disk::FileDevice>> devices;  // secondary devices, in the order of `supplied`
  std::vector<core::platform::Uuid> supplied;                       // secondary members supplied (root excluded)
  std::vector<core::platform::Uuid> unsupplied;                     // every directory slot not supplied (root excluded)
  std::vector<MemberStamp> stamps;                                  // per supplied member
  std::vector<std::pair<std::uint32_t,std::uint64_t>> sizes;        // (own page size, declared total pages) per supplied member: the memory budgets sum these
  std::vector<MemberSeen> seen;  // NEW (P4b): every file this open opened (the root first), kept so a live admission refuses a duplicate file the same way
};
enum class OneMemberOpenCause : std::uint8_t {none,locator,missing,ownership,open_failed,identity};
struct OneMemberOpenResult {
  bool ok=false;
  OneMemberOpenCause cause=OneMemberOpenCause::none;  // the class of the refusal (admission maps it to its deferred / member_changed outcome)
  int os_error=0;
  MemberRefusal refusal;
  std::unique_ptr<storage::disk::FileDevice> device;  // opened on the calling thread, flock held
  MemberStamp stamp;
  std::pair<std::uint32_t,std::uint64_t> size{0,0};    // (own page size, page-zero total pages)
};
OneMemberOpenResult OpenOneFilespaceMember(const std::string& root_path,const core::platform::Uuid& database,
                                           const engine::internal_api::FilespaceMemberOutcome& member,const storage::database::LocatorPolicy& policy,
                                           std::vector<MemberSeen>& seen);
MemberOpenResult OpenFilespaceMembers(const std::string& root_path,const core::platform::Uuid& database,const NativeFilespacePlanResult& plan,
                                      const storage::database::LocatorPolicy& policy) noexcept;
// The refusal a plan carries (acknowledgement, class, locator row, root state), as a vector. nullopt = the plan has none.
bool PlanRefusal(const NativeFilespacePlanResult& plan,MemberRefusal& out) noexcept;
const char* ReconcileClassOpenCode(engine::internal_api::FilespaceReconcileClass c) noexcept;
}  // namespace scratchbird::server
