// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "registry/function_registry.hpp"
#include "registry/function_seed_registry.hpp"
#include "metadata/function_hardening.hpp"
#include "metadata/function_parser_projection.hpp"
#include "common/function_result_helpers.hpp"
#include "families/crypto_hash/crypto_hash_function_landing_zone.hpp"
#include "sblr/sblr_aggregate_window_runtime.hpp"
#include "sblr/sblr_function_diagnostic.hpp"
#include "sblr/sblr_block_runtime.hpp"
#include "sblr/sblr_projection_value_runtime.hpp"
#include "internal_api/api_types.hpp"
#include "blake3_digest.hpp"
#include "scrypt_kdf.hpp"
#include "openpgp_armor.hpp"
#include "../../src/core/common/crypto_random.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <new>
#include <thread>
#include <type_traits>
#include <openssl/evp.h>
#include <openssl/hmac.h>

namespace f = scratchbird::engine::functions;
namespace s = scratchbird::engine::sblr;
namespace {
std::atomic<long> fail_after{-1};
unsigned checks = 0, failures = 0, allocation_faults = 0;
thread_local bool rng_armed=false;
thread_local int rng_result=1, rng_prefix=16, rng_interceptions=0;
thread_local bool rng_watch=false, rng_cleared=false;
thread_local void* rng_scratch=nullptr;
thread_local std::size_t rng_cleansed_bytes=0;
thread_local int rng_requested=0;
thread_local bool rng_supplied=false;
thread_local std::array<unsigned char,1024> rng_bytes{};
thread_local bool salt_cleanup_watch=false;
thread_local std::string_view expected_salt{};
thread_local unsigned salt_result_cleanses=0;
thread_local std::size_t hash_copy_extent=0;
thread_local unsigned hash_input_copies=0;
thread_local bool digest_armed=false;
thread_local int digest_result=1, digest_interceptions=0;
thread_local unsigned digest_length=32;
thread_local bool hmac_armed=false, hmac_watch=false;
thread_local int hmac_return=1, hmac_interceptions=0;
thread_local unsigned hmac_length=32, hmac_cleanses=0;
thread_local void* hmac_scratch=nullptr;
thread_local bool hmac_cleared=false;
thread_local bool scrypt_armed=false,scrypt_watch=false,scrypt_cleared=false;
thread_local int scrypt_return=1,scrypt_interceptions=0;
thread_local std::size_t scrypt_prefix=0,scrypt_scratch_size=0,scrypt_cleanses=0;
thread_local void* scrypt_scratch=nullptr;
thread_local std::array<std::uint64_t,4> scrypt_parameters{};
thread_local std::size_t scrypt_expected_workspace=2432;
thread_local std::array<unsigned char,64> secret_expected{};
thread_local void* scrypt_workspace_allocation=nullptr;
thread_local unsigned secret_allocation_count=0;
thread_local bool prepared_while_workspace_live=false;
struct SecretAllocation {void* address=nullptr;std::size_t size=0;};
thread_local std::array<SecretAllocation,128> secret_allocations{};
thread_local bool secret_deallocation_watch=false,secret_tracking_overflow=false;
thread_local bool armor_secret_watch=false;
thread_local unsigned uncleared_secret_frees=0;
void ObserveSecretAllocation(void* address,std::size_t size) noexcept {
  if(hash_copy_extent&&size==hash_copy_extent)++hash_input_copies;
  if(scrypt_watch&&scrypt_expected_workspace&&size==scrypt_expected_workspace){scrypt_scratch=address;scrypt_scratch_size=size;scrypt_workspace_allocation=address;}
  if(!secret_deallocation_watch||(size!=64&&!(armor_secret_watch&&size==65)))return;
  if(++secret_allocation_count==2&&scrypt_workspace_allocation)prepared_while_workspace_live=true;
  for(auto& slot:secret_allocations)if(!slot.address){slot={address,size};return;}
  secret_tracking_overflow=true;
}
void ReleaseObservedAllocation(void* address) noexcept {
  if(address==scrypt_workspace_allocation)scrypt_workspace_allocation=nullptr;
  if(!secret_deallocation_watch){std::free(address);return;}
  for(auto& slot:secret_allocations)if(slot.address==address&&address) {
    if(secret_deallocation_watch) {
      bool secret=true;
      for(std::size_t i=0;i<64;++i)secret=secret&&static_cast<unsigned char*>(address)[i]==secret_expected[i];
      if(secret)++uncleared_secret_frees;
    }
    slot={};break;
  }
  std::free(address);
}
}
extern "C" int __real_EVP_PBE_scrypt(const char*,std::size_t,const unsigned char*,std::size_t,std::uint64_t,std::uint64_t,std::uint64_t,std::uint64_t,unsigned char*,std::size_t);
extern "C" int __wrap_EVP_PBE_scrypt(const char* password,std::size_t password_size,const unsigned char* salt,std::size_t salt_size,std::uint64_t n,std::uint64_t r,std::uint64_t p,std::uint64_t maxmem,unsigned char* out,std::size_t size) {
  scrypt_parameters={n,r,p,size};
  if(!scrypt_armed)return __real_EVP_PBE_scrypt(password,password_size,salt,salt_size,n,r,p,maxmem,out,size);
  scrypt_armed=false;++scrypt_interceptions;
  for(std::size_t i=0;i<size&&i<scrypt_prefix;++i)out[i]=static_cast<unsigned char>(0xb0+i);
  return scrypt_return;
}
extern "C" void __real_OPENSSL_cleanse(void*,std::size_t);
extern "C" void __wrap_OPENSSL_cleanse(void* bytes,std::size_t count) {
  if(salt_cleanup_watch&&count==expected_salt.size()&&
     std::memcmp(bytes,expected_salt.data(),count)==0)++salt_result_cleanses;
  __real_OPENSSL_cleanse(bytes,count);
  if(bytes==scrypt_scratch) {
    ++scrypt_cleanses;scrypt_cleared=count==scrypt_scratch_size;
    for(std::size_t i=0;i<count;++i)scrypt_cleared=scrypt_cleared&&static_cast<unsigned char*>(bytes)[i]==0;
    scrypt_scratch=nullptr;
  }
  if(bytes==rng_scratch) {
    rng_cleansed_bytes=count;rng_cleared=true;
    for(std::size_t i=0;i<count;++i)rng_cleared=rng_cleared&&static_cast<unsigned char*>(bytes)[i]==0;
    rng_scratch=nullptr;
  }
  if(bytes==hmac_scratch) {
    ++hmac_cleanses;hmac_cleared=count==EVP_MAX_MD_SIZE;
    for(std::size_t i=0;i<count;++i)hmac_cleared=hmac_cleared&&static_cast<unsigned char*>(bytes)[i]==0;
    hmac_scratch=nullptr;
  }
}
extern "C" unsigned char* __real_HMAC(const EVP_MD*,const void*,int,const unsigned char*,std::size_t,unsigned char*,unsigned int*);
extern "C" unsigned char* __wrap_HMAC(const EVP_MD* md,const void* key,int key_length,const unsigned char* data,std::size_t size,unsigned char* out,unsigned int* length) {
  if(hmac_watch)hmac_scratch=out;
  if(!hmac_armed)return __real_HMAC(md,key,key_length,data,size,out,length);
  hmac_armed=false;++hmac_interceptions;
  for(unsigned i=0;i<hmac_length&&i<EVP_MAX_MD_SIZE;++i)out[i]=static_cast<unsigned char>(0xb0+i);
  *length=hmac_length;
  return hmac_return==0?nullptr:(hmac_return==1?out:out+1);
}
extern "C" int __real_EVP_Digest(const void*,std::size_t,unsigned char*,unsigned int*,const EVP_MD*,ENGINE*);
extern "C" int __wrap_EVP_Digest(const void* data,std::size_t count,unsigned char* out,unsigned int* length,const EVP_MD* type,ENGINE* impl) {
  if(!digest_armed)return __real_EVP_Digest(data,count,out,length,type,impl);
  digest_armed=false;++digest_interceptions;
  for(unsigned i=0;i<digest_length&&i<EVP_MAX_MD_SIZE;++i)out[i]=static_cast<unsigned char>(0xc0+i);
  *length=digest_length;
  return digest_result;
}
extern "C" int __real_RAND_bytes(unsigned char*,int);
extern "C" int __wrap_RAND_bytes(unsigned char* out,int count) {
  if(!rng_armed)return __real_RAND_bytes(out,count);
  if(rng_watch)rng_scratch=out;
  rng_requested=count;
  rng_armed=false;++rng_interceptions;
  for(int i=0;i<count&&i<rng_prefix;++i)out[i]=rng_supplied?rng_bytes[i]:static_cast<unsigned char>(0xa0+i);
  return rng_result;
}
void* operator new(std::size_t n) {
  auto remaining = fail_after.load();
  if (remaining >= 0) {
    if (!remaining) throw std::bad_alloc();
    --fail_after;
  }
  if (auto* p = std::malloc(n ? n : 1)) {ObserveSecretAllocation(p,n);return p;}
  throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { ReleaseObservedAllocation(p); }
void operator delete[](void* p) noexcept { ReleaseObservedAllocation(p); }
void operator delete(void* p, std::size_t) noexcept { ReleaseObservedAllocation(p); }
void operator delete[](void* p, std::size_t) noexcept { ReleaseObservedAllocation(p); }

namespace {
void Check(bool ok, const char* why) {
  ++checks;
  if (!ok && ++failures < 20) std::cerr << "FAIL " << why << '\n';
}
constexpr f::FunctionUuid Base() {
  return {{0x01, 0x9f, 0x11, 0x22, 0x33, 0x44, 0x75, 0x66,
           0x87, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee}};
}
f::FunctionRegistryEntry Entry(f::FunctionUuid id, std::string name) {
  f::FunctionRegistryEntry entry;
  entry.function_uuid = id;
  entry.function_id = std::move(name);
  entry.family = "data.scalar";
  entry.short_name = "lower";
  entry.implementation_state = f::FunctionImplementationState::implemented_behavior;
  entry.owner_source = "component test input, not execution evidence";
  entry.owner_test = "function_registry_binary_test.cpp";
  return entry;
}
void Admission() {
  f::FunctionRegistry registry;
  Check(registry.empty(), "new registry not empty");
  std::string error;
  Check(!registry.Register(Entry({}, "nil"), &error) && !error.empty(), "nil system identity admitted");
  Check(!registry.Register(Entry(Base(), ""), &error), "empty symbol admitted");
  for (unsigned version = 0; version < 16; ++version) {
    if (version == 7) continue;
    auto id = Base();
    id.bytes[6] = static_cast<unsigned char>((version << 4) | 5);
    Check(!registry.Register(Entry(id, "version"), &error), "non-v7 system function identity admitted");
    Check(registry.LookupByUuid(id) == nullptr, "refused identity published");
  }
  for (unsigned variant = 0; variant < 256; ++variant) {
    if ((variant & 0xc0) == 0x80) continue;
    auto id = Base();
    id.bytes[8] = static_cast<unsigned char>(variant);
    Check(!registry.Register(Entry(id, "variant"), &error), "invalid UUID variant admitted");
  }
  Check(registry.empty(), "refused registrations mutated registry");
  Check(registry.Register(Entry(Base(), "data.scalar.lower")), "valid binary registration failed");
  const auto* original = registry.LookupByUuid(Base());
  Check(original && original == registry.Lookup("data.scalar.lower"), "lookup routes disagree");
  auto other = Base();
  ++other.bytes[15];
  Check(!registry.Register(Entry(Base(), "different symbol"), &error), "duplicate UUID admitted");
  Check(!registry.Register(Entry(other, "data.scalar.lower"), &error), "duplicate symbol admitted");
  Check(!registry.Lookup("different symbol") && !registry.LookupByUuid(other), "duplicate published a partial entry");
  Check(registry.Entries().size() == 1 && registry.LookupByUuid(Base()) == original, "duplicate changed original entry");
  Check(f::ValidateFunctionRegistryForClosure(registry).empty(), "binary identity rejected by closure validation");
  auto visible = f::BuildFunctionCatalogExportRow(*original, true);
  auto hidden = f::BuildFunctionCatalogExportRow(*original, false);
  Check(visible.function_uuid == Base() && !visible.metadata_redacted, "catalog export lost binary UUID");
  Check(hidden.function_uuid.is_nil() && hidden.metadata_redacted, "catalog redaction exposed identity");
  for (bool metadata_visible : {false, true}) {
    f::FunctionParserProjectionRequest request;
    request.parser_profile = "sbsql";
    request.metadata_visible = metadata_visible;
    request.include_disabled = true;
    auto rows = f::BuildFunctionParserProjection(registry, request);
    unsigned matches = 0;
    for (const auto& row : rows) {
      Check(!row.parser_has_authority, "metadata projection granted engine authority");
      if (row.canonical_function_id == "data.scalar.lower") {
        ++matches;
        Check(row.function_uuid == (metadata_visible ? Base() : f::FunctionUuid{}), "parser projection changed UUID or leaked redacted identity");
        Check(row.metadata_redacted != metadata_visible && row.parser_may_submit_sblr, "projection flags disagree with resolved metadata");
      } else {
        Check(row.function_uuid.is_nil() && !row.parser_may_submit_sblr, "unresolved metadata invented identity");
      }
    }
    Check(matches > 0, "test did not exercise resolved parser metadata");
  }
}
void AllBytes() {
  std::vector<f::FunctionUuid> identities{Base()};
  for (unsigned byte = 0; byte < 16; ++byte) {
    for (unsigned value = 0; value < 256; ++value) {
      if (value == Base().bytes[byte]) continue;
      if (byte == 6 && (value & 0xf0) != 0x70) continue;
      if (byte == 8 && (value & 0xc0) != 0x80) continue;
      auto id = Base();
      id.bytes[byte] = static_cast<unsigned char>(value);
      identities.push_back(id);
    }
  }
  f::FunctionRegistry registry;
  std::vector<const f::FunctionRegistryEntry*> pointers;
  for (std::size_t i = 0; i < identities.size(); ++i) {
    // Long names make accidental text construction visible to the no-allocation gate.
    Check(registry.Register(Entry(identities[i], "binary-function-identity-test-symbol-" + std::to_string(i))), "full-width identities aliased");
    pointers.push_back(registry.LookupByUuid(identities[i]));
  }
  for (std::size_t i = 0; i < identities.size(); ++i) {
    Check(registry.LookupByUuid(identities[i]) == pointers[i], "insertion invalidated borrowed registry entry");
    Check(pointers[i] && pointers[i]->function_uuid == identities[i], "binary key selected a different entry");
  }
  auto sorted = identities;
  std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
    return std::memcmp(a.bytes.data(), b.bytes.data(), 16) < 0;
  });
  auto entries = registry.Entries();
  Check(entries.size() == sorted.size(), "enumeration lost identities");
  for (std::size_t i = 0; i < std::min(entries.size(), sorted.size()); ++i)
    Check(entries[i].function_uuid == sorted[i], "binary registry ordering differs from independent byte oracle");
  bool allocation_free = true;
  fail_after = 0;
  try {
    for (std::size_t i = 0; i < identities.size(); ++i)
      if (registry.LookupByUuid(identities[i]) != pointers[i]) allocation_free = false;
    if (registry.LookupByUuid({}) != nullptr) allocation_free = false;
  } catch (const std::bad_alloc&) { allocation_free = false; }
  fail_after = -1;
  Check(allocation_free, "binary lookup allocated or returned the wrong entry");
  // Publication is single-owner. Only immutable reads are exercised concurrently.
  std::atomic<bool> stable{true};
  std::vector<std::thread> readers;
  for (unsigned t = 0; t < 4; ++t) readers.emplace_back([&] {
    for (unsigned repeat = 0; repeat < 4; ++repeat)
      for (std::size_t i = 0; i < identities.size(); ++i)
        if (registry.LookupByUuid(identities[i]) != pointers[i]) stable = false;
  });
  for (auto& reader : readers) reader.join();
  Check(stable, "immutable concurrent lookup changed identities");
  auto copied = registry;
  for (auto id : identities) {
    auto* copy = copied.LookupByUuid(id);
    Check(copy && copy->function_uuid == id && copy != registry.LookupByUuid(id), "registry copy retained foreign entry pointers");
  }
  auto moved = std::move(copied);
  for (auto id : identities) Check(moved.LookupByUuid(id) != nullptr, "registry move lost UUID index");
}
void PublicationFailures() {
  auto candidate = Base();
  ++candidate.bytes[15];
  bool completed = false;
  for (long failure = 0; failure < 1024; ++failure) {
    f::FunctionRegistry registry;
    Check(registry.Register(Entry(Base(), "existing-symbol-with-nontrivial-length")), "allocation fixture setup failed");
    const auto* original = registry.LookupByUuid(Base());
    auto input = Entry(candidate, "candidate-symbol-with-nontrivial-length");
    bool threw = false, registered = false;
    fail_after = failure;
    try { registered = registry.Register(std::move(input)); }
    catch (const std::bad_alloc&) { threw = true; }
    fail_after = -1;
    Check(registry.LookupByUuid(Base()) == original, "failed publication changed existing entry address");
    Check(registry.Lookup("existing-symbol-with-nontrivial-length") == original, "failed publication damaged original symbol route");
    if (threw) {
      ++allocation_faults;
      Check(!registry.LookupByUuid(candidate), "allocation failure left UUID-only entry");
      Check(!registry.Lookup("candidate-symbol-with-nontrivial-length"), "allocation failure left symbol-only entry");
      Check(registry.Entries().size() == 1, "allocation failure changed visible registry size");
      Check(registry.Register(Entry(candidate, "candidate-symbol-with-nontrivial-length")), "failed publication poisoned retry");
    } else {
      Check(registered && registry.Entries().size() == 2, "successful publication incomplete");
      Check(registry.LookupByUuid(candidate) == registry.Lookup("candidate-symbol-with-nontrivial-length"), "successful publication routes diverged");
      completed = true;
      break;
    }
  }
  Check(completed && allocation_faults > 3, "allocation sweep did not reach full publication");
}
void ProductionSeeds() {
  const auto package = f::BuildStandardFunctionSeedPackage();
  Check(!package.registry.empty() && !package.catalog_registry.empty(), "standard seed package empty");
  // Frozen source inventory regression, not proof of function execution.
  Check(package.registry.Entries().size() == 986 &&
        package.catalog_registry.Entries().size() == 114 && package.name_rows.size() == 6257,
        "binary migration lost standard seed rows");
  for (const auto& entry : package.registry.Entries()) {
    const auto* by_uuid = package.registry.LookupByUuid(entry.function_uuid);
    Check(by_uuid && by_uuid == package.registry.Lookup(entry.function_id), "standard seed lookup routes disagree");
    Check(scratchbird::core::uuid::IsEngineIdentityUuid(entry.function_uuid), "standard seed is not a system UUIDv7");
  }
  for (const auto& row : package.name_rows) {
    const auto* entry = package.catalog_registry.LookupByUuid(row.function_uuid);
    Check(entry && entry->function_id == row.canonical_function_id, "name seed points to missing or wrong binary catalog function");
    const auto* runtime = package.registry.LookupByUuid(row.function_uuid);
    Check(runtime && runtime->function_id == row.canonical_function_id, "name seed and runtime UUID bindings disagree");
  }
  // These independently fixed bytes preserve an existing canonical seed;
  // constructor and name projection must not regenerate its identity.
  constexpr f::FunctionUuid abs_id{{0x01, 0x9d, 0xe5, 0xfc, 0x24, 0x00, 0x76, 0x71,
                                   0x9f, 0x1b, 0x53, 0x50, 0xd1, 0x34, 0xab, 0x0f}};
  const auto* abs = package.registry.LookupByUuid(abs_id);
  Check(abs && abs->function_id == "sb.scalar.abs", "canonical abs seed identity changed");
  std::cout << package.registry.Entries().size() << " runtime seeds, "
            << package.catalog_registry.Entries().size() << " catalog seeds, "
            << package.name_rows.size() << " name seeds\n";
}
void CallBinding() {
  f::FunctionRegistry registry;
  auto entry = Entry(Base(), "engine-owned-canonical-symbol-with-long-name");
  entry.family = "engine-owned-package-with-long-name";
  Check(registry.Register(entry), "binding fixture registration failed");
  f::FunctionCallContext input;
  input.function_uuid = Base();
  input.function_id = "untrusted-symbol-must-not-select-a-function";
  input.package_name = "untrusted-package-must-not-select-a-handler";
  input.sblr_context.session_uuid = Base();
  input.implementation_state = f::FunctionImplementationState::policy_blocked;
  input.package_state = f::FunctionPackageState::optional;
  input.security_allowed = false;
  input.policy_allowed = false;
  input.dependency_available = false;
  bool completed = false;
  unsigned faults = 0;
  for (long fault = 0; fault < 32; ++fault) {
    auto context = input;
    bool threw = false;
    const f::FunctionRegistryEntry* selected = nullptr;
    fail_after = fault;
    try { selected = registry.BindCallContext(context); }
    catch (const std::bad_alloc&) { threw = true; }
    fail_after = -1;
    Check(context.function_uuid == Base() && context.sblr_context.session_uuid == Base(), "binding changed binary request identity");
    Check(!context.security_allowed && !context.policy_allowed && !context.dependency_available, "binding granted execution gates");
    if (threw) {
      ++faults;
      Check(context.function_id == input.function_id && context.package_name == input.package_name &&
            context.implementation_state == input.implementation_state && context.package_state == input.package_state,
            "binding allocation failure partially replaced authority metadata");
    } else {
      Check(selected == registry.LookupByUuid(Base()) && context.function_id == entry.function_id &&
            context.package_name == entry.family && context.implementation_state == entry.implementation_state &&
            context.package_state == entry.package_state, "binary UUID did not select canonical dispatch metadata");
      completed = true;
      break;
    }
  }
  allocation_faults += faults;
  Check(completed && faults == 2, "binding did not exercise both metadata allocations");
  auto absent = input;
  absent.function_id = entry.function_id;
  absent.function_uuid = {};
  fail_after = 0;
  bool rejected = false;
  try { rejected = registry.BindCallContext(absent) == nullptr; }
  catch (const std::bad_alloc&) {}
  fail_after = -1;
  Check(rejected && absent.function_uuid.is_nil() && absent.package_name == input.package_name,
        "text symbol substituted for missing binary UUID or allocated on missing lookup");
  absent.function_uuid = Base();
  ++absent.function_uuid.bytes[0];
  Check(!registry.BindCallContext(absent), "text symbol overrode unknown binary UUID");
}
void BinaryDiagnostics() {
  s::SblrExecutionContext context;
  std::vector<std::pair<const char*, s::SblrUuid*>> fields = {
      {"cluster_uuid", &context.cluster_uuid}, {"node_uuid", &context.node_uuid},
      {"database_uuid", &context.database_uuid}, {"transaction_uuid", &context.transaction_uuid},
      {"statement_uuid", &context.statement_uuid}, {"user_uuid", &context.user_uuid},
      {"parser_profile_uuid", &context.parser_profile_uuid}, {"security_snapshot_uuid", &context.security_snapshot_uuid}};
  unsigned ordinal = 0;
  for (auto [name, id] : fields) { (void)name; *id = Base(); id->bytes[15] = static_cast<unsigned char>(ordinal++); }
  auto diagnostic = s::MakeSblrRefusalDiagnostic("SB_DIAG_FUNCTION_INVALID_INPUT", context, "invalid input");
  Check(scratchbird::core::uuid::IsEngineIdentityUuid(diagnostic.occurrence_uuid), "diagnostic emission did not issue a binary v7 occurrence");
  auto copied = diagnostic;
  Check(copied.occurrence_uuid == diagnostic.occurrence_uuid, "diagnostic copy replaced source occurrence");
  auto second = s::MakeSblrRefusalDiagnostic("SB_DIAG_FUNCTION_INVALID_INPUT", context, "same code and context");
  Check(second.occurrence_uuid != diagnostic.occurrence_uuid, "distinct diagnostic emissions reused an occurrence");
  for (const auto& [name, id] : fields) {
    unsigned matches = 0;
    for (const auto& field : diagnostic.fields) if (field.key == name) {
      ++matches;
      const auto* value = std::get_if<s::SblrUuid>(&field.value);
      Check(value && *value == *id, "diagnostic lost or rendered a binary context identity");
    }
    Check(matches == 1, "diagnostic context identity missing or duplicated");
  }
  Check(s::ValidateDiagnosticCompleteness(diagnostic, nullptr), "typed diagnostic rejected without detail sink");
  std::vector<std::string> missing{"retained caller detail"};
  Check(s::ValidateDiagnosticCompleteness(diagnostic, &missing) && missing.size() == 1,
        "valid diagnostic damaged caller detail list");
  for (const char* key : {"database_uuid", "statement_uuid", "user_uuid", "security_snapshot_uuid"}) {
    for (unsigned mode = 0; mode < 3; ++mode) {
      auto broken = diagnostic;
      const auto where = std::find_if(broken.fields.begin(), broken.fields.end(), [&](const auto& field) { return field.key == key; });
      if (mode == 0) broken.fields.erase(where);
      else if (mode == 1) where->value = std::string("019f1122-3344-7566-8788-99aabbccddee");
      else broken.fields.push_back(*where);
      Check(!s::ValidateDiagnosticCompleteness(broken, nullptr), "missing/textual/duplicate identity falsely validated without detail sink");
      std::vector<std::string> details;
      Check(!s::ValidateDiagnosticCompleteness(broken, &details) && details.size() == 1 && details.front() == key,
            "diagnostic identity failure not reported consistently");
    }
  }
  auto no_context = s::MakeSblrRefusalDiagnostic("SB_DIAG_FUNCTION_INVALID_INPUT", {}, "before context");
  Check(s::ValidateDiagnosticCompleteness(no_context, nullptr), "explicit binary nil context rejected");
  Check(!s::ValidateDiagnosticCompleteness({}, nullptr), "empty diagnostic falsely validated without detail sink");
  auto no_code = diagnostic;
  no_code.diagnostic_id.clear();
  Check(!s::ValidateDiagnosticCompleteness(no_code, nullptr), "missing diagnostic code validated");
  no_code = diagnostic;
  no_code.message_key.clear();
  Check(!s::ValidateDiagnosticCompleteness(no_code, nullptr), "missing message key validated");
  no_code = diagnostic;
  no_code.occurrence_uuid = {};
  Check(!s::ValidateDiagnosticCompleteness(no_code, nullptr), "missing diagnostic occurrence validated");
  no_code.occurrence_uuid = Base();
  no_code.occurrence_uuid.bytes[6] = 0x45;
  Check(!s::ValidateDiagnosticCompleteness(no_code, nullptr), "non-v7 diagnostic occurrence validated");
  fail_after = 0;
  bool no_allocation = false;
  try { no_allocation = s::ValidateDiagnosticCompleteness(diagnostic, nullptr); }
  catch (const std::bad_alloc&) {}
  fail_after = -1;
  Check(no_allocation, "sink-free completeness validation allocated");
  f::FunctionCallRequest request;
  request.context.sblr_context = context;
  request.context.function_uuid = Base();
  request.context.function_id = "function-under-test";
  const auto result = f::RefuseFunctionConversionInput(request, "bad-number", "invalid conversion");
  Check(!result.result.ok() && result.result.diagnostics.size() == 1, "conversion refusal not preserved");
  if (!result.result.diagnostics.empty()) {
    bool saw_function = false, saw_input = false;
    for (const auto& field : result.result.diagnostics.front().fields) {
      if (field.key == "function_uuid") {
        const auto* value = std::get_if<s::SblrUuid>(&field.value);
        saw_function = value && *value == Base();
      }
      if (field.key == "conversion_input_text") {
        const auto* value = std::get_if<std::string>(&field.value);
        saw_input = value && *value == "bad-number";
      }
    }
    Check(saw_function && saw_input, "binary identity and public conversion text lost their distinct types");
    const auto& source = result.result.diagnostics.front();
    const auto projected = s::FunctionDiagnosticToApi(source);
    Check(projected.occurrence_uuid == source.occurrence_uuid.bytes && projected.code == source.diagnostic_id &&
          projected.fields.size() == 1 && projected.fields.front().key == "conversion_input_text" &&
          projected.fields.front().value == "bad-number", "actual API bridge replaced source occurrence or lost safe conversion field");
    for (unsigned malformed = 0; malformed < 6; ++malformed) {
      auto changed = source;
      auto parameter = std::find_if(changed.fields.begin(), changed.fields.end(), [](const auto& field) { return field.key == "conversion_input_text"; });
      if (malformed == 0) changed.diagnostic_id = "SB_DIAG_EXECUTE_FUNCTION_REFUSED";
      if (malformed == 1) parameter->value = Base();
      if (malformed == 2) parameter->value = std::string(1025, 'x');
      if (malformed == 3) parameter->value = std::string("hidden\0payload", 14);
      if (malformed == 4) changed.fields.push_back(*parameter);
      if (malformed == 5) parameter->value = std::string{};
      const auto filtered = s::FunctionDiagnosticToApi(changed);
      Check(filtered.fields.empty() && filtered.occurrence_uuid == changed.occurrence_uuid.bytes && filtered.error,
            "API bridge disclosed undeclared/malformed/ambiguous private parameter or changed occurrence");
    }
  }
  s::SblrFrameStack stack;
  s::SblrFrame frame;
  frame.frame_uuid = Base();
  frame.routine_object_uuid = context.user_uuid;
  frame.package_object_uuid = context.database_uuid;
  Check(s::PushSblrFrame(&stack, frame, nullptr) && stack.frames.back().frame_uuid == Base() &&
        stack.frames.back().routine_object_uuid == context.user_uuid, "frame stack lost binary identities");
  Check(s::PopSblrFrame(&stack, nullptr) && stack.frames.empty(), "binary frame lifecycle did not finish");
}
void BinaryAggregate() {
  constexpr s::SblrUuid sum_uuid{{0x01,0x9d,0xe5,0xfc,0x24,0x00,0x72,0xe4,0x85,0x49,0x82,0xb2,0xee,0xf5,0xa7,0x77}};
  s::SblrExecutionContext context;
  context.database_uuid = Base();
  s::SblrAggregateWindowState state;
  auto initialize = s::InitializeSblrAggregateState("untrusted-label-not-authority", sum_uuid, "int64", context, &state);
  Check(initialize.ok() && state.function_uuid == sum_uuid && state.function_id == "sb.aggregate.sum",
        "aggregate initializer did not bind through binary UUID");
  for (auto number : {2, 3}) {
    s::SblrAggregateUpdateRequest update;
    update.context = context;
    update.values.push_back(f::MakeInt64Value("int64", number));
    Check(s::UpdateSblrAggregateState(&state, update).ok(), "binary-bound aggregate update failed");
  }
  s::SblrAggregateFinalizeRequest finalize;
  finalize.context = context;
  auto result = s::FinalizeSblrAggregateState(state, finalize);
  Check(result.ok() && result.scalar_values.size() == 1 && result.scalar_values.front().descriptor_id == "int64" &&
        result.scalar_values.front().payload_kind == s::SblrValuePayloadKind::high_precision_numeric_text &&
        result.scalar_values.front().encoded_value == "5", "binary-bound sum did not execute and publish five");
  const auto original = state;
  auto invalid_uuid = sum_uuid;
  ++invalid_uuid.bytes[0];
  Check(!s::InitializeSblrAggregateState("sb.aggregate.sum", invalid_uuid, "int64", context, &state).ok() &&
        state.function_uuid == original.function_uuid && state.numeric_sum == original.numeric_sum && state.input_count == original.input_count,
        "text aggregate name rescued unknown UUID or failure changed old state");
  s::SblrAggregateUpdateRequest update;
  update.context = context;
  update.values.push_back(f::MakeInt64Value("int64", 7));
  for (unsigned corruption = 0; corruption < 3; ++corruption) {
    auto bad = original;
    if (corruption == 0) bad.function_uuid = invalid_uuid;
    if (corruption == 1) bad.function_id = "sb.aggregate.avg";
    if (corruption == 2) bad.aggregate_kind = s::SblrAggregateFunctionKind::avg;
    Check(!s::UpdateSblrAggregateState(&bad, update).ok() && bad.numeric_sum == original.numeric_sum && bad.input_count == original.input_count,
          "aggregate update used a cross-bound state");
    Check(!s::FinalizeSblrAggregateState(bad, finalize).ok(), "aggregate finalize published a cross-bound state");
    auto target = original;
    Check(!s::MergeSblrAggregateState(&target, bad, context).ok() && target.numeric_sum == original.numeric_sum &&
          target.input_count == original.input_count, "aggregate merge consumed a cross-bound source");
    Check(!s::MergeSblrAggregateState(&bad, original, context).ok(), "aggregate merge accepted a cross-bound target");
  }
  auto different_descriptor = original;
  different_descriptor.result_descriptor_id = "real64";
  Check(!s::MergeSblrAggregateState(&state, different_descriptor, context).ok() && state.numeric_sum == 5,
        "aggregate merge mixed incompatible result representations");
  auto source = original;
  Check(s::MergeSblrAggregateState(&state, source, context).ok(), "matching binary aggregate states did not merge");
  result = s::FinalizeSblrAggregateState(state, finalize);
  Check(result.ok() && result.scalar_values.size() == 1 && result.scalar_values.front().descriptor_id == "int64" &&
        result.scalar_values.front().encoded_value == "10",
        "binary aggregate merge did not publish ten");
  unsigned faults = 0;
  bool completed = false;
  for (long fault = 0; fault < 32; ++fault) {
    auto target = original;
    bool threw = false, ok = false;
    fail_after = fault;
    try { ok = s::InitializeSblrAggregateState("ignored-symbol", sum_uuid, "int64", context, &target).ok(); }
    catch (const std::bad_alloc&) { threw = true; }
    fail_after = -1;
    if (threw) {
      ++faults;
      Check(target.function_uuid == original.function_uuid && target.function_id == original.function_id &&
            target.numeric_sum == original.numeric_sum && target.input_count == original.input_count && target.initialized,
            "aggregate reinitialization allocation failure destroyed old state");
    } else {
      Check(ok && target.function_uuid == sum_uuid && target.numeric_sum == 0 && target.input_count == 0,
            "aggregate reinitialization did not publish complete new state");
      completed = true;
      break;
    }
  }
  allocation_faults += faults;
  Check(completed && faults >= 2, "aggregate initializer allocation sweep did not reach completion");
}
}
void BinaryUuidValues() {
  static_assert(sizeof(decltype(s::SblrValue::uuid_value))==16);
  static_assert(std::is_same_v<decltype(s::SblrErrorHandlerFrame::handler_uuid),s::SblrUuid>);
  for(unsigned version=1;version<=7;++version) {
    auto uuid=Base();uuid.bytes[6]=static_cast<unsigned char>((version<<4)|(uuid.bytes[6]&15));
    const auto value=s::MakeSblrUuidValue(uuid);
    Check(!value.is_null&&value.payload_kind==s::SblrValuePayloadKind::uuid_binary&&value.uuid_value==uuid,
          "UUID carrier must preserve admitted user UUID versions without rewriting identity");
    Check(value.text_value.empty()&&value.encoded_value.empty()&&value.binary_value.empty(),"UUID has one fixed binary identity payload");
    std::vector<std::uint8_t> output{99,88};
    Check(s::CopySblrUuidPayload(value,&output)&&output.size()==16&&std::equal(output.begin(),output.end(),uuid.bytes.begin()),
          "UUID response payload is exactly the original sixteen bytes");
    for(unsigned fault=0;fault<11;++fault) {
      auto bad=value;
      if(fault==0)bad.text_value="019d0000-0000-7000-8000-000000000001";
      if(fault==1)bad.encoded_value="hidden UUID override";
      if(fault==2)bad.binary_value={1};
      if(fault==3)bad.has_int64_value=true;
      if(fault==4)bad.has_uint64_value=true;
      if(fault==5)bad.has_real64_value=true;
      if(fault==6)bad.is_null=true;
      if(fault==7)bad.payload_kind=s::SblrValuePayloadKind::uuid_text;
      if(fault==8)bad.descriptor_id="text";
      if(fault==9)bad.charset_name="UTF8";
      if(fault==10)bad.collation_name="unicode";
      const auto original=output;
      Check(!s::CopySblrUuidPayload(bad,&output)&&output==original,"conflicting UUID representation must not publish any output");
    }
    Check(!s::CopySblrUuidPayload(value,nullptr),"UUID copy needs output destination");
    const auto original=output;
    fail_after=0;bool threw=false;
    try {(void)s::CopySblrUuidPayload(value,&output);}catch(const std::bad_alloc&){threw=true;}
    fail_after=-1;
    if(threw)++allocation_faults;
    Check(threw&&output==original,"UUID output allocation failure preserves destination");
  }
  const auto nil=s::MakeSblrUuidValue({});
  Check(!nil.is_null&&nil.uuid_value.is_nil(),"nil UUID bits are distinct from SQL null; descriptor policy owns admission");
  s::SblrExecutionContext context;
  s::SblrErrorHandlerFrame handler;handler.handler_uuid=Base();handler.match_code="P0001";
  auto failure=s::RaiseSblrError("test",context,"TEST.ERROR","test source","P0001");
  auto selected=s::SelectSblrErrorHandler("test",{handler},failure,context);
  Check(selected.ok()&&selected.scalar_values.size()==1&&selected.scalar_values[0].uuid_value==handler.handler_uuid&&
        selected.scalar_values[0].payload_kind==s::SblrValuePayloadKind::uuid_binary,"handler selection carries binary frame UUID");
  for(auto& field:failure.diagnostics[0].fields)if(field.key=="sqlstate")field.value=Base();
  Check(!s::SblrErrorHandlerMatches(handler,failure),"binary diagnostic field cannot masquerade as SQLSTATE text");
  s::SblrFrameStack stack;
  Check(s::EnterSblrErrorHandler(&stack,handler).ok()&&stack.frames.size()==1&&stack.frames[0].frame_uuid==handler.handler_uuid,
        "handler entry retains exact binary frame");
  Check(s::UnwindSblrFramesForErrorHandler("test",&stack,handler.handler_uuid,context).ok()&&stack.frames.size()==1,
        "frame selector compares binary identity");
  Check(s::LeaveSblrErrorHandler(&stack).ok()&&stack.frames.empty(),"frame exit retains lifecycle accounting");
}
void CryptoUuidGeneration() {
  const auto package=f::BuildStandardFunctionSeedPackage();
  f::FunctionCallRequest request;
  request.context.function_uuid={{0x01,0x9d,0xff,0xbb,0xf0,0x00,0x76,0x15,0xba,0x9c,0x4d,0xa4,0x76,0x32,0x27,0x45}};
  Check(package.registry.BindCallContext(request.context)!=nullptr&&request.context.function_id=="sb.crypto.gen_random_uuid",
        "crypto UUID invocation binds through the actual fixed binary seed");
  request.context.sblr_context.deterministic_uuid=scratchbird::core::platform::Uuid{{0x01,0x9d,0x00,0x00,0x00,0x00,0x70,0x00,0x80,0x00,0x00,0x00,0x00,0x00,0x00,0x01}};
  rng_armed=true;rng_prefix=16;rng_result=1;rng_interceptions=0;
  const auto generated=f::DispatchCryptoHashFunction(request);
  Check(!rng_armed&&rng_interceptions==1,"crypto UUID generator cannot bypass Core entropy using a fixture override");
  rng_armed=false;
  Check(generated.result.ok()&&generated.result.scalar_values.size()==1&&generated.result.rows.empty(),"Core RNG supplies one UUID result");
  if(!generated.result.scalar_values.empty()) {
    const auto& value=generated.result.scalar_values.front();
    s::SblrUuid expected;
    for(unsigned i=0;i<16;++i)expected.bytes[i]=static_cast<unsigned char>(0xa0+i);
    expected.bytes[6]=0x46;expected.bytes[8]=0xa8;
    Check(value.payload_kind==s::SblrValuePayloadKind::uuid_binary&&value.uuid_value==expected&&
          value.text_value.empty()&&value.encoded_value.empty()&&value.binary_value.empty(),
          "UUIDv4 retains provider bits except RFC version and variant, without text mirrors");
  }
  for(int result:{0,-1})for(int prefix=0;prefix<=16;++prefix) {
    rng_armed=true;rng_prefix=prefix;rng_result=result;rng_interceptions=0;
    const auto failed=f::DispatchCryptoHashFunction(request);
    Check(!rng_armed&&rng_interceptions==1&&!failed.result.ok()&&failed.result.scalar_values.empty()&&failed.result.rows.empty(),
          "every partial RNG failure emits no UUID or partial data");
    rng_armed=false;
    Check(failed.result.diagnostics.size()==1&&failed.result.diagnostics[0].diagnostic_id=="CRYPTO.RNG.UNAVAILABLE",
          "RNG failure has its exact canonical diagnostic");
  }
  request.arguments.push_back({"forbidden",f::MakeInt64Value("int64",1)});
  rng_armed=true;rng_result=1;rng_prefix=16;rng_interceptions=0;
  const auto arity=f::DispatchCryptoHashFunction(request);
  // Error occurrence issuance may itself use the RNG. Count only the semantic
  // result: no UUID is returned and the failure is not replaced by RNG failure.
  rng_armed=false;
  Check(!arity.result.ok()&&arity.result.scalar_values.empty(),"wrong arity cannot generate UUID success");
  request.arguments.clear();
  auto previous=s::SblrUuid{};
  for(unsigned i=0;i<64;++i) {
    const auto real=f::DispatchCryptoHashFunction(request);
    Check(real.result.ok()&&real.result.scalar_values.size()==1,"actual unmodified Core RNG executes");
    if(real.result.scalar_values.empty())continue;
    const auto& uuid=real.result.scalar_values[0].uuid_value;
    Check((uuid.bytes[6]>>4)==4&&(uuid.bytes[8]&0xc0)==0x80&&uuid!=previous,"actual Core UUIDv4 shape and successive identity");
    previous=uuid;
  }
  for(const char* name:{"sb.crypto.blake2b","sb.crypto.sha3_256","sb.crypto.sha3_512","sb.crypto.hmac","sb.crypto.scrypt","sb.crypto.xxhash64","sb.crypto.pgcrypto"}) {
    const auto* entry=package.registry.Lookup(name);
    Check(entry!=nullptr,"crypto arity fixture has an actual seed binding");
    if(!entry)continue;
    request.context.function_uuid=entry->function_uuid;
    Check(package.registry.BindCallContext(request.context)!=nullptr,"crypto arity fixture binds through binary identity");
    const auto invalid=f::DispatchCryptoHashFunction(request);
    Check(!invalid.result.ok()&&invalid.result.scalar_values.empty()&&invalid.result.rows.empty(),"crypto zero-argument probe cannot return a fabricated success marker");
    if(request.context.function_id=="sb.crypto.pgcrypto")Check(invalid.result.diagnostics.size()==1&&invalid.result.diagnostics[0].diagnostic_id=="CRYPTO.PACKAGE.NOT_CALLABLE",
        "package marker uses its specified noncallable diagnostic");
  }
}
void CryptoFixedDigests() {
  const auto package=f::BuildStandardFunctionSeedPackage();
  struct Known {const char* name;const char* hex;};
  const Known cases[]{
    {"sb.crypto.blake3","e1be4d7a8ab5560aa4199eea339849ba8e293d55ca0a81006726d184519e647f"},
    {"sb.crypto.blake2b","ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923"},
    {"sb.crypto.sha3_256","3a985da74fe225b2045c172d6bd390bd855f086e3e9d525b46bfe24511431532"},
    {"sb.crypto.sha3_512","b751850b1a57168a5693cd924b6b096e08f621827444f70d884f5d0240d2712e10e116e9192af3c91a7ec57647e3934057340b4cf408d5a56592f8274eec53f0"}
  };
  for(const auto& known:cases) {
    f::FunctionCallRequest request;
    const auto* entry=package.registry.Lookup(known.name);
    Check(entry!=nullptr,"fixed digest has a registered identity");if(!entry)continue;
    request.context.function_uuid=entry->function_uuid;
    Check(package.registry.BindCallContext(request.context)!=nullptr,"fixed digest binds exact binary identity");
    const bool local_blake3=std::string_view(known.name)=="sb.crypto.blake3";
    const auto input=f::MakeBinaryValue("binary",local_blake3 ? std::vector<std::uint8_t>{0,1,2} : std::vector<std::uint8_t>{'a','b','c'});
    request.arguments={{"value",input}};
    const auto actual=f::DispatchCryptoHashFunction(request);
    std::vector<std::uint8_t> expected;
    const std::string_view hex=known.hex;
    auto nibble=[](char c){return c<='9'?c-'0':c-'a'+10;};
    for(std::size_t i=0;i<hex.size();i+=2)expected.push_back(static_cast<std::uint8_t>(nibble(hex[i])*16+nibble(hex[i+1])));
    Check(actual.result.ok()&&actual.result.scalar_values.size()==1,"fixed digest actual provider succeeds");
    if(!actual.result.scalar_values.empty()) {
      const auto& value=actual.result.scalar_values[0];
      Check(value.descriptor_id=="binary"&&value.payload_kind==s::SblrValuePayloadKind::binary&&value.binary_value==expected&&
            value.text_value.empty()&&value.encoded_value.empty()&&!value.is_null,"fixed known answer is binary digest, never hex text");
    }
    request.arguments[0].value=f::MakeBinaryValue("binary",{});
    const auto empty=f::DispatchCryptoHashFunction(request);
    Check(empty.result.ok()&&empty.result.scalar_values.size()==1&&!empty.result.scalar_values[0].is_null&&
          empty.result.scalar_values[0].binary_value.size()==expected.size()&&empty.result.scalar_values[0].binary_value!=expected,
          "empty byte sequence is hashed, not treated as SQL NULL or constant abc result");
    request.arguments[0].value=f::MakeNullValue("binary");
    digest_armed=true;digest_interceptions=0;
    const auto null=f::DispatchCryptoHashFunction(request);digest_armed=false;
    Check(null.result.ok()&&null.result.scalar_values.size()==1&&null.result.scalar_values[0].is_null&&
          null.result.scalar_values[0].descriptor_id=="binary"&&digest_interceptions==0,"strict typed NULL avoids provider evaluation");
    for(unsigned fault=0;fault<15;++fault) {
      auto bad=input;
      if(fault==0)bad.descriptor_id="character";
      if(fault==1)bad.payload_kind=s::SblrValuePayloadKind::text;
      if(fault==2)bad.text_value="hidden";
      if(fault==3)bad.encoded_value="hidden";
      if(fault==4)bad.charset_name="UTF8";
      if(fault==5)bad.collation_name="unicode";
      if(fault==6)bad.has_int64_value=true;
      if(fault==7)bad.has_uint64_value=true;
      if(fault==8)bad.has_real64_value=true;
      if(fault==9)bad.uuid_value=Base();
      if(fault==10)bad.is_null=true;
      if(fault==11){bad=f::MakeNullValue("binary");bad.binary_value={1};}
      if(fault==12)bad.binary_value.resize(1048577);
      if(fault==13)bad.uuid_array_value={Base()};
      if(fault==14){bad=f::MakeNullValue("binary");bad.uuid_array_value={Base()};}
      request.arguments[0].value=std::move(bad);
      digest_armed=true;digest_interceptions=0;
      const auto invalid=f::DispatchCryptoHashFunction(request);digest_armed=false;
      Check(!invalid.result.ok()&&invalid.result.scalar_values.empty()&&digest_interceptions==0&&
            invalid.result.diagnostics[0].diagnostic_id=="CRYPTO.HASH.INVALID_INPUT","malformed digest input never invokes provider or produces output");
    }
    request.arguments[0].value=input;
    for(unsigned length:{0u,1u,31u,32u,33u,63u,64u,65u,~0u}) {
      if(local_blake3)break;  // The local algorithm does not call EVP_Digest.
      if(length==expected.size())continue;
      digest_length=length;digest_result=1;digest_armed=true;digest_interceptions=0;
      const auto invalid=f::DispatchCryptoHashFunction(request);digest_armed=false;
      Check(!invalid.result.ok()&&invalid.result.scalar_values.empty()&&digest_interceptions==1&&
            invalid.result.diagnostics[0].diagnostic_id=="CRYPTO.PROFILE.UNAVAILABLE","wrong provider output length cannot publish a partial or oversized digest");
    }
    for(int result:{0,-1}) {
      if(local_blake3)break;
      digest_length=13;digest_result=result;digest_armed=true;digest_interceptions=0;
      const auto invalid=f::DispatchCryptoHashFunction(request);digest_armed=false;
      Check(!invalid.result.ok()&&invalid.result.scalar_values.empty()&&digest_interceptions==1&&
            invalid.result.diagnostics[0].diagnostic_id=="CRYPTO.PROFILE.UNAVAILABLE","partial provider failure never publishes digest bytes");
    }
    bool completed=false;unsigned faults=0;
    for(long budget=0;budget<100;++budget) {
      fail_after=budget;
      try {
        const auto result=f::DispatchCryptoHashFunction(request);fail_after=-1;
        Check(result.result.ok()&&result.result.scalar_values.size()==1&&result.result.scalar_values[0].binary_value==expected,
              "digest allocation sweep reaches complete known-answer result");completed=true;break;
      }catch(const std::bad_alloc&){fail_after=-1;++faults;}
      Check(request.arguments[0].value.binary_value==input.binary_value,"digest allocation failures preserve input payload");
    }
    allocation_faults+=faults;
    Check(completed&&faults>0,"digest allocation sweep reaches successful publication");
  }
}

