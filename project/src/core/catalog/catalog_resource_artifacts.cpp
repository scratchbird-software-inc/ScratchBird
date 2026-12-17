// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "catalog_resource_artifacts.hpp"
#include "hash_digest.hpp"
#include "uuid.hpp"
#include <algorithm>
#include <set>

namespace scratchbird::core::catalog {
namespace {
using E=CatalogValueError;using T=CatalogValueType;
constexpr CatalogValueFieldSchema artifact_fields[]{
  {1,T::engine_identity,true,16,UuidKind::object},{2,T::engine_identity,true,16,UuidKind::object},
  {3,T::unsigned_integer,true,8},{4,T::unsigned_integer,true,8},{5,T::opaque_bytes,true,32},
  {6,T::unsigned_integer,true,8},{7,T::unsigned_integer,true,8},
  {8,T::engine_identity,true,16,UuidKind::filespace},{9,T::engine_identity,true,16,UuidKind::object},
  {10,T::unsigned_integer,true,8},{11,T::unsigned_integer,true,8},{12,T::opaque_bytes,true,32},
  {13,T::unsigned_integer,true,8},{14,T::unsigned_integer,true,8},{15,T::unsigned_integer,true,8},
  {16,T::opaque_bytes,true,32}};
constexpr CatalogValueFieldSchema bundle_fields[]{
  {1,T::engine_identity,true,16,UuidKind::object},{2,T::engine_identity,true,16,UuidKind::database},
  {3,T::utf8_text,true,4096},{4,T::utf8_text,true,4096},{5,T::utf8_text,true,24},
  {6,T::engine_identity_list,true,65536,UuidKind::object},{7,T::opaque_bytes,true,32},
  {8,T::engine_identity,true,16,UuidKind::transaction},{9,T::unsigned_integer,true,8},{10,T::unsigned_integer,true,8},
  {11,T::engine_identity,true,16,UuidKind::object}};
constexpr CatalogValueSchemaView artifact_schema{kCatalogResourceArtifactSchemaId,1,artifact_fields};
constexpr CatalogValueSchemaView bundle_schema{kCatalogResourceBundleSchemaId,1,bundle_fields};
bool Id(const Uuid& id){return uuid::IsEngineIdentityUuid(id);}
bool Typed(const TypedUuid& id,UuidKind kind){return id.kind==kind&&Id(id.value);}
bool IsSchema(std::string_view b,u32 id){
  return b.size()>=kCatalogValueBlockHeaderBytes&&b.substr(0,4)=="SBCV"&&
      platform::LoadLittle32(reinterpret_cast<const byte*>(b.data())+16)==id;
}
void Put(std::array<byte,8>& b,u64 v){for(int i=0;i<8;++i)b[i]=static_cast<byte>(v>>(8*i));}
bool Label(const std::string& s){return !s.empty()&&s.size()<=4096&&s.find('\0')==std::string::npos;}
bool FnvHash(const std::string& s){
  if(s.size()!=24||s.compare(0,8,"fnv1a64:")!=0)return false;
  return std::all_of(s.begin()+8,s.end(),[](char c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');});
}
u64 Ceil(u64 a,u64 b){return a/b+(a%b!=0);}
}  // namespace

bool ValidCatalogResourceArtifact(const CatalogResourceArtifact& r) noexcept {
  if(!Id(r.artifact_uuid)||!Id(r.bundle_uuid)||!Id(r.filespace_uuid)||!Id(r.page_size_profile_uuid)||r.artifact_uuid==r.bundle_uuid)
    return false;
  if(r.family>15||!r.resource_epoch||!r.creator_transaction_number||!r.head_page_number||!r.head_page_generation)return false;
  if(!r.body_bytes||r.body_bytes>0xffffffffull||r.content_bytes>r.body_bytes)return false;
  if(r.fragment_count!=Ceil(r.body_bytes,kCatalogResourceFragmentBytes)||!r.page_count||r.page_count>r.fragment_count)return false;
  return true;
}
bool ValidCatalogResourceBundleSelection(const CatalogResourceBundleSelection& r) noexcept {
  try {
    if(!Id(r.bundle_uuid)||!Id(r.database_uuid)||!Typed(r.construction_transaction_uuid,UuidKind::transaction)||
        !Label(r.package_name)||!Label(r.package_version)||!FnvHash(r.content_hash)||
        r.creator_transaction_number!=1||r.resource_epoch!=1||
        // SB_ONE_DATABASE_UUID (owner Q111 = 1): the database catalog object IS the database.
        r.database_catalog_object_uuid!=r.database_uuid)return false;
    if(r.ordered_artifacts.empty()||r.ordered_artifacts.size()>kCatalogResourceBundleMaximumArtifacts)return false;
    std::set<Uuid> seen{r.bundle_uuid,r.database_uuid,r.construction_transaction_uuid.value};
    if(seen.size()!=3)return false;
    for(const auto& id:r.ordered_artifacts)if(!Id(id)||!seen.insert(id).second)return false;
    return true;
  }catch(...){return false;}
}
CatalogValueEncodeIntoResult EncodeCatalogResourceArtifactInto(const CatalogResourceArtifact& r,std::span<byte> backing){
  if(!ValidCatalogResourceArtifact(r))return {E::invalid_value,{}};
  std::array<CatalogValueFieldView,16> views{};std::array<std::array<byte,8>,16> scalars{};std::size_t count=0;
  const auto id=[&](u16 tag,const Uuid& v,UuidKind kind){views[count++]={tag,T::engine_identity,kind,v.bytes};};
  const auto number=[&](u16 tag,u64 v){auto& b=scalars[count];Put(b,v);
    views[count++]={tag,T::unsigned_integer,UuidKind::unknown,std::span<const byte>(b)};};
  const auto digest=[&](u16 tag,const CatalogSha256& d){views[count++]={tag,T::opaque_bytes,UuidKind::unknown,std::span<const byte>(d)};};
  id(1,r.artifact_uuid,UuidKind::object);id(2,r.bundle_uuid,UuidKind::object);number(3,r.family);number(4,r.content_bytes);
  digest(5,r.content_sha256);number(6,r.resource_epoch);number(7,r.creator_transaction_number);
  id(8,r.filespace_uuid,UuidKind::filespace);id(9,r.page_size_profile_uuid,UuidKind::object);
  number(10,r.head_page_number);number(11,r.head_page_generation);digest(12,r.head_sha256);
  number(13,r.page_count);number(14,r.fragment_count);number(15,r.body_bytes);digest(16,r.body_sha256);
  auto encoded=EncodeCatalogValueBlockInto(artifact_schema,std::span<const CatalogValueFieldView>(views).first(count),backing);
  if(encoded.ok()&&encoded.bytes.size()!=kCatalogResourceArtifactPayloadBytes)return {E::invalid_value,{}};
  return encoded;
}
std::optional<std::vector<byte>> EncodeCatalogResourceBundleSelection(const CatalogResourceBundleSelection& r){
  try {
    if(!ValidCatalogResourceBundleSelection(r))return std::nullopt;
    std::vector<byte> list(16*r.ordered_artifacts.size());
    for(std::size_t i=0;i<r.ordered_artifacts.size();++i)
      std::copy(r.ordered_artifacts[i].bytes.begin(),r.ordered_artifacts[i].bytes.end(),list.begin()+static_cast<std::ptrdiff_t>(16*i));
    std::array<CatalogValueFieldView,11> views{};std::array<std::array<byte,8>,11> scalars{};std::size_t count=0;
    const auto id=[&](u16 tag,const Uuid& v,UuidKind kind){views[count++]={tag,T::engine_identity,kind,v.bytes};};
    const auto number=[&](u16 tag,u64 v){auto& b=scalars[count];Put(b,v);
      views[count++]={tag,T::unsigned_integer,UuidKind::unknown,std::span<const byte>(b)};};
    const auto text=[&](u16 tag,const std::string& s){
      views[count++]={tag,T::utf8_text,UuidKind::unknown,std::span<const byte>(reinterpret_cast<const byte*>(s.data()),s.size())};};
    id(1,r.bundle_uuid,UuidKind::object);id(2,r.database_uuid,UuidKind::database);text(3,r.package_name);text(4,r.package_version);
    text(5,r.content_hash);views[count++]={6,T::engine_identity_list,UuidKind::object,std::span<const byte>(list)};
    views[count++]={7,T::opaque_bytes,UuidKind::unknown,std::span<const byte>(r.cohort_sha256)};
    id(8,r.construction_transaction_uuid.value,UuidKind::transaction);number(9,r.creator_transaction_number);
    number(10,r.resource_epoch);id(11,r.database_catalog_object_uuid,UuidKind::object);
    std::vector<byte> backing(kCatalogValueBlockMaxBytes);
    const auto encoded=EncodeCatalogValueBlockInto(bundle_schema,std::span<const CatalogValueFieldView>(views).first(count),backing);
    if(!encoded.ok())return std::nullopt;
    return std::vector<byte>(encoded.bytes.begin(),encoded.bytes.end());
  }catch(...){return std::nullopt;}
}
CatalogResourceRowResult<CatalogResourceArtifact> DecodeCatalogResourceArtifact(std::string_view bytes){
  if(bytes.size()!=kCatalogResourceArtifactPayloadBytes)return {E::size_limit,{}};
  std::array<CatalogValueFieldView,16> backing;
  const auto d=DecodeCatalogValueBlockInto(artifact_schema,{reinterpret_cast<const byte*>(bytes.data()),bytes.size()},backing);
  if(!d.ok())return {d.error,{}};
  CatalogResourceArtifact r;
  const auto digest=[](const CatalogValueFieldView& f,CatalogSha256& out){
    if(f.bytes.size()!=32)return false;std::copy(f.bytes.begin(),f.bytes.end(),out.begin());return true;};
  for(const auto& f:d.fields)switch(f.id){
    case 1:r.artifact_uuid=f.identity()->value;break;case 2:r.bundle_uuid=f.identity()->value;break;
    case 3:r.family=*f.unsigned_value();break;case 4:r.content_bytes=*f.unsigned_value();break;
    case 5:if(!digest(f,r.content_sha256))return {E::invalid_value,{}};break;
    case 6:r.resource_epoch=*f.unsigned_value();break;case 7:r.creator_transaction_number=*f.unsigned_value();break;
    case 8:r.filespace_uuid=f.identity()->value;break;case 9:r.page_size_profile_uuid=f.identity()->value;break;
    case 10:r.head_page_number=*f.unsigned_value();break;case 11:r.head_page_generation=*f.unsigned_value();break;
    case 12:if(!digest(f,r.head_sha256))return {E::invalid_value,{}};break;
    case 13:r.page_count=*f.unsigned_value();break;case 14:r.fragment_count=*f.unsigned_value();break;
    case 15:r.body_bytes=*f.unsigned_value();break;
    case 16:if(!digest(f,r.body_sha256))return {E::invalid_value,{}};break;
  }
  if(!ValidCatalogResourceArtifact(r))return {E::invalid_value,{}};
  return {E::none,r};
}
CatalogResourceRowResult<CatalogResourceBundleSelection> DecodeCatalogResourceBundleSelection(std::string_view bytes){
  try {
    std::array<CatalogValueFieldView,11> backing;
    const auto d=DecodeCatalogValueBlockInto(bundle_schema,{reinterpret_cast<const byte*>(bytes.data()),bytes.size()},backing);
    if(!d.ok())return {d.error,{}};
    CatalogResourceBundleSelection r;
    const auto text=[](const CatalogValueFieldView& f){return std::string(reinterpret_cast<const char*>(f.bytes.data()),f.bytes.size());};
    for(const auto& f:d.fields)switch(f.id){
      case 1:r.bundle_uuid=f.identity()->value;break;case 2:r.database_uuid=f.identity()->value;break;
      case 3:r.package_name=text(f);break;case 4:r.package_version=text(f);break;case 5:r.content_hash=text(f);break;
      case 6:{if(f.bytes.size()%16)return {E::invalid_value,{}};
        r.ordered_artifacts.resize(f.bytes.size()/16);
        for(std::size_t i=0;i<r.ordered_artifacts.size();++i)
          std::copy_n(f.bytes.begin()+static_cast<std::ptrdiff_t>(16*i),16,r.ordered_artifacts[i].bytes.begin());
        break;}
      case 7:if(f.bytes.size()!=32)return {E::invalid_value,{}};std::copy(f.bytes.begin(),f.bytes.end(),r.cohort_sha256.begin());break;
      case 8:r.construction_transaction_uuid=*f.identity();break;
      case 9:r.creator_transaction_number=*f.unsigned_value();break;case 10:r.resource_epoch=*f.unsigned_value();break;
      case 11:r.database_catalog_object_uuid=f.identity()->value;break;
    }
    if(!ValidCatalogResourceBundleSelection(r))return {E::invalid_value,{}};
    return {E::none,std::move(r)};
  }catch(...){return {E::invalid_value,{}};}
}
bool IsCatalogResourceArtifactPayload(std::string_view b){return IsSchema(b,kCatalogResourceArtifactSchemaId);}
bool IsCatalogResourceBundleSelectionPayload(std::string_view b){return IsSchema(b,kCatalogResourceBundleSchemaId);}
bool IsCatalogResourceRow(const CatalogMetadataVersionView& m){
  return m.object_subtype==CatalogObjectSubtype::resource_artifact||m.object_subtype==CatalogObjectSubtype::resource_bundle_selection||
      IsCatalogResourceArtifactPayload(m.record.payload)||IsCatalogResourceBundleSelectionPayload(m.record.payload);
}
bool CatalogResourceRowMatchesMetadata(const CatalogMetadataVersionView& m){
  const auto common=[&](CatalogRecordKind kind,CatalogObjectSubtype subtype,const Uuid& object,const Uuid& parent){
    return m.record.header.kind==kind&&m.object_subtype==subtype&&Typed(m.record.header.object_uuid,UuidKind::object)&&
        m.record.header.object_uuid.value==object&&Typed(m.record.header.row_uuid,UuidKind::row)&&
        m.record.header.row_uuid.value!=object&&m.record.header.parent_uuid.kind==UuidKind::object&&
        m.record.header.parent_uuid.value==parent&&m.authority_scope==CatalogAuthorityScope::local&&m.definition_version==1&&
        Typed(m.creator_transaction_uuid,UuidKind::transaction)&&m.creator_local_transaction_id;
  };
  if(IsCatalogResourceArtifactPayload(m.record.payload)){
    const auto r=DecodeCatalogResourceArtifact(m.record.payload);
    return r.ok()&&common(CatalogRecordKind::resource_artifact,CatalogObjectSubtype::resource_artifact,r.record->artifact_uuid,
        r.record->bundle_uuid)&&r.record->creator_transaction_number==m.creator_local_transaction_id&&
        r.record->resource_epoch==m.resource_epoch;
  }
  if(IsCatalogResourceBundleSelectionPayload(m.record.payload)){
    const auto r=DecodeCatalogResourceBundleSelection(m.record.payload);
    return r.ok()&&common(CatalogRecordKind::resource_bundle,CatalogObjectSubtype::resource_bundle_selection,r.record->bundle_uuid,
        r.record->database_catalog_object_uuid)&&r.record->creator_transaction_number==m.creator_local_transaction_id&&
        r.record->construction_transaction_uuid.value==m.creator_transaction_uuid.value&&r.record->resource_epoch==m.resource_epoch;
  }
  return false;
}
bool CatalogResourceRowMatchesDatabase(const CatalogMetadataVersionView& m,const Uuid& database){
  if(!IsCatalogResourceRow(m))return true;
  if(!CatalogResourceRowMatchesMetadata(m))return false;
  if(IsCatalogResourceBundleSelectionPayload(m.record.payload)){
    const auto r=DecodeCatalogResourceBundleSelection(m.record.payload);
    return r.ok()&&r.record->database_uuid==database;
  }
  return true;
}
std::optional<CatalogSha256> ComputeCatalogResourceCohortSha256(std::span<const CatalogResourceCohortEntry> entries){
  try {
    std::vector<byte> bytes;bytes.reserve(17+8+104*entries.size());
    const std::string_view domain="SBRESOURCEBUNDLE1";
    bytes.insert(bytes.end(),domain.begin(),domain.end());
    const auto le=[&](u64 v){for(int i=0;i<8;++i)bytes.push_back(static_cast<byte>(v>>(8*i)));};
    le(entries.size());
    for(const auto& e:entries){
      bytes.insert(bytes.end(),e.artifact_uuid.bytes.begin(),e.artifact_uuid.bytes.end());
      bytes.insert(bytes.end(),e.content_sha256.begin(),e.content_sha256.end());
      bytes.insert(bytes.end(),e.body_sha256.begin(),e.body_sha256.end());
      le(e.family);le(e.body_bytes);le(e.content_bytes);
    }
    const auto digest=hash::ComputeSha256DigestNative(bytes.data(),bytes.size());
    if(!digest.ok())return std::nullopt;
    return digest.digest;
  }catch(...){return std::nullopt;}
}
} // namespace scratchbird::core::catalog
