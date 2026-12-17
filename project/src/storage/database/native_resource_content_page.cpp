// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "native_resource_content_page.hpp"
#include "hash_digest.hpp"
#include "hash_digest_parts.hpp"
#include "uuid.hpp"
#include <algorithm>

namespace scratchbird::storage::database {
namespace {
using core::platform::byte;using core::platform::u64;using core::platform::u32;using core::platform::Uuid;
using core::platform::UuidKind;
using E=NativeResourceContentPageError;
void PutLe(byte* p,u64 v){for(int i=0;i<8;++i)p[i]=static_cast<byte>(v>>(8*i));}
u64 GetLe(const byte* p){u64 v=0;for(int i=0;i<8;++i)v|=u64{p[i]}<<(8*i);return v;}
// The page seal: SHA-256 over the whole image with only the 32-byte trailer zeroed (the catalog leaf's).
// One pass over the image (no copy): the image without its trailer, then 32 zero bytes.
core::hash::Sha256PartsResult Seal(std::span<const byte> image){
  static constexpr std::array<byte,32> zero{};
  const core::hash::HashDigestSegment parts[]={{image.data(),image.size()-32},{zero.data(),zero.size()}};
  return core::hash::ComputeSha256DigestPartsNative(parts,2);
}
// The diagnostic context the canonical binary cell reader carries (as the type-6 leaf reader does): reporting only.
constexpr core::datatypes::DatatypeBinaryDiagnosticContextV1 kBinaryContext{
  {{0x2d,0x01,0x00,0x00,0x62,0x69,0x7e,0x61,0xb2,0x79,0x00,0x00,0x00,0x00,0x00,0x00}},1};
}  // namespace

NativeResourceContinuation EncodeNativeResourceContinuation(const std::optional<NativeResourceNextPage>& next) noexcept {
  NativeResourceContinuation out{};
  if(!next)return out;
  std::copy(next->page.filespace_uuid.bytes.begin(),next->page.filespace_uuid.bytes.end(),out.begin());
  PutLe(out.data()+16,next->page.page_number);PutLe(out.data()+24,next->page.page_generation);
  std::copy(next->page.page_size_profile_uuid.bytes.begin(),next->page.page_size_profile_uuid.bytes.end(),out.begin()+32);
  std::copy(next->sha256.begin(),next->sha256.end(),out.begin()+48);
  return out;
}
bool DecodeNativeResourceContinuation(std::span<const byte,kNativeResourceContinuationBytes> bytes,
    std::optional<NativeResourceNextPage>& next) noexcept {
  next.reset();
  if(std::all_of(bytes.begin(),bytes.end(),[](byte b){return b==0;}))return true;  // terminal
  NativeResourceNextPage n;
  std::copy_n(bytes.begin(),16,n.page.filespace_uuid.bytes.begin());
  n.page.page_number=GetLe(bytes.data()+16);n.page.page_generation=GetLe(bytes.data()+24);
  std::copy_n(bytes.begin()+32,16,n.page.page_size_profile_uuid.bytes.begin());
  std::copy_n(bytes.begin()+48,32,n.sha256.begin());
  if(n.page.filespace_uuid.is_nil()||n.page.page_size_profile_uuid.is_nil()||!n.page.page_number||!n.page.page_generation||
      std::all_of(n.sha256.begin(),n.sha256.end(),[](byte b){return b==0;}))return false;
  next=n;return true;
}

std::optional<u64> NativeResourceContentRowFootprint(std::size_t fragment_bytes) noexcept {
  try {
    page::RowDataRecord row;
    core::datatypes::DatatypeBinaryValue a,b;
    a.type_id=b.type_id=core::datatypes::CanonicalTypeId::binary;
    a.payload.assign(fragment_bytes,0);b.payload.assign(kNativeResourceContinuationBytes,0);
    row.cells.push_back({1,std::move(a),{}});row.cells.push_back({2,std::move(b),{}});
    return page::RowDataRecordFootprint(row);
  }catch(...){return std::nullopt;}
}
u64 NativeResourceContentPageCapacity(u32 page_size) noexcept {
  if(page_size<=160+page::kRowDataPageBodyHeaderBytes)return 0;
  return page::RowDataPageBodyCapacity(page_size-32)-page::kRowDataPageBodyHeaderBytes;
}

NativeResourceContentPageEncodeResult EncodeNativeResourceContentPage(const NativeResourceContentPageInput& in) noexcept {
  NativeResourceContentPageEncodeResult out;
  try {
    const auto& h=in.header;
    if(h.page_type!=kNativeResourceContentPageType||h.flags){out.error=E::invalid_header;return out;}
    const auto header=disk::EncodeNativeCommonPageHeader(h);
    if(!header.ok()){out.error=E::invalid_header;return out;}
    if(in.rows.empty()||!core::uuid::IsEngineIdentityUuid(in.artifact_uuid)||in.transaction_uuid.kind!=UuidKind::transaction||
        !in.local_transaction_id){out.error=E::row_shape;return out;}
    page::RowDataPageBody body;
    body.relation_uuid={UuidKind::object,in.artifact_uuid};
    body.segment_id=body.segment_generation=body.compaction_generation=1;
    body.page_number=h.page_number;body.page_generation=h.page_generation;body.next_page_number=0;
    u32 ordinal=0;
    for(const auto& r:in.rows){
      if(r.fragment.empty()){out.error=E::row_shape;return out;}
      page::RowDataRecord row;
      row.row_uuid={UuidKind::row,r.row_uuid};row.version_uuid=r.version_uuid;
      row.transaction_uuid=in.transaction_uuid;row.local_transaction_id=in.local_transaction_id;
      row.internal_row_ordinal=ordinal+1;row.stable_slot_id=ordinal+1;++ordinal;
      row.row_version=1;row.storage_generation=h.page_generation;
      core::datatypes::DatatypeBinaryValue fragment,next;
      fragment.type_id=next.type_id=core::datatypes::CanonicalTypeId::binary;
      fragment.payload.assign(reinterpret_cast<const byte*>(r.fragment.data()),reinterpret_cast<const byte*>(r.fragment.data())+r.fragment.size());
      next.payload.assign(in.continuation.begin(),in.continuation.end());
      row.cells.push_back({1,std::move(fragment),{}});row.cells.push_back({2,std::move(next),{}});
      body.rows.push_back(std::move(row));
    }
    auto built=page::BuildRowDataPageBodyOwned(std::move(body),h.page_size_bytes-32);
    if(!built.ok()){out.error=built.resource_failure()?E::resource_exhausted:E::invalid_body;return out;}
    std::vector<byte> bytes(h.page_size_bytes,0);
    std::copy(header.bytes->begin(),header.bytes->end(),bytes.begin());
    if(built.serialized.size()>bytes.size()-160){out.error=E::invalid_body;return out;}
    std::copy(built.serialized.begin(),built.serialized.end(),bytes.begin()+128);
    const auto digest=Seal(bytes);
    if(!digest.ok()){out.error=E::hash_failure;return out;}
    std::copy(digest.digest.begin(),digest.digest.end(),bytes.end()-32);
    out.bytes=std::move(bytes);out.error=E::none;return out;
  }catch(const std::bad_alloc&){out.error=E::resource_exhausted;return out;}
   catch(...){out.error=E::invalid_body;return out;}
}

NativeResourceContentPageDecodeResult DecodeNativeResourceContentPage(std::span<const byte> bytes) noexcept {
  NativeResourceContentPageDecodeResult out;
  try {
    const auto header=disk::DecodeNativeCommonPageHeader(bytes.data(),std::min<std::size_t>(bytes.size(),128));
    if(!header.ok()||header.header->page_type!=kNativeResourceContentPageType||header.header->flags||
        bytes.size()!=header.header->page_size_bytes||bytes.size()<=160){out.error=E::invalid_header;return out;}
    const auto digest=Seal(bytes);
    if(!digest.ok()){out.error=E::hash_failure;return out;}
    if(!std::equal(digest.digest.begin(),digest.digest.end(),bytes.end()-32)){out.error=E::invalid_integrity;return out;}
    const auto body_bytes=bytes.subspan(128,bytes.size()-160);
    auto body=page::ParseRowDataPageRowsWithCanonicalBinaryCells(body_bytes,header.header->page_number,kBinaryContext);
    if(body.binary_diagnostic||!body.ok()){out.error=body.resource_failure()?E::resource_exhausted:E::invalid_body;return out;}
    const auto& b=body.body;
    if(b.page_number!=header.header->page_number||b.page_generation!=header.header->page_generation||b.next_page_number||
        b.segment_id!=1||b.segment_generation!=1||b.compaction_generation!=1||b.relation_uuid.kind!=UuidKind::object||
        !core::uuid::IsEngineIdentityUuid(b.relation_uuid.value)||b.free_space_offset>body_bytes.size()||
        !std::all_of(body_bytes.begin()+b.free_space_offset,body_bytes.end(),[](byte x){return x==0;})){
      out.error=E::invalid_body;return out;}
    if(b.rows.empty()){out.error=E::row_shape;return out;}
    NativeResourceContentPage page;page.header=*header.header;page.artifact_uuid=b.relation_uuid.value;
    std::copy(digest.digest.begin(),digest.digest.end(),page.image_sha256.begin());
    bool first=true;
    for(const auto& row:b.rows){
      if(row.deleted||row.cells.size()!=2||row.stable_slot_id==0||row.row_version!=1||!row.previous_version_uuid.is_nil()||
          !row.next_version_uuid.is_nil()||row.row_uuid.kind!=UuidKind::row)
        {out.error=E::row_shape;return out;}
      for(unsigned c=0;c<2;++c){
        const auto& cell=row.cells[c];
        if(cell.column_ordinal!=c+1||cell.external_value||cell.value.type_id!=core::datatypes::CanonicalTypeId::binary||
            cell.value.is_null||cell.value.payload_is_toast_reference){out.error=E::row_shape;return out;}
      }
      const auto& next=row.cells[1].value.payload;
      if(next.size()!=kNativeResourceContinuationBytes||row.cells[0].value.payload.empty()){out.error=E::row_shape;return out;}
      if(first){std::copy(next.begin(),next.end(),page.continuation.begin());first=false;}
      else if(!std::equal(next.begin(),next.end(),page.continuation.begin())){out.error=E::continuation_mismatch;return out;}
      page.rows.push_back({row.row_uuid.value,row.version_uuid,row.transaction_uuid,row.local_transaction_id,row.cells[0].value.payload});
    }
    out.page=std::move(page);out.error=E::none;return out;
  }catch(const std::bad_alloc&){out.error=E::resource_exhausted;return out;}
   catch(...){out.error=E::invalid_body;return out;}
}
}  // namespace scratchbird::storage::database