void Blake3KnownAnswers() {
  // Fixed reference facts, not output generated by the implementation under test.
  // https://github.com/BLAKE3-team/BLAKE3/blob/master/test_vectors/test_vectors.json
  // Message byte i is i modulo 251; only unkeyed 256-bit outputs apply here.
  struct Known {std::size_t size; const char* hex;};
  const Known cases[]{
    {0,"af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262"},
    {1,"2d3adedff11b61f14c886e35afa036736dcd87a74d27b5c1510225d0f592e213"},
    {63,"e9bc37a594daad83be9470df7f7b3798297c3d834ce80ba85d6e207627b7db7b"},
    {64,"4eed7141ea4a5cd4b788606bd23f46e212af9cacebacdc7d1f4c6dc7f2511b98"},
    {65,"de1e5fa0be70df6d2be8fffd0e99ceaa8eb6e8c93a63f2d8d1c30ecb6b263dee"},
    {127,"d81293fda863f008c09e92fc382a81f5a0b4a1251cba1634016a0f86a6bd640d"},
    {128,"f17e570564b26578c33bb7f44643f539624b05df1a76c81f30acd548c44b45ef"},
    {129,"683aaae9f3c5ba37eaaf072aed0f9e30bac0865137bae68b1fde4ca2aebdcb12"},
    {1023,"10108970eeda3eb932baac1428c7a2163b0e924c9a9e25b35bba72b28f70bd11"},
    {1024,"42214739f095a406f3fc83deb889744ac00df831c10daa55189b5d121c855af7"},
    {1025,"d00278ae47eb27b34faecf67b4fe263f82d5412916c1ffd97c8cb7fb814b8444"},
    {2048,"e776b6028c7cd22a4d0ba182a8bf62205d2ef576467e838ed6f2529b85fba24a"},
    {2049,"5f4d72f40d7a5f82b15ca2b2e44b1de3c2ef86c426c95c1af0b6879522563030"},
    {3072,"b98cb0ff3623be03326b373de6b9095218513e64f1ee2edd2525c7ad1e5cffd2"},
    {3073,"7124b49501012f81cc7f11ca069ec9226cecb8a2c850cfe644e327d22d3e1cd3"},
    {4096,"015094013f57a5277b59d8475c0501042c0b642e531b0a1c8f58d2163229e969"},
    {4097,"9b4052b38f1c5fc8b1f9ff7ac7b27cd242487b3d890d15c96a1c25b8aa0fb995"},
    {5120,"9cadc15fed8b5d854562b26a9536d9707cadeda9b143978f319ab34230535833"},
    {5121,"628bd2cb2004694adaab7bbd778a25df25c47b9d4155a55f8fbd79f2fe154cff"},
    {6144,"3e2e5b74e048f3add6d21faab3f83aa44d3b2278afb83b80b3c35164ebeca205"},
    {6145,"f1323a8631446cc50536a9f705ee5cb619424d46887f3c376c695b70e0f0507f"},
    {7168,"61da957ec2499a95d6b8023e2b0e604ec7f6b50e80a9678b89d2628e99ada77a"},
    {7169,"a003fc7a51754a9b3c7fae0367ab3d782dccf28855a03d435f8cfe74605e7817"},
    {8192,"aae792484c8efe4f19e2ca7d371d8c467ffb10748d8a5a1ae579948f718a2a63"},
    {8193,"bab6c09cb8ce8cf459261398d2e7aef35700bf488116ceb94a36d0f5f1b7bc3b"},
    {16384,"f875d6646de28985646f34ee13be9a576fd515f76b5b0a26bb324735041ddde4"},
    {31744,"62b6960e1a44bcc1eb1a611a8d6235b6b4b78f32e7abc4fb4c6cdcce94895c47"},
    {102400,"bc3e3d41a1146b069abffad3c0d44860cf664390afce4d9661f7902e7943e085"}
  };
  const auto package=f::BuildStandardFunctionSeedPackage();
  const auto* entry=package.registry.Lookup("sb.crypto.blake3");
  Check(entry!=nullptr,"BLAKE3 reference test has actual seed binding");if(!entry)return;
  // SB_CRYPTO_ROUTE (2026-12-31): BLAKE3 is implemented natively, so its registry state is implemented_behavior. OLD: the registry still carried the
  // dependency-refusal state of the retired provider-refuses blake3, which contradicted the vectors this very test runs.
  Check(entry->implementation_state==f::FunctionImplementationState::implemented_behavior,"BLAKE3 registry state is implemented_behavior, not the dependency-refusal state");
  f::FunctionCallRequest request;request.context.function_uuid=entry->function_uuid;
  Check(package.registry.BindCallContext(request.context)!=nullptr,"BLAKE3 binds through binary function identity");
  for(const auto& known:cases) {
    std::vector<std::uint8_t> input(known.size);
    for(std::size_t i=0;i<input.size();++i)input[i]=static_cast<std::uint8_t>(i%251);
    const auto saved=input;
    scratchbird::core::hash::Blake3Digest expected{};
    auto nibble=[](char c){return c<='9'?c-'0':c-'a'+10;};
    for(std::size_t i=0;i<expected.size();++i)expected[i]=static_cast<std::uint8_t>(nibble(known.hex[2*i])*16+nibble(known.hex[2*i+1]));
    fail_after=0;
    const auto actual=scratchbird::core::hash::ComputeBlake3Digest(input);
    const bool no_allocation=fail_after.load()==0;fail_after=-1;
    Check(actual==expected&&no_allocation,"allocation-free BLAKE3 Core computation matches independent vector");
    Check(input==saved,"BLAKE3 leaves caller-owned bytes unchanged");
    request.arguments={{"value",f::MakeBinaryValue("binary",input)}};
    digest_armed=true;digest_interceptions=0;
    const auto result=f::DispatchCryptoHashFunction(request);digest_armed=false;
    Check(result.result.ok()&&result.result.scalar_values.size()==1&&digest_interceptions==0,
          "BLAKE3 executes locally without an external digest provider");
    if(!result.result.scalar_values.empty()) {
      const auto& value=result.result.scalar_values[0];
      Check(value.binary_value.size()==32&&std::equal(value.binary_value.begin(),value.binary_value.end(),expected.begin())&&
            value.descriptor_id=="binary"&&value.payload_kind==s::SblrValuePayloadKind::binary&&
            !value.is_null&&value.text_value.empty()&&value.encoded_value.empty(),"BLAKE3 family publishes complete binary known answer");
    }
    if(!input.empty()) {
      input.back()^=0x80;
      Check(scratchbird::core::hash::ComputeBlake3Digest(input)!=expected,"BLAKE3 includes the final byte of every extent");
      input=saved;
    }
    input.push_back(0);
    Check(scratchbird::core::hash::ComputeBlake3Digest(input)!=expected,"BLAKE3 length distinguishes trailing zero from padding");
    std::atomic<unsigned> mismatches{0};
    std::vector<std::thread> threads;
    for(unsigned t=0;t<4;++t)threads.emplace_back([&]{
      for(unsigned repetition=0;repetition<4;++repetition)
        if(scratchbird::core::hash::ComputeBlake3Digest(saved)!=expected)++mismatches;
    });
    for(auto& thread:threads)thread.join();
    Check(mismatches==0,"concurrent BLAKE3 calls have no shared mutable digest state");
  }
}
void CryptoHmac() {
  struct Profile {const char* name;const EVP_MD*(*digest)();std::size_t block;const char* known;};
  // SHA2 fixed values: RFC4231 case1. SHA3/BLAKE2b: independent inner/outer
  // digest composition, also checked below without invoking an HMAC provider.
  const Profile profiles[]{
    {"sha256",EVP_sha256,64,"b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"},
    {"sha512",EVP_sha512,128,"87aa7cdea5ef619d4ff0b4241a1d6cb02379f4e2ce4ec2787ad0b30545e17cdedaa833b7d6b8a702038b274eaea3f4e4be9d914eeb61f1702e696c203a126854"},
    {"sha3_256",EVP_sha3_256,136,"ba85192310dffa96e2a3a40e69774351140bb7185e1202cdcc917589f95e16bb"},
    {"sha3_512",EVP_sha3_512,72,"eb3fbd4b2eaab8f5c504bd3a41465aacec15770a7cabac531e482f860b5ec7ba47ccb2c6f2afce8f88d22b6dc61380f23a668fd3888bb80537c0a0b86407689e"},
    {"blake2b",EVP_blake2b512,128,"358a6a184924894fc34bee5680eedf57d84a37bb38832f288e3b27dc63a98cc8c91e76da476b508bc6b2d408a248857452906e4a20b48c6b4b55d2df0fe1dd24"}
  };
  const auto package=f::BuildStandardFunctionSeedPackage();
  const auto refusal=[](const f::FunctionCallResult& result,const char* code) {
    return !result.result.ok()&&result.result.scalar_values.empty()&&!result.result.diagnostics.empty()&&
           result.result.diagnostics[0].diagnostic_id==code;
  };
  const auto output=[](const f::FunctionCallResult& result,const std::vector<std::uint8_t>& bytes) {
    if(!result.result.ok()||result.result.scalar_values.size()!=1)return false;
    const auto& value=result.result.scalar_values[0];
    return !value.is_null&&value.descriptor_id=="binary"&&value.payload_kind==s::SblrValuePayloadKind::binary&&
           value.binary_value==bytes&&value.text_value.empty()&&value.encoded_value.empty();
  };
  for(const char* function:{"sb.crypto.hmac","sb.crypto.hmac_value_key_algo"}) {
    const auto* entry=package.registry.Lookup(function);Check(entry!=nullptr,"HMAC identity exists");if(!entry)continue;
    f::FunctionCallRequest request;request.context.function_uuid=entry->function_uuid;
    Check(package.registry.BindCallContext(request.context)!=nullptr,"HMAC alias and base bind their actual binary identities");
    for(const auto& profile:profiles) {
      const std::vector<std::uint8_t> data{'H','i',' ','T','h','e','r','e'}, key(20,0x0b);
      std::vector<std::uint8_t> expected;
      const std::string_view hex=profile.known;
      auto nibble=[](char c){return c<='9'?c-'0':c-'a'+10;};
      for(std::size_t i=0;i<hex.size();i+=2)expected.push_back(static_cast<std::uint8_t>(nibble(hex[i])*16+nibble(hex[i+1])));
      request.arguments={{"value",f::MakeBinaryValue("binary",data)},{"key",f::MakeBinaryValue("binary",key)},
                         {"algorithm",f::MakeTextValue("character",profile.name)}};
      hmac_watch=true;hmac_cleanses=0;hmac_cleared=false;
      Check(output(f::DispatchCryptoHashFunction(request),expected),"HMAC actual provider publishes fixed binary known answer");
      Check(hmac_cleanses==1&&hmac_cleared,"successful HMAC clears provider scratch");hmac_watch=false;
      const auto original=request.arguments;
      for(unsigned null_index=0;null_index<3;++null_index) {
        request.arguments=original;request.arguments[null_index].value=f::MakeNullValue(null_index==2?"character":"binary");
        hmac_armed=true;hmac_interceptions=0;
        const auto result=f::DispatchCryptoHashFunction(request);hmac_armed=false;
        Check(result.result.ok()&&result.result.scalar_values.size()==1&&result.result.scalar_values[0].is_null&&
              result.result.scalar_values[0].descriptor_id=="binary"&&hmac_interceptions==0,"HMAC strict typed NULL does not invoke provider");
      }
      request.arguments=original;
      for(unsigned length:{0u,1u,31u,32u,33u,63u,64u,65u,~0u}) {
        if(length==expected.size())continue;
        hmac_watch=true;hmac_cleanses=0;hmac_cleared=false;hmac_armed=true;hmac_length=length;hmac_return=1;
        Check(refusal(f::DispatchCryptoHashFunction(request),"CRYPTO.PROFILE.UNAVAILABLE"),"HMAC never trusts short, long or oversized provider lengths");
        Check(hmac_cleanses==1&&hmac_cleared,"HMAC wrong-length refusal clears scratch");hmac_armed=false;hmac_watch=false;
      }
      for(int result:{0,2}) {
        hmac_watch=true;hmac_cleanses=0;hmac_cleared=false;hmac_armed=true;hmac_length=13;hmac_return=result;
        Check(refusal(f::DispatchCryptoHashFunction(request),"CRYPTO.PROFILE.UNAVAILABLE"),"HMAC partial failure or foreign result pointer never publishes bytes");
        Check(hmac_cleanses==1&&hmac_cleared,"HMAC failed provider clears scratch");hmac_armed=false;hmac_watch=false;
      }
      for(unsigned slot=0;slot<3;++slot)for(unsigned fault=0;fault<12;++fault) {
        request.arguments=original;auto& bad=request.arguments[slot].value;
        if(fault==0)bad.descriptor_id="int64";
        if(fault==1)bad.payload_kind=s::SblrValuePayloadKind::uuid_binary;
        if(fault==2)bad.has_int64_value=true;
        if(fault==3)bad.has_uint64_value=true;
        if(fault==4)bad.has_real64_value=true;
        if(fault==5)bad.uuid_value=Base();
        if(fault==6)bad.is_null=true;
        if(fault==7)bad.encoded_value="secret-conflicting-mirror";
        if(fault==8){if(slot==2)bad.binary_value={1};else bad.charset_name="UTF8";}
        if(fault==9){if(slot==2)bad.descriptor_id="binary";else bad=f::MakeTextValue("character","secret-key");}
        if(fault==10)bad.uuid_array_value={Base()};
        if(fault==11){bad=f::MakeNullValue(slot==2?"character":"binary");bad.uuid_array_value={Base()};}
        hmac_armed=true;hmac_interceptions=0;
        const auto result=f::DispatchCryptoHashFunction(request);hmac_armed=false;
        Check(refusal(result,"CRYPTO.HMAC.INVALID_INPUT")&&hmac_interceptions==0,"invalid HMAC representations never reach provider");
        if(!result.result.diagnostics.empty())Check(result.result.diagnostics[0].detail.find("secret")==std::string::npos,"HMAC diagnostics do not disclose input or key");
      }
      request.arguments=original;
      for(const auto& token:std::vector<std::string>{"", "sha3_256()", "sha256 ", " sha256", "sha-256", "sha1", "md5", "blake3",std::string("sha256\0",7),"SHA\xc4\xb0"}) {
        request.arguments[2].value=f::MakeTextValue("character",token);hmac_armed=true;hmac_interceptions=0;
        Check(refusal(f::DispatchCryptoHashFunction(request),"CRYPTO.HMAC.UNSUPPORTED_ALGORITHM")&&hmac_interceptions==0,"HMAC algorithm tokens use exact ASCII profile vocabulary");hmac_armed=false;
      }
      for(const auto& token:std::vector<std::string>{profile.name,std::string(profile.name)=="sha3_256"?"ShA3-256":std::string(profile.name)=="sha3_512"?"SHA3-512":std::string(profile.name)=="blake2b"?"BLAKE2B512":std::string(profile.name)=="sha256"?"SHA256":"SHA512"}) {
        request.arguments[2].value=f::MakeTextValue("character",token);
        Check(output(f::DispatchCryptoHashFunction(request),expected),"HMAC profile aliases and ASCII case preserve exact digest");
      }
      // Independent construction over the raw digest API, never HMAC(). Covers
      // empty keys/data and key hashing on both sides of each block boundary.
      const auto raw_hash=[&](const std::vector<std::uint8_t>& bytes) {
        std::vector<std::uint8_t> result(EVP_MAX_MD_SIZE);unsigned count=0;
        Check(EVP_Digest(bytes.data(),bytes.size(),result.data(),&count,profile.digest(),nullptr)==1,"independent HMAC construction digest succeeds");
        result.resize(count);return result;
      };
      for(std::size_t length:{std::size_t{0},std::size_t{1},profile.block-1,profile.block,profile.block+1,std::size_t{8193}}) {
        std::vector<std::uint8_t> input(length), material(length);
        for(std::size_t i=0;i<length;++i){input[i]=static_cast<std::uint8_t>(i*17);material[i]=static_cast<std::uint8_t>(i*31);}
        auto padded=material.size()>profile.block?raw_hash(material):material;padded.resize(profile.block);
        std::vector<std::uint8_t> inner(profile.block),outer(profile.block);
        for(std::size_t i=0;i<profile.block;++i){inner[i]=padded[i]^0x36;outer[i]=padded[i]^0x5c;}
        inner.insert(inner.end(),input.begin(),input.end());const auto inner_digest=raw_hash(inner);
        outer.insert(outer.end(),inner_digest.begin(),inner_digest.end());const auto wanted=raw_hash(outer);
        for(bool text:{false,true}) {
          auto value=text?f::MakeTextValue("character",std::string(input.begin(),input.end())):f::MakeBinaryValue("binary",input);
          auto secret=text?f::MakeTextValue("character",std::string(material.begin(),material.end())):f::MakeBinaryValue("binary",material);
          if(text){value.charset_name="ISO8859_1";secret.charset_name="ISO8859_1";value.collation_name="does_not_transform_hmac_bytes";}
          request.arguments={{"value",value},{"key",secret},{"algorithm",f::MakeTextValue("character",profile.name)}};
          Check(output(f::DispatchCryptoHashFunction(request),wanted),"binary and descriptor-encoded text HMAC use every byte including NUL and high bytes");
        }
      }
      request.arguments=original;
      bool completed=false;unsigned faults=0;
      for(long budget=0;budget<100;++budget) {
        hmac_watch=true;hmac_cleanses=0;hmac_cleared=false;fail_after=budget;
        try {const auto result=f::DispatchCryptoHashFunction(request);fail_after=-1;
          Check(output(result,expected),"HMAC allocation sweep reaches known answer");completed=true;
        }catch(const std::bad_alloc&){fail_after=-1;++faults;}
        hmac_watch=false;
        Check(hmac_scratch==nullptr&&(hmac_cleanses==0||hmac_cleared),"HMAC allocation failure cannot leave uncleared provider scratch");
        Check(request.arguments[1].value.binary_value==key,"HMAC allocation failure preserves caller key");
        if(completed)break;
      }
      allocation_faults+=faults;Check(completed&&faults>0,"HMAC allocation faults exercised through publication");
      for(std::size_t arity:{std::size_t{0},std::size_t{1},std::size_t{2},std::size_t{4}}) {
        request.arguments=original;request.arguments.resize(arity);
        Check(refusal(f::DispatchCryptoHashFunction(request),"CRYPTO.HMAC.INVALID_INPUT"),"HMAC enforces exactly three arguments");
      }
    }
  }
}

