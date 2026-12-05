// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "startup_credential_source.hpp"
#include "native_hosted_database_custody.hpp"
#include "engine/internal_api/security/native_runtime_security_observation.hpp"
#include "engine/internal_api/security/native_runtime_authorization_projection.hpp"
#include "engine/internal_api/security/local_password_credential.hpp"
#include "core/catalog/catalog_bootstrap_policy.hpp"
#include "core/hash/crypto_memory_adapter.hpp"
#include "storage/database/native_owned_checkpoint_writer.hpp"
#include <concepts>
#include <stop_token>
#include <variant>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace scratchbird::server {
enum class NativeRuntimePrincipalCredentialError {
  none, invalid_request, cancelled, backing_unavailable, security_source_failure,
  provider_source_failure, provider_absent, provider_ambiguous, provider_invalid,
  provider_inactive, provider_generation_mismatch, local_provider_required,
  credential_source_unavailable, credential_binding_mismatch,
  protected_workspace_required, crypto_scope_unavailable, credential_rejected,
  provider_failure, resource_exhausted
};

// Prepare before acquiring ANY source/device guards. This owns two independent
// governed catalog readers: provider observation must not invalidate the
// security/verifier views while they are being authenticated.
struct NativeRuntimePrincipalCredentialPreparedMemory {
  engine::internal_api::NativeRuntimeSecurityPreparedMemory security;
  storage::database::NativeCatalogVisibilityPreparedMemory provider;
  explicit operator bool() const noexcept { return bool(security) && bool(provider); }
};
inline core::platform::usize NativeRuntimePrincipalCredentialWorkspaceBytes(
    const storage::database::NativeCatalogRelationMemoryLimits& limits) noexcept {
  const auto a = engine::internal_api::NativeRuntimeSecurityWorkspaceBytes(limits);
  const auto b = storage::database::NativeCatalogVisibilityWorkspaceBytes(limits);
  return !a || !b || a > std::numeric_limits<core::platform::usize>::max() - b ? 0 : a + b;
}
struct NativeRuntimePrincipalCredentialPreparation {
  NativeRuntimePrincipalCredentialError error = NativeRuntimePrincipalCredentialError::invalid_request;
  storage::database::NativeStorageMemoryError memory_error = storage::database::NativeStorageMemoryError::none;
  core::platform::Status allocation_status;
  core::platform::DiagnosticRecord allocation_diagnostic;
  NativeRuntimePrincipalCredentialPreparedMemory workspace;
  bool ok() const noexcept { return error == NativeRuntimePrincipalCredentialError::none && bool(workspace); }
};
inline NativeRuntimePrincipalCredentialPreparation PrepareNativeRuntimePrincipalCredential(
    const storage::database::NativeCatalogRelationMemoryLimits& limits,
    storage::database::NativeStorageMemory& memory,
    const storage::database::NativeStorageMemoryBinding& binding) noexcept {
  NativeRuntimePrincipalCredentialPreparation out;
  if (!NativeRuntimePrincipalCredentialWorkspaceBytes(limits)) return out;
  auto security = engine::internal_api::PrepareNativeRuntimeSecurityRead(limits, memory, binding);
  if (!security.ok()) {
    out.error = NativeRuntimePrincipalCredentialError::backing_unavailable;
    out.memory_error = security.memory_error; out.allocation_status = security.allocation_status;
    out.allocation_diagnostic = std::move(security.allocation_diagnostic); return out;
  }
  auto provider = storage::database::PrepareNativeCatalogVisibilityRead(limits, memory, binding);
  if (!provider.ok()) {
    out.error = NativeRuntimePrincipalCredentialError::backing_unavailable;
    out.memory_error = provider.memory_error; out.allocation_status = provider.allocation_status;
    out.allocation_diagnostic = std::move(provider.allocation_diagnostic); return out;
  }
  out.workspace.security = std::move(security.workspace);
  out.workspace.provider = std::move(provider.workspace);
  out.error = NativeRuntimePrincipalCredentialError::none; return out;
}

