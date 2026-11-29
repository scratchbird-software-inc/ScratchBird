// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "catalog_text_definitions.hpp"
#include "uuid.hpp"
#include <algorithm>

namespace scratchbird::core::catalog {
namespace {
using E=CatalogValueError;using T=CatalogValueType;
constexpr CatalogValueFieldSchema charset_fields[]{
  {1,T::engine_identity,true,16,UuidKind::object},{2,T::engine_identity,true,16,UuidKind::database},
  {3,T::unsigned_integer,true,8},{4,T::unsigned_integer,true,8},{5,T::unsigned_integer,true,8},
  {6,T::unsigned_integer,true,8},{7,T::engine_identity,true,16,UuidKind::object},
  {8,T::unsigned_integer,true,8},{9,T::unsigned_integer,true,8},
  {10,T::engine_identity,true,16,UuidKind::transaction},{11,T::unsigned_integer,true,8}};
constexpr CatalogValueFieldSchema collation_fields[]{
  {1,T::engine_identity,true,16,UuidKind::object},{2,T::engine_identity,true,16,UuidKind::database},
  {3,T::engine_identity,true,16,UuidKind::object},{4,T::unsigned_integer,true,8},{5,T::unsigned_integer,true,8},
  {6,T::unsigned_integer,true,8},{7,T::unsigned_integer,true,8},
  {8,T::engine_identity,true,16,UuidKind::transaction},{9,T::unsigned_integer,true,8}};
constexpr CatalogValueSchemaView charset_schema{kCatalogTextCharsetSchemaId,1,charset_fields};
constexpr CatalogValueSchemaView collation_schema{kCatalogTextCollationSchemaId,1,collation_fields};
bool Id(const Uuid& id){return uuid::IsEngineIdentityUuid(id);}
bool Typed(const TypedUuid& id,UuidKind kind){return id.kind==kind&&Id(id.value);}
bool Valid(const CatalogTextCharsetDefinition& r){
  if(!Id(r.charset_uuid)||!Id(r.database_uuid)||!Id(r.default_collation_uuid)||!r.min_bytes||r.max_bytes<r.min_bytes||
      r.max_bytes>16||!r.resource_epoch||!r.family_epoch||!Typed(r.origin_transaction_uuid,UuidKind::transaction)||
      !r.origin_local_transaction_id)return false;
  const auto e=static_cast<u64>(r.encoding);
  if(e<1||e>3)return false;
  for(const auto& id:{r.database_uuid,r.default_collation_uuid,r.origin_transaction_uuid.value})
    if(r.charset_uuid==id)return false;
  return r.default_collation_uuid!=r.database_uuid&&r.default_collation_uuid!=r.origin_transaction_uuid.value;
}
bool Valid(const CatalogTextCollationDefinition& r){
  if(!Id(r.collation_uuid)||!Id(r.database_uuid)||!Id(r.charset_uuid)||!r.resource_epoch||!r.family_epoch||
      !Typed(r.origin_transaction_uuid,UuidKind::transaction)||!r.origin_local_transaction_id)return false;
  if(static_cast<u64>(r.comparison_profile)>static_cast<u64>(resources::CollationProfile::uca17_root_identical)||
      !resources::ValidCollationProfile(r.comparison_profile,r.case_insensitive,r.accent_insensitive))return false;
  for(const auto& id:{r.database_uuid,r.charset_uuid,r.origin_transaction_uuid.value})
    if(r.collation_uuid==id)return false;
  return r.charset_uuid!=r.database_uuid&&r.charset_uuid!=r.origin_transaction_uuid.value;
}
bool Common(const CatalogMetadataVersionView& m,CatalogRecordKind kind,CatalogObjectSubtype subtype,const Uuid& object,
    const Uuid& other_row_must_differ,const TypedUuid& origin,u64 origin_local){
  return m.record.header.kind==kind&&Typed(m.record.header.object_uuid,UuidKind::object)&&
      m.record.header.object_uuid.value==object&&Typed(m.record.header.row_uuid,UuidKind::row)&&
      m.record.header.row_uuid.value!=object&&m.record.header.row_uuid.value!=other_row_must_differ&&
      m.object_subtype==subtype&&m.authority_scope==CatalogAuthorityScope::local&&m.definition_version==1&&
      Typed(m.owner_uuid,UuidKind::principal)&&Typed(m.audit_uuid,UuidKind::object)&&
      Typed(m.security_policy_uuid,UuidKind::object)&&Typed(m.owning_schema_uuid,UuidKind::schema)&&
      Typed(m.creator_transaction_uuid,UuidKind::transaction)&&m.creator_local_transaction_id&&
      Typed(m.record.header.parent_uuid,UuidKind::object)&&m.record.header.parent_uuid.value==m.owning_schema_uuid.value&&
      origin_local<=m.creator_local_transaction_id&&origin.value==m.creator_transaction_uuid.value&&
      origin_local==m.creator_local_transaction_id;
}
bool Family(const CatalogMetadataVersionView& m){
  return m.object_subtype==CatalogObjectSubtype::text_charset_definition||
      m.object_subtype==CatalogObjectSubtype::text_collation_definition||
      IsCatalogTextCharsetDefinitionPayload(m.record.payload)||IsCatalogTextCollationDefinitionPayload(m.record.payload);
}
std::optional<Uuid> DatabaseOf(const CatalogMetadataVersionView& m){
  if(IsCatalogTextCharsetDefinitionPayload(m.record.payload)){
    const auto r=DecodeCatalogTextCharsetDefinition(m.record.payload);if(r.ok())return r.record->database_uuid;
  }else if(IsCatalogTextCollationDefinitionPayload(m.record.payload)){
    const auto r=DecodeCatalogTextCollationDefinition(m.record.payload);if(r.ok())return r.record->database_uuid;
  }
  return std::nullopt;
}
bool IsSchema(std::string_view b,u32 id){
  return b.size()>=kCatalogValueBlockHeaderBytes&&b.substr(0,4)=="SBCV"&&
      platform::LoadLittle32(reinterpret_cast<const byte*>(b.data())+16)==id;
}
void Put(std::array<byte,8>& b,u64 v){for(int i=0;i<8;++i)b[i]=static_cast<byte>(v>>(8*i));}
} // namespace
CatalogValueEncodeIntoResult EncodeCatalogTextCharsetDefinitionInto(const CatalogTextCharsetDefinition& r,std::span<byte> backing){
  if(!Valid(r))return {E::invalid_value,{}};
  std::array<CatalogValueFieldView,11> views{};std::array<std::array<byte,8>,11> scalars{};std::size_t count=0;
  const auto id=[&](u16 tag,const Uuid& v,UuidKind kind){views[count++]={tag,T::engine_identity,kind,v.bytes};};
  const auto number=[&](u16 tag,u64 v){auto& b=scalars[count];Put(b,v);
    views[count++]={tag,T::unsigned_integer,UuidKind::unknown,std::span<const byte>(b)};};
  id(1,r.charset_uuid,UuidKind::object);id(2,r.database_uuid,UuidKind::database);number(3,r.min_bytes);number(4,r.max_bytes);
  number(5,r.variable_width?1:0);number(6,static_cast<u64>(r.encoding));id(7,r.default_collation_uuid,UuidKind::object);
  number(8,r.resource_epoch);number(9,r.family_epoch);id(10,r.origin_transaction_uuid.value,UuidKind::transaction);
  number(11,r.origin_local_transaction_id);
  return EncodeCatalogValueBlockInto(charset_schema,std::span<const CatalogValueFieldView>(views).first(count),backing);
}
CatalogValueEncodeIntoResult EncodeCatalogTextCollationDefinitionInto(const CatalogTextCollationDefinition& r,std::span<byte> backing){
  if(!Valid(r))return {E::invalid_value,{}};
  std::array<CatalogValueFieldView,9> views{};std::array<std::array<byte,8>,9> scalars{};std::size_t count=0;
  const auto id=[&](u16 tag,const Uuid& v,UuidKind kind){views[count++]={tag,T::engine_identity,kind,v.bytes};};
  const auto number=[&](u16 tag,u64 v){auto& b=scalars[count];Put(b,v);
    views[count++]={tag,T::unsigned_integer,UuidKind::unknown,std::span<const byte>(b)};};
  const u64 flags=(r.default_for_charset?kCatalogTextCollationDefaultForCharset:0)|
      (r.case_insensitive?kCatalogTextCollationCaseInsensitive:0)|(r.accent_insensitive?kCatalogTextCollationAccentInsensitive:0);
  id(1,r.collation_uuid,UuidKind::object);id(2,r.database_uuid,UuidKind::database);id(3,r.charset_uuid,UuidKind::object);
  number(4,static_cast<u64>(r.comparison_profile));number(5,flags);number(6,r.resource_epoch);number(7,r.family_epoch);
  id(8,r.origin_transaction_uuid.value,UuidKind::transaction);number(9,r.origin_local_transaction_id);
  return EncodeCatalogValueBlockInto(collation_schema,std::span<const CatalogValueFieldView>(views).first(count),backing);
}
CatalogTextDefinitionResult<CatalogTextCharsetDefinition> DecodeCatalogTextCharsetDefinition(std::string_view bytes){
  std::array<CatalogValueFieldView,11> backing;
  const auto d=DecodeCatalogValueBlockInto(charset_schema,{reinterpret_cast<const byte*>(bytes.data()),bytes.size()},backing);
  if(!d.ok())return {d.error,{}};
  CatalogTextCharsetDefinition r;
  for(const auto& f:d.fields)switch(f.id){
    case 1:r.charset_uuid=f.identity()->value;break;case 2:r.database_uuid=f.identity()->value;break;
    case 3:r.min_bytes=*f.unsigned_value();break;case 4:r.max_bytes=*f.unsigned_value();break;
    case 5:if(*f.unsigned_value()>1)return {E::invalid_value,{}};r.variable_width=*f.unsigned_value()==1;break;
    case 6:r.encoding=static_cast<CatalogTextEncodingClass>(*f.unsigned_value());break;
    case 7:r.default_collation_uuid=f.identity()->value;break;
    case 8:r.resource_epoch=*f.unsigned_value();break;case 9:r.family_epoch=*f.unsigned_value();break;
    case 10:r.origin_transaction_uuid=*f.identity();break;case 11:r.origin_local_transaction_id=*f.unsigned_value();break;
  }
  if(!Valid(r))return {E::invalid_value,{}};
  return {E::none,r};
}
CatalogTextDefinitionResult<CatalogTextCollationDefinition> DecodeCatalogTextCollationDefinition(std::string_view bytes){
  std::array<CatalogValueFieldView,9> backing;
  const auto d=DecodeCatalogValueBlockInto(collation_schema,{reinterpret_cast<const byte*>(bytes.data()),bytes.size()},backing);
  if(!d.ok())return {d.error,{}};
  CatalogTextCollationDefinition r;
  for(const auto& f:d.fields)switch(f.id){
    case 1:r.collation_uuid=f.identity()->value;break;case 2:r.database_uuid=f.identity()->value;break;
    case 3:r.charset_uuid=f.identity()->value;break;
    case 4:r.comparison_profile=static_cast<resources::CollationProfile>(*f.unsigned_value());break;
    case 5:{const u64 flags=*f.unsigned_value();
      if(flags&~(kCatalogTextCollationDefaultForCharset|kCatalogTextCollationCaseInsensitive|kCatalogTextCollationAccentInsensitive))
        return {E::invalid_value,{}};
      r.default_for_charset=flags&kCatalogTextCollationDefaultForCharset;r.case_insensitive=flags&kCatalogTextCollationCaseInsensitive;
      r.accent_insensitive=flags&kCatalogTextCollationAccentInsensitive;break;}
    case 6:r.resource_epoch=*f.unsigned_value();break;case 7:r.family_epoch=*f.unsigned_value();break;
    case 8:r.origin_transaction_uuid=*f.identity();break;case 9:r.origin_local_transaction_id=*f.unsigned_value();break;
  }
  if(!Valid(r))return {E::invalid_value,{}};
  return {E::none,r};
}
bool IsCatalogTextCharsetDefinitionPayload(std::string_view b){return IsSchema(b,kCatalogTextCharsetSchemaId);}
bool IsCatalogTextCollationDefinitionPayload(std::string_view b){return IsSchema(b,kCatalogTextCollationSchemaId);}
bool CatalogTextDefinitionMatchesHeader(const CatalogTypedRecordView& m){
  if(IsCatalogTextCharsetDefinitionPayload(m.payload)){
    const auto r=DecodeCatalogTextCharsetDefinition(m.payload);
    return r.ok()&&m.header.kind==CatalogRecordKind::charset&&m.header.object_uuid.value==r.record->charset_uuid&&
        Typed(m.header.object_uuid,UuidKind::object)&&Typed(m.header.row_uuid,UuidKind::row);
  }
  if(IsCatalogTextCollationDefinitionPayload(m.payload)){
    const auto r=DecodeCatalogTextCollationDefinition(m.payload);
    return r.ok()&&m.header.kind==CatalogRecordKind::collation&&m.header.object_uuid.value==r.record->collation_uuid&&
        Typed(m.header.object_uuid,UuidKind::object)&&Typed(m.header.row_uuid,UuidKind::row);
  }
  return false;
}
bool CatalogTextDefinitionMatchesMetadata(const CatalogMetadataVersionView& m){
  if(IsCatalogTextCharsetDefinitionPayload(m.record.payload)){
    const auto r=DecodeCatalogTextCharsetDefinition(m.record.payload);
    return r.ok()&&Common(m,CatalogRecordKind::charset,CatalogObjectSubtype::text_charset_definition,r.record->charset_uuid,
        r.record->default_collation_uuid,r.record->origin_transaction_uuid,r.record->origin_local_transaction_id);
  }
  if(IsCatalogTextCollationDefinitionPayload(m.record.payload)){
    const auto r=DecodeCatalogTextCollationDefinition(m.record.payload);
    return r.ok()&&Common(m,CatalogRecordKind::collation,CatalogObjectSubtype::text_collation_definition,r.record->collation_uuid,
        r.record->charset_uuid,r.record->origin_transaction_uuid,r.record->origin_local_transaction_id);
  }
  return false;
}
bool CatalogTextDefinitionPreservesOrigin(const CatalogMetadataVersionView& a,const CatalogMetadataVersionView& b){
  if(!Family(a)&&!Family(b))return true;
  return CatalogTextDefinitionMatchesMetadata(a)&&CatalogTextDefinitionMatchesMetadata(b)&&a.record.payload==b.record.payload;
}
bool CatalogTextDefinitionMatchesDatabase(const CatalogMetadataVersionView& m,const Uuid& db){
  if(!Family(m))return true;
  const auto database=DatabaseOf(m);
  return Id(db)&&database&&*database==db&&CatalogTextDefinitionMatchesMetadata(m);
}
} // namespace scratchbird::core::catalog