void CryptoRandomBytes() {
  const auto package=f::BuildStandardFunctionSeedPackage();
  const auto refuse=[](const f::FunctionCallResult& result,const char* code) {
    return !result.result.ok()&&result.result.scalar_values.empty()&&!result.result.diagnostics.empty()&&result.result.diagnostics[0].diagnostic_id==code;
  };
  const auto arm=[](int result,int prefix) {
    rng_armed=true;rng_result=result;rng_prefix=prefix;rng_interceptions=0;rng_requested=0;
    rng_watch=true;rng_scratch=nullptr;rng_cleared=false;rng_cleansed_bytes=0;
  };
  const auto disarm=[] {rng_armed=false;rng_watch=false;};
  // Refusal diagnostics can issue a fresh UUID and legitimately request16
  // entropy bytes on a new clock tick. That is not random-byte result work.
  const auto diagnostic_entropy_only=[] {return rng_interceptions==0||(rng_interceptions==1&&rng_requested==16);};
  for(const char* name:{"sb.crypto.gen_random_bytes","sb.crypto.gen_random_bytes_n"}) {
    const auto* entry=package.registry.Lookup(name);Check(entry!=nullptr,"random-byte function has actual registry identity");if(!entry)continue;
    f::FunctionCallRequest request;request.context.function_uuid=entry->function_uuid;
    Check(package.registry.BindCallContext(request.context)!=nullptr,"random-byte alias and base bind actual binary identities");
    request.context.sblr_context.deterministic_random_bytes_hex=std::string(2048,'f');
    for(unsigned length=1;length<=1024;++length) {
      request.arguments={{"count",f::MakeUint64Value("uint32",length)}};
      if(length%2==0){request.arguments[0].value.text_value.clear();request.arguments[0].value.encoded_value.clear();}
      arm(1,static_cast<int>(length));
      const auto result=f::DispatchCryptoHashFunction(request);disarm();
      Check(result.result.ok()&&result.result.scalar_values.size()==1&&rng_interceptions==1&&rng_requested==static_cast<int>(length),"every admitted random-byte length requests actual entropy despite context override");
      if(!result.result.scalar_values.empty()) {
        const auto& value=result.result.scalar_values[0];bool exact=value.binary_value.size()==length;
        for(std::size_t i=0;i<value.binary_value.size();++i)exact=exact&&value.binary_value[i]==static_cast<unsigned char>(0xa0+i);
        Check(exact&&!value.is_null&&value.descriptor_id=="binary"&&value.payload_kind==s::SblrValuePayloadKind::binary&&value.text_value.empty()&&value.encoded_value.empty(),"random-byte publication is exact binary entropy, never the request hex override");
      }
      Check(rng_scratch==nullptr&&rng_cleared&&rng_cleansed_bytes==1024,"random-byte success cleanses all owned entropy scratch");
    }
    for(unsigned length:{1u,16u,255u,1024u})for(int result:{0,-1})for(unsigned prefix:{0u,1u,length/2,length}) {
      request.arguments={{"count",f::MakeUint64Value("uint32",length)}};arm(result,static_cast<int>(prefix));
      const auto failed=f::DispatchCryptoHashFunction(request);disarm();
      Check(refuse(failed,"CRYPTO.RNG.UNAVAILABLE")&&rng_interceptions==1,"partial failed entropy produces no binary prefix or fallback");
      Check(rng_scratch==nullptr&&rng_cleared&&rng_cleansed_bytes==length,"Core shared entropy helper clears failed provider output");
    }
    for(auto length:{std::uint64_t{0},std::uint64_t{1025},std::uint64_t{0xffffffff},std::uint64_t{0x100000000},~std::uint64_t{0}}) {
      request.arguments={{"count",f::MakeUint64Value("uint32",length)}};arm(1,1024);
      Check(refuse(f::DispatchCryptoHashFunction(request),"CRYPTO.RNG.INVALID_LENGTH")&&diagnostic_entropy_only(),"random-byte invalid lengths never generate result entropy or narrow uint64");disarm();
    }
    for(unsigned fault=0;fault<17;++fault) {
      auto count=f::MakeUint64Value("uint32",32);
      if(fault==0)count.descriptor_id="uint64";
      if(fault==1)count=f::MakeInt64Value("int32",16);
      if(fault==2)count=f::MakeTextValue("character","16");
      if(fault==3)count.payload_kind=s::SblrValuePayloadKind::text;
      if(fault==4)count.has_uint64_value=false;
      if(fault==5)count.has_int64_value=true;
      if(fault==6)count.has_real64_value=true;
      if(fault==7)count.uuid_value=Base();
      if(fault==8)count.binary_value={16};
      if(fault==9)count.charset_name="UTF8";
      if(fault==10)count.collation_name="binary";
      if(fault==11)count.text_value="15";
      if(fault==12)count.encoded_value="016";
      if(fault==13)count.is_null=true;
      if(fault==14){count=f::MakeNullValue("uint32");count.text_value="secret-count";}
      if(fault==15)count.uuid_array_value={Base()};
      if(fault==16){count=f::MakeNullValue("uint32");count.uuid_array_value={Base()};}
      request.arguments={{"count",count}};arm(1,16);
      Check(refuse(f::DispatchCryptoHashFunction(request),"CRYPTO.RNG.INVALID_LENGTH")&&diagnostic_entropy_only(),"malformed random-byte count carrier is never parsed/coerced");disarm();
    }
    for(unsigned arity:{0u,2u}) {
      request.arguments.resize(arity);arm(1,16);
      Check(refuse(f::DispatchCryptoHashFunction(request),"CRYPTO.RNG.INVALID_LENGTH")&&diagnostic_entropy_only(),"random-byte count is mandatory for both aliases");disarm();
    }
    request.arguments={{"count",f::MakeNullValue("uint32")}};arm(1,16);
    const auto null=f::DispatchCryptoHashFunction(request);disarm();
    Check(null.result.ok()&&null.result.scalar_values.size()==1&&null.result.scalar_values[0].is_null&&null.result.scalar_values[0].descriptor_id=="binary"&&rng_interceptions==0,"random-byte strict uint32 NULL is binary NULL without entropy");
    request.arguments={{"count",f::MakeUint64Value("uint32",32)}};
    std::vector<std::uint8_t> previous;
    for(unsigned i=0;i<16;++i) {
      const auto result=f::DispatchCryptoHashFunction(request);
      Check(result.result.ok()&&result.result.scalar_values.size()==1&&result.result.scalar_values[0].binary_value.size()==32,"real unmodified Core RNG returns requested bytes");
      if(!result.result.scalar_values.empty()) {
        const auto& bytes=result.result.scalar_values[0].binary_value;
        Check(bytes!=previous&&bytes!=std::vector<std::uint8_t>(32,0xff),"real random-byte generation does not replay prior bytes or context fixture");previous=bytes;
      }
    }
    for(bool failure:{false,true}) {
      unsigned faults=0;bool completed=false;
      for(long budget=0;budget<100;++budget) {
        arm(failure?0:1,failure?13:32);fail_after=budget;
        try {const auto result=f::DispatchCryptoHashFunction(request);fail_after=-1;
          Check(failure?refuse(result,"CRYPTO.RNG.UNAVAILABLE"):(result.result.ok()&&result.result.scalar_values.size()==1&&result.result.scalar_values[0].binary_value.size()==32),"random-byte allocation sweep reaches truthful success/failure publication");completed=true;
        }catch(const std::bad_alloc&){fail_after=-1;++faults;}
        disarm();
        Check(rng_scratch==nullptr&&(rng_interceptions==0||rng_cleared),"entropy scratch cleared on success and diagnostic allocation unwind");
        Check(request.arguments[0].value.uint64_value==32,"random-byte allocation failure leaves caller count intact");
        if(completed)break;
      }
      allocation_faults+=faults;Check(completed&&faults>0,"random-byte success and failure allocation positions exercised");
    }
  }
  arm(1,16);
  Check(scratchbird::core::FillCryptographicRandomBytes(nullptr,0)&&!scratchbird::core::FillCryptographicRandomBytes(nullptr,1)&&rng_interceptions==0,"Core entropy validates null extents without a provider call");disarm();
  for(unsigned size:{1u,16u,1024u}) {
    std::vector<unsigned char> bytes(size,0x55);arm(0,static_cast<int>(size/2));fail_after=0;
    const bool filled=scratchbird::core::FillCryptographicRandomBytes(bytes.data(),bytes.size());fail_after=-1;disarm();
    Check(!filled&&std::all_of(bytes.begin(),bytes.end(),[](unsigned char ch){return ch==0;}),"shared Core entropy clears entire preexisting destination after partial provider failure without allocating");
  }
}

