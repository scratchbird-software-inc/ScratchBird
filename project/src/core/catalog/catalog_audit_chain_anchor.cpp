// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "catalog_audit_chain_anchor.hpp"
#include "uuid.hpp"
#include <array>
#include <limits>

namespace scratchbird::core::catalog {
namespace {
using E=CatalogValueError;using T=CatalogValueType;
constexpr u32 schema_id=65681;
constexpr CatalogValueFieldSchema fields[]{
  {1,T::engine_identity,true,16,UuidKind::object},
  {2,T::engine_identity,true,16,UuidKind::database},
  {3,T::engine_identity,true,16,UuidKind::filespace},
  {4,T::engine_identity,true,16,UuidKind::object},
  {5,T::engine_identity,true,16,UuidKind::transaction},
  {6,T::unsigned_integer,true,8},{7,T::unsigned_integer,true,8},
  {8,T::unsigned_integer,true,8},{9,T::unsigned_integer,true,8},
  {10,T::unsigned_integer,true,8},
  {11,T::opaque_bytes,true,32}};
constexpr CatalogValueSchemaView schema{schema_id,1,fields};
bool Id(const Uuid& id){return uuid::IsEngineIdentityUuid(id);}
bool Typed(const TypedUuid& id,UuidKind kind){return id.kind==kind&&Id(id.value);}
bool Valid(const CatalogAuditChainAnchor& r){
  if(!Typed(r.origin_transaction_uuid,UuidKind::transaction)||!r.first_page||!r.page_size||r.hash_algorithm_id!=1||
      r.geometry_id!=1||!r.genesis_time_utc_us)return false;
  const std::array<Uuid,5> ids{r.chain_uuid,r.database_uuid,r.filespace_uuid,r.genesis_entry_uuid,r.origin_transaction_uuid.value};
  for(unsigned i=0;i<ids.size();++i){if(!Id(ids[i]))return false;
    for(unsigned j=0;j<i;++j)if(ids[i]==ids[j])return false;}
  return true;
}
struct Backing {
  std::array<CatalogValueFieldView,11> views{};
  std::array<std::array<byte,8>,5> numbers{};
  std::size_t size=0;
  void Identity(u16 tag,const Uuid& id,UuidKind kind){views[size++]={tag,T::engine_identity,kind,id.bytes};}
  void Number(u16 tag,u64 value){auto& b=numbers[tag-6];platform::StoreLittle64(b.data(),value);
    views[size++]={tag,T::unsigned_integer,UuidKind::unknown,b};}
  explicit Backing(const CatalogAuditChainAnchor& r){
    Identity(1,r.chain_uuid,UuidKind::object);Identity(2,r.database_uuid,UuidKind::database);
    Identity(3,r.filespace_uuid,UuidKind::filespace);Identity(4,r.genesis_entry_uuid,UuidKind::object);
    Identity(5,r.origin_transaction_uuid.value,UuidKind::transaction);
    Number(6,r.first_page);Number(7,r.page_size);Number(8,r.hash_algorithm_id);Number(9,r.geometry_id);
    Number(10,r.genesis_time_utc_us);
    views[size++]={11,T::opaque_bytes,UuidKind::unknown,r.genesis_entry_hash};
  }
  auto View()const{return std::span<const CatalogValueFieldView>(views).first(size);}
};
bool Header(const CatalogTypedRecordView& m,const CatalogAuditChainAnchor& r){
  return m.header.kind==CatalogRecordKind::audit_evidence&&Typed(m.header.object_uuid,UuidKind::object)&&
      m.header.object_uuid.value==r.chain_uuid&&Typed(m.header.row_uuid,UuidKind::row)&&
      m.header.row_uuid.value!=r.chain_uuid;
}
bool Metadata(const CatalogMetadataVersionView& m,const CatalogAuditChainAnchor& r){
  if(!Header(m.record,r)||m.object_subtype!=CatalogObjectSubtype::audit_chain_anchor||m.authority_scope!=CatalogAuthorityScope::local||
      !Typed(m.owner_uuid,UuidKind::principal)||!Typed(m.owning_schema_uuid,UuidKind::schema)||
      !Typed(m.record.header.parent_uuid,UuidKind::object)||m.record.header.parent_uuid.value!=m.owning_schema_uuid.value||
      !Typed(m.audit_uuid,UuidKind::object)||m.audit_uuid.value==r.chain_uuid||
      !Typed(m.creator_transaction_uuid,UuidKind::transaction)||m.creator_local_transaction_id<1||!m.definition_version||
      (m.definition_version==1&&(m.creator_transaction_uuid.value!=r.origin_transaction_uuid.value||m.creator_local_transaction_id!=1)))return false;
  for(const auto& id:{r.chain_uuid,r.database_uuid,r.filespace_uuid,r.genesis_entry_uuid,r.origin_transaction_uuid.value})
    if(m.record.header.row_uuid.value==id||m.owning_schema_uuid.value==id)return false;
  return true;
}
bool Family(const CatalogMetadataVersionView& m){return m.object_subtype==CatalogObjectSubtype::audit_chain_anchor||IsCatalogAuditChainAnchorPayload(m.record.payload);}
}
std::optional<std::size_t> CatalogAuditChainAnchorEncodedBytes(const CatalogAuditChainAnchor& r){
  if(!Valid(r))return {};const Backing b(r);
  if(ValidateCatalogValueFields(schema,b.View())!=E::none)return {};
  std::array<byte,kCatalogAuditChainAnchorMaxBytes> bytes;
  const auto e=EncodeCatalogValueBlockInto(schema,b.View(),bytes);
  if(!e.ok())return {};return e.bytes.size();
}
CatalogValueEncodeIntoResult EncodeCatalogAuditChainAnchorInto(const CatalogAuditChainAnchor& r,std::span<byte> out){
  if(!Valid(r))return {E::invalid_value,{}};
  const auto dest=reinterpret_cast<std::uintptr_t>(out.data()),input=reinterpret_cast<std::uintptr_t>(&r);
  if((out.size()&&!out.data())||out.size()>std::numeric_limits<std::uintptr_t>::max()-dest||
      (dest<input+sizeof(r)&&input<dest+out.size()))return {E::invalid_backing,{}};
  const Backing backing(r);return EncodeCatalogValueBlockInto(schema,backing.View(),out);
}
CatalogAuditChainAnchorResult DecodeCatalogAuditChainAnchor(std::string_view bytes){
  std::array<CatalogValueFieldView,11> backing;
  const auto d=DecodeCatalogValueBlockInto(schema,{reinterpret_cast<const byte*>(bytes.data()),bytes.size()},backing);
  if(!d.ok())return {d.error,{}};
  CatalogAuditChainAnchor r;
  for(const auto& f:d.fields)switch(f.id){
    case 1:r.chain_uuid=f.identity()->value;break;case 2:r.database_uuid=f.identity()->value;break;
    case 3:r.filespace_uuid=f.identity()->value;break;case 4:r.genesis_entry_uuid=f.identity()->value;break;
    case 5:r.origin_transaction_uuid=*f.identity();break;
    case 6:r.first_page=*f.unsigned_value();break;case 7:r.page_size=*f.unsigned_value();break;
    case 8:r.hash_algorithm_id=*f.unsigned_value();break;case 9:r.geometry_id=*f.unsigned_value();break;
    case 10:r.genesis_time_utc_us=*f.unsigned_value();break;
    case 11:if(f.bytes.size()!=32)return {E::invalid_value,{}};std::copy(f.bytes.begin(),f.bytes.end(),r.genesis_entry_hash.begin());break;
  }
  if(!Valid(r))return {E::invalid_value,{}};return {E::none,r};
}
bool IsCatalogAuditChainAnchorPayload(std::string_view b){return b.size()>=kCatalogValueBlockHeaderBytes&&b.substr(0,4)=="SBCV"&&
    platform::LoadLittle32(reinterpret_cast<const byte*>(b.data())+16)==schema_id;}
bool CatalogAuditChainAnchorMatchesHeader(const CatalogTypedRecordView& m){const auto r=DecodeCatalogAuditChainAnchor(m.payload);return r.ok()&&Header(m,*r.record);}
bool CatalogAuditChainAnchorMatchesMetadata(const CatalogMetadataVersionView& m){const auto r=DecodeCatalogAuditChainAnchor(m.record.payload);return r.ok()&&Metadata(m,*r.record);}
bool CatalogAuditChainAnchorMatchesDatabase(const CatalogMetadataVersionView& m,const Uuid& db){if(!Family(m))return true;
  const auto r=DecodeCatalogAuditChainAnchor(m.record.payload);return Id(db)&&r.ok()&&r.record->database_uuid==db&&Metadata(m,*r.record);}
} // namespace scratchbird::core::catalog