struct NativeRuntimePrincipalCredentialRequest {
  engine::internal_api::NativeRuntimeSecurityReadRequest security;
  std::stop_token stop;
};
struct NativeRuntimePrincipalCredentialResult;
class NativeRuntimePrincipalCredentialLease;
struct NativeLocalServiceStartupSelectionResult;
struct NativeLocalServiceStartupConfigurationResult;
struct NativeLocalServiceAgentConfigurationResult;
class NativeHostedDatabaseRuntime;
// SB_NATIVE_FIXED_ROOT_READ: every alternative retains an actual read through
// page zero's fixed roots (the three selected-checkpoint alternatives went with
// that layer, W4d). The writer reader additionally retains its outer operation
// reservation; it exposes no mutable devices and cannot be converted to the
// independent read-source alternative. Hosted readers also pin the original
// server route owner for their lifetime.
template<class Source>
concept NativeRuntimeCredentialSource =
    std::same_as<Source, storage::database::NativeFixedRootMemoryHandle> ||
    std::same_as<Source, storage::database::NativeOwnedCheckpointWriter::FixedRootReadLease> ||
    std::same_as<Source, NativeHostedDatabaseCustody::FixedRootReadLease>;
namespace native_credential_detail {
// The lease a credential source holds, whichever kind it is.
template<NativeRuntimeCredentialSource Source>
const auto& Lease(const Source& source) noexcept {
  if constexpr (std::same_as<Source, storage::database::NativeFixedRootMemoryHandle>)
    return *source;
  else return source.source();
}
}  // namespace native_credential_detail
inline NativeLocalServiceStartupSelectionResult SelectNativeLocalServiceStartupDeclarations(
    const NativeRuntimePrincipalCredentialLease&) noexcept;
inline NativeLocalServiceStartupConfigurationResult SelectNativeLocalServiceStartupConfiguration(
    const NativeRuntimePrincipalCredentialLease&) noexcept;
template<NativeRuntimeCredentialSource Source>
inline NativeRuntimePrincipalCredentialResult VerifyNativeRuntimePrincipalCredential(
    const NativeRuntimePrincipalCredentialRequest&,
    Source&,
    NativeRuntimePrincipalCredentialPreparedMemory&, StartupCredentialSource::Lease&,
    const core::memory::ScopedProtectedBuffer&) noexcept;