void CryptoScrypt() {
  const auto package=f::BuildStandardFunctionSeedPackage();
  const auto* entry=package.registry.Lookup("sb.crypto.scrypt");Check(entry!=nullptr,"scrypt has registered seed identity");if(!entry)return;
  f::FunctionCallRequest request;request.context.function_uuid=entry->function_uuid;
  Check(package.registry.BindCallContext(request.context)!=nullptr,"scrypt binds actual binary function identity");
  const auto make=[&](std::string password,std::vector<std::uint8_t> salt,std::uint64_t n,std::uint64_t r,std::uint64_t p,std::uint64_t count) {
    request.arguments={{"password",f::MakeTextValue("character",std::move(password))},{"salt",f::MakeBinaryValue("binary",std::move(salt))},
      {"n",f::MakeUint64Value("uint64",n)},{"r",f::MakeUint64Value("uint32",r)},{"p",f::MakeUint64Value("uint32",p)},{"output_bytes",f::MakeUint64Value("uint16",count)}};
  };
  const auto hex_bytes=[](std::string_view hex) {
    std::vector<std::uint8_t> bytes;auto nibble=[](char c){return c<='9'?c-'0':c-'a'+10;};
    for(std::size_t i=0;i<hex.size();i+=2)bytes.push_back(static_cast<std::uint8_t>(nibble(hex[i])*16+nibble(hex[i+1])));
    return bytes;
  };
  const auto refuse=[](const f::FunctionCallResult& result,const char* code) {
    return !result.result.ok()&&result.result.scalar_values.empty()&&!result.result.diagnostics.empty()&&result.result.diagnostics[0].diagnostic_id==code;
  };
  const auto binary=[](const f::FunctionCallResult& result,std::size_t count) {
    if(!result.result.ok()||result.result.scalar_values.size()!=1)return false;
    const auto& v=result.result.scalar_values[0];
    return !v.is_null&&v.descriptor_id=="binary"&&v.payload_kind==s::SblrValuePayloadKind::binary&&v.binary_value.size()==count&&v.text_value.empty()&&v.encoded_value.empty();
  };
  const auto watch=[&] {
    scrypt_watch=true;scrypt_cleanses=0;scrypt_cleared=false;scrypt_scratch=nullptr;scrypt_workspace_allocation=nullptr;
    scrypt_armed=true;scrypt_return=0;scrypt_prefix=0;scrypt_interceptions=0;
    scrypt_expected_workspace=0;
    if(request.arguments.size()==6) {
      scratchbird::core::crypto::ScryptWorkEstimate cost;
      if(scratchbird::core::crypto::EstimateScryptWork(request.arguments[0].value.text_value.size(),request.arguments[1].value.binary_value.size(),
          request.arguments[2].value.uint64_value,request.arguments[3].value.uint64_value,request.arguments[4].value.uint64_value,request.arguments[5].value.uint64_value,cost)==scratchbird::core::crypto::ScryptEstimateCode::ok)
        scrypt_expected_workspace=static_cast<std::size_t>(cost.workspace_bytes);
    }
  };
  const auto arm=[&](int result,std::size_t prefix) {watch();scrypt_armed=true;scrypt_return=result;scrypt_prefix=prefix;scrypt_interceptions=0;};
  const auto disarm=[] {scrypt_armed=false;scrypt_watch=false;};
  // Fixed independent RFC7914 section12 known answers, not generated by the
  // provider or function implementation under test.
  struct Known {const char* password;const char* salt;std::uint64_t n,r,p;const char* hex;};
  const Known known[]{
    {"","",16,1,1,"77d6576238657b203b19ca42c18a0497f16b4844e3074ae8dfdffa3fede21442fcd0069ded0948f8326a753a0fc81f17e8d3e0fb2e0d3628cf35e20c38d18906"},
    {"password","NaCl",1024,8,16,"fdbabe1c9d3472007856e7190d01e9fe7c6ad7cbc8237830e77376634b3731622eaf30d92e22a3886ff109279d9830dac727afb94a83ee6d8360cbdfa2cc0640"},
    {"pleaseletmein","SodiumChloride",16384,8,1,"7023bdcb3afd7348461c06cd81fd38ebfda8fbba904f8e3ea9b543f6545da1f2d5432955613f0fcf62d49705242a9af9e61e85dc0d651e40dfcf017b45575887"}
  };
  for(const auto& v:known) {
    const std::string salt=v.salt;make(v.password,{salt.begin(),salt.end()},v.n,v.r,v.p,64);watch();
    const auto result=f::DispatchCryptoHashFunction(request);disarm();
    Check(binary(result,64)&&result.result.scalar_values[0].binary_value==hex_bytes(v.hex),"actual scrypt execution matches RFC7914 full known answer");
    Check(scrypt_scratch==nullptr&&scrypt_cleanses==1&&scrypt_cleared&&scrypt_interceptions==0,"actual native scrypt clears its entire workspace without an EVP scrypt call");
  }
  // Fixed SHA256 checksums of independently computed Python hashlib.scrypt
  // output for password00-70-e9, salt00-ff-01-00, N16/r1/p1. Python and the
  // product use independent scrypt implementations; the RFC vectors also
  // supply independent algorithm KATs.
  struct Extent {unsigned count;const char* checksum;};
  for(const auto& v:std::array<Extent,7>{{
    {1,"6b23c0d5f35d1b11f9b683f0b0a617355deb11277d91ae091d399c655b87940d"},
    {32,"44247a2a614145831d56b359402d942e8f350f8fde96be2ce4d7710fc414ffc6"},
    {64,"566cd4003b4b7767de424a3dfd602d388c8c3f72d316f102143216259494c1f5"},
    {128,"9a04870a5090f9a28da5478f651c4a55fd3927b6ae8ab80390433bb68aa4af98"},
    {129,"58d97d9700dfd425d146fa7e9aa50d9399dd5fe50884f0cacb37e3e2cd50202e"},
    {1024,"9b4842674d38b31095774ee1f0643e0492d21a5210131b3cd2a60b6bd44f7c11"},
    {65535,"280bcec14a981ac48dbc3a6de65b8164fad046490341f317d41090c301119091"}}}) {
    make(std::string("\0p\xe9",3),{0,255,1,0},16,1,1,v.count);request.arguments[0].value.charset_name="ISO8859_1";
    watch();const auto result=f::DispatchCryptoHashFunction(request);disarm();
    Check(binary(result,v.count)&&scrypt_interceptions==0,"native scrypt publishes requested uint16 output length including above128 bytes");
    if(binary(result,v.count)) {
      std::array<unsigned char,EVP_MAX_MD_SIZE> hash{};unsigned count=0;
      const auto& bytes=result.result.scalar_values[0].binary_value;
      const bool hashed=EVP_Digest(bytes.data(),bytes.size(),hash.data(),&count,EVP_sha256(),nullptr)==1;
      Check(hashed&&count==32&&std::equal(hash.begin(),hash.begin()+32,hex_bytes(v.checksum).begin()),"scrypt preserves embedded NUL/high bytes and the entire independently checksummed output");
    }
  }
  make("",{},16,1,1,64);const auto valid=request.arguments;
  for(unsigned slot=0;slot<6;++slot) {
    request.arguments=valid;request.arguments[slot].value=f::MakeNullValue(valid[slot].value.descriptor_id);arm(0,13);
    const auto result=f::DispatchCryptoHashFunction(request);disarm();
    Check(result.result.ok()&&result.result.scalar_values.size()==1&&result.result.scalar_values[0].is_null&&result.result.scalar_values[0].descriptor_id=="binary"&&scrypt_interceptions==0,"each typed scrypt NULL avoids KDF computation");
  }
  for(unsigned arity:{0u,1u,2u,3u,4u,5u,7u}) {
    request.arguments=valid;request.arguments.resize(arity);arm(0,13);
    Check(refuse(f::DispatchCryptoHashFunction(request),"CRYPTO.PASSWORD.INVALID_PARAMETER")&&scrypt_interceptions==0,"scrypt has no optional argument defaults");disarm();
  }
  for(unsigned slot=0;slot<6;++slot)for(unsigned fault=0;fault<9;++fault) {
    request.arguments=valid;auto& value=request.arguments[slot].value;
    if(fault==0)value.descriptor_id="other";
    if(fault==1)value.has_int64_value=true;
    if(fault==2)value.has_real64_value=true;
    if(fault==3)value.uuid_value=Base();
    if(fault==4)value.payload_kind=s::SblrValuePayloadKind::uuid_binary;
    if(fault==5)value.encoded_value="secret-conflicting-mirror";
    if(fault==6){if(slot==1)value.text_value="secret-salt";else value.binary_value={1};}
    if(fault==7){if(slot<2)value.has_uint64_value=true;else value.has_uint64_value=false;}
    if(fault==8){if(slot==0)value.descriptor_id="binary";else value.charset_name="UTF8";}
    arm(0,13);const auto result=f::DispatchCryptoHashFunction(request);disarm();
    Check(refuse(result,"CRYPTO.PASSWORD.INVALID_PARAMETER")&&scrypt_interceptions==0,"scrypt structural carrier conflicts never invoke provider");
    if(!result.result.diagnostics.empty())Check(result.result.diagnostics[0].detail.find("secret")==std::string::npos,"scrypt rejection diagnostics do not expose secrets");
  }
  struct Invalid {unsigned slot;std::uint64_t value;};
  for(const auto& bad:std::array<Invalid,15>{{{2,0},{2,1},{2,3},{2,65536},{2,~std::uint64_t{0}},{3,0},{4,0},{3,0x100000000ULL},{4,0x100000000ULL},{3,1ULL<<30},{4,1ULL<<30},{5,0},{5,65536},{5,~std::uint64_t{0}},{3,0xffffffffULL}}}) {
    request.arguments=valid;request.arguments[bad.slot].value=f::MakeUint64Value(valid[bad.slot].value.descriptor_id,bad.value);arm(0,13);
    Check(refuse(f::DispatchCryptoHashFunction(request),"CRYPTO.PASSWORD.INVALID_PARAMETER")&&scrypt_interceptions==0,"scrypt RFC/width bounds reject before provider with overflow-safe checks");disarm();
  }
  // Resource costs are rejected before any expensive work. No simulated
  // provider acceptance or failure stands in for execution.
  for(const auto& tuple:std::array<std::array<std::uint64_t,4>,3>{{{1ULL<<31,2,1,64},{1ULL<<63,4,1,64},{2,1,(1ULL<<30)-1,65535}}}) {
    make("",{},tuple[0],tuple[1],tuple[2],tuple[3]);arm(0,13);
    Check(refuse(f::DispatchCryptoHashFunction(request),"RESOURCE.BUDGET_EXCEEDED")&&scrypt_interceptions==0&&scrypt_cleanses==0,
          "structurally valid excessive costs are resource failures, not malformed parameters or provider outages");disarm();
  }
  for(unsigned slot:{0u,1u}) {
    make("",{},16,1,1,64);
    if(slot==0)request.arguments[0].value=f::MakeTextValue("character",std::string(1048577,'x'));
    else request.arguments[1].value=f::MakeBinaryValue("binary",std::vector<std::uint8_t>(1048577,0x55));
    arm(0,13);Check(refuse(f::DispatchCryptoHashFunction(request),"RESOURCE.BUDGET_EXCEEDED")&&scrypt_interceptions==0&&scrypt_cleanses==0,
      "retained input capacity guard is not a claim of invalid password/salt semantics");disarm();
  }
  // Formerly intercepted-only N32768/r1/p1 now executes through the actual
  // function. OpenSSL is an independent test oracle, never its provider.
  make("",{},32768,1,1,64);std::vector<unsigned char> expected(64);const unsigned char empty=0;
  Check(__real_EVP_PBE_scrypt("",0,&empty,0,32768,1,1,32ULL*1024*1024,expected.data(),expected.size())==1,"independent larger-profile oracle executes");
  watch();const auto large=f::DispatchCryptoHashFunction(request);disarm();
  Check(binary(large,64)&&large.result.scalar_values[0].binary_value==expected&&scrypt_interceptions==0,
        "actual function executes larger native profile without external provider or parameter narrowing");
  request.arguments=valid;bool completed=false;unsigned faults=0;
  for(long budget=0;budget<150;++budget) {
    watch();fail_after=budget;
    try {const auto result=f::DispatchCryptoHashFunction(request);fail_after=-1;
      Check(binary(result,64)&&result.result.scalar_values[0].binary_value==hex_bytes(known[0].hex),"native scrypt allocation sweep reaches full known-answer publication");completed=true;
    }catch(const std::bad_alloc&){fail_after=-1;++faults;}
    disarm();Check(scrypt_scratch==nullptr&&(scrypt_cleanses==0||scrypt_cleared)&&scrypt_interceptions==0,"allocation unwind leaves no uncleared native workspace and never invokes EVP scrypt");
    Check(request.arguments[2].value.uint64_value==16,"native allocation failure preserves caller parameters");
    if(completed)break;
  }
  allocation_faults+=faults;Check(completed&&faults>0,"native key/workspace/result allocations exercised through publication");
}

