// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_NATIVE_PROOF_FIXTURE (see native_proof_fixture.hpp).

#include "native_proof_fixture.hpp"

#include "catalog_name_record_codec.hpp"
#include "catalog_record_codec.hpp"
#include "catalog_schema_definition.hpp"
#include "catalog_native_security_record.hpp"
#include "hash_digest.hpp"
#include "memory.hpp"
#include "memory_policy_config.hpp"
#include "native_catalog_visibility_lease_reader.hpp"
#include "native_fixed_root_memory_lease.hpp"
#include "server/config.hpp"
#include "server/engine_host.hpp"
#include "uuid.hpp"
#include "native_common_page_header.hpp"
#include "native_database_create_fixture.hpp"
#include "native_database_open_discovery.hpp"

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <stdexcept>
#include <system_error>

namespace scratchbird::tests {
namespace {
namespace fs = std::filesystem;
namespace d = scratchbird::storage::disk;
namespace p = scratchbird::core::platform;

constexpr std::uint16_t Le16(const p::byte* at) { return static_cast<std::uint16_t>(at[0] | (at[1] << 8)); }
constexpr std::uint32_t Le32(const p::byte* at) {
  return static_cast<std::uint32_t>(at[0]) | (static_cast<std::uint32_t>(at[1]) << 8) |
         (static_cast<std::uint32_t>(at[2]) << 16) | (static_cast<std::uint32_t>(at[3]) << 24);
}

// pread of exactly `bytes` at `offset`; false if the file is shorter or unreadable.
bool ReadExact(const fs::path& path, std::uint64_t offset, std::vector<p::byte>& out, std::size_t bytes) {
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  out.assign(bytes, 0);
  std::size_t done = 0;
  while (done < bytes) {
    const ssize_t n = ::pread(fd, out.data() + done, bytes - done, static_cast<off_t>(offset + done));
    if (n <= 0) {
      ::close(fd);
      return false;
    }
    done += static_cast<std::size_t>(n);
  }
  ::close(fd);
  return true;
}

std::string Sha256OfFile(const fs::path& path, std::uint64_t* bytes_out) {
  std::vector<p::byte> bytes;
  {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    const off_t size = ::lseek(fd, 0, SEEK_END);
    ::close(fd);
    if (size < 0) return {};
    if (size > 0 && !ReadExact(path, 0, bytes, static_cast<std::size_t>(size))) return {};
  }
  if (bytes_out) *bytes_out = bytes.size();
  const auto digest = scratchbird::core::hash::ComputeSha256Digest(bytes.data(), bytes.size());
  return digest.ok() ? scratchbird::core::hash::HexLower(digest.digest) : std::string{};
}

std::string Hex(const p::Uuid& id) {
  static const char* digits = "0123456789abcdef";
  std::string out;
  for (const auto b : id.bytes) {
    out.push_back(digits[b >> 4]);
    out.push_back(digits[b & 15]);
  }
  return out;
}
}  // namespace

NativeProofFixture::NativeProofFixture(std::uint32_t page_size, std::string_view stem) : page_size_(page_size) {
  auto pattern = (fs::temp_directory_path() / ("sb-proof-" + std::string(stem) + "-" + std::to_string(page_size) + "-XXXXXX")).string();
  if (::mkdtemp(pattern.data()) == nullptr) throw std::runtime_error("cannot create the proof fixture directory under TMPDIR");
  directory_ = pattern;
  database_path_ = directory_ / "proof.sdb";
}

NativeProofFixture::~NativeProofFixture() {
  std::error_code ignored;
  if (!directory_.empty()) fs::remove_all(directory_, ignored);
}

ProofCreateOutcome NativeProofFixture::Create(std::uint64_t total_pages) {
  NativeFixtureCreateRequest request;
  request.path = database_path_;
  request.page_size = page_size_;
  request.database_name = "structure_proof";
  request.total_pages = total_pages;
  const auto made = CreateNativeFixtureDatabase(request);
  ProofCreateOutcome out;
  out.ok = made.ok;
  out.code = made.diagnostic_code;
  out.detail = made.diagnostic_detail;
  return out;
}

ProofOpenOutcome NativeProofFixture::Open() const {
  const auto found = storage::database::DiscoverNativeDatabaseAtPath(database_path_.string());
  ProofOpenOutcome out;
  out.ok = found.ok();
  out.code = found.code;
  out.detail = found.detail;
  out.page_zero = found.page_zero;
  return out;
}

ProofServeOutcome NativeProofFixture::ServeInNewProcess(const std::string& serving_bin) const { return ServeInNewProcess(serving_bin, std::string{}); }

ProofServeOutcome NativeProofFixture::ServeInNewProcess(const std::string& serving_bin, const std::string& variant) const {
  ProofServeOutcome out;
  const std::string command = "'" + serving_bin + "' serve '" + database_path_.string() + "'" + (variant.empty() ? std::string{} : " '" + variant + "'") + " 2>&1";
  std::FILE* pipe = ::popen(command.c_str(), "r");
  if (pipe == nullptr) return out;
  char chunk[4096];
  std::size_t got;
  while ((got = std::fread(chunk, 1, sizeof chunk, pipe)) > 0) out.all_output.append(chunk, got);
  const int status = ::pclose(pipe);
  out.exit_status = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
  out.first_line = out.all_output.substr(0, out.all_output.find('\n'));
  return out;
}

std::vector<ProofFileEntry> NativeProofFixture::Listing() const {
  std::vector<ProofFileEntry> entries;
  std::error_code error;
  for (const auto& entry : fs::directory_iterator(directory_, error)) {
    ProofFileEntry item;
    item.name = entry.path().filename().string();
    item.regular = entry.is_regular_file(error);
    if (item.regular) item.sha256 = Sha256OfFile(entry.path(), &item.bytes);
    entries.push_back(std::move(item));
  }
  std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
  return entries;
}

std::string NativeProofFixture::DigestOf(const fs::path& path) {
  std::uint64_t bytes = 0;
  const auto hex = Sha256OfFile(path, &bytes);
  return hex.empty() ? std::string{} : std::to_string(bytes) + ":" + hex;
}

std::string NativeProofFixture::DatabaseDigest() const { return DigestOf(database_path_); }

fs::path NativeProofFixture::CopyDatabaseTo(std::string_view file_name) const {
  const auto target = directory_ / std::string(file_name);
  fs::copy_file(database_path_, target, fs::copy_options::overwrite_existing);
  return target;
}

ProofFinding NativeProofFixture::AssertSingleFile() const {
  ProofFinding finding;
  const auto entries = Listing();
  std::string names;
  for (const auto& entry : entries) names += entry.name + ";";
  finding.Note("directory listing: " + names);
  std::size_t extra = 0;
  bool found_database = false;
  for (const auto& entry : entries) {
    if (entry.name == database_file_name()) {
      found_database = true;
      finding.Require(entry.regular, "the database entry is a regular file");
      finding.Require(entry.bytes != 0 && entry.bytes % page_size_ == 0,
                      "the file length (" + std::to_string(entry.bytes) + ") is a whole number of " + std::to_string(page_size_) + "-byte pages");
      continue;
    }
    const bool allowed = std::find(kAllowedExtraFiles.begin(), kAllowedExtraFiles.end(), entry.name) != kAllowedExtraFiles.end();
    if (!allowed) {
      ++extra;
      finding.Require(false, "a second file beside the database: " + entry.name + " (" + std::to_string(entry.bytes) + " bytes): the design is ONE file");
    }
  }
  finding.Require(found_database, "the database file exists");
  finding.Require(extra == 0, "no file other than the database file in the database directory");
  return finding;
}

ProofFinding NativeProofFixture::AssertDeclaredFiles(const std::map<std::string, DeclaredFile>& declared) const {
  ProofFinding finding;
  const auto entries = Listing();
  std::string names;
  for (const auto& entry : entries) names += entry.name + ";";
  finding.Note("directory listing: " + names);
  std::set<std::string> seen;
  for (const auto& entry : entries) {
    const auto at = declared.find(entry.name);
    if (at == declared.end()) {
      finding.Require(false, "a file the directory does not declare: " + entry.name + " (" + std::to_string(entry.bytes) + " bytes): no lock, tmp, rename artifact or .sb.* file may exist");
      continue;
    }
    seen.insert(entry.name);
    finding.Require(entry.regular, entry.name + " is a regular file");
    const auto& want = at->second;
    finding.Require(want.page_size != 0 && entry.bytes % want.page_size == 0 && entry.bytes >= want.total_pages * want.page_size,
                    entry.name + ": length " + std::to_string(entry.bytes) + " is a whole number of its OWN " + std::to_string(want.page_size) +
                        "-byte pages and at least " + std::to_string(want.total_pages) + " of them");
  }
  for (const auto& [name, want] : declared) {
    (void)want;
    finding.Require(seen.count(name) != 0, "the declared file " + name + " exists");
  }
  return finding;
}

ProofFinding NativeProofFixture::AssertHeaderRecord(const d::FilespacePageZero& zero, std::uint32_t expected_page_size) {
  ProofFinding finding;
  finding.Require(zero.bootstrap.page_size_bytes == expected_page_size,
                  "the page size recorded in the page-zero preamble is " + std::to_string(zero.bootstrap.page_size_bytes) +
                      ", expected " + std::to_string(expected_page_size));
  const auto* profile = d::FindCanonicalFilespacePageProfileForSize(expected_page_size);
  finding.Require(profile != nullptr && profile->uuid == zero.bootstrap.page_size_profile_uuid,
                  "the preamble's page_size_profile_uuid is the registry row for the size");
  finding.Require(zero.bootstrap.filespace_role == 1, "filespace 0 role is active_primary (1)");
  finding.Require(zero.bootstrap.lifecycle_state == 1, "filespace 0 lifecycle state is online (1)");
  finding.Require(zero.total_pages != 0, "total_pages is not zero");
  std::set<std::uint16_t> kinds;
  for (const auto& root : zero.roots) kinds.insert(root.kind);
  // OLD: only kCodeRequiredRootKinds (1-8) were required and 22, 23, 24 were a Note.  NEW (owner Q3 ratified 2026-12-01): the
  // required set is kinds 1-8 plus 22, 23, 24, each exactly once; kinds 10 and 25 are recorded, not asserted.
  for (const auto kind : kRatifiedRequiredRootKinds)
    finding.Require(kinds.count(kind) == 1, "root kind " + std::to_string(kind) + " (ratified required set 1-8, 22, 23, 24) is in the root list");
  // OLD: kinds 10 and 25 were recorded as undecided.  NEW (owner 2026-12-01): both are in kRatifiedRequiredRootKinds above.
  finding.Note(std::string("kind 9 (retired) present: ") + (kinds.count(9) ? "yes" : "no"));
  std::string list, missing;
  for (const auto kind : kinds) list += std::to_string(kind) + ",";
  for (const auto kind : kRecommendedExtraRootKinds)
    if (kinds.count(kind) == 0) missing += std::to_string(kind) + ",";
  finding.Note("root kinds present: " + list);
  finding.Note(std::string("Q4 recommended extras (22,23,24) missing: ") + (missing.empty() ? "none" : missing));
  finding.Note(std::string("spec-listed retired kind 9 present: ") + (kinds.count(9) ? "yes" : "no"));
  return finding;
}

ProofFinding NativeProofFixture::AssertStructureInsideFile() const {
  ProofFinding finding;
  std::vector<p::byte> zero_page;
  if (!ReadExact(database_path_, 0, zero_page, 4096 + 128)) {
    finding.Require(false, "the first 4224 bytes of the file are readable");
    return finding;
  }
  // The preamble bytes themselves, not through the decoder: SBFP, version 1, length 4096, page size.
  finding.Require(std::memcmp(zero_page.data(), "SBFP", 4) == 0, "page zero starts with the SBFP magic");
  finding.Require(Le16(zero_page.data() + 4) == 1 && Le16(zero_page.data() + 6) == 4096, "preamble version 1, preamble length 4096");
  finding.Require(Le32(zero_page.data() + 8) == page_size_,
                  "raw preamble page_size_bytes is " + std::to_string(Le32(zero_page.data() + 8)) + ", expected " + std::to_string(page_size_));
  finding.Require(std::memcmp(zero_page.data() + 4096, "SBPGV002", 8) == 0, "the common page header SBPGV002 sits at byte 4096");
  const auto opened = Open();
  if (!opened.ok) {
    finding.Require(false, "page zero decodes through the production open discovery: " + opened.code + " " + opened.detail);
    return finding;
  }
  const auto& zero = *opened.page_zero;
  finding.Merge(AssertHeaderRecord(zero, page_size_));
  std::uint64_t file_bytes = 0;
  {
    std::error_code error;
    file_bytes = fs::file_size(database_path_, error);
  }
  finding.Require(file_bytes == zero.total_pages * page_size_,
                  "file length " + std::to_string(file_bytes) + " equals total_pages * page size (" + std::to_string(zero.total_pages) + " * " +
                      std::to_string(page_size_) + ")");
  std::set<std::uint64_t> pages;
  for (const auto& root : zero.roots) {
    finding.Require(root.page_number < zero.total_pages, "root kind " + std::to_string(root.kind) + " page " + std::to_string(root.page_number) + " is inside the file");
    pages.insert(root.page_number);
    // NEW (4096): no root may sit inside the page-zero region (page 1 at 4096 is the region's second page).
    finding.Require(root.page_number >= d::FilespacePageZeroRegionPages(page_size_),
                    "root kind " + std::to_string(root.kind) + " is not inside the page-zero region (first allocatable page is " +
                        std::to_string(d::FilespacePageZeroRegionPages(page_size_)) + ")");
    std::vector<p::byte> head;
    if (!ReadExact(database_path_, root.page_number * page_size_, head, 128)) {
      finding.Require(false, "root kind " + std::to_string(root.kind) + ": its page is readable");
      continue;
    }
    const auto header = d::DecodeNativeCommonPageHeader(head.data(), head.size());
    if (!header.ok()) {
      finding.Require(false, "root kind " + std::to_string(root.kind) + ": the common page header at page " + std::to_string(root.page_number) + " decodes");
      continue;
    }
    const auto& h = *header.header;
    finding.Require(h.page_size_bytes == page_size_, "root kind " + std::to_string(root.kind) + ": the page header records page size " + std::to_string(h.page_size_bytes));
    finding.Require(h.page_type == root.page_type, "root kind " + std::to_string(root.kind) + ": the page header type equals the root entry's page type");
    finding.Require(h.page_number == root.page_number, "root kind " + std::to_string(root.kind) + ": the page header number equals its position");
    finding.Require(h.database_uuid == zero.bootstrap.database_uuid && h.filespace_uuid == zero.bootstrap.filespace_uuid,
                    "root kind " + std::to_string(root.kind) + ": the page names this database and filespace");
    finding.Require(h.page_size_profile_uuid == zero.bootstrap.page_size_profile_uuid,
                    "root kind " + std::to_string(root.kind) + ": the page carries the filespace's page size profile");
  }
  {
    std::map<std::uint64_t, std::string> by_page;
    for (const auto& root : zero.roots) by_page[root.page_number] += std::to_string(root.kind) + ",";
    for (const auto& [page, kinds_here] : by_page)
      if (std::count(kinds_here.begin(), kinds_here.end(), ',') > 1)
        finding.Note("root kinds sharing page " + std::to_string(page) + ": " + kinds_here + " (an alias; asserted below to have equal generation, type and object)");
    // OLD: R0.2 said 'no two root entries alias a page' and the proof only noted aliases.  NEW (owner Q3 ratified 2026-12-01: the
    // alias is ALLOWED, e.g. roots 2 and 8 share one page): if two roots name one page, their generation, page type and object
    // UUID must be equal, exactly the rule the code's page-zero validation enforces.
    for (std::size_t a = 0; a < zero.roots.size(); ++a)
      for (std::size_t b = a + 1; b < zero.roots.size(); ++b) {
        const auto& x = zero.roots[a];
        const auto& y = zero.roots[b];
        if (x.filespace_uuid == y.filespace_uuid && x.page_number == y.page_number)
          finding.Require(x.page_generation == y.page_generation && x.page_type == y.page_type && x.object_uuid == y.object_uuid,
                          "root kinds " + std::to_string(x.kind) + " and " + std::to_string(y.kind) + " alias page " +
                              std::to_string(x.page_number) + " with equal generation, page type and object");
      }
  }
  finding.Note("distinct root pages: " + std::to_string(pages.size()) + " of " + std::to_string(zero.roots.size()) + " roots; database_uuid=" +
               Hex(zero.bootstrap.database_uuid));
  return finding;
}

namespace {
namespace mem = scratchbird::core::memory;
namespace db = scratchbird::storage::database;
namespace cat = scratchbird::core::catalog;

p::Uuid NewIdentity() {
  const auto id = scratchbird::core::uuid::IssueRuntimeIdentityV7();
  if (!id.has_value()) throw std::runtime_error("no runtime identity");
  return *id;
}

// The reservation-backed memory the visibility reader reads through (the same grant native_name_resolve_test's BoundMemory makes).
struct ProofBoundMemory {
  mem::MemoryManager manager;
  mem::HierarchicalMemoryBudgetLedger ledger{3, 5};
  db::NativeStorageMemoryBinding binding;
  db::NativeStorageMemory memory;
  static auto Policy(std::uint64_t bytes) {
    auto policy = mem::DefaultLocalEngineMemoryPolicy();
    policy.hard_limit_bytes = policy.per_context_limit_bytes = 4 * bytes;
    policy.soft_limit_bytes = 0;
    return policy;
  }
  ProofBoundMemory(const p::Uuid& database, std::uint64_t bytes) : manager(Policy(bytes)), binding{database, NewIdentity(), NewIdentity(), NewIdentity()} {
    mem::ReservationBackedMemoryResourceRequest r;
    r.memory_manager = &manager;
    r.reservation_ledger = &ledger;
    r.consumer_kind = mem::ReservationBackedMemoryConsumerKind::background_maintenance;
    r.category = mem::MemoryCategory::page_buffer;
    r.requested_bytes = bytes;
    r.memory_class = "page_buffer";
    r.route_label = "native proof fixture offline read";
    r.purpose = "the proof's own read-only catalog read";
    r.binary_operation_uuid = binding.operation_uuid.bytes;
    r.binary_ownership[mem::MemoryBinaryScopeKind::database] = binding.database_uuid.bytes;
    r.binary_ownership[mem::MemoryBinaryScopeKind::owner] = binding.owner_uuid.bytes;
    r.binary_ownership[mem::MemoryBinaryScopeKind::context] = binding.context_uuid.bytes;
    r.scope_chain = {{mem::HierarchicalMemoryScopeKind::process, {}, NewIdentity().bytes},
                     {mem::HierarchicalMemoryScopeKind::database, {}, binding.database_uuid.bytes}};
    r.provenance.source = mem::HierarchicalMemoryBudgetProvenanceSource::server_runtime_api;
    r.provenance.source_label = "native proof fixture";
    for (const auto& scope : r.scope_chain) {
      mem::HierarchicalMemoryBudget b;
      b.scope = scope;
      b.hard_limit_bytes = bytes;
      b.provenance = r.provenance;
      if (!ledger.SetBudget(b).ok()) throw std::runtime_error("proof read parent budget");
    }
    auto grant = mem::AcquireReservationBackedMemoryResource(r);
    if (!grant.ok()) throw std::runtime_error("proof read memory grant");
    auto adopted = db::AdoptNativeStorageMemory(binding, grant.resource);
    if (!adopted.ok()) throw std::runtime_error("proof read grant adoption");
    memory = std::move(adopted.memory);
  }
};

bool ConfigureProcessMemoryOnce() {
  static const bool configured = [] {
    namespace srv = scratchbird::server;
    srv::ServerBootstrapConfig config;
    config.database_policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
    config.memory_enable_platform_memory_probe = false;
    const auto policy = srv::ResolveServerMemoryAllocationPolicy(config);
    return policy.ok() && mem::ConfigureDefaultMemoryManager(policy.policy, config.memory_policy_provenance).ok();
  }();
  return configured;
}
}  // namespace

ProofFinding NativeProofFixture::AssertClusterSchemaPresent() const {
  ProofFinding finding;
  if (!ConfigureProcessMemoryOnce()) {
    finding.Require(false, "the process memory manager could not be configured for the read-only catalog read");
    return finding;
  }
  d::FileDevice device;
  if (!device.Open(database_path_.string(), d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok()) {
    finding.Require(false, "the file opens read-only for the catalog read");
    return finding;
  }
  const auto zero = d::ReadFilespacePageZeroFromOpenDevice(device);
  if (!zero.ok()) {
    finding.Require(false, "page zero reads for the catalog read");
    (void)device.Close();
    return finding;
  }
  const auto size = zero.record->bootstrap.page_size_bytes;
  const auto database = zero.record->bootstrap.database_uuid;
  const auto filespace = zero.record->bootstrap.filespace_uuid;
  const auto profile = zero.record->bootstrap.page_size_profile_uuid;
  const auto budget = db::NativeHostedSourceBackingBytes(size);
  const db::NativeCatalogRelationMemoryLimits limits{profile, 1, db::NativeCatalogScanBasePages(size), db::kNativeCatalogScanRelationMaximumRows,
      db::kNativeCatalogScanRelationMaximumRows, db::NativeCatalogScanNavigationLimits(size),
      db::NativeNameTreeNavigationLimits(size, db::kNativeCatalogScanRelationMaximumRows)};
  try {
    ProofBoundMemory workspace_memory(database, db::NativeCatalogVisibilityWorkspaceBytes(limits));
    ProofBoundMemory source_memory(database, 32ull * 1024 * 1024);
    auto prepared = db::PrepareNativeCatalogVisibilityRead(limits, workspace_memory.memory, workspace_memory.binding);
    finding.Require(prepared.ok(), "the catalog visibility workspace prepares");
    const std::array<d::NativeFilespaceDevice, 1> devices{{{filespace, profile, &device}}};
    auto source = db::AcquireNativeFixedRootMemoryLease(database, devices, filespace, {budget, 32ull * 1024 * 1024}, source_memory.memory,
                                                        source_memory.binding);
    finding.Require(source.ok(), "a fixed-root lease over the file");
    if (prepared.ok() && source.ok()) {
      const auto& lease = *source.lease;
      std::size_t cluster_typed = 0;
      std::set<p::Uuid> cluster_schema_objects;
      {
        const auto objects = db::NativeCatalogVisibilityLeaseReader::ReadCommittedSelected(lease, 2, 1, budget, prepared.workspace);
        finding.Require(objects.ok(), "the object catalog relation (role 1) reads");
        for (const auto& row : objects.rows) {
          const auto& m = row.metadata;
          if (m.record.header.deleted || m.record.header.kind != cat::CatalogRecordKind::schema) continue;
          const auto schema = cat::DecodeCatalogSchemaDefinition(m.record.payload);
          if (!schema.ok()) continue;
          if (schema.definition->schema_type == cat::CatalogSchemaType::cluster) {
            ++cluster_typed;
            cluster_schema_objects.insert(m.record.header.object_uuid.value);
            finding.Require(m.authority_scope == cat::CatalogAuthorityScope::local, "a cluster-type schema is a LOCAL object (no cluster authority row standalone)");
          }
        }
      }
      bool named_cluster = false;
      {
        const auto names = db::NativeCatalogVisibilityLeaseReader::ReadCommittedSelected(lease, 2, 2, budget, prepared.workspace);
        finding.Require(names.ok(), "the names relation (role 2) reads");
        for (const auto& row : names.rows) {
          if (!row.name_payload || row.metadata.record.header.deleted || row.provisional) continue;
          const auto* e = std::get_if<cat::CatalogNameEntryView>(&*row.name_payload);
          if (e && e->raw_name_text == "cluster" && cluster_schema_objects.count(e->object_uuid.value) != 0) named_cluster = true;
        }
      }
      finding.Require(named_cluster, "a schema named \"cluster\" of schema type cluster exists (Q32)");
      finding.Require(cluster_typed == 6, "the cluster schema and its five children: cluster-type schema count is " + std::to_string(cluster_typed) + ", expected 6");
      finding.Note("cluster-type schemas: " + std::to_string(cluster_typed));
    }
    source.lease.Reset();
  } catch (const std::exception& error) {
    finding.Require(false, std::string("the catalog read could not be set up: ") + error.what());
  }
  (void)device.Close();
  return finding;
}

ProofSecurityRows NativeProofFixture::ReadSecurityRows() const {
  ProofSecurityRows out;
  if (!ConfigureProcessMemoryOnce()) {
    out.error = "the process memory manager could not be configured";
    return out;
  }
  d::FileDevice device;
  if (!device.Open(database_path_.string(), d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok()) {
    out.error = "the file does not open read-only";
    return out;
  }
  const auto zero = d::ReadFilespacePageZeroFromOpenDevice(device);
  if (!zero.ok()) {
    out.error = "page zero does not read";
    (void)device.Close();
    return out;
  }
  const auto size = zero.record->bootstrap.page_size_bytes;
  const auto database = zero.record->bootstrap.database_uuid;
  const auto filespace = zero.record->bootstrap.filespace_uuid;
  const auto profile = zero.record->bootstrap.page_size_profile_uuid;
  const auto budget = db::NativeHostedSourceBackingBytes(size);
  const db::NativeCatalogRelationMemoryLimits limits{profile, 1, db::NativeCatalogScanBasePages(size), db::kNativeCatalogScanRelationMaximumRows,
      db::kNativeCatalogScanRelationMaximumRows, db::NativeCatalogScanNavigationLimits(size),
      db::NativeNameTreeNavigationLimits(size, db::kNativeCatalogScanRelationMaximumRows)};
  try {
    ProofBoundMemory workspace_memory(database, db::NativeCatalogVisibilityWorkspaceBytes(limits));
    ProofBoundMemory source_memory(database, 32ull * 1024 * 1024);
    auto prepared = db::PrepareNativeCatalogVisibilityRead(limits, workspace_memory.memory, workspace_memory.binding);
    const std::array<d::NativeFilespaceDevice, 1> devices{{{filespace, profile, &device}}};
    auto source = db::AcquireNativeFixedRootMemoryLease(database, devices, filespace, {budget, 32ull * 1024 * 1024}, source_memory.memory, source_memory.binding);
    if (!prepared.ok() || !source.ok()) {
      out.error = "the catalog read could not be prepared";
    } else {
      const auto& lease = *source.lease;
      const auto security = db::NativeCatalogVisibilityLeaseReader::ReadCommittedSelected(lease, 2, 4, budget, prepared.workspace);
      if (!security.ok()) {
        out.error = "the security relation (role 4) does not read";
      } else {
        namespace cat = scratchbird::core::catalog;
        const auto copy = [](const p::Uuid& u) { return u.bytes; };
        const auto opt = [&](const std::optional<p::Uuid>& u) { return u ? u->bytes : std::array<unsigned char, 16>{}; };
        for (const auto& row : security.rows) {
          const auto& m = row.metadata;
          if (m.record.header.deleted) continue;
          const auto decoded = cat::DecodeNativeSecurityRecord(m.record.header.kind, m.record.payload);
          if (!decoded.ok()) continue;
          ++out.rows;
          const auto& rec = *decoded.record;
          if (const auto* principal = rec.principal()) {
            ProofSecurityRows::Principal pr;
            pr.id = copy(principal->principal_uuid);
            pr.service = principal->principal_kind == cat::CatalogSecurityPrincipalKind::service;
            pr.bootstrap = principal->bootstrap_principal;
            pr.active = principal->active;
            pr.authority_class = static_cast<unsigned>(principal->authority_class.value_or(cat::CatalogSecurityAuthorityClass::none));
            out.principals.push_back(pr);
          } else if (const auto* grant = rec.grant()) {
            ProofSecurityRows::Grant g;
            g.id = copy(grant->grant_uuid);
            g.grant_class = static_cast<unsigned>(grant->grant_class);
            g.subject = opt(grant->subject_uuid);
            g.member = opt(grant->member_uuid);
            g.parent = opt(grant->parent_uuid);
            g.target = opt(grant->target_uuid);
            g.subject_kind = grant->subject_kind ? static_cast<unsigned>(*grant->subject_kind) : 0;
            g.member_kind = grant->member_kind ? static_cast<unsigned>(*grant->member_kind) : 0;
            g.parent_kind = grant->parent_kind ? static_cast<unsigned>(*grant->parent_kind) : 0;
            g.right = grant->right ? static_cast<unsigned>(*grant->right) : 0;
            g.deny = grant->effect && *grant->effect == cat::CatalogSecurityEffect::deny;
            out.grants.push_back(g);
          } else if (const auto* role = rec.role()) {
            ProofSecurityRows::Role r;
            r.id = copy(role->role_uuid);
            r.active = role->active;
            out.roles.push_back(r);
          } else if (rec.group()) {
            ++out.groups;
          }
        }
        out.ok = true;
      }
    }
    source.lease.Reset();
  } catch (const std::exception& error) {
    out.error = std::string("the catalog read could not be set up: ") + error.what();
  }
  (void)device.Close();
  return out;
}

std::uint32_t ProofPageSizeFromArguments(int argc, char** argv) {
  for (int i = 1; i + 1 < argc; ++i)
    if (std::string_view(argv[i]) == "--page-size") return static_cast<std::uint32_t>(std::strtoul(argv[i + 1], nullptr, 10));
  if (const char* env = std::getenv("SB_PROOF_PAGE_SIZE")) return static_cast<std::uint32_t>(std::strtoul(env, nullptr, 10));
  return 0;
}

std::string ProofServingBinFromArguments(int argc, char** argv) {
  for (int i = 1; i + 1 < argc; ++i)
    if (std::string_view(argv[i]) == "--serving-bin") return argv[i + 1];
  if (const char* env = std::getenv("SB_PROOF_SERVING_BIN")) return env;
  return {};
}

}  // namespace scratchbird::tests