// A privately issued comparison proof, NOT an authenticated session, effective
// authorization, provider/configuration activation, startup permit or BEGIN.
// Keeps the original actual source and protected credential-source fence alive.
// The node devices, granting managers and StartupCredentialSource outlive it.
// Read-only source custody cannot be upgraded to a write/publication lease.
// Quiesce all borrowed record users before destroying this acquiring-thread
// owner. No plaintext credential or derived key is returned or retained here.
class NativeRuntimePrincipalCredentialLease final {
 public:
  NativeRuntimePrincipalCredentialLease(const NativeRuntimePrincipalCredentialLease&) = delete;
  NativeRuntimePrincipalCredentialLease& operator=(const NativeRuntimePrincipalCredentialLease&) = delete;
  NativeRuntimePrincipalCredentialLease(NativeRuntimePrincipalCredentialLease&& other) noexcept
      : workspace_(TakeWorkspace(other)), source_(std::move(other.source_)),
        retained_operation_(std::move(other.retained_operation_)),
        credential_(std::move(other.credential_)), observation_(other.observation_),
        provider_(other.provider_), provider_version_(other.provider_version_),
        credential_binding_(other.credential_binding_), configuration_(other.configuration_),
        source_identity_(other.source_identity_), process_(other.process_), thread_(other.thread_) {}
  NativeRuntimePrincipalCredentialLease& operator=(NativeRuntimePrincipalCredentialLease&&) = delete;
  ~NativeRuntimePrincipalCredentialLease() {
    CheckThread();
    // The credential owner erases/releases protected memory. Drop all native
    // device guards before that cleanup or either workspace's deallocation.
    std::visit([](auto& source) { source.Reset(); }, source_); credential_.Reset();
    retained_operation_.Reset();
  }
  bool valid() const noexcept {
    CheckThread();
    return (has_selected_source() || bool(retained_operation_)) &&
        credential_.binding().has_value();
  }
  bool has_selected_source() const noexcept {
    CheckThread();
    return std::visit([](const auto& source) { return bool(source); }, source_);
  }
  // Actual custody, not a cached operation UUID or an admission declaration.
  // Only the owning hosted runtime can transfer the matching reservation here.
  bool has_retained_operation() const noexcept {
    CheckThread(); return bool(retained_operation_);
  }
  // Reporting identity only, never a writable capability or BEGIN receipt.
  std::optional<core::platform::Uuid> writer_operation_uuid() const noexcept {
    CheckAccess();
    if (retained_operation_) return retained_operation_.identity();
    return std::visit([](const auto& source) -> std::optional<core::platform::Uuid> {
      using S = std::decay_t<decltype(source)>;
      if constexpr (std::same_as<S, storage::database::NativeFixedRootMemoryHandle>)
        return std::nullopt;
      else return source.operation_uuid();
    }, source_);
  }
  const core::catalog::CatalogRuntimeAuthorityBinding& binding() const noexcept {
    CheckAccess(); return *observation_.binding;
  }
  const engine::internal_api::NativeRuntimeServicePrincipalObservation& principal() const noexcept {
    CheckAccess(); return *observation_.principal;
  }
  const core::platform::Uuid& binding_version_uuid() const noexcept {
    CheckAccess(); return observation_.binding_version_uuid;
  }
  const engine::internal_api::NativeRuntimeSelectedCatalogObservation& selected_catalog() const noexcept {
    CheckAccess(); return *observation_.selected_catalog;
  }
  const core::catalog::CatalogBootstrapSecurityProvider& provider() const noexcept {
    CheckAccess(); return provider_;
  }
  const core::platform::Uuid& provider_version_uuid() const noexcept { CheckAccess(); return provider_version_; }
  const StartupCredentialTransportBinding& credential_binding() const noexcept { CheckAccess(); return credential_binding_; }
  std::span<const engine::internal_api::NativeRuntimeSecurityRecordObservation> security_records() const noexcept {
    CheckAccess(); return observation_.records;
  }
  // The identity of the source this comparison read. It stays valid after the
  // hosted runtime retains the operation and releases the reader.
  const storage::database::NativeReadSourceIdentity& source_identity() const noexcept {
    CheckAccess(); return source_identity_;
  }
  // Project the exact source retained by this private credential comparison,
  // never caller-supplied security observations. Prepare graph backing before
  // source acquisition; its result borrows that backing and this source owner.
  // Base-rights data is not provider activation, session or BEGIN admission.
  engine::internal_api::NativeRuntimeAuthorizationResult ProjectAuthorization(
      engine::internal_api::NativeRuntimeAuthorizationPreparedMemory& workspace) const noexcept {
    CheckThread();
    if (!valid()) return {};
    return engine::internal_api::ProjectNativeRuntimeAuthorization(observation_, workspace);
  }
  // SB_NATIVE_AUTHORIZATION_PROJECTION_OTHER_PRINCIPAL (audit P4): the same projection rooted at ANOTHER service principal of the retained security rows. Borrows
  // the workspace like ProjectAuthorization: extract the answers, then project the binding's own principal again to restore the borrowed spans.
  engine::internal_api::NativeRuntimeAuthorizationResult ProjectAuthorizationFor(
      engine::internal_api::NativeRuntimeAuthorizationPreparedMemory& workspace,
      const core::platform::Uuid& service_principal) const noexcept {
    CheckThread();
    if (!valid()) return {};
    return engine::internal_api::ProjectNativeRuntimeAuthorization(observation_, workspace, &service_principal);
  }
 private:
  friend class NativeHostedDatabaseRuntime;
  // Capture the exact outer reservation before dropping its reader. No new
  // attempt or mutable device escapes; caller keeps the governed catalog
  // workspace and protected-source generation owner alive. The reservation
  // fences the observed graph while later resource/provider work may allocate.
  bool RetainHostedOperationAndReleaseDeviceGuards(
      NativeHostedDatabaseCustody::Operation& operation) noexcept {
    CheckAccess();
    if (retained_operation_) return !operation;
    if (!operation) return false;
    const auto retain = [&](auto* hosted) {
      if (!hosted || !*hosted || hosted->operation_uuid() != operation.identity()) return false;
      retained_operation_ = std::move(operation);
      hosted->Reset();
      return true;
    };
    return retain(std::get_if<NativeHostedDatabaseCustody::FixedRootReadLease>(&source_));
  }
  template<NativeRuntimeCredentialSource Source>
  friend NativeRuntimePrincipalCredentialResult VerifyNativeRuntimePrincipalCredential(
      const NativeRuntimePrincipalCredentialRequest&, Source&,
      NativeRuntimePrincipalCredentialPreparedMemory&, StartupCredentialSource::Lease&,
      const core::memory::ScopedProtectedBuffer&) noexcept;
  friend NativeLocalServiceStartupSelectionResult SelectNativeLocalServiceStartupDeclarations(
      const NativeRuntimePrincipalCredentialLease&) noexcept;
  friend NativeLocalServiceStartupConfigurationResult SelectNativeLocalServiceStartupConfiguration(
      const NativeRuntimePrincipalCredentialLease&) noexcept;
  friend NativeLocalServiceAgentConfigurationResult SelectNativeLocalServiceAgentConfiguration(
      const NativeRuntimePrincipalCredentialLease&) noexcept;
  template<NativeRuntimeCredentialSource Source>
  NativeRuntimePrincipalCredentialLease(NativeRuntimePrincipalCredentialPreparedMemory&& workspace,
      Source&& source, StartupCredentialSource::Lease&& credential,
      engine::internal_api::NativeRuntimeSecurityObservationResult observation,
      core::catalog::CatalogBootstrapSecurityProvider provider, core::platform::Uuid provider_version,
      StartupCredentialTransportBinding credential_binding,
      std::span<const storage::database::NativeCatalogVisibleRow> configuration,
      storage::database::NativeReadSourceIdentity source_identity) noexcept
      : workspace_(std::move(workspace)), source_(std::in_place_type<Source>, std::move(source)), credential_(std::move(credential)),
        observation_(std::move(observation)), provider_(provider), provider_version_(provider_version),
        credential_binding_(credential_binding), configuration_(configuration), source_identity_(source_identity),
        process_(CurrentProcess()), thread_(std::this_thread::get_id()) {}
  static std::uint64_t CurrentProcess() noexcept {
#if defined(_WIN32)
    return static_cast<std::uint64_t>(::_getpid());
#else
    return static_cast<std::uint64_t>(::getpid());
#endif
  }
  void CheckThread() const noexcept {
    // A fork preserves this thread's native identity but not permission to
    // access inherited provider/source mutexes or transfer governed custody.
    // Check immutable process/thread facts before ANY workspace or source use,
    // including on an already moved-from proof and before TakeWorkspace.
    if (process_ != CurrentProcess() || thread_ != std::this_thread::get_id()) std::terminate();
  }
  void CheckAccess() const noexcept { if (!valid()) std::terminate(); }
  // The committed transaction inventory of the retained source.
  std::span<const transaction::mga::TransactionInventoryEntry> SourceInventory() const noexcept {
    CheckAccess();
    if (!has_selected_source()) std::terminate();
    return std::visit([](const auto& source) -> std::span<const transaction::mga::TransactionInventoryEntry> {
      return storage::database::detail::NativeLeaseSourceAccess::From(native_credential_detail::Lease(source)).inventory->entries;
    }, source_);
  }
  static NativeRuntimePrincipalCredentialPreparedMemory TakeWorkspace(NativeRuntimePrincipalCredentialLease& other) noexcept {
    other.CheckThread(); return std::move(other.workspace_);
  }
  // Reverse destruction releases credential and source guards BEFORE governed
  // catalog backing; no allocation/deallocation callback runs under them.
  NativeRuntimePrincipalCredentialPreparedMemory workspace_;
  std::variant<storage::database::NativeFixedRootMemoryHandle,
      storage::database::NativeOwnedCheckpointWriter::FixedRootReadLease,
      NativeHostedDatabaseCustody::FixedRootReadLease> source_;
  NativeHostedDatabaseCustody::Operation retained_operation_;
  StartupCredentialSource::Lease credential_;
  engine::internal_api::NativeRuntimeSecurityObservationResult observation_;
  core::catalog::CatalogBootstrapSecurityProvider provider_;
  core::platform::Uuid provider_version_;
  StartupCredentialTransportBinding credential_binding_;
  // Exact immutable rows already read into the retained provider workspace.
  // Accessible only to the native declaration selector, not a mutable catalog
  // or an independently constructible configuration/activation authority.
  std::span<const storage::database::NativeCatalogVisibleRow> configuration_;
  storage::database::NativeReadSourceIdentity source_identity_;
  std::uint64_t process_;
  std::thread::id thread_;
};