void ScryptCancellation() {
  const auto package=f::BuildStandardFunctionSeedPackage();
  const auto* entry=package.registry.Lookup("sb.crypto.scrypt");Check(entry!=nullptr,"KDF cancellation uses actual scrypt seed");if(!entry)return;
  f::FunctionCallRequest request;request.context.function_uuid=entry->function_uuid;
  Check(package.registry.BindCallContext(request.context)!=nullptr,"KDF cancellation retains binary function binding");
  scratchbird::engine::internal_api::EngineRequestContext owner;
  request.context.engine_request_context=&owner;
  request.arguments={{"password",f::MakeTextValue("character","")},{"salt",f::MakeBinaryValue("binary",{})},
    {"n",f::MakeUint64Value("uint64",16)},{"r",f::MakeUint64Value("uint32",1)},{"p",f::MakeUint64Value("uint32",1)},{"output_bytes",f::MakeUint64Value("uint16",64)}};
  const auto valid=request.arguments;
  constexpr std::string_view expected="77d6576238657b203b19ca42c18a0497f16b4844e3074ae8dfdffa3fede21442fcd0069ded0948f8326a753a0fc81f17e8d3e0fb2e0d3628cf35e20c38d18906";
  const auto nibble=[](char c){return c<='9'?c-'0':c-'a'+10;};
  for(std::size_t i=0;i<64;++i)secret_expected[i]=static_cast<unsigned char>(16*nibble(expected[2*i])+nibble(expected[2*i+1]));
  const auto arm=[] {
    scrypt_armed=true;scrypt_watch=true;scrypt_return=0;scrypt_prefix=0;scrypt_interceptions=0;
    scrypt_expected_workspace=2432;scrypt_scratch=nullptr;scrypt_cleanses=0;scrypt_cleared=false;scrypt_workspace_allocation=nullptr;
    secret_allocation_count=0;prepared_while_workspace_live=false;
    secret_allocations={};secret_tracking_overflow=false;uncleared_secret_frees=0;secret_deallocation_watch=true;
  };
  const auto finish=[] {
    scrypt_armed=false;scrypt_watch=false;secret_deallocation_watch=false;
    Check(!secret_tracking_overflow&&uncleared_secret_frees==0,"no unpublished complete real RFC key is freed without erasure");
    Check(scrypt_scratch==nullptr&&(scrypt_cleanses==0||scrypt_cleared),"function cancellation/exception clears actual native workspace");
    Check(!scrypt_workspace_allocation&&!prepared_while_workspace_live,"native workspace is freed before preparing copied result bytes");
    Check(scrypt_interceptions==0,"function computation and cancellation never invoke EVP scrypt");
  };
  const auto cancelled=[](const f::FunctionCallResult& result) {
    return !result.result.ok()&&result.result.scalar_values.empty()&&!result.result.diagnostics.empty()&&result.result.diagnostics[0].diagnostic_id=="PROCESS.CANCELLED";
  };
  unsigned total_polls=0;owner.query_cancellation_requested=[&]{++total_polls;return false;};
  const auto normal=f::DispatchCryptoHashFunction(request);
  Check(normal.result.ok()&&normal.result.scalar_values.size()==1&&
        normal.result.scalar_values[0].binary_value==std::vector<std::uint8_t>(secret_expected.begin(),secret_expected.end())&&total_polls>4,
        "uncancelled function computes real RFC key with internal cancellation opportunities");
  for(bool null_value:{false,true})for(unsigned stop=1;stop<=(null_value?2:total_polls);++stop) {
    request.arguments=valid;if(null_value)request.arguments[0].value=f::MakeNullValue("character");
    unsigned polls=0;owner.query_cancellation_requested=[&]{return ++polls==stop;};arm();
    {const auto result=f::DispatchCryptoHashFunction(request);
      Check(cancelled(result)&&polls==stop,"every function/computation/final-publication fence honors owning request cancellation");}
    if(null_value||stop==1)Check(scrypt_cleanses==0,"NULL and initial cancellation allocate no native workspace");
    finish();
  }
  struct ProbeFailure {};
  // An independent publication trigger, not a poll-count oracle: request
  // cancellation when the current adapter allocates its prepared key copy.
  // Removing the final function fence must not shorten a self-derived sweep
  // and thereby evade cancellation coverage.
  for(bool throws:{false,true}) {
    request.arguments=valid;
    owner.query_cancellation_requested=[&]{if(secret_allocation_count<2)return false;if(throws)throw ProbeFailure{};return true;};
    arm();bool threw=false;
    try {const auto result=f::DispatchCryptoHashFunction(request);Check(!throws&&cancelled(result),"cancellation after actual key-copy allocation prevents function publication");}
    catch(const ProbeFailure&){threw=true;}
    Check(secret_allocation_count>=2&&threw==throws,"prepared-output cancellation/throw trigger was reached independently of probe count");finish();
  }
  for(unsigned stop=1;stop<=total_polls;++stop) {
    request.arguments=valid;unsigned polls=0;
    owner.query_cancellation_requested=[&]{if(++polls==stop)throw ProbeFailure{};return false;};arm();bool threw=false;
    try {const auto result=f::DispatchCryptoHashFunction(request);(void)result;}catch(const ProbeFailure&){threw=true;}
    Check(threw&&polls==stop,"throwing probes at every native/function fence never approve publication");finish();
  }
  // Fail each C++ allocation through final cancellation diagnostic creation.
  // The native computation still runs, and the observer recognizes its real
  // full RFC key in both original scratch and prepared unpublished output.
  request.arguments=valid;bool completed=false;unsigned faults=0;
  for(long budget=0;budget<180;++budget) {
    unsigned polls=0;owner.query_cancellation_requested=[&]{return ++polls==total_polls;};arm();fail_after=budget;
    try {const auto result=f::DispatchCryptoHashFunction(request);fail_after=-1;
      Check(cancelled(result),"native function allocation sweep reaches final cancellation without scalar publication");completed=true;
    }catch(const std::bad_alloc&){fail_after=-1;++faults;}
    finish();if(completed)break;
  }
  allocation_faults+=faults;Check(completed&&faults>0,"native allocation failures cover workspace, key, prepared output and cancellation diagnostics");
  request.context.engine_request_context=nullptr;
}

scratchbird::engine::internal_api::EngineDescriptor Uint16ProjectionDescriptor();

