// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
// Reuse the qualified real native-file byte and fault fixtures, not their main.
#define SB_NATIVE_RUNTIME_SECURITY_FIXTURE_WITHOUT_MAIN
#include "native_runtime_security_observation_test.cpp"
#undef SB_NATIVE_RUNTIME_SECURITY_FIXTURE_WITHOUT_MAIN
#include "../../src/server/database_ownership.hpp"
#include "../../src/server/native_local_service_startup_selection.hpp"
#include "../../src/server/native_local_service_startup_credentials.hpp"
#include "runtime_crypto_pool_owner.hpp"
#include <sys/mman.h>
#include <sys/wait.h>
#include <fcntl.h>

// Unlike the imported byte fixture's aborting dispatcher, this composition's
// assertions unwind its actual device/source/protected owners before terminal
// crypto cleanup. No throwing assertion is evaluated inside a noexcept API.
#define Check CheckCredentialTest
namespace {
namespace server=scratchbird::server;
namespace mem=scratchbird::core::memory;
namespace hash=scratchbird::core::hash;
namespace runtime=scratchbird::core::runtime;
using CredentialError=server::NativeRuntimePrincipalCredentialError;
using CredentialResult=server::NativeRuntimePrincipalCredentialResult;
// W4d: the selected-checkpoint sources were deleted; the fixed-root ones stand
// in (a bare lease is not a source; the custody's read lease is).
static_assert(!server::NativeRuntimeCredentialSource<db::NativeFixedRootMemoryLease>);
static_assert(!server::NativeRuntimeCredentialSource<db::NativeOwnedCheckpointWriter::Operation>);
static_assert(!server::NativeRuntimeCredentialSource<runtime_security::NativeRuntimeSecurityObservationResult>);
static_assert(server::NativeRuntimeCredentialSource<server::NativeHostedDatabaseCustody::FixedRootReadLease>);
static_assert(!server::NativeRuntimeCredentialSource<server::NativeHostedDatabaseCustody::Operation>);
constexpr std::string_view password="DBLC013G-fixture-password";
constexpr std::string_view verifier=
    "local-password-pbkdf2-sha256:v1:iterations=600000:salt=0123456789abcdef0123456789abcdef:"
    "verifier=4ce03aa5a5657aaf221192635ed9c63acdb76d78a0994ec6e6ab55286e29e6a5";
// 3a-2: the stored verifier's parts as the typed native principal holds them,
// parsed here independently of the engine from the text form above.
catalog::NativeSecurityCredential VerifierParts(std::string_view text){
  catalog::NativeSecurityCredential c;c.scheme=catalog::CatalogSecurityCredentialScheme::pbkdf2_sha256_v1;
  const auto at=[&](std::string_view key){const auto k=text.find(key);return k==text.npos?k:k+key.size();};
  const auto i=at("iterations="),sa=at(":salt="),v=at(":verifier=");
  c.iterations=std::stoull(std::string(text.substr(i,text.find(':',i)-i)));
  const auto unhex=[&](std::size_t from,auto& out){for(std::size_t n=0;n<out.size();++n)
    out[n]=static_cast<platform::byte>(std::stoi(std::string(text.substr(from+2*n,2)),nullptr,16));};
  unhex(sa,c.salt);unhex(v,c.verifier);return c;
}
bool password_provider_fault=false;
unsigned password_calls=0;
std::stop_source* password_cancel=nullptr;
void CheckCredentialTest(bool value,const char* label){++checks;if(value)return;
  allocation_budget=-1;read_fault=0;track_reads=false;password_provider_fault=false;password_cancel=nullptr;
  throw std::runtime_error(label);}

// The parent, not an intentionally terminated child, owns ALL child files.
// Every target is a fresh mkdtemp descendant, never a shared/pre-existing path.
struct ParentOwnedArtifacts {
  scratchbird::tests::OwnedTempDirectory directory;
  std::optional<std::string> previous;
  ParentOwnedArtifacts(){if(const auto* p=std::getenv("TMPDIR"))previous=p;
    Check(::setenv("TMPDIR",directory.path().c_str(),1)==0,"private parent-owned test TMPDIR");}
  ~ParentOwnedArtifacts(){Restore();}
  void Restore()noexcept {if(previous)(void)::setenv("TMPDIR",previous->c_str(),1);else(void)::unsetenv("TMPDIR");}
  void Cleanup(){Check(previous ? ::setenv("TMPDIR",previous->c_str(),1)==0 : ::unsetenv("TMPDIR")==0,"restore original test temporary namespace");
    directory.Cleanup();}
};

// All provider backing is actually admitted, protected and retained until the
// final OpenSSL thread/provider drain. These are deliberately small bounded
// component pools, not a production default selection.
struct CredentialCryptoOwner {
  static mem::AllocationPolicy Policy(){auto p=mem::DefaultLocalEngineMemoryPolicy();
    p.hard_limit_bytes=p.per_context_limit_bytes=p.page_buffer_pool_limit_bytes=16*1024*1024;
    p.soft_limit_bytes=0;return p;}
  mem::MemoryManager manager{Policy()};mem::HierarchicalMemoryBudgetLedger ledger;
  hash::CryptoMemoryBinding binding;
  runtime::RuntimeCryptoPoolOwner owner;
  CredentialCryptoOwner(unsigned database,unsigned seed,std::size_t bytes):binding{database?Id(database):platform::Uuid{},Id(seed),Id(seed+1),Id(seed+2)} {
    try {
    if(!database)binding.process=Id(230);
    mem::ReservationBackedMemoryResourceRequest q;q.memory_manager=&manager;q.reservation_ledger=&ledger;
    q.requested_bytes=bytes;q.category=mem::MemoryCategory::core_runtime;q.memory_class="crypto_provider";
    q.consumer_kind=mem::ReservationBackedMemoryConsumerKind::background_maintenance;
    q.route_label="native credential component";q.purpose="actual bounded provider backing";
    q.binary_operation_uuid=binding.operation.bytes;
    q.binary_ownership[mem::MemoryBinaryScopeKind::database]=binding.database.bytes;
    q.binary_ownership[mem::MemoryBinaryScopeKind::process]=binding.process.bytes;
    q.binary_ownership[mem::MemoryBinaryScopeKind::owner]=binding.owner.bytes;
    q.binary_ownership[mem::MemoryBinaryScopeKind::context]=binding.context.bytes;
    q.scope_chain={{mem::HierarchicalMemoryScopeKind::process,{},Id(230).bytes}};
    if(database)q.scope_chain.push_back({mem::HierarchicalMemoryScopeKind::database,{},Id(database).bytes});
    q.provenance.source=mem::HierarchicalMemoryBudgetProvenanceSource::server_runtime_api;
    q.provenance.source_label="actual native credential component";
    for(const auto& scope:q.scope_chain){mem::HierarchicalMemoryBudget budget;budget.scope=scope;
      budget.hard_limit_bytes=bytes;budget.provenance=q.provenance;Check(ledger.SetBudget(budget).ok(),"actual crypto parent budget");}
    auto grant=mem::AcquireReservationBackedMemoryResource(q);Check(grant.ok(),"actual binary crypto capacity admission");
    Check(owner.Adopt(binding,grant.resource,bytes,mem::ProtectedMemoryPlatformPolicy::require_lock_and_no_dump).ok(),
        "actual strict protected crypto custody");
    }catch(...){if(!owner.Close().ok())std::terminate();throw;}
  }
  template<class F>void With(F&& f){Check(owner.WithMemoryScope(binding,std::forward<F>(f)).ok(),"actual lexical provider scope");}
  void Close(){Check(owner.Close().ok(),"provider drained before actual protected grant release");
    Check(manager.Snapshot().current_bytes==0&&manager.Snapshot().reserved_capacity_bytes==0&&ledger.Snapshot().current_bytes==0,
        "actual provider charge fully released");}
};

enum class CredentialVariant { valid,malformed_verifier,inactive_principal,retired_principal,retired_binding,external_binding,
    absent_provider,stale_provider,disabled_provider,wrong_provider_class,retired_provider,
    absent_posture,retired_posture,wrong_posture_class,wrong_posture_mode,foreign_posture_pack,
    stale_posture_pack,absent_pack,retired_pack,wrong_pack_class,stale_pack_reference,posture_resource };
struct CredentialNativeFixture {
  scratchbird::tests::OwnedTempDirectory artifacts;disk::FileDevice device;unsigned profile;u64 budget;
  db::NativeCreationWorkspaceReceipt receipt;
  CredentialNativeFixture(unsigned p,bool indexed=false,CredentialVariant variant=CredentialVariant::valid):profile(p),budget(512*u64{sizes[p]}) {
    using K=catalog::CatalogRecordKind;db::NativeCreationCatalogSeed seed;db::NativeCreationCatalogIndexes indexes;
    // 3a-2: the typed service principal; its name is a names-table entry and
    // its stored verifier the typed binary credential. The typed codec cannot
    // hold a malformed verifier ("not-a-verifier" was text), so the malformed
    // variant stores NO verifier: the comparison refuses it the same way
    // (credential_rejected, verifier_error invalid_verifier).
    auto principal=SecurityRecord(K::user_account,200);
    {auto& p=AsPrincipal(principal);p.principal_kind=catalog::CatalogSecurityPrincipalKind::service;p.bootstrap_principal=false;
     if(variant!=CredentialVariant::malformed_verifier)p.credential=VerifierParts(verifier);
     if(variant==CredentialVariant::inactive_principal)p.active=false;}
    auto principal_row=SecurityMetadata(principal,0);
    if(variant==CredentialVariant::retired_principal){
      principal_row.metadata.lifecycle=catalog::CatalogObjectLifecycle::archived;principal_row.metadata.status=catalog::CatalogObjectStatus::retired;
      principal_row.metadata.retired_transaction_uuid=security_tx;}
    seed[3].push_back(std::move(principal_row));
    auto grant=SecurityRecord(K::grant_record,201);
    {auto& g=AsGrant(grant);g.subject_uuid=Id(200);g.grant_class=catalog::CatalogSecurityGrantClass::privilege;
     g.subject_kind=catalog::CatalogSecuritySubjectKind::principal;g.right=catalog::CatalogSecurityRight::CONNECT;
     g.effect=catalog::CatalogSecurityEffect::allow;}
    seed[3].push_back(SecurityMetadata(grant,1));
    catalog::CatalogRuntimeAuthorityBinding binding;binding.binding_uuid=Id(180);binding.database_uuid=binding.security_authority_uuid=Id(1);
    binding.service_principal_uuid=Id(200);binding.provider_uuid=Id(210);binding.policy_uuid=Id(52);binding.credential_reference_uuid=Id(211);
    binding.generation=binding.security_epoch=binding.catalog_generation=binding.provider_generation=1;binding.policy_epoch=31;
    if(variant==CredentialVariant::stale_provider)binding.provider_generation=2;
    binding.authority_mode=variant==CredentialVariant::external_binding?catalog::RuntimeAuthorityMode::security_database:catalog::RuntimeAuthorityMode::database_local;
    binding.origin_transaction_uuid=security_tx;binding.origin_local_transaction_id=1;
    auto encoded=catalog::EncodeCatalogRuntimeAuthorityBinding(binding);Check(encoded.ok(),"exact actual native runtime binding payload");
    auto metadata=security_fixture::Metadata(0,security_tx,Id(61),{});metadata.record.header.kind=K::config_profile;
    metadata.record.header.object_uuid={platform::UuidKind::object,Id(180)};metadata.record.header.row_uuid={platform::UuidKind::row,security_fixture::Id(3100)};
    metadata.security_policy_uuid={platform::UuidKind::object,binding.policy_uuid};
    metadata.object_subtype=scratchbird::core::catalog::CatalogObjectSubtype::agent_runtime_authority;metadata.record.payload.assign(encoded.bytes.begin(),encoded.bytes.end());
    if(variant==CredentialVariant::retired_binding){metadata.lifecycle=catalog::CatalogObjectLifecycle::archived;
      metadata.status=catalog::CatalogObjectStatus::retired;metadata.retired_transaction_uuid=security_tx;}
    seed[4].push_back({metadata,{}});
    security_fixture::Fixture policy(security_tx);policy.provider.provider_uuid=Id(210);
    policy.profile.profile_uuid=Id(52);policy.profile.area=catalog::BootstrapPolicyArea::default_security_posture;policy.profile.mode=catalog::BootstrapPolicyMode::deny_by_default;/*3b*/
    if(variant==CredentialVariant::foreign_posture_pack)policy.profile.policy_pack_uuid=Id(249);
    if(variant==CredentialVariant::stale_posture_pack)policy.profile.policy_pack_generation=2;
    // 3b: modes are constants; a valid mode other than deny_by_default is the
    // wrong posture mode (the free text "allow_all" has no constant).
    if(variant==CredentialVariant::wrong_posture_mode)policy.profile.mode=catalog::BootstrapPolicyMode::secure_defaults;
    if(variant==CredentialVariant::posture_resource){policy.profile.resource_definition_uuid=Id(248);
      policy.profile.resource_definition_generation=1;}
    if(variant==CredentialVariant::stale_pack_reference){policy.provider.policy_pack_generation=2;policy.profile.policy_pack_generation=2;}
    if(variant!=CredentialVariant::absent_provider){
      if(variant==CredentialVariant::disabled_provider)policy.provider.enabled_by_default=false;
      auto provider_meta=security_fixture::Metadata(1,security_tx,Id(61),security_fixture::EncodeGolden(policy.provider));
      provider_meta.record.header.object_uuid={platform::UuidKind::object,Id(210)};
      provider_meta.record.header.row_uuid={platform::UuidKind::row,security_fixture::Id(3101)};
      if(variant==CredentialVariant::wrong_provider_class){
        // A valid other family at the selected identity, not corrupt bytes
        // that the native leaf codec must refuse before family selection.
        auto other=binding;other.binding_uuid=Id(210);const auto payload=catalog::EncodeCatalogRuntimeAuthorityBinding(other);
        Check(payload.ok(),"valid foreign family for exact provider identity");
        provider_meta.record.header.kind=K::config_profile;provider_meta.object_subtype=scratchbird::core::catalog::CatalogObjectSubtype::agent_runtime_authority;
        provider_meta.security_policy_uuid={platform::UuidKind::object,other.policy_uuid};
        provider_meta.record.payload.assign(payload.bytes.begin(),payload.bytes.end());}
      if(variant==CredentialVariant::retired_provider){provider_meta.lifecycle=catalog::CatalogObjectLifecycle::archived;
        provider_meta.status=catalog::CatalogObjectStatus::retired;provider_meta.retired_transaction_uuid=security_tx;}
      seed[4].push_back({provider_meta,{}});}
    if(variant!=CredentialVariant::absent_posture){
      auto meta=security_fixture::Metadata(2,security_tx,Id(61),security_fixture::EncodeGolden(policy.profile));
      meta.record.header.object_uuid={platform::UuidKind::object,Id(52)};
      meta.record.header.row_uuid={platform::UuidKind::row,security_fixture::Id(3102)};
      if(variant==CredentialVariant::retired_posture){meta.lifecycle=catalog::CatalogObjectLifecycle::archived;
        meta.status=catalog::CatalogObjectStatus::retired;meta.retired_transaction_uuid=security_tx;}
      if(variant==CredentialVariant::wrong_posture_class){auto other=binding;other.binding_uuid=Id(52);other.policy_uuid=Id(248);
        const auto bytes=catalog::EncodeCatalogRuntimeAuthorityBinding(other);Check(bytes.ok(),"valid other family at selected posture identity");
        meta.record.header.kind=K::config_profile;meta.object_subtype=scratchbird::core::catalog::CatalogObjectSubtype::agent_runtime_authority;
        meta.security_policy_uuid={platform::UuidKind::object,other.policy_uuid};meta.record.payload.assign(bytes.bytes.begin(),bytes.bytes.end());}
      seed[4].push_back({std::move(meta),{}});
    }
    if(variant!=CredentialVariant::absent_pack){
      auto meta=security_fixture::Metadata(0,security_tx,Id(61),security_fixture::EncodeGolden(policy.pack));
      meta.record.header.row_uuid={platform::UuidKind::row,security_fixture::Id(3103)};
      if(variant==CredentialVariant::retired_pack){meta.lifecycle=catalog::CatalogObjectLifecycle::archived;
        meta.status=catalog::CatalogObjectStatus::retired;meta.retired_transaction_uuid=security_tx;}
      if(variant==CredentialVariant::wrong_pack_class){auto other=policy.profile;other.profile_uuid=policy.pack.policy_pack_uuid;
        other.policy_pack_uuid=Id(247);meta.object_subtype=scratchbird::core::catalog::CatalogObjectSubtype::bootstrap_policy_profile;meta.record.payload=security_fixture::EncodeGolden(other);}
      seed[4].push_back({std::move(meta),{}});
    }
    if(indexed)for(unsigned role:{3u,4u}){page::NativeBtreeDependencies deps;deps.index_uuid=security_fixture::Id(8000+role);
      deps.descriptor_generation=deps.storage_generation=1;deps.key_profile_uuid=security_fixture::Id(8100+role);
      deps.visibility_profile_uuid=security_fixture::Id(8200+role);deps.dependency_map_uuid=security_fixture::Id(8300+role);
      deps.dependency_map_sha256.fill(role+1);indexes[role]=db::NativeCreationCatalogIndexBinding{security_fixture::Id(8400+role),deps};}
    db::NativeFilespaceInitializationRequest request;request.bootstrap={Id(1),Id(2),Profile(p),disk::kNativeBootstrapIntegrityProfile,{},sizes[p],1,0,1,7};
    request.operation_uuid=Id(3);request.writer_uuid=Id(4);request.policy_snapshot_uuid=Id(10);request.creator.transaction_uuid=security_tx;
    request.creator.local_id=mga::MakeLocalTransactionId(1);request.creator.scope=mga::TransactionScope::local_node;
    request.total_pages=256;request.creation_utc_millis=1789357072000ULL;
    scratchbird::core::uuid::StandaloneUuidV7Issuer issuer({Id(1),Id(10)},{{},0,1000});
    for(unsigned role=0;role<seed.size();++role)for(const auto& row:seed[role]){
      const auto invalid=catalog::ValidateCatalogMetadataVersionView(catalog::BorrowCatalogMetadataVersion(row.metadata));
      if(invalid)std::cerr<<"credential metadata role="<<role+1<<" variant="<<int(variant)<<" detail="<<invalid->detail<<'\n';
      Check(!invalid,"complete native credential family/common metadata before physical construction");}
    const auto path=(artifacts.path()/"native-credential").string();Check(device.Open(path,disk::FileOpenMode::create_new,disk::DatabaseFileOwnership::native_data_file).ok(),"create real native credential fixture");
    // SB_NATIVE_FIXED_ROOT (in-place writes W4b): the production create's
    // fixed-root graph; every reader below goes through page zero's roots.
    request.genesis_graph=db::NativeCreationGenesisGraph::fixed_roots;
    const auto made=db::InitializeIndexedNativeCreationWorkspaceOnOpenDevice(device,request,seed,indexes,budget,issuer);
    if(!made.ok())std::cerr<<"credential fixture creation="<<int(made.error)<<" variant="<<int(variant)<<" profile="<<p
      <<" catalog="<<(made.catalog_read_error?int(*made.catalog_read_error):-1)<<" relation="<<(made.catalog_relation_error?int(*made.catalog_relation_error):-1)<<'\n';
    Check(made.ok(),"actual security/provider definitions persisted in roles4/5");receipt=*made.receipt;
    Check(device.Close().ok()&&device.Open(path,disk::FileOpenMode::open_existing,disk::DatabaseFileOwnership::native_data_file).ok(),"independent native credential physical reopen");
  }
  auto Request()const {server::NativeRuntimePrincipalCredentialRequest r;r.security.database_uuid=Id(1);r.security.runtime_binding_uuid=Id(180);
    r.security.runtime_binding_generation=1;r.security.maximum_retained_image_bytes=budget;
    r.security.configuration_relation={receipt.relation_uuids[4],receipt.index_dependencies[4]};
    r.security.security_relation={receipt.relation_uuids[3],receipt.index_dependencies[3]};return r;}
};

// Password framing is written directly from protected staging into the sealed
// source. The runtime's protected import and held generation lock are real.
struct CredentialCustody {
  mem::MemoryManager manager{CredentialCryptoOwner::Policy()};mem::MemoryTag tag;
  server::StartupCredentialSource source{Id(231),4};
  std::optional<server::StartupCredentialSource::Lease> lease;mem::ScopedProtectedBuffer derived;
  server::StartupCredentialTransportBinding binding{Id(1),Id(200),Id(210),Id(211),7,static_cast<std::uint32_t>(::geteuid())};
  CredentialCustody(unsigned mismatch=0,bool wrong_password=false,std::size_t derived_bytes=32,unsigned derived_database=1) {
    tag.category=mem::MemoryCategory::core_runtime;tag.binary_ownership[mem::MemoryBinaryScopeKind::database]=Id(1).bytes;
    tag.binary_ownership[mem::MemoryBinaryScopeKind::owner]=Id(200).bytes;tag.binary_ownership[mem::MemoryBinaryScopeKind::context]=Id(222).bytes;
    if(mismatch==1)binding.principal=Id(249);if(mismatch==2)binding.provider=Id(249);if(mismatch==3)binding.credential_reference=Id(249);
    const std::string_view secret=wrong_password?"wrong-password":password;
    mem::ProtectedMemoryRequest request;request.bytes=server::kStartupCredentialHeaderBytes+secret.size();request.tag=tag;
    request.material_class="credential protected staging";request.platform_policy=mem::ProtectedMemoryPlatformPolicy::require_lock_and_no_dump;
    auto staging=manager.AllocateProtected(request);Check(staging.ok(),"actual protected credential frame staging");
    Check(server::EncodeStartupCredentialFrame(binding,{reinterpret_cast<const std::uint8_t*>(secret.data()),secret.size()},
        {static_cast<std::uint8_t*>(staging.buffer.data()),staging.buffer.size()})==server::StartupCredentialFrameError::none,"exact binary protected frame");
    const int fd=::memfd_create("native-credential-test",MFD_CLOEXEC|MFD_ALLOW_SEALING);Check(fd>=0,"actual anonymous credential descriptor");
    Check(::write(fd,staging.buffer.data(),staging.buffer.size())==static_cast<ssize_t>(staging.buffer.size())&&::fchmod(fd,0400)==0&&
        ::fcntl(fd,F_ADD_SEALS,F_SEAL_WRITE|F_SEAL_GROW|F_SEAL_SHRINK|F_SEAL_SEAL)==0,"actual sealed protected source");
    const server::StartupCredentialSource::Request publication{Id(231),Id(232),0,{}, {}};
    Check(source.Publish(publication,fd,binding,manager,tag).ok(),"actual source generation publication");Check(::close(fd)==0,"release caller descriptor");
    staging.buffer={};auto acquired=source.Acquire({Id(231),Id(233),7,{},{}},manager,tag);
    Check(acquired.outcome.ok()&&acquired.lease,"actual current generation credential lease");lease.emplace(std::move(*acquired.lease));
    request.bytes=derived_bytes;request.tag.binary_ownership[mem::MemoryBinaryScopeKind::database]=Id(derived_database).bytes;
    request.material_class="local password derivation";auto scratch=manager.AllocateProtected(request);
    Check(scratch.ok(),"actual private protected derivation workspace");derived=std::move(scratch.buffer);
  }
};
void Refused(const CredentialResult& result,CredentialError expected){
  if(result.error!=expected)std::cerr<<"credential error="<<int(result.error)<<" expected="<<int(expected)<<" security="<<int(result.security_error)
    <<" source="<<int(result.source_error)<<" record="<<int(result.record_error)<<'\n';
  Check(result.error==expected&&!result.lease&&!result.ok(),"refusal exposes no private-issued credential proof");
}
bool Zero(const mem::ScopedProtectedBuffer& buffer){return std::all_of(static_cast<const unsigned char*>(buffer.data()),
    static_cast<const unsigned char*>(buffer.data())+buffer.size(),[](auto b){return b==0;});}

template<class Work>void InheritedCredentialRefusals(Work&& work) {
  // The parent retains every actual guard, provider and protected-memory owner.
  // The child must terminate before touching inherited custody or unlocking a
  // parent mutex. It creates no fixture or ordinary cleanup obligation.
  for(unsigned mode=0;mode<4;++mode){const auto child=::fork();Check(child>=0,"actual inherited credential child");
    if(!child){std::set_terminate([]{::_exit(73);});work(mode);::_exit(74);}
    int status=0;Check(::waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==73,
        "foreign process refuses live/moved-from credential access and moves before inherited custody");
  }
}

template<class Work>void OnActualSource(CredentialNativeFixture& fixture,Work&& work,unsigned custody_mismatch=0,bool wrong_password=false,
    std::size_t derived_bytes=32,unsigned derived_database=1) {
  const db::NativeCatalogRelationMemoryLimits limits{Profile(fixture.profile),1,16,64,64,{4,16*static_cast<std::size_t>(sizes[fixture.profile])}};
  const auto bytes=server::NativeRuntimePrincipalCredentialWorkspaceBytes(limits);Check(bytes,"checked full credential observation workspace");
  LeafMemoryFixture memory(bytes),source_memory(32*1024*1024);
  auto prepared=server::PrepareNativeRuntimePrincipalCredential(limits,memory.memory,memory.binding);Check(prepared.ok(),"both readers admitted before guards");
  CredentialCustody custody(custody_mismatch,wrong_password,derived_bytes,derived_database);
  const std::array<disk::NativeFilespaceDevice,1> devices{{{Id(2),Profile(fixture.profile),&fixture.device}}};
  auto selected=db::AcquireNativeFixedRootMemoryLease(Id(1),devices,Id(2),{fixture.budget,32*1024*1024},source_memory.memory,source_memory.binding);
  Check(selected.ok(),"actual fixed-root lease over the in-place inventory");
  auto request=fixture.Request();
  work(request,selected.lease,prepared.workspace,*custody.lease,custody.derived);
  selected.lease.Reset();custody.lease.reset();prepared.workspace={};
  memory.memory={};source_memory.memory={};memory.Empty();source_memory.Empty();
}
template<server::NativeRuntimeCredentialSource Source>
auto Verify(const server::NativeRuntimePrincipalCredentialRequest& request,Source& source,
    server::NativeRuntimePrincipalCredentialPreparedMemory& workspace,server::StartupCredentialSource::Lease& credential,
    const mem::ScopedProtectedBuffer& derived) {
  allocation_budget=0;auto result=server::VerifyNativeRuntimePrincipalCredential(request,source,workspace,credential,derived);
  const auto remaining=allocation_budget;allocation_budget=-1;
  Check(remaining==0,"native credential verification allocates no ordinary heap under device guards");return result;
}
template<class Work>void OnActualWriterSource(CredentialNativeFixture& fixture,Work&& work,bool wrong_password=false) {
  const db::NativeCatalogRelationMemoryLimits limits{Profile(fixture.profile),1,16,64,64,{4,16*static_cast<std::size_t>(sizes[fixture.profile])}};
  LeafMemoryFixture memory(server::NativeRuntimePrincipalCredentialWorkspaceBytes(limits));
  LeafMemoryFixture persistent(64*1024),transient(32*1024*1024),reading(32*1024*1024);
  auto prepared=server::PrepareNativeRuntimePrincipalCredential(limits,memory.memory,memory.binding);
  Check(prepared.ok(),"writer credential readers prepared before actual native guards");
  const auto path=fixture.device.path();Check(fixture.device.Close().ok(),"release fixture handle before real route ownership");
  server::DatabaseOwnershipRequest ownership;ownership.database_path=path;ownership.storage_access=disk::RouteStorageAccess::read_write;
  ownership.ownership=disk::DatabaseFileOwnership::native_data_file;// S1b: native file, native owner
  auto route=server::AcquireDatabaseOwnership(ownership);Check(route.acquired&&route.lock,"real credential writer route ownership");
  auto transition=route.lock->BeginNativeSourceTransition();Check(transition.ok(),"real legacy drain and native writer transfer");
  std::vector<std::unique_ptr<disk::FileDevice>> secondary;
  using Writer=db::NativeOwnedCheckpointWriter;
  auto adopted=Writer::AdoptRouteWithMemory(transition.transition,Id(1),Id(2),secondary,
      {64*1024,{fixture.budget,32*1024*1024}},persistent.memory,persistent.binding,transient.memory,transient.binding);
  Check(adopted.ok(),"actual writable primary adopted with complete real native checkpoint");
  auto operation=Writer::TryBeginOperation(adopted.writer,Id(234));Check(operation.ok(),"real reserved writer operation before selected inspection");
  CredentialCustody custody(0,wrong_password);
  auto selected=operation.operation.ReadFixedRootWithMemory({fixture.budget,32*1024*1024},reading.memory,reading.binding);
  Check(selected.ok()&&selected.lease.operation_uuid()==Id(234),"restricted fixed-root reader retains exact writer reservation");
  auto request=fixture.Request();work(request,selected.lease,prepared.workspace,*custody.lease,custody.derived,
      operation.operation,adopted.writer,custody);
  selected.lease.Reset();operation.operation.Reset();custody.lease.reset();prepared.workspace={};
  adopted.writer.reset();transition.transition.reset();route.lock.reset();
  memory.memory={};persistent.memory={};transient.memory={};reading.memory={};
  memory.Empty();persistent.Empty();transient.Empty();reading.Empty();
}
void WriterCredentials(unsigned profile,bool indexed,int death_mode=0) {
  using Writer=db::NativeOwnedCheckpointWriter;using WE=db::NativeWriterError;
  CredentialNativeFixture fixture(profile,indexed);
  const runtime_security::NativeRuntimeAuthorizationLimits graph_limits{64,64,100000};
  LeafMemoryFixture graph_memory(runtime_security::NativeRuntimeAuthorizationWorkspaceBytes(graph_limits));
  auto graph=runtime_security::PrepareNativeRuntimeAuthorizationProjection(graph_limits,graph_memory.memory,graph_memory.binding);
  Check(graph.ok(),"writer rights workspace admitted before guards");
  OnActualWriterSource(fixture,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived,
      auto& operation,const auto& writer,auto& custody){
    const auto effects=operation.effects();const auto writes=stage_writes,syncs=stage_syncs;
    auto bad=request;bad.security.runtime_binding_generation=2;
    Refused(Verify(bad,source,workspace,credential,derived),CredentialError::security_source_failure);
    Check(source&&workspace&&credential.binding()&&Zero(derived),"writer refusal preserves every original input owner and erases scratch");
    auto result=Verify(request,source,workspace,credential,derived);
    Check(result.ok()&&!source&&!workspace&&!credential.binding()&&Zero(derived)&&result.lease->writer_operation_uuid()==Id(234),
        "actual password verification consumes restricted reader without extracting a writer or read-source handle");
    allocation_budget=0;const auto selected=server::SelectNativeLocalServiceStartupDeclarations(*result.lease);
    const auto rights=result.lease->ProjectAuthorization(graph.workspace);const auto remaining=allocation_budget;allocation_budget=-1;
    Check(selected.ok()&&rights.ok()&&rights.projection.Allows(catalog::CatalogSecurityRight::CONNECT)&&!rights.projection.Allows(catalog::CatalogSecurityRight::CATALOG_MUTATE)&&remaining==0,
        "writer comparison selects same committed policy and actual rights without ordinary allocation");
    Check(operation.effects()==effects&&stage_writes==writes&&stage_syncs==syncs,
        "writer credential comparison and projection perform no physical mutation or activation");
    std::array<platform::byte,16> bytes{};
    Check(operation.ReadAtBounded(Id(2),Profile(profile),0,bytes).error==WE::read_handle_live&&
        operation.WriteAtBounded(Id(2),Profile(profile),0,bytes).error==WE::read_handle_live&&
        operation.Sync(Id(2),Profile(profile)).error==WE::read_handle_live,
        "private comparison keeps physical I/O excluded for entire borrowed observation lifetime");
    WE contended=WE::none;std::thread contender([&]{contended=Writer::TryBeginOperation(writer,Id(235)).error;});contender.join();
    Check(contended==WE::busy,"another thread cannot reserve the native writer during credential comparison");
    auto moved=std::move(*result.lease);
    Check(moved.valid()&&moved.writer_operation_uuid()==Id(234)&&!result.lease->valid(),"moving writer proof retains original reservation and invalidates old proof");
    if(profile==0&&!indexed&&!death_mode)InheritedCredentialRefusals([&](unsigned mode){
      if(mode==0)(void)moved.valid();
      if(mode==1){auto inherited=std::move(moved);(void)inherited;}
      if(mode==2)(void)result.lease->ProjectAuthorization(graph.workspace);
      if(mode==3){auto inherited=std::move(*result.lease);(void)inherited;}
    });
    if(death_mode){std::set_terminate([]{::_exit(73);});
      if(death_mode==6){std::thread other([&]{(void)moved.writer_operation_uuid();});other.join();}
      if(death_mode==7){std::thread other([&]{auto foreign=std::move(moved);(void)foreign;});other.join();}
      if(death_mode==8){std::thread other([&]{(void)result.lease->ProjectAuthorization(graph.workspace);});other.join();}
      ::_exit(74);}
    // The actual source-generation owner cannot finish revocation while the
    // comparison holds its private use lease, including after a proof move.
    server::StartupCredentialSource::Outcome revoke;
    std::thread revoker([&]{revoke=custody.source.Revoke({Id(231),Id(236),7,
        server::StartupCredentialSource::Mutex::Clock::now()+std::chrono::milliseconds(20),{}});});revoker.join();
    Check(revoke.error==server::StartupCredentialSource::Error::wait,"source generation stays fenced during writer proof lifetime");
    // Destroy the proof while preserving the SAME outer operation. Releasing
    // selected guards must neither release nor re-create that reservation.
    {auto final=std::move(moved);}
    Check(!moved.valid()&&operation.identity()==Id(234)&&Writer::TryBeginOperation(writer,Id(235)).error==WE::busy,
        "proof retirement releases readers but preserves original outer writer reservation");
    Check(operation.ReadAtBounded(Id(2),Profile(profile),0,bytes).ok(),"bounded physical reads resume only after real native guards are released");
    Check(custody.source.Revoke({Id(231),Id(236),7,{},{}}).ok(),"actual revocation completes after proof erases protected credential custody");
    const auto reacquired=custody.source.Acquire({Id(231),Id(237),7,{},{}},custody.manager,custody.tag);
    Check(reacquired.outcome.error==server::StartupCredentialSource::Error::revoked&&!reacquired.lease,
        "retired comparison cannot reacquire revoked generation or authorize another startup");
  });
  graph.workspace={};graph_memory.memory={};graph_memory.Empty();
  CredentialNativeFixture wrong(profile,indexed);
  OnActualWriterSource(wrong,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived,
      auto& operation,const auto&,auto&){
    Refused(Verify(request,source,workspace,credential,derived),CredentialError::credential_rejected);
    Check(source&&workspace&&credential.binding()&&Zero(derived),"writer wrong-password refusal preserves original custody and erases derived bytes");
    std::array<platform::byte,1> byte{};Check(operation.ReadAtBounded(Id(2),Profile(profile),0,byte).error==WE::read_handle_live,
        "failed verification leaves caller reader held rather than silently enabling physical I/O");
  },true);
  if(profile==0&&!indexed){CredentialNativeFixture reset(profile,indexed);
    OnActualWriterSource(reset,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived,
        auto& operation,const auto& writer,auto&){
      auto result=Verify(request,source,workspace,credential,derived);Check(result.ok(),"real writer proof before caller handle retirement");
      operation.Reset();
      Check(!operation&&result.lease->writer_operation_uuid()==Id(234)&&
          Writer::TryBeginOperation(writer,Id(235)).error==WE::busy&&
          server::SelectNativeLocalServiceStartupDeclarations(*result.lease).ok(),
          "private proof retains original operation and source after external operation handle reset");
      result.lease.reset();auto next=Writer::TryBeginOperation(writer,Id(235));
      Check(next.ok()&&next.operation.identity()==Id(235),"only final reader retirement releases a reset external reservation");
    });}
}
// fixed: the direct read goes through page zero's fixed roots instead of the
// selected checkpoint. The composed startup read always uses page zero.
void HostedCredentials(unsigned profile,bool indexed,bool compose=false) {
  using Host=server::NativeHostedDatabaseCustody;
  CredentialNativeFixture fixture(profile,indexed);
  const db::NativeCatalogRelationMemoryLimits limits{Profile(profile),1,16,64,64,{4,16*static_cast<std::size_t>(sizes[profile])}};
  LeafMemoryFixture memory(server::NativeRuntimePrincipalCredentialWorkspaceBytes(limits));
  LeafMemoryFixture persistent(64*1024),transient(32*1024*1024),reading(32*1024*1024);
  const runtime_security::NativeRuntimeAuthorizationLimits graph_limits{64,64,100000};
  LeafMemoryFixture graph_memory(runtime_security::NativeRuntimeAuthorizationWorkspaceBytes(graph_limits));
  auto prepared=server::PrepareNativeRuntimePrincipalCredential(limits,memory.memory,memory.binding);
  auto graph=runtime_security::PrepareNativeRuntimeAuthorizationProjection(graph_limits,graph_memory.memory,graph_memory.binding);
  Check(prepared.ok()&&graph.ok(),"host credential and actual rights backing admitted before native guards");
  const auto path=fixture.device.path();Check(fixture.device.Close().ok(),"release independent fixture before hosted native ownership");
  server::DatabaseOwnershipRequest ownership;ownership.database_path=path;ownership.storage_access=disk::RouteStorageAccess::read_write;
  ownership.ownership=disk::DatabaseFileOwnership::native_data_file;// S1b: native file, native owner
  auto route=server::AcquireDatabaseOwnership(ownership);Check(route.acquired&&route.lock,"actual original server route owner");
  auto hosted=Host::Begin(route.lock);Check(hosted.ok(),"host retains original route while fencing legacy borrowers");
  std::vector<std::unique_ptr<disk::FileDevice>> secondary;
  Check(Host::AdoptWriter(hosted.custody,Id(1),Id(2),secondary,{64*1024,{fixture.budget,32*1024*1024}},
      persistent.memory,persistent.binding,transient.memory,transient.binding).ok(),"host adopts full actual native checkpoint and original writer capability");
  auto operation=Host::TryBeginOperation(hosted.custody,Id(234));Check(operation.ok(),"hosted operation before credential inspection");
  CredentialCustody custody;
  Host::FixedRootReadResult fixed_root;
  auto result=[&]() -> CredentialResult {
    // The hosted direct read goes through page zero's roots (W4b: the
    // checkpoint-era selected reader of the same custody is gone with the
    // fixed-root fixture).
    if(!compose){
      fixed_root=operation.operation.ReadFixedRootWithMemory({fixture.budget,32*1024*1024},reading.memory,reading.binding);
      Check(fixed_root.ok(),"actual hosted native fixed-root reader");
      return Verify(fixture.Request(),fixed_root.lease,prepared.workspace,*custody.lease,custody.derived);
    }
    // The production composition must import protected material before it
    // obtains any selected-checkpoint device guards. Release the fixture's
    // earlier use lease so the actual source owner can issue that acquisition.
    custody.lease->Reset();
    server::NativeLocalServiceStartupCredentialsRequest request;
    request.credential=fixture.Request();
    request.credential.security.catalog_selection=runtime_security::NativeRuntimeCatalogSelection::discover_selected;
    request.credential.security.configuration_relation={};request.credential.security.security_relation={};
    request.source={Id(231),Id(235),7,
        server::StartupCredentialSource::Mutex::Clock::now()+std::chrono::seconds(10),{}};
    request.fixed_root_limits={fixture.budget,32*1024*1024};
    const auto call=[&](const auto& input){
      return server::ReadNativeLocalServiceStartupCredentials(input,std::move(operation.operation),
          prepared.workspace,reading.memory,reading.binding,custody.source,custody.manager,custody.tag,custody.derived);
    };
    if(!profile&&!indexed){
      using E=server::NativeLocalServiceStartupCredentialsError;
      const auto writes=stage_writes,syncs=stage_syncs;
      auto bad=request;bad.source.deadline.reset();auto invalid=call(bad);
      Check(invalid.error==E::invalid_request&&invalid.operation&&!invalid.comparison&&prepared.workspace,
          "startup composition requires a finite credential wait and retains original operation on refusal");
      operation.operation=std::move(invalid.operation);
      std::stop_source stop;stop.request_stop();bad=request;bad.credential.stop=stop.get_token();auto cancelled=call(bad);
      Check(cancelled.error==E::cancelled&&cancelled.operation&&!cancelled.comparison&&prepared.workspace,
          "pre-cancelled composition cannot acquire a credential or checkpoint source");
      operation.operation=std::move(cancelled.operation);
      bad=request;bad.source.generation=8;auto stale=call(bad);
      Check(stale.error==E::credential_source&&stale.credential_source.error==server::StartupCredentialSource::Error::stale&&
          stale.operation&&!stale.comparison&&prepared.workspace,
          "startup source generation cannot be inferred from the native binding generation");
      operation.operation=std::move(stale.operation);
      bad=request;bad.credential.security.runtime_binding_generation=2;auto wrong=call(bad);
      Check(wrong.error==E::credential_verification&&wrong.comparison&&
          wrong.comparison->security_error==SecurityError::binding_generation_mismatch&&wrong.operation&&prepared.workspace,
          "startup composition retains exact native binding failure and its operation for retry");
      operation.operation=std::move(wrong.operation);
      Check(stage_writes==writes&&stage_syncs==syncs,"startup prerequisite refusals create no physical publication");
    }
    auto composed=call(request);
    Check(composed.ok()&&composed.selection.declarations&&composed.operation&&
        composed.comparison->lease->writer_operation_uuid()==Id(234),
        "composed protected-source acquisition and native verification retain the same original hosted operation");
    return std::move(*composed.comparison);
  }();
  Check(result.ok()&&!fixed_root.lease&&!prepared.workspace&&!custody.lease->binding()&&Zero(custody.derived),
      "private native comparison consumes hosted reader without fabricating activation or rights");
  // The catalog is reached through page zero's catalog root (kind 2), the
  // only source a fixed-root file has.
  Check(result.lease->selected_catalog().checkpoint.kind==2&&result.lease->selected_catalog().catalog_generation>0,
      "the catalog observation names the root it was reached through");
  const auto original_owner=std::weak_ptr(route.lock);const auto host_owner=std::weak_ptr(hosted.custody);
  operation.operation.Reset();hosted.custody.reset();route.lock.reset();
  Check(!original_owner.expired()&&!host_owner.expired()&&result.lease->writer_operation_uuid()==Id(234),
      "credential proof alone retains complete original server owner as well as exact native writer operation");
  allocation_budget=0;const auto declarations=server::SelectNativeLocalServiceStartupDeclarations(*result.lease);
  const auto rights=result.lease->ProjectAuthorization(graph.workspace);const auto remaining=allocation_budget;allocation_budget=-1;
  Check(declarations.ok()&&rights.ok()&&remaining==0&&rights.projection.Allows(catalog::CatalogSecurityRight::CONNECT)&&!rights.projection.Allows(catalog::CatalogSecurityRight::CATALOG_MUTATE),
      "hosted proof reads exact committed policy and rights without an allocation or invented catalog privilege");
  server::StartupCredentialSource::Outcome revoke;
  std::thread revoker([&]{revoke=custody.source.Revoke({Id(231),Id(236),7,
      server::StartupCredentialSource::Mutex::Clock::now()+std::chrono::milliseconds(5),{}});});revoker.join();
  Check(revoke.error==server::StartupCredentialSource::Error::wait,"hosted comparison retains actual protected source generation fence");
  result.lease.reset();
  Check(original_owner.expired()&&host_owner.expired(),"last proof releases selected guards before full original host custody");
  Check(custody.source.Revoke({Id(231),Id(236),7,{},{}}).ok(),"owning thread can revoke source after hosted proof retirement");
  custody.lease.reset();prepared.workspace={};graph.workspace={};
  memory.memory={};persistent.memory={};transient.memory={};reading.memory={};graph_memory.memory={};
  memory.Empty();persistent.Empty();transient.Empty();reading.Empty();graph_memory.Empty();
}
void Success(unsigned profile,bool indexed,int death_mode=0,bool discover=false) {
  CredentialNativeFixture fixture(profile,indexed);const auto writes=stage_writes,syncs=stage_syncs;
  const runtime_security::NativeRuntimeAuthorizationLimits graph_limits{64,64,100000};
  LeafMemoryFixture graph_memory(runtime_security::NativeRuntimeAuthorizationWorkspaceBytes(graph_limits));
  auto graph=runtime_security::PrepareNativeRuntimeAuthorizationProjection(graph_limits,graph_memory.memory,graph_memory.binding);
  Check(graph.ok(),"rights projection backing prepared before native/credential guards");
  OnActualSource(fixture,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived){
    if(discover){request.security.catalog_selection=runtime_security::NativeRuntimeCatalogSelection::discover_selected;
      request.security.configuration_relation={};request.security.security_relation={};}
    const auto calls=password_calls;auto result=Verify(request,source,workspace,credential,derived);
    if(!result.ok())std::cerr<<"positive credential="<<int(result.error)<<" verifier="<<int(result.verifier_error)<<" source="<<int(result.source_error)<<'\n';
    Check(result.ok()&&password_calls==calls+1,"real PBKDF2 against actual committed native verifier");
    Check(!source&&!workspace&&!credential.binding()&&Zero(derived),"success transfers all fences and erases actual derived secret");
    Check(result.lease->binding().binding_uuid==Id(180)&&result.lease->principal().principal_uuid==Id(200)&&
        result.lease->principal().security_context_generation==9&&result.lease->principal().security_generation==11&&
        result.lease->provider().provider_uuid==Id(210)&&result.lease->provider().generation==1&&
        result.lease->credential_binding().generation==7&&result.lease->security_records().size()==2,
        "source/provider/credential generations stay distinct and exact real grants retained");
    allocation_budget=0;const auto selected=server::SelectNativeLocalServiceStartupDeclarations(*result.lease);
    const auto selection_budget=allocation_budget;allocation_budget=-1;
    Check(selected.ok()&&selection_budget==0&&selected.declarations->posture.profile_uuid==Id(52)&&
        selected.declarations->posture.area==catalog::BootstrapPolicyArea::default_security_posture&&/*3b*/
        selected.declarations->posture.mode==catalog::BootstrapPolicyMode::deny_by_default&&
        selected.declarations->pack.policy_pack_uuid==security_fixture::Id(9000)&&selected.declarations->pack.generation==1&&
        selected.declarations->posture.generation==1&&result.lease->binding().policy_epoch==31&&
        !selected.declarations->pack_version_uuid.is_nil()&&!selected.declarations->posture_version_uuid.is_nil(),
        "same actual retained configuration selects exact pack/posture without allocation or conflating context epochs");
    allocation_budget=0;
    const auto rights=result.lease->ProjectAuthorization(graph.workspace);
    const auto graph_budget=allocation_budget;allocation_budget=-1;
    Check(rights.ok()&&graph_budget==0&&rights.projection.Allows(catalog::CatalogSecurityRight::CONNECT)&&
        !rights.projection.Allows(catalog::CatalogSecurityRight::CATALOG_MUTATE)&&rights.projection.grants().size()==1&&
        rights.projection.principal().security_context_generation==9&&
        rights.projection.binding().policy_epoch==31,
        "verified credential projects only its actual retained rights and independent context generations");
    const auto row=result.lease->security_records().front().object_uuid;
    auto moved=std::move(*result.lease);Check(!result.ok()&&!result.lease->valid()&&moved.valid()&&moved.security_records().front().object_uuid==row,
        "proof move transfers original backing and invalidates old proof without copying secret");
    Check(!server::SelectNativeLocalServiceStartupDeclarations(*result.lease).ok()&&
        server::SelectNativeLocalServiceStartupDeclarations(moved).ok(),"declaration selection cannot reuse moved-from credential custody");
    Check(!result.lease->ProjectAuthorization(graph.workspace).ok(),
        "moved-from credential proof cannot project retained native rights");
    if(profile==0&&!indexed&&!death_mode)InheritedCredentialRefusals([&](unsigned mode){
      if(mode==0)(void)moved.binding();
      if(mode==1){auto inherited=std::move(moved);(void)inherited;}
      if(mode==2)(void)result.lease->valid();
      if(mode==3){auto inherited=std::move(*result.lease);(void)inherited;}
    });
    if(death_mode){std::set_terminate([]{::_exit(73);});
      if(death_mode==1){std::thread other([&]{(void)moved.binding();});other.join();}
      if(death_mode==2){std::thread other([&]{auto foreign=std::move(moved);(void)foreign;});other.join();}
      if(death_mode==3)(void)result.lease->binding();
      if(death_mode==4){std::thread other([&]{(void)moved.ProjectAuthorization(graph.workspace);});other.join();}
      if(death_mode==5){std::thread other([&]{(void)result.lease->ProjectAuthorization(graph.workspace);});other.join();}
      ::_exit(74);}
  });
  graph.workspace={};graph_memory.memory={};graph_memory.Empty();
  Check(stage_writes==writes&&stage_syncs==syncs,"observation/authentication never creates or publishes BEGIN/storage effects");
}
void Refusals(CredentialCryptoOwner& foreign) {
  for(unsigned epoch=0;epoch<2;++epoch){
    CredentialNativeFixture stale_source(0);
    SecurityFixture::BindingEpochsOnDevice(stale_source.device,0,stale_source.receipt.relations[4],epoch?1:2,epoch?2:1);
    OnActualSource(stale_source,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived){
      const auto calls=password_calls;const auto refused=Verify(request,source,workspace,credential,derived);
      Refused(refused,CredentialError::security_source_failure);
      Check(refused.security_error==(epoch?SecurityError::binding_security_epoch_mismatch:SecurityError::binding_catalog_generation_mismatch)&&
          refused.expected_generation==1&&refused.observed_generation==2&&calls==password_calls&&
          source&&workspace&&credential.binding()&&Zero(derived),
          "actual future native binding provenance refuses before PBKDF2, preserving exact root generation cause and all original owners");
    });
  }
  {
    CredentialNativeFixture older_binding(0);
    SecurityFixture::SelectedCatalogEpochsOnDevice(older_binding.device,0,older_binding.budget,2,4,19,23);
    OnActualSource(older_binding,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived){
      const auto compared=Verify(request,source,workspace,credential,derived);
      Check(compared.ok()&&compared.lease->binding().catalog_generation==1&&compared.lease->binding().security_epoch==1&&
          compared.lease->selected_catalog().catalog_generation==2&&compared.lease->selected_catalog().security_epoch==4&&
          compared.lease->selected_catalog().schema_epoch==19&&compared.lease->selected_catalog().resource_epoch==23&&Zero(derived),
          "unchanged visible binding remains eligible with distinct actual root epochs; comparison does not activate a session");
    });
  }
  CredentialNativeFixture fixture(0);
  OnActualSource(fixture,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived){
    const auto retained=credential.binding();const auto password_pointer=credential.credential().data();
    const auto retained_owner=[&]{Check(bool(source)&&bool(workspace)&&credential.binding()&&credential.credential().data()==password_pointer&&
        credential.binding()->generation==retained->generation,"failed verification leaves actual source/workspace/protected credential custody intact");};
    auto bad=request;bad.security.runtime_binding_generation=2;auto stale=Verify(bad,source,workspace,credential,derived);
    Refused(stale,CredentialError::security_source_failure);Check(stale.security_error==SecurityError::binding_generation_mismatch,"stale exact runtime generation cause");retained_owner();
    bad=request;bad.security.database_uuid=Id(250);Refused(Verify(bad,source,workspace,credential,derived),CredentialError::protected_workspace_required);retained_owner();
    bad=request;bad.security.maximum_retained_image_bytes=1;auto bounded=Verify(bad,source,workspace,credential,derived);
    Refused(bounded,CredentialError::security_source_failure);retained_owner();
    std::stop_source stop;stop.request_stop();bad=request;bad.stop=stop.get_token();const auto calls=password_calls;
    Refused(Verify(bad,source,workspace,credential,derived),CredentialError::cancelled);Check(password_calls==calls,"pre-cancellation performs no password provider operation");retained_owner();
    password_provider_fault=true;auto failed=Verify(request,source,workspace,credential,derived);Refused(failed,CredentialError::provider_failure);
    Check(failed.verifier_error==runtime_security::LocalPasswordCredentialError::provider_failure&&Zero(derived),"partial provider output erased with exact typed cause");retained_owner();
    std::stop_source after;bad=request;bad.stop=after.get_token();password_cancel=&after;
    Refused(Verify(bad,source,workspace,credential,derived),CredentialError::cancelled);password_cancel=nullptr;
    Check(Zero(derived),"post-provider cancellation erases secret and publishes no proof");retained_owner();
    reads=0;track_reads=true;read_fault=1;auto io=Verify(request,source,workspace,credential,derived);read_fault=0;track_reads=false;
    Refused(io,CredentialError::security_source_failure);Check(io.io_failure&&!io.io_failure->ok()&&io.io_failure_filespace_uuid==Id(2),"actual I/O failure retains physical cause");retained_owner();
  });
  // Owner Check/Snapshot and scope admission happen before acquiring ANY
  // device guard. Public source hashing here is not credential admission; the
  // credential gate must reject this actual foreign database crypto scope.
  foreign.With([&]{OnActualSource(fixture,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived){
    auto wrong=Verify(request,source,workspace,credential,derived);Refused(wrong,CredentialError::crypto_scope_unavailable);
    Check(wrong.crypto_error==hash::CryptoMemoryError::invalid_binding&&source&&workspace&&credential.binding()&&Zero(derived),
        "actual foreign database crypto scope rejected without consuming input owners");});});
  for(unsigned mismatch=1;mismatch<=3;++mismatch)OnActualSource(fixture,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived){
    Refused(Verify(request,source,workspace,credential,derived),CredentialError::credential_binding_mismatch);
    Check(source&&workspace&&credential.binding()&&Zero(derived),"foreign principal/provider/reference refuses without consuming owners");},mismatch);
  OnActualSource(fixture,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived){
    auto result=Verify(request,source,workspace,credential,derived);Refused(result,CredentialError::credential_rejected);
    Check(result.verifier_error==runtime_security::LocalPasswordCredentialError::mismatch&&Zero(derived),"wrong actual protected password is mismatch not malformed verifier");},0,true);
  for(unsigned kind=0;kind<2;++kind)OnActualSource(fixture,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived){
    Refused(Verify(request,source,workspace,credential,derived),CredentialError::protected_workspace_required);
    Check(source&&workspace&&credential.binding(),"invalid protected workspace retains all input custody");},0,false,kind?32:31,kind?250:1);
  const std::array variants{CredentialVariant::malformed_verifier,CredentialVariant::inactive_principal,CredentialVariant::retired_principal,
    CredentialVariant::retired_binding,CredentialVariant::external_binding,
    CredentialVariant::absent_provider,CredentialVariant::stale_provider,CredentialVariant::wrong_provider_class,CredentialVariant::retired_provider};
  for(auto variant:variants){CredentialNativeFixture invalid(0,false,variant);
    OnActualSource(invalid,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived){
      auto result=Verify(request,source,workspace,credential,derived);
      const auto expected=variant==CredentialVariant::malformed_verifier?CredentialError::credential_rejected:
        variant==CredentialVariant::inactive_principal||variant==CredentialVariant::retired_principal||
        variant==CredentialVariant::retired_binding||variant==CredentialVariant::external_binding?CredentialError::security_source_failure:
        variant==CredentialVariant::absent_provider?CredentialError::provider_absent:variant==CredentialVariant::stale_provider?CredentialError::provider_generation_mismatch:
        variant==CredentialVariant::retired_provider?CredentialError::provider_inactive:CredentialError::provider_invalid;
      Refused(result,expected);Check(source&&workspace&&credential.binding()&&Zero(derived),"actual malformed/stale/retired native declarations leave no partial proof");
      if(variant==CredentialVariant::malformed_verifier)Check(result.verifier_error==runtime_security::LocalPasswordCredentialError::invalid_verifier,
          "native stored malformed verifier cause distinct from wrong password");
    });}
  CredentialNativeFixture default_disabled(0,false,CredentialVariant::disabled_provider);
  const auto before_writes=stage_writes,before_syncs=stage_syncs;
  OnActualSource(default_disabled,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived){
    auto observed=Verify(request,source,workspace,credential,derived);
    Check(observed.ok()&&!observed.lease->provider().enabled_by_default&&Zero(derived),
        "real comparison preserves default-disabled declaration without claiming current provider activation");
  });
  Check(stage_writes==before_writes&&stage_syncs==before_syncs,
      "default-disabled credential comparison publishes no activation or other storage effects");
}
void SelectionRefusals(){
  using V=CredentialVariant;using E=server::NativeLocalServiceStartupSelectionError;
  const std::array cases{std::pair{V::absent_posture,E::policy_absent},std::pair{V::retired_posture,E::policy_inactive},
      std::pair{V::wrong_posture_class,E::policy_invalid},std::pair{V::wrong_posture_mode,E::posture_not_supported},
      std::pair{V::foreign_posture_pack,E::pack_binding_mismatch},std::pair{V::stale_posture_pack,E::pack_binding_mismatch},
      std::pair{V::absent_pack,E::pack_absent},std::pair{V::retired_pack,E::pack_inactive},
      std::pair{V::wrong_pack_class,E::pack_invalid},std::pair{V::stale_pack_reference,E::pack_binding_mismatch},
      std::pair{V::posture_resource,E::posture_not_supported}};
  for(const auto& [variant,expected]:cases){CredentialNativeFixture fixture(0,false,variant);
    const auto writes=stage_writes,syncs=stage_syncs;
    OnActualSource(fixture,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived){
      auto compared=Verify(request,source,workspace,credential,derived);
      Check(compared.ok(),"credential comparison is distinct from actual selected policy/pack validation");
      allocation_budget=0;const auto selected=server::SelectNativeLocalServiceStartupDeclarations(*compared.lease);
      const auto remaining=allocation_budget;allocation_budget=-1;
      Check(!selected.ok()&&!selected.declarations&&selected.error==expected&&!selected.failing_object_uuid.is_nil()&&
          remaining==0&&compared.lease->valid()&&Zero(derived),
          "actual native policy/pack refusal preserves precise binary cause and original custody with no partial selection");
    });
    Check(stage_writes==writes&&stage_syncs==syncs,"refused startup declaration selection has no physical effects");
  }
}
void PreparationFaults(){const db::NativeCatalogRelationMemoryLimits limits{Profile(0),1,16,64,64,{4,16*static_cast<std::size_t>(sizes[0])}};
  const auto bytes=server::NativeRuntimePrincipalCredentialWorkspaceBytes(limits);
  // Each visibility reader has an observation arena and a relation's overhead,
  // root, Btree and one arena per maximum base leaf; security adds its records.
  const auto physical_allocations=1+2*(4+limits.maximum_base_pages);
  // Measure THIS complete successful prepare, excluding admission and explicit
  // allocating snapshots. Never guess a fixed allocation-site ceiling: every
  // real retained base-leaf workspace has its own allocator/bookkeeping work.
  const auto allocation_sites=[&]{LeafMemoryFixture memory(bytes);
    observed_allocations=0;count_allocations=true;
    auto prepared=server::PrepareNativeRuntimePrincipalCredential(limits,memory.memory,memory.binding);
    count_allocations=false;const auto sites=observed_allocations;
    const auto actual=memory.manager.Snapshot();
    Check(prepared.ok()&&actual.current_bytes==bytes&&actual.active_allocation_count==physical_allocations&&
        actual.reserved_capacity_bytes==0&&memory.ledger.Snapshot().current_bytes==bytes,
        "measured baseline owns every actual admitted preparation backing");
    prepared.workspace={};const auto released=memory.manager.Snapshot();
    Check(!released.current_bytes&&!released.active_allocation_count&&released.reserved_capacity_bytes==bytes,
        "measured baseline releases every physical owner before its capacity");
    memory.memory={};memory.Empty();return sites;}();
  Check(allocation_sites&&allocation_sites<static_cast<unsigned long>(std::numeric_limits<long>::max()),
      "actual preparation allocation count fits complete checked fault-position range");
  bool completed=false;unsigned refused=0,reporting_only=0;
  for(unsigned long fault=0;fault<=allocation_sites&&!completed;++fault){LeafMemoryFixture memory(bytes);
    const auto before=memory.manager.Snapshot();
    Check(!before.current_bytes&&!before.active_allocation_count&&before.reserved_capacity_bytes==bytes,
        "preparation fault attempt starts with real reserved credit and no physical payload");
    allocation_budget=fault;
    auto prepared=server::PrepareNativeRuntimePrincipalCredential(limits,memory.memory,memory.binding);
    const auto remaining=allocation_budget;allocation_budget=-1;
    const auto after=memory.manager.Snapshot();
    if(!prepared.ok()){++refused;Check(remaining==-1&&!prepared.workspace,
        "each consumed allocation refusal publishes neither partial security nor partial provider reader");}
    else {
      Check(bool(prepared.workspace)&&after.current_bytes==bytes&&after.active_allocation_count==physical_allocations&&
          after.reserved_capacity_bytes==0&&memory.ledger.Snapshot().current_bytes==bytes,
          "successful preparation retains every real backing and exact physical/hierarchical charges");
      if(remaining==-1){
        // Core memory67–71: failure of optional reporting AFTER physical commit
        // must not turn real owned backing into a false allocation refusal.
        // Classify it explicitly and keep sweeping: it is NOT terminal proof.
        ++reporting_only;Check(after.telemetry_truncation_count>before.telemetry_truncation_count,
            "consumed reporting-only fault preserves complete backing and records actual telemetry loss");
      }else {completed=true;Check(remaining>=0,"terminal successful preparation has no consumed hidden allocation fault");}
    }
    prepared.workspace={};const auto released=memory.manager.Snapshot();
    Check(!released.current_bytes&&!released.active_allocation_count&&released.reserved_capacity_bytes==bytes&&
        memory.ledger.Snapshot().current_bytes==bytes,"all successful/refused preparation payloads released before original capacity");
    memory.memory={};memory.Empty();}
  Check(completed&&refused&&reporting_only,"complete backing/refusal/reporting fault sweep reaches genuine unconsumed terminal success");
}
}
extern "C" int __real_PKCS5_PBKDF2_HMAC(const char*,int,const unsigned char*,int,int,const EVP_MD*,int,unsigned char*);
extern "C" int __wrap_PKCS5_PBKDF2_HMAC(const char* p,int pn,const unsigned char* s,int sn,int iterations,const EVP_MD* md,int n,unsigned char* out){
  ++password_calls;if(password_provider_fault){password_provider_fault=false;if(n>0)out[0]=0xa5;return 0;}
  const auto result=__real_PKCS5_PBKDF2_HMAC(p,pn,s,sn,iterations,md,n,out);
  if(password_cancel)password_cancel->request_stop();return result;
}
// 3a-2 known-answer vector: the same password verified through the text
// fingerprint and through the typed binary parts of that fingerprint gives
// the same verdict -- both accept the right password, both refuse a wrong one
// as a mismatch -- and each runs the one PBKDF2 derivation exactly once.
void KnownAnswerCredential(){
  const auto parts=VerifierParts(verifier);
  const runtime_security::LocalPasswordStoredVerifier stored{parts.iterations,
      std::span<const unsigned char,16>(parts.salt),std::span<const unsigned char,32>(parts.verifier)};
  std::array<std::byte,32> derived{};
  const auto text=[&](std::string_view candidate){return runtime_security::VerifyLocalPasswordCredential(verifier,candidate,derived).error;};
  const auto binary=[&](std::string_view candidate){return runtime_security::VerifyLocalPasswordCredential(stored,candidate,derived).error;};
  using LE=runtime_security::LocalPasswordCredentialError;
  for(const auto candidate:{password,std::string_view("DBLC013G-fixture-passwore"),std::string_view("wrong")}){
    const auto calls=password_calls;const auto a=text(candidate);const auto after_text=password_calls;const auto b=binary(candidate);
    Check(a==b&&(candidate==password?a==LE::none:a==LE::mismatch),"text and binary verifier forms give the same verdict");
    Check(after_text==calls+1&&password_calls==after_text+1,"each form runs the shared PBKDF2 derivation once");
    Check(std::all_of(derived.begin(),derived.end(),[](std::byte x){return x==std::byte{0};}),"the derived workspace is erased");
  }
  // The binary form keeps the text form's admission rules.
  Check(binary("")==LE::invalid_credential&&text("")==LE::invalid_credential,"empty password refused by both forms");
  auto low=stored;low.iterations=599999;
  Check(runtime_security::VerifyLocalPasswordCredential(low,password,derived).error==LE::invalid_verifier,"iterations below the floor refused");
  std::array<unsigned char,16> zero_salt{};auto zeroed=stored;zeroed.salt=zero_salt;
  Check(runtime_security::VerifyLocalPasswordCredential(zeroed,password,derived).error==LE::invalid_verifier,"an all-zero salt refused");
  const runtime_security::LocalPasswordStoredVerifier aliased{parts.iterations,
      std::span<const unsigned char,16>(reinterpret_cast<const unsigned char*>(derived.data()),16),stored.verifier};
  Check(runtime_security::VerifyLocalPasswordCredential(aliased,password,derived).error==LE::invalid_workspace,"a workspace aliasing the salt refused");
}
int CredentialMain(int argc,char** argv){
  ParentOwnedArtifacts artifacts;
  const int death=argc==2?std::atoi(argv[1]):0;
  if(!death)for(int mode=1;mode<=8;++mode){const auto pid=::fork();Check(pid>=0,"owned credential thread-affinity child");
    if(!pid){const std::string option=std::to_string(mode);::execl(argv[0],argv[0],option.c_str(),nullptr);::_exit(72);}
    int status=0;Check(::waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==73,"foreign access/move and moved-from access terminate before custody access");}
  std::optional<CredentialCryptoOwner> process,database,foreign;bool installed=false;int outcome=0;
  try {
  process.emplace(0,240,4*1024*1024);database.emplace(1,244,2*1024*1024);foreign.emplace(250,248,128*1024);
  Check(process->owner.InstallProcessAdapter().ok(),"actual process allocator installed before first OpenSSL allocation");installed=true;
  database->With([&]{if(death){if(death<=5)Success(0,false,death);else WriterCredentials(0,false,death);return;}
    for(unsigned profile=0;profile<6;++profile)for(bool indexed:{false,true}){Success(profile,indexed);Success(profile,indexed,0,true);}  // 4096 tentative: OLD 5 profiles, NEW 6
    for(unsigned profile=0;profile<6;++profile)for(bool indexed:{false,true})WriterCredentials(profile,indexed);  // 4096 tentative: OLD 5 profiles, NEW 6
    for(unsigned profile=0;profile<6;++profile)for(bool indexed:{false,true})HostedCredentials(profile,indexed);  // 4096 tentative: OLD 5 profiles, NEW 6
    for(unsigned profile=0;profile<6;++profile)for(bool indexed:{false,true})HostedCredentials(profile,indexed,true);  // 4096 tentative: OLD 5 profiles, NEW 6
    Refusals(*foreign);SelectionRefusals();PreparationFaults();KnownAnswerCredential();});
  // No implicit process fallback: construct/read selected source under a real
  // database scope, then explicitly execute the gate without an active scope.
  std::optional<CredentialNativeFixture> no_scope;
  database->With([&]{no_scope.emplace(0);});
  OnActualSource(*no_scope,[&](auto& request,auto& source,auto& workspace,auto& credential,const auto& derived){
    auto result=Verify(request,source,workspace,credential,derived);Refused(result,CredentialError::crypto_scope_unavailable);
    Check(result.crypto_error==hash::CryptoMemoryError::no_explicit_scope&&source&&workspace&&credential.binding(),"process pool never substitutes an explicit database scope");});
  no_scope.reset();
  }catch(const std::exception& e){allocation_budget=-1;read_fault=0;track_reads=false;password_cancel=nullptr;
    std::cerr<<"native runtime principal credential FAIL "<<e.what()<<" checks="<<checks<<'\n';outcome=1;}
  // The try block has unwound every native guard/credential use lease and every
  // lexical scope before provider cleanup; do not try to drain active users.
  if(installed){OPENSSL_thread_stop();OPENSSL_cleanup();
    Check(hash::StopCryptoMemoryAdapter()==hash::CryptoMemoryError::none,"terminal provider allocator drained");}
  if(foreign)foreign->Close();if(database)database->Close();if(process)process->Close();
  artifacts.Cleanup();if(!outcome)std::cout<<"native runtime principal credential PASS "<<checks<<" checks\n";return outcome;
}
int main(int argc,char** argv){try{return CredentialMain(argc,argv);}catch(const std::exception& e){std::cerr<<"native credential owner cleanup FAIL "<<e.what()<<'\n';return 1;}}
#undef Check
