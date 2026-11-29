// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "catalog_policy_snapshot.hpp"
#include "hash_digest.hpp"
#include "uuid.hpp"
#include <algorithm>
#include <vector>

namespace scratchbird::core::catalog {
namespace {
using E=CatalogValueError;using T=CatalogValueType;
constexpr CatalogValueFieldSchema fields[]{
  {1,T::engine_identity,true,16,UuidKind::object},{2,T::engine_identity,true,16,UuidKind::database},
  {3,T::unsigned_integer,true,8},{4,T::engine_identity,true,16,UuidKind::object},
  {5,T::opaque_bytes,true,32},{6,T::unsigned_integer,true,8},{7,T::opaque_bytes,true,32},
  {8,T::engine_identity,true,16,UuidKind::transaction},{9,T::unsigned_integer,true,8},
  {10,T::engine_identity,false,16,UuidKind::object}};
constexpr CatalogValueSchemaView schema{kCatalogPolicySnapshotSchemaId,1,fields};
bool Id(const Uuid& id){return uuid::IsEngineIdentityUuid(id);}
bool Typed(const TypedUuid& id,UuidKind kind){return id.kind==kind&&Id(id.value);}
bool Valid(const CatalogPolicySnapshot& r){
  if(!Id(r.snapshot_uuid)||!Id(r.database_uuid)||!Id(r.policy_pack_uuid)||!r.policy_generation||!r.policy_row_count||
      !Typed(r.origin_transaction_uuid,UuidKind::transaction)||!r.origin_local_transaction_id)return false;
  for(const auto& id:{r.database_uuid,r.policy_pack_uuid,r.origin_transaction_uuid.value})
    if(r.snapshot_uuid==id)return false;
  if(r.policy_pack_uuid==r.database_uuid||r.policy_pack_uuid==r.origin_transaction_uuid.value)return false;
  if(r.predecessor_snapshot_uuid&&(!Id(*r.predecessor_snapshot_uuid)||*r.predecessor_snapshot_uuid==r.snapshot_uuid))return false;
  return true;
}
bool Header(const CatalogTypedRecordView& m,const CatalogPolicySnapshot& r){
  return m.header.kind==CatalogRecordKind::policy&&Typed(m.header.object_uuid,UuidKind::object)&&
      m.header.object_uuid.value==r.snapshot_uuid&&Typed(m.header.row_uuid,UuidKind::row)&&
      m.header.row_uuid.value!=r.snapshot_uuid&&m.header.row_uuid.value!=r.policy_pack_uuid;
}
bool Metadata(const CatalogMetadataVersionView& m,const CatalogPolicySnapshot& r){
  return Header(m.record,r)&&m.object_subtype==CatalogObjectSubtype::policy_snapshot&&
      m.authority_scope==CatalogAuthorityScope::local&&m.definition_version==1&&
      Typed(m.owner_uuid,UuidKind::principal)&&Typed(m.audit_uuid,UuidKind::object)&&
      Typed(m.security_policy_uuid,UuidKind::object)&&Typed(m.owning_schema_uuid,UuidKind::schema)&&
      Typed(m.creator_transaction_uuid,UuidKind::transaction)&&m.creator_local_transaction_id&&
      Typed(m.record.header.parent_uuid,UuidKind::object)&&m.record.header.parent_uuid.value==m.owning_schema_uuid.value&&
      r.origin_local_transaction_id<=m.creator_local_transaction_id&&
      r.origin_transaction_uuid.value==m.creator_transaction_uuid.value&&
      r.origin_local_transaction_id==m.creator_local_transaction_id;
}
bool Family(const CatalogMetadataVersionView& m){
  return m.object_subtype==CatalogObjectSubtype::policy_snapshot||IsCatalogPolicySnapshotPayload(m.record.payload);
}
} // namespace
bool IsCatalogPolicySnapshotSeededSubtype(CatalogObjectSubtype s) noexcept {
  using S=CatalogObjectSubtype;
  switch(s){
    case S::bootstrap_policy_pack:case S::bootstrap_security_provider:case S::bootstrap_policy_profile:
    case S::policy_descriptor:case S::verification_policy_body:case S::evidence_policy_body:
    case S::authorization_policy_body:case S::transaction_policy_body:case S::lock_policy_body:
    case S::isolation_profile:case S::naming_collision_policy_body:return true;
    default:return false;
  }
}
CatalogPolicySnapshotRowSet DigestCatalogPolicySnapshotRowSet(std::span<const std::pair<Uuid,Uuid>> pairs){
  CatalogPolicySnapshotRowSet out;
  std::vector<std::pair<Uuid,Uuid>> sorted(pairs.begin(),pairs.end());
  std::sort(sorted.begin(),sorted.end());
  constexpr std::string_view label="ScratchBird.PolicySnapshot.RowSet.V1";
  std::vector<byte> bytes;bytes.reserve(label.size()+8+sorted.size()*32);
  for(const char c:label)bytes.push_back(static_cast<byte>(c));
  for(int i=0;i<8;++i)bytes.push_back(static_cast<byte>(static_cast<u64>(sorted.size())>>(8*i)));
  for(const auto& [object,row]:sorted){
    bytes.insert(bytes.end(),object.bytes.begin(),object.bytes.end());
    bytes.insert(bytes.end(),row.bytes.begin(),row.bytes.end());
  }
  const auto digest=hash::ComputeSha256Digest(bytes);
  if(!digest.ok())return out;
  out.count=sorted.size();out.sha256=digest.digest;out.ok=true;return out;
}
CatalogValueEncodeIntoResult EncodeCatalogPolicySnapshotInto(const CatalogPolicySnapshot& r,std::span<byte> backing){
  if(!Valid(r))return {E::invalid_value,{}};
  std::array<CatalogValueFieldView,10> views{};std::array<std::array<byte,8>,10> scalars{};std::size_t count=0;
  const auto id=[&](u16 tag,const Uuid& v,UuidKind kind){views[count++]={tag,T::engine_identity,kind,v.bytes};};
  const auto number=[&](u16 tag,u64 v){
    auto& b=scalars[count];for(int i=0;i<8;++i)b[i]=static_cast<byte>(v>>(8*i));
    views[count++]={tag,T::unsigned_integer,UuidKind::unknown,std::span<const byte>(b)};};
  const auto bytes=[&](u16 tag,std::span<const byte> v){views[count++]={tag,T::opaque_bytes,UuidKind::unknown,v};};
  id(1,r.snapshot_uuid,UuidKind::object);id(2,r.database_uuid,UuidKind::database);number(3,r.policy_generation);
  id(4,r.policy_pack_uuid,UuidKind::object);bytes(5,r.pack_content_sha256);number(6,r.policy_row_count);
  bytes(7,r.policy_rows_sha256);id(8,r.origin_transaction_uuid.value,UuidKind::transaction);
  number(9,r.origin_local_transaction_id);
  if(r.predecessor_snapshot_uuid)id(10,*r.predecessor_snapshot_uuid,UuidKind::object);
  return EncodeCatalogValueBlockInto(schema,std::span<const CatalogValueFieldView>(views).first(count),backing);
}
CatalogPolicySnapshotResult<CatalogPolicySnapshot> DecodeCatalogPolicySnapshot(std::string_view bytes){
  std::array<CatalogValueFieldView,10> backing;
  const auto d=DecodeCatalogValueBlockInto(schema,{reinterpret_cast<const byte*>(bytes.data()),bytes.size()},backing);
  if(!d.ok())return {d.error,{}};
  CatalogPolicySnapshot r;
  for(const auto& f:d.fields)switch(f.id){
    case 1:r.snapshot_uuid=f.identity()->value;break;case 2:r.database_uuid=f.identity()->value;break;
    case 3:r.policy_generation=*f.unsigned_value();break;case 4:r.policy_pack_uuid=f.identity()->value;break;
    case 5:if(f.bytes.size()!=32)return {E::invalid_value,{}};std::copy(f.bytes.begin(),f.bytes.end(),r.pack_content_sha256.begin());break;
    case 6:r.policy_row_count=*f.unsigned_value();break;
    case 7:if(f.bytes.size()!=32)return {E::invalid_value,{}};std::copy(f.bytes.begin(),f.bytes.end(),r.policy_rows_sha256.begin());break;
    case 8:r.origin_transaction_uuid=*f.identity();break;case 9:r.origin_local_transaction_id=*f.unsigned_value();break;
    case 10:r.predecessor_snapshot_uuid=f.identity()->value;break;
  }
  if(!Valid(r))return {E::invalid_value,{}};
  return {E::none,r};
}
bool IsCatalogPolicySnapshotPayload(std::string_view b){
  return b.size()>=kCatalogValueBlockHeaderBytes&&b.substr(0,4)=="SBCV"&&
      platform::LoadLittle32(reinterpret_cast<const byte*>(b.data())+16)==kCatalogPolicySnapshotSchemaId;
}
bool CatalogPolicySnapshotMatchesHeader(const CatalogTypedRecordView& m){
  const auto r=DecodeCatalogPolicySnapshot(m.payload);return r.ok()&&Header(m,*r.record);
}
bool CatalogPolicySnapshotMatchesMetadata(const CatalogMetadataVersionView& m){
  const auto r=DecodeCatalogPolicySnapshot(m.record.payload);return r.ok()&&Metadata(m,*r.record);
}
bool CatalogPolicySnapshotPreservesOrigin(const CatalogMetadataVersionView& a,const CatalogMetadataVersionView& b){
  if(!Family(a)&&!Family(b))return true;
  return CatalogPolicySnapshotMatchesMetadata(a)&&CatalogPolicySnapshotMatchesMetadata(b)&&a.record.payload==b.record.payload;
}
bool CatalogPolicySnapshotMatchesDatabase(const CatalogMetadataVersionView& m,const Uuid& db){
  if(!Family(m))return true;
  const auto r=DecodeCatalogPolicySnapshot(m.record.payload);return Id(db)&&r.ok()&&r.record->database_uuid==db&&Metadata(m,*r.record);
}
} // namespace scratchbird::core::catalog