void ProjectionBinaryValues() {
  namespace api = scratchbird::engine::internal_api;
  for (const char* type : {"binary", "varbinary"}) for (unsigned size : {0u, 1u, 16u, 257u, 65535u}) {
    api::EngineProjectionFunctionArgument argument;
    argument.type_name = type;
    argument.binary_value.resize(size);
    for (unsigned i = 0; i < size; ++i) argument.binary_value[i] = static_cast<std::uint8_t>(i);
    Check(s::ProjectionArgumentEncodingValid(argument), "projection accepts raw binary bytes including empty and all octets");
    const auto value = s::SblrValueFromProjectionArgument(argument);
    Check(!value.is_null && value.payload_kind == s::SblrValuePayloadKind::binary &&
          value.binary_value == argument.binary_value && value.text_value.empty() && value.encoded_value.empty(),
          "projection does not parse hex or introduce text mirrors");
    const auto result = s::EngineTypedValueFromSblrValue(value);
    Check(!result.isSqlNull() && result.binary_value == argument.binary_value && result.encoded_value.empty(),
          "binary result retains exact raw bytes without engine rendering");
    const auto copied = api::MakeProjectionFunctionArgument("value", result);
    Check(copied.binary_value == result.binary_value && copied.encoded_value.empty() &&
          copied.state == result.state && copied.type_name == type, "actual canonical producer copies raw payload and state");
    Check(copied.descriptor == result.descriptor, "copy producer retains complete descriptor record");
    auto move_source = result;
    const auto* old_data = move_source.binary_value.data();
    const auto moved = api::MakeProjectionFunctionArgument("value", std::move(move_source));
    Check(moved.binary_value == result.binary_value && (size == 0 || moved.binary_value.data() == old_data) &&
          move_source.binary_value.empty(), "nested producer transfers actual vector storage without another payload copy");
    Check(moved.descriptor == result.descriptor, "move producer retains complete descriptor record");
    for (unsigned fault = 0; fault < 10; ++fault) {
      auto bad = argument;
      if (fault == 0) bad.encoded_value = "00";
      else if (fault == 1) {bad.type_name = "character"; bad.binary_value = {0};}
      else if (fault == 2) {bad.is_null = true; bad.binary_value = {0};}
      else if (fault == 3) {bad.state = api::EngineValueState::sql_null; bad.binary_value = {0};}
      else bad.state = static_cast<api::EngineValueState>(fault - 2);
      Check(!s::ProjectionArgumentEncodingValid(bad), "conflicting binary and unresolved state cannot become a scalar");
    }
    for (unsigned fault = 0; fault < 12; ++fault) {
      auto bad = value;
      if (fault == 0) bad.encoded_value = "00";
      if (fault == 1) bad.text_value = "00";
      if (fault == 2) bad.charset_name = "utf8";
      if (fault == 3) bad.collation_name = "unicode";
      if (fault == 4) bad.uuid_value = Base();
      if (fault == 5) bad.has_int64_value = true;
      if (fault == 6) bad.has_uint64_value = true;
      if (fault == 7) bad.has_real64_value = true;
      if (fault == 8) bad.descriptor_id = "character";
      if (fault == 9) bad.is_null = true;
      if (fault == 10) bad.payload_kind = s::SblrValuePayloadKind::text;
      if (fault == 11) bad.payload_kind = s::SblrValuePayloadKind::none;
      bool threw = false;
      try {(void)s::EngineTypedValueFromSblrValue(bad);} catch (const std::invalid_argument&) {threw = true;}
      Check(threw && !s::ProjectionSblrValueResolved(bad), "conflicting binary result cannot publish bytes or NULL");
    }
    if (size == 257) {
      bool completed = false; unsigned faults = 0;
      for (long budget = 0; budget < 20; ++budget) {
        api::EngineTypedValue destination; destination.binary_value = {99};
        fail_after = budget;
        try {destination = s::EngineTypedValueFromSblrValue(value); fail_after = -1; completed = true;}
        catch (const std::bad_alloc&) {fail_after = -1; ++faults;}
        Check(value.binary_value == argument.binary_value && (completed ? destination.binary_value == value.binary_value :
              destination.binary_value == std::vector<std::uint8_t>{99}), "output allocation fault preserves source and prior destination");
        if (completed) break;
      }
      allocation_faults += faults;
      Check(completed && faults > 0, "binary output copy allocation failures were exercised");
      fail_after = 0;
      bool validation = false, validation_threw = false;
      try {validation = s::ProjectionArgumentEncodingValid(argument);} catch (const std::bad_alloc&) {validation_threw = true;}
      fail_after = -1;
      Check(validation && !validation_threw, "binary validation does not allocate a duplicate secret payload");
      fail_after = 0; bool input_threw = false;
      try {(void)s::SblrValueFromProjectionArgument(argument);} catch (const std::bad_alloc&) {input_threw = true;}
      fail_after = -1;
      if (input_threw) ++allocation_faults;
      Check(input_threw && argument.binary_value == value.binary_value, "input copy allocation failure preserves source bytes");
    }
    argument.binary_value.clear(); argument.state = api::EngineValueState::sql_null;
    const auto null_value = s::SblrValueFromProjectionArgument(argument);
    const auto null_result = s::EngineTypedValueFromSblrValue(null_value);
    Check(s::ProjectionArgumentEncodingValid(argument) && null_result.isSqlNull() &&
          null_result.binary_value.empty() && null_result.encoded_value.empty(), "typed NULL retains state without payload");
  }
  for (unsigned version = 1; version <= 7; ++version) {
    auto uuid = Base(); uuid.bytes[6] = static_cast<std::uint8_t>((version << 4) | 1);
    api::EngineProjectionFunctionArgument argument;
    argument.type_name = "uuid"; argument.binary_value.assign(uuid.bytes.begin(), uuid.bytes.end());
    const auto value = s::SblrValueFromProjectionArgument(argument);
    const auto output = s::EngineTypedValueFromSblrValue(value);
    Check(s::ProjectionArgumentEncodingValid(argument) && value.payload_kind == s::SblrValuePayloadKind::uuid_binary &&
          value.uuid_value == uuid && output.binary_value == argument.binary_value && output.encoded_value.empty(),
          "projection UUID preserves all user version bits without text identity");
    for (unsigned size : {0u, 15u, 17u, 36u}) {auto bad = argument; bad.binary_value.resize(size);
      Check(!s::ProjectionArgumentEncodingValid(bad), "UUID projection rejects every non-sixteen-byte carrier");}
    argument.encoded_value = "019d0000-0000-7000-8000-000000000001";
    Check(!s::ProjectionArgumentEncodingValid(argument), "UUID projection refuses text alternatives");
  }
  for (unsigned state = 0; state <= 7; ++state) {
    api::EngineTypedValue value; value.descriptor.canonical_type_name = "binary";
    value.setState(static_cast<api::EngineValueState>(state));
    const auto argument = api::MakeProjectionFunctionArgument("state", value);
    Check(argument.state == value.state && argument.is_null == value.isSqlNull() &&
          s::ProjectionArgumentEncodingValid(argument) == (state <= 1), "producer cannot flatten missing, error or protected state");
  }
  {
    api::EngineTypedValue value; value.descriptor.canonical_type_name.assign(200, 'x');
    value.descriptor.descriptor_kind.assign(160, 's');
    value.descriptor.encoded_descriptor = "precision=38;scale=18;rounding=half_even;" + std::string(200, 'm');
    value.descriptor.descriptor_uuid = Base();
    value.descriptor.type_uuid = Base(); value.descriptor.type_uuid.bytes[15] ^= 1;
    value.descriptor.collation_uuid = Base(); value.descriptor.collation_uuid.bytes[15] ^= 2;
    value.encoded_value = "retained text"; value.binary_value = {0, 1, 255};
    bool completed = false; unsigned faults = 0;
    for (long budget = 0; budget < 20; ++budget) {
      auto source = value;
      api::EngineProjectionFunctionArgument output;
      fail_after = budget;
      try {output = api::MakeProjectionFunctionArgument("value", std::move(source)); fail_after = -1; completed = true;}
      catch (const std::bad_alloc&) {fail_after = -1; ++faults;}
      Check(source.descriptor == value.descriptor && (completed ? output.descriptor == value.descriptor &&
            output.binary_value == value.binary_value && output.encoded_value == value.encoded_value :
            source.binary_value == value.binary_value && source.encoded_value == value.encoded_value),
            "all descriptor preparation failures precede payload moves and success retains full binding");
      if (completed) break;
    }
    allocation_faults += faults;
    Check(completed && faults >= 4, "each fallible complete-descriptor copy was exercised");
  }
  // Exercise the same adapter used by dispatch, actual binary binding, real
  // SHA3 execution and response adaptation; this is not SQL/IPC qualification.
  const auto package = f::BuildStandardFunctionSeedPackage();
  const auto* entry = package.registry.Lookup("sb.crypto.sha3_256");
  Check(entry != nullptr, "projection digest seed exists");
  if (entry) {
    api::EngineTypedValue source;
    source.descriptor.canonical_type_name = "binary"; source.binary_value = {'a','b','c'};
    const auto argument = api::MakeProjectionFunctionArgument("value", source);
    f::FunctionCallRequest request; request.context.function_uuid = entry->function_uuid;
    Check(package.registry.BindCallContext(request.context) != nullptr, "projection digest binds actual UUID");
    request.arguments.push_back({"value", s::SblrValueFromProjectionArgument(argument)});
    const auto computed = f::DispatchCryptoHashFunction(request);
    Check(computed.result.ok() && computed.result.scalar_values.size() == 1, "real digest executes through strict projection argument");
    if (computed.result.scalar_values.size() == 1) {
      const auto output = s::EngineTypedValueFromSblrValue(computed.result.scalar_values.front());
      const std::uint8_t expected[]{0x3a,0x98,0x5d,0xa7,0x4f,0xe2,0x25,0xb2,0x04,0x5c,0x17,0x2d,0x6b,0xd3,0x90,0xbd,
                                  0x85,0x5f,0x08,0x6e,0x3e,0x9d,0x52,0x5b,0x46,0xbf,0xe2,0x45,0x11,0x43,0x15,0x32};
      Check(output.binary_value.size() == sizeof(expected) && std::equal(output.binary_value.begin(), output.binary_value.end(), expected) &&
            output.encoded_value.empty(), "known SHA3 result has exact bytes and no secret hex copy");
    }
  }
  const auto* scrypt_entry = package.registry.Lookup("sb.crypto.scrypt");
  Check(scrypt_entry != nullptr, "projection scrypt seed exists");
  if (scrypt_entry) {
    for (const std::uint16_t output_bytes : {std::uint16_t{1}, std::uint16_t{64}, std::uint16_t{65535}}) {
    std::vector<api::EngineTypedValue> values(6);
    const char* types[]{"character", "binary", "uint64", "uint32", "uint32", "uint16"};
    for (unsigned i = 0; i < 6; ++i) values[i].descriptor.canonical_type_name = types[i];
    values[0].encoded_value = std::string("a\0b", 3); values[1].binary_value = {0, 255, 1, 128};
    values[2].binary_value = {16, 0, 0, 0, 0, 0, 0, 0};
    values[3].encoded_value = "1"; values[4].encoded_value = "1";
    values[5].descriptor = Uint16ProjectionDescriptor();
    values[5].binary_value = {static_cast<std::uint8_t>(output_bytes & 255),
                              static_cast<std::uint8_t>(output_bytes >> 8)};
    std::vector<unsigned char> expected(output_bytes);
    Check(__real_EVP_PBE_scrypt(values[0].encoded_value.data(), 3, values[1].binary_value.data(), 4, 16, 1, 1,
                              1024 * 1024, expected.data(), expected.size()) == 1, "independent scrypt oracle computes nonempty opaque salt");
    f::FunctionCallRequest request; request.context.function_uuid = scrypt_entry->function_uuid;
    Check(package.registry.BindCallContext(request.context) != nullptr, "projection scrypt binds binary function UUID");
    for (const auto& value : values) {
      const auto argument = api::MakeProjectionFunctionArgument("arg", value);
      Check(s::ProjectionArgumentEncodingValid(argument), "scrypt argument survives actual producer validation");
      request.arguments.push_back({"arg", s::SblrValueFromProjectionArgument(argument)});
    }
    const auto result = f::DispatchCryptoHashFunction(request);
    Check(result.result.ok() && result.result.scalar_values.size() == 1, "native scrypt executes raw nonempty salt from projection producer");
    if (result.result.scalar_values.size() == 1) {
      const auto output = s::EngineTypedValueFromSblrValue(result.result.scalar_values[0]);
      Check(output.binary_value.size() == expected.size() && std::equal(output.binary_value.begin(), output.binary_value.end(), expected.begin()) &&
            output.encoded_value.empty(), "projection scrypt response matches entire independent key without hex encoding");
    }
    // A numerically identical decimal shadow must fail before any KDF effect.
    auto bad = request;
    bad.arguments[5].value.text_value = std::to_string(output_bytes);
    api::EngineRequestContext refusal_owner;
    unsigned refusal_probes = 0;
    refusal_owner.query_cancellation_requested = [&] {++refusal_probes; return false;};
    bad.context.engine_request_context = &refusal_owner;
    const auto refused = f::DispatchCryptoHashFunction(bad);
    Check(refusal_probes == 0 && !refused.result.ok() && refused.result.scalar_values.empty() &&
          !refused.result.diagnostics.empty() &&
          refused.result.diagnostics.front().diagnostic_id == "CRYPTO.PASSWORD.INVALID_PARAMETER",
          "scrypt rejects even matching decimal shadows before KDF admission");
    bad = request;
    bad.context.engine_request_context = &refusal_owner;
    auto stale_binding = std::make_shared<api::EngineDescriptor>(*bad.arguments[5].value.projection_descriptor);
    stale_binding->datatype_descriptor_generation = 2;
    bad.arguments[5].value.projection_descriptor = stale_binding;
    const auto stale_result = f::DispatchCryptoHashFunction(bad);
    Check(refusal_probes == 0 && !stale_result.result.ok() && stale_result.result.scalar_values.empty() &&
          !stale_result.result.diagnostics.empty() &&
          stale_result.result.diagnostics.front().diagnostic_id == "CRYPTO.PASSWORD.INVALID_PARAMETER",
          "scrypt refuses supplied stale projection bindings before KDF admission");
    values[5].binary_value.clear();
    values[5].setState(api::EngineValueState::sql_null);
    auto null_request = request;
    null_request.arguments[5].value = s::SblrValueFromProjectionArgument(
        api::MakeProjectionFunctionArgument("output_bytes", values[5]));
    const auto null_result = f::DispatchCryptoHashFunction(null_request);
    Check(null_result.result.ok() && null_result.result.scalar_values.size() == 1 &&
          null_result.result.scalar_values.front().is_null,
          "actual uint16 projection producer preserves Scrypt NULL semantics");
    }
  }
}

scratchbird::engine::internal_api::EngineDescriptor Uint16ProjectionDescriptor() {
  scratchbird::engine::internal_api::EngineDescriptor descriptor;
  descriptor.descriptor_uuid = Base();
  descriptor.descriptor_kind = "scalar";
  descriptor.canonical_type_name = "uint16";
  descriptor.encoded_descriptor = "nullability=nullable;fixture_metadata=" + std::string(200, 'm');
  descriptor.type_uuid = {{0x01,0x9d,0,0,0,0,0x70,0,0x80,0,0,0,0,0,0xd8,0x06}};
  descriptor.datatype_descriptor_uuid = {{0x79,0,0,0,0x75,0x69,0x7e,0x74,0xb1,0x36,0,0,0,0,0,0}};
  descriptor.datatype_descriptor_generation = 1;
  return descriptor;
}

void ProjectionUint16Values() {
  namespace api = scratchbird::engine::internal_api;
  api::EngineTypedValue source;
  source.descriptor = Uint16ProjectionDescriptor();
  source.binary_value.resize(2);
  for (std::uint32_t number = 0; number <= 65535; ++number) {
    source.binary_value[0] = static_cast<std::uint8_t>(number & 255);
    source.binary_value[1] = static_cast<std::uint8_t>(number >> 8);
    const auto argument = api::MakeProjectionFunctionArgument("value", source);
    const auto native = s::SblrValueFromProjectionArgument(argument);
    Check(s::ProjectionArgumentEncodingValid(argument) &&
          s::ProjectionSblrValueResolved(native) && !native.is_null &&
          native.uint64_value == number && native.has_uint64_value &&
          native.text_value.empty() && native.encoded_value.empty() && native.binary_value.empty(),
          "every uint16 LE2 value becomes exactly one native unsigned scalar");
    const auto result = s::EngineTypedValueFromSblrValue(native);
    Check(result.descriptor == source.descriptor && result.state == api::EngineValueState::value &&
          !result.is_null && result.binary_value == source.binary_value && result.encoded_value.empty(),
          "every uint16 round trip preserves exact bytes and complete descriptor");
  }
  source.binary_value = {0x34, 0x32};
  auto argument = api::MakeProjectionFunctionArgument("value", source);
  auto native = s::SblrValueFromProjectionArgument(argument);
  Check(native.uint64_value == 12852, "ASCII-looking uint16 bytes are not parsed as decimal digits");
  argument.descriptor.encoded_descriptor = "changed after conversion";
  argument.descriptor.descriptor_uuid = {};
  Check(s::EngineTypedValueFromSblrValue(native).descriptor == source.descriptor,
        "SBLR projection owns an immutable complete binding independent of input lifetime");
  argument = api::MakeProjectionFunctionArgument("value", source);
  const auto reject_argument = [&](const api::EngineProjectionFunctionArgument& bad) {
    const auto unresolved = s::SblrValueFromProjectionArgument(bad);
    Check(!s::ProjectionArgumentEncodingValid(bad) && !s::ProjectionSblrValueResolved(unresolved) &&
          !unresolved.is_null && unresolved.payload_kind == s::SblrValuePayloadKind::none &&
          !unresolved.projection_descriptor,
          "malformed uint16 ingress never publishes a value or manufactures NULL");
  };
  for (unsigned width : {0u, 1u, 3u, 8u, 16u, 36u}) {
    auto bad = argument; bad.binary_value.resize(width); reject_argument(bad);
  }
  for (unsigned fault = 0; fault < 17; ++fault) {
    auto bad = argument;
    if (fault == 0) bad.encoded_value = "12852";
    if (fault == 1) {bad.encoded_value = "42"; bad.binary_value.clear();}
    if (fault == 2) bad.descriptor = {};
    if (fault == 3) bad.descriptor.type_uuid.bytes[15] ^= 1;
    if (fault == 4) bad.descriptor.datatype_descriptor_uuid.bytes[15] ^= 1;
    if (fault == 5) bad.descriptor.datatype_descriptor_generation = 0;
    if (fault == 6) bad.descriptor.datatype_descriptor_generation = 2;
    if (fault == 7) bad.descriptor.descriptor_uuid = {};
    if (fault == 8) bad.descriptor.descriptor_uuid.bytes[6] = 0x40;
    if (fault == 9) bad.descriptor.descriptor_uuid.bytes[8] = 0;
    if (fault == 10) bad.descriptor.canonical_type_name = "uint32";
    if (fault == 11) bad.descriptor.descriptor_kind = "domain";
    if (fault == 12) bad.descriptor.charset_uuid = Base();
    if (fault == 13) bad.descriptor.collation_uuid = Base();
    if (fault == 14) {bad.type_name = "uint32"; bad.binary_value.clear(); bad.is_null = true;}
    if (fault == 15 || fault == 16) {
      bad.type_name = bad.descriptor.canonical_type_name = "uint32";
      bad.binary_value.clear(); bad.is_null = true;
      if (fault == 15) bad.descriptor.type_uuid = {};
      else bad.descriptor.datatype_descriptor_uuid = {};
    }
    reject_argument(bad);
  }
  for (unsigned state = 0; state <= 255; ++state) {
    auto candidate = argument;
    candidate.state = static_cast<api::EngineValueState>(state);
    candidate.is_null = true;
    candidate.binary_value.clear();
    if (state > 1) {reject_argument(candidate); continue;}
    auto null_value = s::SblrValueFromProjectionArgument(candidate);
    const auto result = s::EngineTypedValueFromSblrValue(null_value);
    Check(s::ProjectionArgumentEncodingValid(candidate) && null_value.is_null &&
          result.isSqlNull() && result.binary_value.empty() && result.encoded_value.empty() &&
          result.descriptor == source.descriptor, "both documented SQL_NULL carriers preserve exact binding");
    candidate.binary_value = {0, 0}; reject_argument(candidate);
    candidate.binary_value.clear(); candidate.encoded_value = "0"; reject_argument(candidate);
  }
  for (bool is_null : {false, true}) {
    auto valid = native;
    if (is_null) {valid.is_null = true; valid.uint64_value = 0; valid.has_uint64_value = false;
                 valid.payload_kind = s::SblrValuePayloadKind::none;}
    for (unsigned fault = 0; fault < 18; ++fault) {
      auto bad = valid;
      if (fault == 0) bad.text_value = "12852";
      if (fault == 1) bad.encoded_value = "12852";
      if (fault == 2) bad.binary_value = {0x34, 0x32};
      if (fault == 3) bad.uuid_value = Base();
      if (fault == 4) bad.uuid_array_value = {Base()};
      if (fault == 5) bad.has_int64_value = true;
      if (fault == 6) bad.has_real64_value = true;
      if (fault == 7) bad.int64_value = 1;
      if (fault == 8) bad.real64_value = 1;
      if (fault == 9) bad.charset_name = "UTF8";
      if (fault == 10) bad.collation_name = "binary";
      if (fault == 11) bad.projection_descriptor.reset();
      if (fault == 12) bad.uint64_value = 65536;
      if (fault == 13) bad.uint64_value = ~std::uint64_t{0};
      if (fault == 14) bad.payload_kind = s::SblrValuePayloadKind::signed_integer;
      if (fault == 15) bad.has_uint64_value = !valid.has_uint64_value;
      if (fault == 16) {
        auto binding = std::make_shared<api::EngineDescriptor>(*valid.projection_descriptor);
        binding->datatype_descriptor_generation = 2; bad.projection_descriptor = binding;
      }
      if (fault == 17) bad.descriptor_id = "uint32";
      bool rejected = false;
      try {(void)s::EngineTypedValueFromSblrValue(bad);} catch (const std::invalid_argument&) {rejected = true;}
      Check(!s::ProjectionSblrValueResolved(bad) && rejected,
            "uint16 egress refuses mixed, out-of-range, null-payload and unbound carriers");
    }
  }
  // Both validators must remain allocation-free; conversion owns metadata and
  // bytes, and must preserve caller state at every failing allocation.
  fail_after = 0;
  const bool validated = s::Uint16ProjectionArgumentValid(argument) && s::SblrUint16ProjectionResolved(native);
  fail_after = -1;
  Check(validated, "uint16 structural validation does not allocate");
  for (bool ingress : {true, false}) {
    bool completed = false; unsigned faults = 0;
    for (long budget = 0; budget < 32; ++budget) {
      api::EngineTypedValue output; output.encoded_value = "sentinel";
      s::SblrValue projected; projected.descriptor_id = "sentinel";
      fail_after = budget;
      try {
        if (ingress) projected = s::SblrValueFromProjectionArgument(argument);
        else output = s::EngineTypedValueFromSblrValue(native);
        fail_after = -1; completed = true;
      } catch (const std::bad_alloc&) {fail_after = -1; ++faults;}
      Check(argument.descriptor == source.descriptor && argument.binary_value == source.binary_value &&
            *native.projection_descriptor == source.descriptor && native.uint64_value == 12852,
            "uint16 conversion allocation failure preserves all source data and binding");
      if (!completed) Check(ingress ? projected.descriptor_id == "sentinel" : output.encoded_value == "sentinel",
                            "failed uint16 conversion never assigns a partial output");
      else {
        Check(ingress ? s::ProjectionSblrValueResolved(projected) : output.binary_value == source.binary_value,
              "uint16 conversion eventually succeeds after allocation fault sweep");
        break;
      }
    }
    allocation_faults += faults;
    Check(completed && faults >= 2, "both directions exercise actual binding and payload allocation faults");
  }
}