struct NativeRuntimePrincipalCredentialResult {
  NativeRuntimePrincipalCredentialError error = NativeRuntimePrincipalCredentialError::invalid_request;
  engine::internal_api::NativeRuntimeSecurityReadError security_error = engine::internal_api::NativeRuntimeSecurityReadError::none;
  engine::internal_api::RuntimeAuthorityBindingReadError binding_error = engine::internal_api::RuntimeAuthorityBindingReadError::none;
  storage::database::NativePinnedCatalogReadError source_error = storage::database::NativePinnedCatalogReadError::none;
  storage::database::NativeCatalogRelationLeaseError relation_error = storage::database::NativeCatalogRelationLeaseError::none;
  core::catalog::CatalogValueError record_error = core::catalog::CatalogValueError::none;
  transaction::mga::MgaObservationStatus visibility_diagnostic;
  core::hash::CryptoMemoryError crypto_error = core::hash::CryptoMemoryError::none;
  engine::internal_api::LocalPasswordCredentialError verifier_error = engine::internal_api::LocalPasswordCredentialError::none;
  core::platform::u64 physical_bytes_read = 0;
  core::platform::u64 expected_generation = 0, observed_generation = 0;
  std::optional<storage::disk::BoundedIoResult> io_failure;
  core::platform::Uuid io_failure_filespace_uuid;
  std::optional<NativeRuntimePrincipalCredentialLease> lease;
  bool ok() const noexcept { return error == NativeRuntimePrincipalCredentialError::none && lease && lease->valid(); }
};

