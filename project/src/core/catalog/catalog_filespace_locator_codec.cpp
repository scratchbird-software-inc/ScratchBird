// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "catalog_filespace_locator_codec.hpp"
#include "uuid.hpp"
#include <algorithm>
#include <array>
#include <limits>

namespace scratchbird::core::catalog {
namespace {
using E=CatalogValueError;using T=CatalogValueType;using Cause=CatalogFilespaceLocatorCause;
constexpr u32 schema_id=65703;
constexpr CatalogValueFieldSchema fields[]{
  {1,T::engine_identity,true,16,UuidKind::object},
  {2,T::engine_identity,true,16,UuidKind::filespace},
  {3,T::unsigned_integer,true,8},
  {4,T::opaque_bytes,true,static_cast<u32>(kCatalogFilespaceLocatorMaximumBytes)},
  {5,T::unsigned_integer,true,8},
  {6,T::unsigned_integer,true,8}};
constexpr CatalogValueSchemaView schema{schema_id,1,fields};
bool Id(const Uuid& id){return uuid::IsEngineIdentityUuid(id);}
struct Backing {
  std::array<CatalogValueFieldView,6> views{};
  std::array<std::array<byte,8>,3> numbers{};
  explicit Backing(const CatalogFilespaceLocator& r){
    views[0]={1,T::engine_identity,UuidKind::object,r.locator_uuid.bytes};
    views[1]={2,T::engine_identity,UuidKind::filespace,r.filespace_uuid.bytes};
    platform::StoreLittle64(numbers[0].data(),r.locator_kind);views[2]={3,T::unsigned_integer,UuidKind::unknown,numbers[0]};
    views[3]={4,T::opaque_bytes,UuidKind::unknown,std::span<const byte>(r.locator_bytes)};
    platform::StoreLittle64(numbers[1].data(),r.locator_generation);views[4]={5,T::unsigned_integer,UuidKind::unknown,numbers[1]};
    platform::StoreLittle64(numbers[2].data(),r.creator_transaction_number);views[5]={6,T::unsigned_integer,UuidKind::unknown,numbers[2]};
  }
  std::span<const CatalogValueFieldView> View()const{return views;}
};
}
namespace {
Cause ValidateParts(const Uuid& locator,const Uuid& filespace,u16 kind,std::span<const byte> bytes,u64 generation,u64 creator) noexcept {
  if(!Id(locator)||!Id(filespace))return Cause::identity_invalid;
  if(locator==filespace)return Cause::identities_equal;
  if(kind==4)return Cause::kind_reserved_uri;
  if(kind<1||kind>3)return Cause::kind_unregistered;
  if(bytes.empty())return Cause::bytes_empty;
  if(bytes.size()>kCatalogFilespaceLocatorMaximumBytes)return Cause::bytes_too_long;
  if(std::find(bytes.begin(),bytes.end(),byte{0})!=bytes.end())return Cause::bytes_contain_nul;
  if(!generation)return Cause::generation_zero;
  if(!creator)return Cause::transaction_zero;
  return Cause::none;
}
}
CatalogFilespaceLocatorCause ValidateCatalogFilespaceLocator(const CatalogFilespaceLocator& r) noexcept {
  return ValidateParts(r.locator_uuid,r.filespace_uuid,r.locator_kind,r.locator_bytes,r.locator_generation,r.creator_transaction_number);
}
std::optional<std::size_t> CatalogFilespaceLocatorEncodedBytes(const CatalogFilespaceLocator& r){
  if(ValidateCatalogFilespaceLocator(r)!=Cause::none)return {};
  return 24+6*8+16+16+8+r.locator_bytes.size()+8+8;
}
CatalogValueEncodeIntoResult EncodeCatalogFilespaceLocatorInto(const CatalogFilespaceLocator& r,std::span<byte> out){
  if(ValidateCatalogFilespaceLocator(r)!=Cause::none)return {E::invalid_value,{}};
  const auto dest=reinterpret_cast<std::uintptr_t>(out.data()),input=reinterpret_cast<std::uintptr_t>(&r);
  if((out.size()&&!out.data())||out.size()>std::numeric_limits<std::uintptr_t>::max()-dest||
      (dest<input+sizeof(r)&&input<dest+out.size()))return {E::invalid_backing,{}};
  const Backing backing(r);return EncodeCatalogValueBlockInto(schema,backing.View(),out);
}
CatalogValueEncodeResult EncodeCatalogFilespaceLocator(const CatalogFilespaceLocator& r){
  const auto size=CatalogFilespaceLocatorEncodedBytes(r);
  if(!size)return {E::invalid_value,{}};
  std::vector<byte> bytes(*size);
  const auto e=EncodeCatalogFilespaceLocatorInto(r,bytes);
  if(!e.ok())return {e.error,{}};
  bytes.resize(e.bytes.size());return {E::none,std::move(bytes)};
}
CatalogFilespaceLocatorViewResult DecodeCatalogFilespaceLocatorView(std::string_view bytes) noexcept {
  CatalogFilespaceLocatorViewResult out;
  if(bytes.size()<kCatalogValueBlockHeaderBytes||bytes.size()>kCatalogFilespaceLocatorEncodedMaximum){out.cause=Cause::framing;out.error=E::invalid_framing;return out;}
  std::array<CatalogValueFieldView,6> backing;
  const auto d=DecodeCatalogValueBlockInto(schema,{reinterpret_cast<const byte*>(bytes.data()),bytes.size()},backing);
  if(!d.ok()){out.error=d.error;out.cause=Cause::value_block;return out;}
  CatalogFilespaceLocatorView r;
  for(const auto& f:d.fields)switch(f.id){
    case 1:r.locator_uuid=f.identity()->value;break;case 2:r.filespace_uuid=f.identity()->value;break;
    case 3:{const auto v=*f.unsigned_value();r.locator_kind=v>std::numeric_limits<u16>::max()?u16{0xffff}:static_cast<u16>(v);break;}
    case 4:r.locator_bytes=f.bytes;break;
    case 5:r.locator_generation=*f.unsigned_value();break;case 6:r.creator_transaction_number=*f.unsigned_value();break;
  }
  const auto cause=ValidateParts(r.locator_uuid,r.filespace_uuid,r.locator_kind,r.locator_bytes,r.locator_generation,r.creator_transaction_number);
  if(cause!=Cause::none){out.error=E::invalid_value;out.cause=cause;return out;}
  out.error=E::none;out.cause=Cause::none;out.record=r;return out;
}
CatalogFilespaceLocatorResult DecodeCatalogFilespaceLocator(std::string_view bytes){
  CatalogFilespaceLocatorResult out;
  const auto v=DecodeCatalogFilespaceLocatorView(bytes);
  out.error=v.error;out.cause=v.cause;
  if(!v.ok())return out;
  CatalogFilespaceLocator r;
  r.locator_uuid=v.record->locator_uuid;r.filespace_uuid=v.record->filespace_uuid;r.locator_kind=v.record->locator_kind;
  r.locator_bytes.assign(v.record->locator_bytes.begin(),v.record->locator_bytes.end());
  r.locator_generation=v.record->locator_generation;r.creator_transaction_number=v.record->creator_transaction_number;
  out.record=std::move(r);return out;
}
bool IsCatalogFilespaceLocatorPayload(std::string_view b){return b.size()>=kCatalogValueBlockHeaderBytes&&b.substr(0,4)=="SBCV"&&
    platform::LoadLittle32(reinterpret_cast<const byte*>(b.data())+16)==schema_id;}
bool CatalogFilespaceLocatorMatchesHeader(const CatalogTypedRecordView& m){
  const auto r=DecodeCatalogFilespaceLocatorView(m.payload);  // heap-free: the open-time verifier calls this under an allocation ban
  return r.ok()&&m.header.kind==CatalogRecordKind::filespace&&m.header.object_uuid.kind==UuidKind::object&&
      m.header.object_uuid.value==r.record->locator_uuid&&m.header.row_uuid.kind==UuidKind::row&&
      m.header.row_uuid.value!=r.record->locator_uuid&&m.header.row_uuid.value!=r.record->filespace_uuid;
}
bool CatalogFilespaceLocatorMatchesMetadata(const CatalogMetadataVersionView& m){
  return m.object_subtype==CatalogObjectSubtype::filespace_locator&&m.owning_schema_uuid.value.is_nil()&&
      CatalogFilespaceLocatorMatchesHeader(m.record);
}
} // namespace scratchbird::core::catalog