void CryptoArmor() {
  namespace c=scratchbird::core::crypto;
  const auto package=f::BuildStandardFunctionSeedPackage();
  const auto call=[&](const char* name,s::SblrValue input,auto* context) {
    f::FunctionCallRequest request;const auto* entry=package.registry.Lookup(std::string("sb.crypto.")+name);
    Check(entry!=nullptr,"armor binary builtin identity exists");
    request.context.function_uuid=entry->function_uuid;
    Check(package.registry.BindCallContext(request.context)!=nullptr,"armor call binds its binary identity");
    request.context.engine_request_context=context;request.arguments={{"value",std::move(input)}};
    return f::DispatchCryptoHashFunction(request);
  };
  scratchbird::engine::internal_api::EngineRequestContext* no_context=nullptr;
  const auto wrap=[](std::string data){return "-----BEGIN PGP MESSAGE-----\n\n"+data+"-----END PGP MESSAGE-----\n";};
  const auto refusal=[](const auto& result,const char* code){return !result.result.ok()&&result.result.scalar_values.empty()&&
    !result.result.diagnostics.empty()&&result.result.diagnostics.front().diagnostic_id==code;};
  const auto output=[](const auto& result,bool binary,const std::vector<std::uint8_t>& bytes,bool null=false){
    if(!result.result.ok()||result.result.scalar_values.size()!=1)return false;
    const auto& v=result.result.scalar_values.front();
    if(v.is_null!=null||v.descriptor_id!=(binary?"binary":"character")||!v.collation_name.empty()||
       v.payload_kind!=(null?s::SblrValuePayloadKind::none:binary?s::SblrValuePayloadKind::binary:s::SblrValuePayloadKind::text))return false;
    if(binary)return v.binary_value==bytes&&v.text_value.empty()&&v.encoded_value.empty()&&v.charset_name.empty();
    return v.text_value==std::string(bytes.begin(),bytes.end())&&v.encoded_value==v.text_value&&v.binary_value.empty()&&v.charset_name=="UTF-8";
  };
  const auto bytes=[](const std::string& text){return std::vector<std::uint8_t>(text.begin(),text.end());};
  // RFC4648 independent base64 answers, wrapped according to native profile.
  for(auto pair:{std::pair{"",""},{"f","Zg==\n"},{"fo","Zm8=\n"},{"foo","Zm9v\n"},{"foob","Zm9vYg==\n"},
                {"fooba","Zm9vYmE=\n"},{"foobar","Zm9vYmFy\n"}}) {
    const auto raw=bytes(pair.first),armored=bytes(wrap(pair.second));
    for(const char* name:{"armor","armor_binary"})Check(output(call(name,f::MakeBinaryValue("binary",raw),no_context),
      std::string_view(name)=="armor_binary",armored),"armor known answer and exact charset-free binary/text result");
    for(const char* name:{"dearmor","dearmor_text"})Check(output(call(name,f::MakeTextValue("character",wrap(pair.second)),no_context),
      std::string_view(name)=="dearmor",raw),"dearmor known answer and exact result type");
  }
  for(unsigned n:{1u,2u,3u,47u,48u,49u,56u,57u,58u,4095u,4096u,4097u,1048576u}) {
    std::vector<std::uint8_t> raw(n);for(unsigned i=0;i<n;++i)raw[i]=i%256;
    // Independent OpenSSL base64 oracle with explicit64-column native framing.
    std::string b64(4*((n+2)/3)+1,'\0');const auto count=EVP_EncodeBlock(reinterpret_cast<unsigned char*>(b64.data()),raw.data(),n);
    b64.resize(count);std::string body;for(std::size_t at=0;at<b64.size();at+=64)body+=b64.substr(at,64)+"\n";
    const auto expected=wrap(body);
    const auto a=call("armor",f::MakeBinaryValue("binary",raw),no_context);
    const auto b=call("armor_binary",f::MakeBinaryValue("binary",raw),no_context);
    Check(output(a,false,bytes(expected))&&output(b,true,bytes(expected)),"all-byte opaque payload and independent line/padding boundaries");
    Check(output(call("dearmor",f::MakeTextValue("character",expected),no_context),true,raw),"full binary round trip including maximum raw capacity");
  }
  for(const char* label:{"MESSAGE","PUBLIC KEY BLOCK","PRIVATE KEY BLOCK","SIGNATURE"}) {
    const std::string text=" \t\r\n-----BEGIN PGP "+std::string(label)+"----- \t\r\nComment: \r\nX-Custom: ignored\r\nCharset: ISO-8859-1\r\n\r\n Z m\t9\rv\v\f\n=bad checksum ignored\r\n-----END PGP "+label+"----- \r\n\t\r\n";
    Check(output(call("dearmor",f::MakeTextValue("character",text),no_context),true,bytes("foo")),"RFC whitespace/headers/labels and nonauthoritative malformed checksum");
  }
  const std::vector<std::string> invalid{
    "Zm9v","SBSFC-057 armor for secret","-----BEGIN SCRATCHBIRD PGCRYPTO ARMOR-----\n\nZm9v\n-----END SCRATCHBIRD PGCRYPTO ARMOR-----",
    wrap("Zg=\n"),wrap("Zh==\n"),wrap("Zm9=\n"),wrap("=AAA\nZm9v\n"),wrap("Zm9v!\n"),wrap("Zg==AAAA\n"),
    wrap("Zg==\nAAAA\n"),wrap("=AAAA\n=BBBB\n"),wrap("Zg==\n")+"junk",wrap("Zg==\n")+wrap("Zm9v\n"),
    "-----BEGIN PGP MESSAGE-----\nZm9v\n-----END PGP MESSAGE-----\n",
    "-----BEGIN PGP MESSAGE-----\n\nZm9v\n-----END PGP SIGNATURE-----\n",
    " -----BEGIN PGP MESSAGE-----\n\nZm9v\n-----END PGP MESSAGE-----\n",
    "-----BEGIN PGP MESSAGE-----\nBad Header\n\nZm9v\n-----END PGP MESSAGE-----\n",
    "-----BEGIN PGP SIGNED MESSAGE-----\n\nZm9v\n-----END PGP SIGNED MESSAGE-----\n"};
  for(const auto& text:invalid)for(const char* name:{"dearmor","dearmor_text"})
    Check(refusal(call(name,f::MakeTextValue("character",text),no_context),"CRYPTO.ARMOR.INVALID_INPUT"),"malformed/legacy/fixture input never yields decoded bytes");
  // Valid Unicode scalar boundaries and binary-only invalid UTF-8, no normalization.
  for(const std::vector<std::uint8_t> raw:{std::vector<std::uint8_t>{0,0x7f,0xc2,0x80,0xe0,0xa0,0x80,0xef,0xbf,0xbf,0xf0,0x90,0x80,0x80,0xf4,0x8f,0xbf,0xbf},
      {0xc0,0x80},{0xc1,0xbf},{0xed,0xa0,0x80},{0xf4,0x90,0x80,0x80},{0x80},{0xc2},{0xe2,0x82},{0xff}}) {
    const auto armored=call("armor",f::MakeBinaryValue("binary",raw),no_context);
    const auto text=armored.result.scalar_values.front().text_value;
    Check(output(call("dearmor",f::MakeTextValue("character",text),no_context),true,raw),"dearmor never translates binary input");
    const auto decoded=call("dearmor_text",f::MakeTextValue("character",text),no_context);
    Check(raw.front()==0?output(decoded,false,raw):refusal(decoded,"CRYPTO.ARMOR.INVALID_INPUT"),"dearmor_text validates full shortest-form UTF8 with embedded NUL");
  }
  for(const char* name:{"armor","armor_binary","dearmor","dearmor_text"}) {
    const bool decode=std::string_view(name).find("dearmor")==0,binary=std::string_view(name)=="armor_binary"||std::string_view(name)=="dearmor";
    auto value=decode?f::MakeTextValue("character",wrap("Zm9v\n")):f::MakeBinaryValue("binary",bytes("foo"));
    Check(output(call(name,f::MakeNullValue(decode?"character":"binary"),no_context),binary,{},true),"strict NULL preserves each armor result type");
    for(bool null:{false,true})for(unsigned fault=0;fault<10;++fault) {
      auto bad=null?f::MakeNullValue(decode?"character":"binary"):value;
      if(fault==0)bad.descriptor_id="uuid";if(fault==1)bad.has_int64_value=true;if(fault==2)bad.has_uint64_value=true;
      if(fault==3)bad.has_real64_value=true;if(fault==4)bad.uuid_value=Base();if(fault==5)bad.uuid_array_value.push_back(Base());
      if(fault==6)bad.payload_kind=s::SblrValuePayloadKind::uuid_binary;
      if(fault==7){if(decode)bad.binary_value={1};else bad.text_value="hidden";}
      if(fault==8)bad.encoded_value="hidden";
      if(fault==9){if(decode)bad.descriptor_id="binary";else bad.charset_name="UTF-8";}
      Check(refusal(call(name,std::move(bad),no_context),"CRYPTO.ARMOR.INVALID_INPUT"),"all malformed armor carriers reject before NULL");
    }
    // Request construction and binding are outside fault/cancellation testing.
    f::FunctionCallRequest request;request.context.function_uuid=package.registry.Lookup(std::string("sb.crypto.")+name)->function_uuid;
    Check(package.registry.BindCallContext(request.context)!=nullptr,"armor fault fixture binding");request.arguments={{"value",value}};
    scratchbird::engine::internal_api::EngineRequestContext context;request.context.engine_request_context=&context;
    unsigned polls=0;context.query_cancellation_requested=[&]{++polls;return false;};
    Check(f::DispatchCryptoHashFunction(request).result.ok(),"armor cancellation baseline");const auto points=polls;
    for(bool throwing:{false,true})for(unsigned stop=1;stop<=points;++stop){
      polls=0;context.query_cancellation_requested=[&]{if(++polls!=stop)return false;if(throwing)throw stop;return true;};
      bool caught=false;try{Check(refusal(f::DispatchCryptoHashFunction(request),"PROCESS.CANCELLED"),"armor cancellation publishes no scalar");}
      catch(unsigned where){caught=where==stop;}Check(caught==throwing&&polls==stop,"armor cancellation exceptions do not approve publication");
    }
    request.context.engine_request_context=nullptr;bool success=false;
    for(long fail=0;fail<200&&!success;++fail){fail_after=fail;try{const auto r=f::DispatchCryptoHashFunction(request);fail_after=-1;
      success=r.result.ok();Check(success,"allocation sweep never reports partial armor success");}catch(const std::bad_alloc&){fail_after=-1;++allocation_faults;}}
    Check(success,"armor allocation-fault sweep reaches complete result");
  }
  // Exact-sized caller-owned codec uses no C++ heap at all, even on failure.
  for(const char* name:{"armor","armor_binary","dearmor","dearmor_text"}) {
    const bool decode=std::string_view(name).find("dearmor")==0;
    const auto secret=decode?std::string(64,'Q'):wrap("c2VjcmV0\n");Check(secret.size()==64,"armor cleanup oracle width");
    std::copy(secret.begin(),secret.end(),secret_expected.begin());
    const auto encoded=call("armor",f::MakeBinaryValue("binary",bytes(std::string(64,'Q'))),no_context).result.scalar_values.front().text_value;
    f::FunctionCallRequest request;request.context.function_uuid=package.registry.Lookup(std::string("sb.crypto.")+name)->function_uuid;
    Check(package.registry.BindCallContext(request.context)!=nullptr,"armor erasure binding");
    request.arguments={{"value",decode?f::MakeTextValue("character",encoded):f::MakeBinaryValue("binary",bytes("secret"))}};
    scratchbird::engine::internal_api::EngineRequestContext context;request.context.engine_request_context=&context;
    unsigned polls=0;context.query_cancellation_requested=[&]{++polls;return false;};
    Check(f::DispatchCryptoHashFunction(request).result.ok(),"armor erasure baseline");const auto last_poll=polls;
    const auto arm=[&]{secret_allocations={};uncleared_secret_frees=0;secret_tracking_overflow=false;secret_allocation_count=0;
      armor_secret_watch=true;secret_deallocation_watch=true;};
    const auto finish=[&]{secret_deallocation_watch=false;armor_secret_watch=false;
      Check(!uncleared_secret_frees&&!secret_tracking_overflow,"all actual unpublished armor result allocations erased before free");};
    // Negative control proves the allocator observer detects an actual leak.
    arm();auto* leaked=::operator new(64);std::memcpy(leaked,secret_expected.data(),64);::operator delete(leaked);
    secret_deallocation_watch=false;armor_secret_watch=false;Check(uncleared_secret_frees==1,"armor cleanup oracle negative control");
    for(bool throwing:{false,true})for(unsigned stop=1;stop<=last_poll;++stop){
      polls=0;context.query_cancellation_requested=[&]{if(++polls!=stop)return false;if(throwing)throw stop;return true;};
      arm();bool caught=false;try{Check(refusal(f::DispatchCryptoHashFunction(request),"PROCESS.CANCELLED"),"actual armor storage cancellation");}
      catch(unsigned n){caught=n==stop;}finish();Check(caught==throwing&&polls==stop,"actual armor exception erasure");
    }
    bool completed=false;
    for(long budget=0;budget<200&&!completed;++budget){
      polls=0;context.query_cancellation_requested=[&]{return ++polls==last_poll;};arm();fail_after=budget;
      try{const auto result=f::DispatchCryptoHashFunction(request);fail_after=-1;completed=refusal(result,"PROCESS.CANCELLED");
        Check(completed,"armor allocation sweep reaches final cancellation diagnostic");}
      catch(const std::bad_alloc&){fail_after=-1;++allocation_faults;}finish();
    }
    Check(completed,"armor allocation unwind checked through final diagnostic creation");
  }
  const auto text=wrap("Zm9v\n");std::vector<std::uint8_t> raw(3,0xa5),encoded(text.size(),0xa5);
  fail_after=0;auto code=c::DecodeArmor({reinterpret_cast<const std::uint8_t*>(text.data()),text.size()},{raw.data(),raw.size()});
  auto encoded_code=c::EncodeArmor({raw.data(),raw.size()},{encoded.data(),encoded.size()});const bool untouched_budget=fail_after==0;fail_after=-1;
  Check(code==c::PgpCode::ok&&encoded_code==c::PgpCode::ok&&untouched_budget&&encoded==bytes(text),"native armor codec allocation-free encode/decode");
  Check(c::ArmorEncodedSize(std::numeric_limits<std::size_t>::max()).code==c::PgpCode::size_overflow,"armor encoded-size overflow detected");
  const auto saved=encoded;Check(c::DecodeArmor({encoded.data(),encoded.size()},{encoded.data()+1,3})==c::PgpCode::invalid_extent&&encoded==saved,"overlap rejection untouched");
}

