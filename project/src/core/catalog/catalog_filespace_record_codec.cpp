// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "catalog_filespace_record_codec.hpp"
#include "catalog_filespace_constants.hpp"
#include "uuid.hpp"
#include <array>
#include <cstdint>
#include <limits>
#include <utility>

namespace scratchbird::core::catalog {
namespace {
using R=CatalogFilespaceRecord;
using T=CatalogValueType;
using Cause=CatalogFilespaceRecordCause;
constexpr std::array<std::pair<u16,u64 R::*>,11> kCounters{{
    {3,&R::filespace_role},{10,&R::state},{11,&R::physical_filespace_id},
    {12,&R::lifecycle_generation},{13,&R::filespace_manifest_generation},
    {14,&R::catalog_manifest_format_version},{15,&R::resource_seed_manifest_format_version},
    {16,&R::registered_txn},{17,&R::last_lifecycle_transaction},{18,&R::uuid_source},
    {37,&R::creator_transaction_number}}};
constexpr std::array<std::pair<u16,bool R::*>,24> kFlags{{
    {4,&R::first_filespace},{5,&R::startup_authority},{6,&R::catalog_persistence_owner},
    {7,&R::filespace_manifest_owner},{8,&R::recovery_evidence_owner},{9,&R::read_only},
    {19,&R::header_database_uuid_match_required},{20,&R::header_filespace_uuid_match_required},
    {21,&R::startup_state_coupled},{22,&R::page_header_coupled},{23,&R::open_validate_header},
    {24,&R::attach_admission_validate_header},{25,&R::transaction_admission_validate_filespace},
    {26,&R::maintenance_validate_header},{27,&R::verify_repair_validate_header},
    {28,&R::shutdown_validate_header},{29,&R::recovery_validate_header},
    {30,&R::drop_requires_database_lifecycle},{31,&R::quarantine_on_ambiguous},
    {32,&R::state_change_evidence_before_success},{33,&R::mga_visibility_required},
    {34,&R::path_is_locator_not_identity},{35,&R::duplicate_identity_refusal},
    {36,&R::stale_identity_refusal}}};
constexpr unsigned kV1Fields=37,kV2Fields=41;
constexpr auto kFields=[] {
  std::array<CatalogValueFieldSchema,kV2Fields> out{};
  for(unsigned i=0;i<kV1Fields;++i)out[i]={static_cast<u16>(i+1),T::boolean,true,1};
  out[0]={1,T::engine_identity,true,16,UuidKind::filespace};
  out[1]={2,T::engine_identity,true,16,UuidKind::database};
  for(const auto& [tag,member]:kCounters)out[tag-1]={tag,T::unsigned_integer,true,8};
  // Version 2 (appended; fields 39-41 are optional: absent = nil).
  out[37]={38,T::engine_identity,true,16,UuidKind::object};
  out[38]={39,T::engine_identity,false,16,UuidKind::object};
  out[39]={40,T::engine_identity,false,16,UuidKind::filespace};
  out[40]={41,T::engine_identity,false,16,UuidKind::object};
  return out;
}();
constexpr CatalogValueSchemaView kSchema1{65538,1,std::span<const CatalogValueFieldSchema>(kFields.data(),kV1Fields)};
constexpr CatalogValueSchemaView kSchema2{65538,2,std::span<const CatalogValueFieldSchema>(kFields.data(),kV2Fields)};
bool Id(const Uuid& v){return uuid::IsEngineIdentityUuid(v);}
bool Shadow(u64 role){return role==2||role==15;}
}
CatalogFilespaceRecordCause ValidateCatalogFilespaceRecord(const R& r) noexcept {
  constexpr auto max=std::numeric_limits<u32>::max();
  if(r.schema_version!=1&&r.schema_version!=2)return Cause::schema_version_unsupported;
  if(r.filespace_uuid.kind!=UuidKind::filespace||!Id(r.filespace_uuid.value)||
      r.database_uuid.kind!=UuidKind::database||!Id(r.database_uuid.value))return Cause::identity_invalid;
  if(!IsRegisteredCatalogFilespaceRole(r.filespace_role))return Cause::role_unregistered;
  if(!IsRegisteredCatalogFilespaceState(r.state))return Cause::state_unregistered;
  if(r.uuid_source!=1)return Cause::uuid_source;
  if(r.physical_filespace_id>max||r.catalog_manifest_format_version>max||r.resource_seed_manifest_format_version>max)return Cause::counter_range;
  if(!r.lifecycle_generation||!r.filespace_manifest_generation)return Cause::generation_zero;
  if(!r.catalog_manifest_format_version||!r.resource_seed_manifest_format_version)return Cause::format_version;
  if(!r.registered_txn||!r.last_lifecycle_transaction||!r.creator_transaction_number)return Cause::transaction_zero;
  const bool v2_fields=!r.page_size_profile_uuid.is_nil()||!r.locator_uuid.is_nil()||!r.shadow_of_uuid.is_nil()||!r.creation_request_uuid.is_nil();
  if(r.schema_version==1){
    if(v2_fields)return Cause::version1_carries_version2_fields;
    if(!r.first_filespace)return Cause::version2_required_for_non_first;
    return Cause::none;
  }
  if(r.page_size_profile_uuid.is_nil()||!Id(r.page_size_profile_uuid))return Cause::profile_missing;
  if(!r.locator_uuid.is_nil()&&!Id(r.locator_uuid))return Cause::identity_invalid;
  if(!r.creation_request_uuid.is_nil()&&!Id(r.creation_request_uuid))return Cause::identity_invalid;
  if(!r.shadow_of_uuid.is_nil()&&!Id(r.shadow_of_uuid))return Cause::identity_invalid;
  if(r.locator_uuid.is_nil()&&!r.first_filespace)return Cause::locator_missing_for_non_first;
  if(r.creation_request_uuid.is_nil()&&!r.first_filespace)return Cause::request_missing_for_non_first;
  if(Shadow(r.filespace_role)&&r.shadow_of_uuid.is_nil())return Cause::shadow_of_missing;
  if(!Shadow(r.filespace_role)&&!r.shadow_of_uuid.is_nil())return Cause::shadow_of_not_allowed;
  return Cause::none;
}
const CatalogValueSchema& CatalogFilespaceRecordSchema(u16 version) {
  static const CatalogValueSchema v1{65538,1,{kFields.begin(),kFields.begin()+kV1Fields}};
  static const CatalogValueSchema v2{65538,2,{kFields.begin(),kFields.end()}};
  return version==1?v1:v2;
}
std::optional<std::size_t> CatalogFilespaceRecordEncodedBytes(const R& r) {
  if(ValidateCatalogFilespaceRecord(r)!=Cause::none)return {};
  if(r.schema_version==1)return kCatalogFilespaceRecordVersion1Bytes;
  // 24 header + 8 per present field + data: 37 original fields carry 144 data bytes; field 38 is 16; fields 39-41 only when present.
  return 24+38*8+144+16+(r.locator_uuid.is_nil()?0:24)+(r.shadow_of_uuid.is_nil()?0:24)+(r.creation_request_uuid.is_nil()?0:24);
}
CatalogValueEncodeIntoResult EncodeCatalogFilespaceRecordInto(const R& r,std::span<byte> backing) {
  if(ValidateCatalogFilespaceRecord(r)!=Cause::none)return {CatalogValueError::invalid_value,{}};
  const auto out=reinterpret_cast<std::uintptr_t>(backing.data());
  const auto input=reinterpret_cast<std::uintptr_t>(&r);
  if((backing.size()&&!backing.data())||backing.size()>std::numeric_limits<std::uintptr_t>::max()-out||
      (out<input+sizeof(r)&&input<out+backing.size()))return {CatalogValueError::invalid_backing,{}};
  std::array<std::array<byte,8>,kV1Fields> scalars{};
  std::array<CatalogValueFieldView,kV2Fields> fields{};
  fields[0]={1,T::engine_identity,r.filespace_uuid.kind,r.filespace_uuid.value.bytes};
  fields[1]={2,T::engine_identity,r.database_uuid.kind,r.database_uuid.value.bytes};
  for(const auto& [tag,member]:kCounters) {
    for(unsigned i=0;i<8;++i)scalars[tag-1][i]=static_cast<byte>((r.*member)>>(8*i));
    fields[tag-1]={tag,T::unsigned_integer,UuidKind::unknown,scalars[tag-1]};
  }
  for(const auto& [tag,member]:kFlags) {
    scalars[tag-1][0]=r.*member;
    fields[tag-1]={tag,T::boolean,UuidKind::unknown,std::span(scalars[tag-1]).first<1>()};
  }
  if(r.schema_version==1)return EncodeCatalogValueBlockInto(kSchema1,std::span<const CatalogValueFieldView>(fields.data(),kV1Fields),backing);
  std::size_t count=kV1Fields;
  fields[count++]={38,T::engine_identity,UuidKind::object,r.page_size_profile_uuid.bytes};
  if(!r.locator_uuid.is_nil())fields[count++]={39,T::engine_identity,UuidKind::object,r.locator_uuid.bytes};
  if(!r.shadow_of_uuid.is_nil())fields[count++]={40,T::engine_identity,UuidKind::filespace,r.shadow_of_uuid.bytes};
  if(!r.creation_request_uuid.is_nil())fields[count++]={41,T::engine_identity,UuidKind::object,r.creation_request_uuid.bytes};
  return EncodeCatalogValueBlockInto(kSchema2,std::span<const CatalogValueFieldView>(fields.data(),count),backing);
}
CatalogValueEncodeResult EncodeCatalogFilespaceRecord(const R& r) {
  std::array<byte,kCatalogFilespaceRecordMaximumBytes> backing;
  const auto encoded=EncodeCatalogFilespaceRecordInto(r,backing);
  if(!encoded.ok())return {encoded.error,{}};
  return {CatalogValueError::none,{encoded.bytes.begin(),encoded.bytes.end()}};
}
CatalogFilespaceRecordDecodeResult DecodeCatalogFilespaceRecord(std::string_view bytes) {
  const auto fail=[](CatalogValueError e,Cause c){CatalogFilespaceRecordDecodeResult r;r.error=e;r.cause=c;return r;};
  // The reader selects the admitted schema from the framing's version field; any other version is a typed refusal, never a guess.
  if(bytes.size()<24)return fail(CatalogValueError::invalid_framing,Cause::framing);
  const auto* raw=reinterpret_cast<const byte*>(bytes.data());
  const unsigned version=raw[20]|(unsigned{raw[21]}<<8);
  if(version!=1&&version!=2)return fail(CatalogValueError::invalid_schema,Cause::schema_version_unsupported);
  if(version==1&&bytes.size()!=kCatalogFilespaceRecordVersion1Bytes)return fail(CatalogValueError::invalid_framing,Cause::framing);
  if(version==2&&(bytes.size()<488||bytes.size()>kCatalogFilespaceRecordMaximumBytes))return fail(CatalogValueError::invalid_framing,Cause::framing);
  std::array<CatalogValueFieldView,kV2Fields> fields;
  const auto decoded=DecodeCatalogValueBlockInto(version==1?kSchema1:kSchema2,{raw,bytes.size()},fields);
  if(!decoded.ok())return fail(decoded.error,Cause::value_block);
  const auto find=[&](u16 id)->const CatalogValueFieldView*{
    for(const auto& f:decoded.fields)if(f.id==id)return &f;return nullptr;};
  R r;r.schema_version=static_cast<u16>(version);
  r.filespace_uuid=*find(1)->identity();r.database_uuid=*find(2)->identity();
  for(const auto& [tag,member]:kCounters)r.*member=*find(tag)->unsigned_value();
  for(const auto& [tag,member]:kFlags)r.*member=find(tag)->bytes[0]!=0;
  if(version==2){
    r.page_size_profile_uuid=find(38)->identity()->value;
    if(const auto* f=find(39))r.locator_uuid=f->identity()->value;
    if(const auto* f=find(40))r.shadow_of_uuid=f->identity()->value;
    if(const auto* f=find(41))r.creation_request_uuid=f->identity()->value;
  }
  const auto cause=ValidateCatalogFilespaceRecord(r);
  if(cause!=Cause::none)return fail(CatalogValueError::invalid_value,cause);
  CatalogFilespaceRecordDecodeResult out;out.record=r;return out;
}
} // namespace scratchbird::core::catalog