// All owners/backing and the actual database CryptoMemoryScope must already be
// admitted before entry. The private credential lease proves protected source
// generation custody, not permission to release credentials; its provisioner
// retains that separate authority. No password, grant or snapshot supplied by
// a caller substitutes the internal native reads below. Failure never consumes
// the caller's source/workspace/credential owners or exposes a partial proof.
template<NativeRuntimeCredentialSource Source>
inline NativeRuntimePrincipalCredentialResult VerifyNativeRuntimePrincipalCredential(
    const NativeRuntimePrincipalCredentialRequest& request,
    Source& source,
    NativeRuntimePrincipalCredentialPreparedMemory& workspace,
    StartupCredentialSource::Lease& credential,
    const core::memory::ScopedProtectedBuffer& derived) noexcept {
  namespace api = engine::internal_api; namespace db = storage::database;
  namespace catalog = core::catalog; namespace mga = transaction::mga;
  using E = NativeRuntimePrincipalCredentialError;
  NativeRuntimePrincipalCredentialResult out;
  const auto fail = [&](E error) { out.error = error; return std::move(out); };
  if (request.stop.stop_requested()) return fail(E::cancelled);
  if (!source || !workspace || !core::uuid::IsEngineIdentityUuid(request.security.database_uuid)) return out;
  const auto& selected_source = native_credential_detail::Lease(source);
  const auto custody = credential.binding();
  if (!custody) return fail(E::credential_source_unavailable);
  if (!derived.valid() || derived.size() != 32 ||
      !derived.evidence().platform_lock_succeeded || !derived.evidence().no_dump_succeeded ||
      derived.tag().binary_ownership[core::memory::MemoryBinaryScopeKind::database] != request.security.database_uuid.bytes)
    return fail(E::protected_workspace_required);
  struct EraseDerived {
    void* bytes;
    ~EraseDerived() { OPENSSL_cleanse(bytes,32); }
  } erase_derived{derived.data()};
  out.crypto_error = core::hash::CheckExplicitCryptoMemoryScope(request.security.database_uuid);
  if (out.crypto_error != core::hash::CryptoMemoryError::none) return fail(E::crypto_scope_unavailable);
  auto observed = api::ReadCommittedNativeRuntimeSecurityOnLease(selected_source, request.security, workspace.security);
  out.physical_bytes_read = observed.physical_bytes_read;
  out.security_error = observed.error; out.source_error = observed.source_error;
  out.binding_error = observed.binding_error;
  out.expected_generation = observed.expected_generation; out.observed_generation = observed.observed_generation;
  out.relation_error = observed.relation_error; out.record_error = observed.record_error;
  out.visibility_diagnostic = observed.visibility_diagnostic;
  out.io_failure = observed.io_failure; out.io_failure_filespace_uuid = observed.io_failure_filespace_uuid;
  if (!observed.ok()) return fail(E::security_source_failure);
  const auto& binding = *observed.binding;
  if (!binding.credential_reference_uuid || custody->database != binding.database_uuid ||
      custody->principal != binding.service_principal_uuid || custody->provider != binding.provider_uuid ||
      custody->credential_reference != *binding.credential_reference_uuid || !custody->generation)
    return fail(E::credential_binding_mismatch);
  if (request.stop.stop_requested()) return fail(E::cancelled);
  const auto rows = request.security.catalog_selection == api::NativeRuntimeCatalogSelection::discover_selected
      ? db::NativeCatalogVisibilityLeaseReader::ReadCommittedSelected(selected_source, 2, 5,
          request.security.maximum_retained_image_bytes, workspace.provider)
      : db::NativeCatalogVisibilityLeaseReader::ReadCommitted(selected_source, 2, 5,
          request.security.configuration_relation, request.security.maximum_retained_image_bytes, workspace.provider);
  if (rows.source.physical_bytes_read > std::numeric_limits<core::platform::u64>::max() - out.physical_bytes_read)
    return fail(E::resource_exhausted);
  out.physical_bytes_read += rows.source.physical_bytes_read;
  if (!rows.ok()) {
    out.source_error = rows.error; out.relation_error = rows.source.error;
    out.visibility_diagnostic = rows.visibility_diagnostic;
    const auto io = [&](const auto& r) {
      if (!r.io.ok()) { out.io_failure = r.io; out.io_failure_filespace_uuid = r.io_filespace_uuid; }
    };
    io(rows.source.roots); io(rows.source.tree); io(rows.source.leaf_failure);
    return fail(E::provider_source_failure);
  }
  const db::NativeCatalogVisibleRow* selected = nullptr;
  for (const auto& row : rows.rows) {
    if (row.metadata.record.header.object_uuid.value != binding.provider_uuid) continue;
    if (selected) return fail(E::provider_ambiguous);
    selected = &row;
  }
  if (!selected) return fail(E::provider_absent);
  const auto& metadata = selected->metadata;
  if (!catalog::CatalogBootstrapPolicyMatchesMetadata(metadata) || metadata.object_subtype != scratchbird::core::catalog::CatalogObjectSubtype::bootstrap_security_provider)
    return fail(E::provider_invalid);
  const auto provider = catalog::DecodeCatalogBootstrapSecurityProvider(metadata.record.payload);
  out.record_error = provider.error;
  if (!provider.ok() || provider.record->provider_uuid != binding.provider_uuid) return fail(E::provider_invalid);
  if (selected->provisional || metadata.record.header.deleted ||
      selected->effective_lifecycle != catalog::CatalogObjectLifecycle::active ||
      selected->effective_status != catalog::CatalogObjectStatus::active)
    return fail(E::provider_inactive);
  if (provider.record->generation != binding.provider_generation) return fail(E::provider_generation_mismatch);
  if (provider.record->family != catalog::BootstrapProviderFamily::local_password ||
      provider.record->authority != catalog::BootstrapProviderAuthority::durable_catalog ||
      provider.record->external_provider ||
      provider.record->verifier_policy != catalog::BootstrapVerifierPolicy::local_password_verifier_required)
    return fail(E::local_provider_required);
  // An imported default is not current provider activation. Preserve its exact
  // value in the comparison proof; actual admission decides activation later.
  const auto inventory = db::detail::NativeLeaseSourceAccess::From(selected_source).inventory->entries;
  const auto origin = std::lower_bound(inventory.begin(), inventory.end(), provider.record->origin_local_transaction_id,
      [](const auto& e, auto id) { return e.identity.local_id.value < id; });
  if (origin == inventory.end() || origin->identity.local_id.value != provider.record->origin_local_transaction_id ||
      origin->identity.transaction_uuid.value != provider.record->origin_transaction_uuid.value ||
      origin->identity.scope != mga::TransactionScope::local_node || !mga::HasCommittedInventoryOutcome(*origin))
    return fail(E::provider_invalid);
  // 3a-2: the typed principal's binary verifier parts (no text fingerprint).
  std::optional<api::LocalPasswordStoredVerifier> verifier;
  for (const auto& record : observed.records)
    if (record.object_uuid == binding.service_principal_uuid)
      if (const auto* principal = record.record.principal(); principal && principal->credential)
        verifier = api::LocalPasswordStoredVerifier{principal->credential->iterations,
            std::span<const unsigned char, 16>(principal->credential->salt),
            std::span<const unsigned char, 32>(principal->credential->verifier)};
  if (!verifier) {
    out.verifier_error = api::LocalPasswordCredentialError::invalid_verifier;
    return fail(E::credential_rejected);
  }
  if (request.stop.stop_requested()) return fail(E::cancelled);
  const auto verified = api::VerifyLocalPasswordCredential(*verifier, credential.credential(),
      std::span<std::byte,32>{static_cast<std::byte*>(derived.data()),32});
  out.verifier_error = verified.error;
  if (!verified.verified()) return fail(verified.error == api::LocalPasswordCredentialError::provider_failure
      ? E::provider_failure : E::credential_rejected);
  if (request.stop.stop_requested()) return fail(E::cancelled);
  out.crypto_error = core::hash::CheckExplicitCryptoMemoryScope(request.security.database_uuid);
  if (out.crypto_error != core::hash::CryptoMemoryError::none) return fail(E::crypto_scope_unavailable);
  const auto source_identity = db::NativeReadSourceIdentityFromFixedRoot(selected_source.identity());
  NativeRuntimePrincipalCredentialLease proof(std::move(workspace), std::move(source), std::move(credential),
      std::move(observed), *provider.record, selected->version_uuid, *custody, rows.rows, source_identity);
  out.lease.emplace(std::move(proof)); out.error = E::none; return out;
}
} // namespace scratchbird::server