void CryptoSalt() {
  const auto package=f::BuildStandardFunctionSeedPackage();
  const auto refuses=[](const f::FunctionCallResult& r,const char* code) {
    return !r.result.ok()&&r.result.scalar_values.empty()&&!r.result.diagnostics.empty()&&r.result.diagnostics[0].diagnostic_id==code;
  };
  const auto arm=[](int result=1,int prefix=16) {
    rng_armed=true;rng_result=result;rng_prefix=prefix;rng_interceptions=0;rng_requested=0;
    rng_watch=true;rng_scratch=nullptr;rng_cleared=false;rng_cleansed_bytes=0;
  };
  const auto disarm=[] {rng_armed=false;rng_watch=false;};
  // Independent EVP radix64 oracle with alphabet substitution; no production
  // salt encoder or bit extraction is used to construct the expected result.
  const auto oracle=[](bool bcrypt,unsigned cost) {
    unsigned char encoded[25]{};
    const auto size=EVP_EncodeBlock(encoded,rng_bytes.data(),bcrypt?16:6);
    const std::string standard="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const std::string alphabet=bcrypt?"./ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789":
                                      "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    std::string out=bcrypt?"$2b$"+(cost<10?std::string("0"):std::string())+std::to_string(cost)+"$":"$1$";
    for(int i=0;i<size&&encoded[i]!='=';++i)out.push_back(alphabet[standard.find(static_cast<char>(encoded[i]))]);
    if(!bcrypt)out.push_back('$');return out;
  };
  const auto correct=[](const f::FunctionCallResult& r,const std::string& expected) {
    if(!r.result.ok()||r.result.scalar_values.size()!=1)return false;
    const auto& v=r.result.scalar_values[0];return !v.is_null&&v.descriptor_id=="character"&&
      v.payload_kind==s::SblrValuePayloadKind::text&&v.text_value==expected&&v.encoded_value==expected&&
      v.charset_name=="utf8"&&v.collation_name.empty()&&v.binary_value.empty()&&v.uuid_value.is_nil()&&v.uuid_array_value.empty();
  };
  rng_supplied=true;
  for(const char* name:{"sb.crypto.gen_salt","sb.crypto.gen_salt_algo"}) {
    const bool explicit_cost=std::string_view(name)=="sb.crypto.gen_salt_algo";
    f::FunctionCallRequest request;const auto* entry=package.registry.Lookup(name);
    Check(entry!=nullptr,"salt builtin has registered binary identity");if(!entry)continue;
    request.context.function_uuid=entry->function_uuid;
    Check(package.registry.BindCallContext(request.context)!=nullptr,"salt builtin binds through UUID");
    request.context.sblr_context.deterministic_random_bytes_hex="deliberately-invalid override ignored";
    for(const char* algorithm:{"bf","BF","bcrypt","BcRyPt","md5","MD5"}) {
      const bool bcrypt=algorithm[0]!='m'&&algorithm[0]!='M';
      const unsigned first=bcrypt?4:1000,last=bcrypt?31:1000;
      for(unsigned cost=first;cost<=last;++cost) {
        for(unsigned i=0;i<16;++i)rng_bytes[i]=static_cast<unsigned char>(i*17+cost);
        request.arguments={{"algorithm",f::MakeTextValue("character",algorithm)},{"cost",f::MakeUint64Value("uint32",cost)}};
        if(cost%2==0){request.arguments[1].value.text_value.clear();request.arguments[1].value.encoded_value.clear();}
        const auto expected=oracle(bcrypt,cost);arm();const auto r=f::DispatchCryptoHashFunction(request);disarm();
        Check(correct(r,expected)&&rng_interceptions==1&&rng_requested==(bcrypt?16:6),"all costs/algorithm aliases consume fresh entropy and match independent salt encoding");
        Check(rng_scratch==nullptr&&rng_cleared&&rng_cleansed_bytes==16,"salt success erases full fixed entropy scratch");
      }
    }
    // Every entropy bit matters, including bits the old mask/repetition lost.
    request.arguments={{"algorithm",f::MakeTextValue("character","bf")},{"cost",f::MakeUint64Value("uint32",6)}};
    for(unsigned bit=0;bit<128;++bit) {
      rng_bytes.fill(0);rng_bytes[bit/8]=static_cast<unsigned char>(1u<<(bit%8));
      const auto expected=oracle(true,6);arm();const auto r=f::DispatchCryptoHashFunction(request);disarm();
      Check(correct(r,expected),"each of128 salt bits survives canonical bcrypt encoding");
    }
    if(!explicit_cost)for(const auto* algorithm:{"bf","md5"}) {
      request.arguments={{"algorithm",f::MakeTextValue("character",algorithm)}};
      const bool bcrypt=algorithm[0]=='b';const auto expected=oracle(bcrypt,bcrypt?6:1000);
      arm();const auto r=f::DispatchCryptoHashFunction(request);disarm();Check(correct(r,expected),"only optional cost selects registered format default");
    }
    const std::vector<std::string> bad_algorithms{""," BF","bf ","bf()","des","xdes","sha512","bcrypt\n",std::string("bf\0",3),"b\xc3\xa9"};
    for(const auto& algorithm:bad_algorithms) {
      request.arguments={{"algorithm",f::MakeTextValue("character",algorithm)},{"cost",f::MakeUint64Value("uint32",6)}};
      Check(refuses(f::DispatchCryptoHashFunction(request),"CRYPTO.PASSWORD.UNSUPPORTED_ALGORITHM"),"algorithm matching has no trim, Unicode, NUL truncation or unknown profile fallback");
    }
    for(const char* algorithm:{"bf","md5"})for(auto cost:{0ULL,1ULL,3ULL,32ULL,999ULL,1001ULL,0xffffffffULL}) {
      request.arguments={{"algorithm",f::MakeTextValue("character",algorithm)},{"cost",f::MakeUint64Value("uint32",cost)}};
      Check(refuses(f::DispatchCryptoHashFunction(request),"CRYPTO.PASSWORD.INVALID_COST"),"invalid profile costs have exact diagnostic before result entropy");
    }
    request.arguments={{"algorithm",f::MakeTextValue("character","bf")},{"cost",f::MakeUint64Value("uint32",6)}};
    const auto good=request.arguments;
    for(std::size_t arg=0;arg<2;++arg)for(unsigned fault=0;fault<15;++fault) {
      request.arguments=good;auto& v=request.arguments[arg].value;
      if(fault==0)v.descriptor_id="int64";
      if(fault==1)v.binary_value={0};
      if(fault==2)v.uuid_value=Base();
      if(fault==3)v.uuid_array_value={Base()};
      if(fault==4)v.has_int64_value=true;
      if(fault==5)v.has_real64_value=true;
      if(fault==6)v.int64_value=7;
      if(fault==7)v.real64_value=7;
      if(fault==8)v.payload_kind=s::SblrValuePayloadKind::binary;
      if(fault==9)v.encoded_value="secret wrong mirror";
      if(fault==10)v.is_null=true;
      if(fault==11){v=f::MakeNullValue(arg?"uint32":"character");v.uuid_array_value={Base()};}
      if(fault==12){if(arg)v.uint64_value=0x100000000ULL;else v.has_uint64_value=true;}
      if(fault==13){if(arg)v.charset_name="utf8";else v.uint64_value=5;}
      if(fault==14){if(arg)v.has_uint64_value=false;else v.text_value="mismatch";}
      const auto r=f::DispatchCryptoHashFunction(request);
      Check(refuses(r,"CRYPTO.PASSWORD.INVALID_PARAMETER"),"salt rejects conflicting carriers and widths including NULL before computation");
      if(!r.result.diagnostics.empty())Check(r.result.diagnostics[0].detail.find("secret")==std::string::npos,"salt diagnostic redacts malformed input");
    }
    for(unsigned count:{0u,1u,3u}) {
      if(!explicit_cost&&count==1)continue;
      request.arguments=good;request.arguments.resize(count);
      Check(refuses(f::DispatchCryptoHashFunction(request),"CRYPTO.PASSWORD.INVALID_PARAMETER"),"exact registered salt arity enforced");
    }
    for(std::size_t arg=0;arg<2;++arg) {
      request.arguments=good;request.arguments[arg].value=f::MakeNullValue(arg?"uint32":"character");
      arm();const auto r=f::DispatchCryptoHashFunction(request);disarm();
      Check(r.result.ok()&&r.result.scalar_values.size()==1&&r.result.scalar_values[0].is_null&&
        r.result.scalar_values[0].descriptor_id=="character"&&rng_interceptions==0,"typed salt NULL returns NULL with no entropy use");
    }
    request.arguments=good;
    for(int code:{0,-1})for(int prefix:{0,1,8,16}) {
      arm(code,prefix);const auto r=f::DispatchCryptoHashFunction(request);disarm();
      Check(refuses(r,"CRYPTO.RNG.UNAVAILABLE")&&rng_interceptions==1&&rng_cleared&&rng_scratch==nullptr,
        "partial entropy failure yields no salt/fallback and erases supplied prefix");
    }
    scratchbird::engine::internal_api::EngineRequestContext owner;request.context.engine_request_context=&owner;
    request.arguments[0].value=f::MakeTextValue("character",std::string(1024*1024,'a'));
    for(bool unequal:{false,true}) {
      if(unequal)request.arguments[0].value.encoded_value.back()='b';
      unsigned polls=0;owner.query_cancellation_requested=[&]{return ++polls==2;};
      Check(refuses(f::DispatchCryptoHashFunction(request),"PROCESS.CANCELLED")&&polls==2,
        "long equal/equal-prefix salt mirrors have bounded validation cancellation");
      owner.query_cancellation_requested={};
      Check(refuses(f::DispatchCryptoHashFunction(request),unequal?"CRYPTO.PASSWORD.INVALID_PARAMETER":"CRYPTO.PASSWORD.UNSUPPORTED_ALGORITHM"),
        "uncancelled long salt mirrors retain exact validation before token matching");
    }
    for(bool bcrypt:{false,true}) {
      request.arguments={{"algorithm",f::MakeTextValue("character",bcrypt?"bf":"md5")},{"cost",f::MakeUint64Value("uint32",bcrypt?6:1000)}};
      const auto valid=request.arguments;const auto expected=oracle(bcrypt,bcrypt?6:1000);
      unsigned total=0;owner.query_cancellation_requested=[&]{++total;return false;};arm();
      const auto r=f::DispatchCryptoHashFunction(request);disarm();Check(correct(r,expected)&&total>=4,"salt lifecycle polls prework, entropy and publication");
      struct ProbeFailure{};
      for(bool null_value:{false,true})for(bool throws:{false,true})for(unsigned stop=1;stop<=(null_value?2:total);++stop) {
        request.arguments=valid;if(null_value)request.arguments[0].value=f::MakeNullValue("character");
        unsigned polls=0;owner.query_cancellation_requested=[&]{if(++polls!=stop)return false;if(throws)throw ProbeFailure{};return true;};
        expected_salt=expected;salt_cleanup_watch=true;salt_result_cleanses=0;arm();bool threw=false;
        try {const auto failed=f::DispatchCryptoHashFunction(request);Check(!throws&&refuses(failed,"PROCESS.CANCELLED"),"every salt cancellation fence returns no value");}
        catch(const ProbeFailure&){threw=true;}
        disarm();salt_cleanup_watch=false;
        Check(threw==throws&&polls==stop,"salt throwing probes unwind at exact fence");
        if(!null_value&&stop==total)Check(salt_result_cleanses==2,"both unpublished salt result mirrors erased at final cancellation/throw");
        // An early refusal may generate a diagnostic UUID using16 entropy
        // bytes. It is not salt scratch. Salt entropy has run only before
        // the last two non-NULL probes (post-RNG and publication).
        if(!null_value&&stop>=total-1)Check(rng_requested==(bcrypt?16:6)&&rng_cleared&&rng_scratch==nullptr,
          "actual salt entropy cleared during cancellation/unwind");
        else Check(rng_interceptions==0||rng_requested==16,"early cancellation obtains at most diagnostic UUID entropy");
      }
      request.arguments=valid;
      for(bool cancel_final:{false,true}) {
        bool complete=false;unsigned faults=0;
        for(long budget=0;budget<150&&!complete;++budget) {
          unsigned polls=0;owner.query_cancellation_requested=[&]{return ++polls==total&&cancel_final;};
          expected_salt=expected;salt_cleanup_watch=true;salt_result_cleanses=0;arm();fail_after=budget;
          try {const auto result=f::DispatchCryptoHashFunction(request);fail_after=-1;
            Check(cancel_final?refuses(result,"PROCESS.CANCELLED"):correct(result,expected),"salt allocation-failure sweep reaches exact outcome");complete=true;}
          catch(const std::bad_alloc&){fail_after=-1;++faults;}
          disarm();salt_cleanup_watch=false;
          if(polls==total&&cancel_final)Check(salt_result_cleanses==2,"even diagnostic allocation failure erases both unpublished salt mirrors");
          if(polls>=total-1)Check(rng_requested==(bcrypt?16:6)&&rng_cleared&&rng_scratch==nullptr,
            "actual salt entropy retained under cleanup during allocation failure");
        }
        allocation_faults+=faults;Check(complete&&faults>0,"salt allocation sweep covers metadata, both result carriers and diagnostics");
      }
    }
  }
  rng_supplied=false;salt_cleanup_watch=false;expected_salt={};
}

void CryptoXxhash() {
  const auto package=f::BuildStandardFunctionSeedPackage();
  const auto refuse=[](const f::FunctionCallResult& r,const char* code) {
    return !r.result.ok()&&r.result.scalar_values.empty()&&!r.result.diagnostics.empty()&&r.result.diagnostics[0].diagnostic_id==code;
  };
  const auto scalar=[](const f::FunctionCallResult& r) {
    if(!r.result.ok()||r.result.scalar_values.size()!=1)return false;
    const auto& v=r.result.scalar_values[0];return v.descriptor_id=="uint64"&&!v.is_null&&v.has_uint64_value&&
      v.payload_kind==s::SblrValuePayloadKind::unsigned_integer&&v.binary_value.empty()&&v.uuid_value.is_nil()&&
      v.uuid_array_value.empty()&&!v.has_int64_value&&!v.has_real64_value;
  };
  struct Vector {std::uint64_t seed;const char* digest;};
  // SHA256 of concatenated LE8 XXH64 outputs from independent libxxhash.so.0
  // over lengths0..65,127,128,129,4095..4097,65535..65537,1048576.
  // Input byte[i]=(i*37+11) mod256. Not generated with this implementation.
  const Vector known[]{
    {0,"b7a2fe6a8fb7e80c23a0c53e7bee6baaf25242f95eff4b48aaf5144617841c62"},
    {1,"54a9d56bbf9d9ab4a76731446579432764f74f852c3d59d55c91329cf81a89e9"},
    {UINT64_MAX,"19aab48ba59bcd8f5f780786c32281f271b83d1188ad6e206f1a46c00f44deea"},
    {0x0123456789abcdefULL,"c316ebf80a4e8978cad0e89e6dc4d949f642a06b3607d07129d256f4be120461"}};
  for(bool seeded:{false,true}) {
    f::FunctionCallRequest request;const auto* entry=package.registry.Lookup(seeded?"sb.crypto.xxhash64_value_seed":"sb.crypto.xxhash64");
    Check(entry!=nullptr,"xxhash actual binary seed exists");if(!entry)continue;
    request.context.function_uuid=entry->function_uuid;Check(package.registry.BindCallContext(request.context)!=nullptr,"xxhash UUID binds through actual registry");
    for(const auto& v:known) {
      if(!seeded&&v.seed)continue;
      for(bool text:{false,true}) {
        std::vector<std::uint8_t> results;
        std::vector<std::size_t> lengths;for(std::size_t n=0;n<=65;++n)lengths.push_back(n);
        for(auto n:{127u,128u,129u,4095u,4096u,4097u,65535u,65536u,65537u,1048576u})lengths.push_back(n);
        for(auto n:lengths) {
          std::vector<std::uint8_t> bytes(n);for(std::size_t i=0;i<n;++i)bytes[i]=static_cast<std::uint8_t>(i*37+11);
          const std::string lexical(bytes.begin(),bytes.end());
          request.arguments={{"value",text?f::MakeTextValue("character",lexical):f::MakeBinaryValue("binary",bytes)}};
          if(text){request.arguments[0].value.charset_name="ISO-8859-1";request.arguments[0].value.collation_name="binary";}
          if(seeded){request.arguments.push_back({"seed",f::MakeUint64Value("uint64",v.seed)});
            if(n%2==0){request.arguments[1].value.text_value.clear();request.arguments[1].value.encoded_value.clear();}}
          hash_copy_extent=n>=65536?n:0;hash_input_copies=0;
          const auto r=f::DispatchCryptoHashFunction(request);hash_copy_extent=0;
          Check(scalar(r)&&hash_input_copies==0,"xxhash borrows full declared-encoding/opaque input without a payload heap copy");
          if(scalar(r))for(unsigned byte=0;byte<8;++byte)results.push_back(static_cast<std::uint8_t>(r.result.scalar_values[0].uint64_value>>(byte*8)));
        }
        std::array<unsigned char,32> digest{};unsigned length=0;
        Check(EVP_Digest(results.data(),results.size(),digest.data(),&length,EVP_sha256(),nullptr)==1&&length==32,"independent aggregate SHA256 computed");
        std::string hex;constexpr char digits[]="0123456789abcdef";for(auto c:digest){hex.push_back(digits[c>>4]);hex.push_back(digits[c&15]);}
        Check(hex==v.digest,"every strip/tail/empty/large input and complete64-bit seed agrees with independent xxHash oracle");
      }
    }
    request.arguments={{"value",f::MakeBinaryValue("binary",{})}};
    if(seeded)request.arguments.push_back({"seed",f::MakeUint64Value("uint64",0)});
    const auto good=request.arguments;
    for(std::size_t arg=0;arg<good.size();++arg)for(unsigned fault=0;fault<15;++fault) {
      request.arguments=good;auto& v=request.arguments[arg].value;
      if(fault==0)v.descriptor_id="int64";
      if(fault==1)v.uuid_value=Base();
      if(fault==2)v.uuid_array_value={Base()};
      if(fault==3)v.has_int64_value=true;
      if(fault==4)v.has_real64_value=true;
      if(fault==5)v.int64_value=1;
      if(fault==6)v.real64_value=1;
      if(fault==7)v.payload_kind=s::SblrValuePayloadKind::text;
      if(fault==8)v.text_value="secret";
      if(fault==9)v.encoded_value="secret";
      if(fault==10)v.charset_name="utf8";
      if(fault==11)v.collation_name="binary";
      if(fault==12){if(arg)v.has_uint64_value=false;else v.has_uint64_value=true;}
      if(fault==13){v=f::MakeNullValue(arg?"uint64":"binary");v.uuid_array_value={Base()};}
      if(fault==14){v=f::MakeNullValue(arg?"uint64":"binary");v.uint64_value=1;}
      Check(refuse(f::DispatchCryptoHashFunction(request),"CRYPTO.HASH.INVALID_INPUT"),"xxhash rejects mixed UUID/text/numeric/NULL carriers and no implicit seed cast");
    }
    for(unsigned count:{0u,1u,2u,3u}) {
      if(count==(seeded?2u:1u))continue;
      request.arguments=good;request.arguments.resize(count);
      Check(refuse(f::DispatchCryptoHashFunction(request),"CRYPTO.HASH.INVALID_INPUT"),"unseeded and seeded builtin identities enforce exact arity");
    }
    request.arguments=good;request.arguments[0].value=f::MakeBinaryValue("binary",std::vector<std::uint8_t>(1048577));
    Check(refuse(f::DispatchCryptoHashFunction(request),"RESOURCE.BUDGET_EXCEEDED"),"xxhash working-capacity refusal is not malformed input");
    for(std::size_t arg=0;arg<good.size();++arg) {
      request.arguments=good;request.arguments[arg].value=f::MakeNullValue(arg?"uint64":"binary");
      const auto r=f::DispatchCryptoHashFunction(request);
      Check(r.result.ok()&&r.result.scalar_values.size()==1&&r.result.scalar_values[0].is_null&&r.result.scalar_values[0].descriptor_id=="uint64","xxhash strict NULL differs from hash of empty input");
    }
    scratchbird::engine::internal_api::EngineRequestContext owner;request.context.engine_request_context=&owner;
    for(bool text:{false,true}) {
      request.arguments=good;request.arguments[0].value=text?f::MakeTextValue("character",std::string(131073,'a')):
        f::MakeBinaryValue("binary",std::vector<std::uint8_t>(131073,'a'));
      const auto valid=request.arguments;unsigned total=0;
      owner.query_cancellation_requested=[&]{++total;return false;};
      Check(scalar(f::DispatchCryptoHashFunction(request))&&total>=5,"xxhash polls input work and final result preparation");
      struct ProbeFailure{};
      for(bool null_value:{false,true})for(bool throws:{false,true})for(unsigned stop=1;stop<=(null_value?2:total);++stop) {
        request.arguments=valid;if(null_value)request.arguments[0].value=f::MakeNullValue(text?"character":"binary");
        unsigned polls=0;owner.query_cancellation_requested=[&]{if(++polls!=stop)return false;if(throws)throw ProbeFailure{};return true;};bool caught=false;
        try {const auto r=f::DispatchCryptoHashFunction(request);Check(!throws&&refuse(r,"PROCESS.CANCELLED"),"xxhash cancellation at every validation/work/publication fence yields no digest");}
        catch(const ProbeFailure&){caught=true;}
        Check(polls==stop&&caught==throws,"xxhash cancellation exceptions cannot approve publication");
      }
      request.arguments=valid;
      if(text) {
        request.arguments[0].value.encoded_value.back()='b';
        unsigned polls=0;owner.query_cancellation_requested=[&]{return ++polls==2;};
        Check(refuse(f::DispatchCryptoHashFunction(request),"PROCESS.CANCELLED")&&polls==2,"equal-prefix hash mirror validation has bounded cancellation");
        owner.query_cancellation_requested={};
        Check(refuse(f::DispatchCryptoHashFunction(request),"CRYPTO.HASH.INVALID_INPUT"),"hash mirror mismatch is not silently hashed");
      }
    }
    owner.query_cancellation_requested={};request.arguments=good;
    bool complete=false;unsigned faults=0;
    for(long budget=0;budget<100&&!complete;++budget) {
      fail_after=budget;try {const auto r=f::DispatchCryptoHashFunction(request);fail_after=-1;
        Check(scalar(r)&&r.result.scalar_values[0].uint64_value==0xef46db3751d8e999ULL,"xxhash allocation sweep preserves independent empty known answer");complete=true;}
      catch(const std::bad_alloc&){fail_after=-1;++faults;}
    }
    allocation_faults+=faults;Check(complete&&faults>0,"xxhash result allocation faults are exercised");
  }
}

int main() {
  static_assert(sizeof(f::FunctionUuid) == 16);
  static_assert(std::is_same_v<decltype(f::FunctionRegistryEntry{}.function_uuid), f::FunctionUuid>);
  static_assert(std::is_same_v<decltype(f::FunctionCatalogExportRow{}.function_uuid), f::FunctionUuid>);
  static_assert(std::is_same_v<decltype(f::FunctionParserProjectionRow{}.function_uuid), f::FunctionUuid>);
  static_assert(std::is_same_v<decltype(f::FunctionNameSeedRow{}.function_uuid), f::FunctionUuid>);
  static_assert(!std::is_convertible_v<std::string, f::FunctionUuid>);
  Admission();
  AllBytes();
  PublicationFailures();
  ProductionSeeds();
  CallBinding();
  BinaryDiagnostics();
  BinaryAggregate();
  BinaryUuidValues();
  ProjectionBinaryValues();
  ProjectionUint16Values();
  CryptoUuidGeneration();
  CryptoFixedDigests();
  Blake3KnownAnswers();
  CryptoHmac();
  CryptoRandomBytes();
  CryptoScrypt();
  ScryptCancellation();
  CryptoArmor();
  CryptoSalt();
  CryptoXxhash();
  std::cout << checks << " checks, " << allocation_faults << " allocation faults, " << failures << " failures\n";
  return failures ? 1 : 0;
}
