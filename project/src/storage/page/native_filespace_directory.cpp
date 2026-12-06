// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "native_filespace_directory.hpp"
#include "native_directory_chain_backing.hpp"
#include "native_metadata_memory.hpp"
#include <map>
#include "native_decoded_storage_ranges.hpp"
#include "disk_device.hpp"
#include "hash_digest.hpp"
#include "hash_digest_parts.hpp"
#include <algorithm>
#include <limits>
#include <new>
#include <set>
#include <stdexcept>
#include <string_view>

namespace scratchbird::storage::page {
namespace {
using namespace scratchbird::core::platform;
using E=NativeDirectoryError;
namespace hash=scratchbird::core::hash;
constexpr std::size_t kHeader=128,kFamily=128,kFamilyEnd=376,kUnit=kNativeDirectoryUnitBytes,kSlot=kNativeDirectorySlotBytes,kSlotsAt=kNativeDirectorySlotsOffset;
constexpr char kMagic[]="SBFDIR03";
bool Zero(const byte* p,std::size_t n){return std::all_of(p,p+n,[](byte b){return !b;});}
bool V7(const Uuid& id){return !id.is_nil()&&(id.bytes[6]>>4)==7&&(id.bytes[8]&0xc0)==0x80;}
Uuid GetUuid(const byte* p){Uuid id;std::copy_n(p,16,id.bytes.begin());return id;}
void PutUuid(byte* p,const Uuid& id){std::copy(id.bytes.begin(),id.bytes.end(),p);}
disk::NativePageReference GetRef(const byte* p){return {GetUuid(p),LoadLittle64(p+16),LoadLittle64(p+24),GetUuid(p+32)};}
void PutRef(byte* p,const disk::NativePageReference& r){PutUuid(p,r.filespace_uuid);StoreLittle64(p+16,r.page_number);StoreLittle64(p+24,r.page_generation);PutUuid(p+32,r.page_size_profile_uuid);}
bool Ref(const disk::NativePageReference& r){const auto* p=disk::FindCanonicalFilespacePageProfile(r.page_size_profile_uuid);
  return V7(r.filespace_uuid)&&p&&r.page_number&&r.page_generation&&r.page_number<std::numeric_limits<u64>::max()/p->page_size_bytes;}
// The digest of a whole page (the historical-root form): SHA-256 over every byte. OLD: the sealed image's digest with its seal field zeroed.
auto PageDigest(std::span<const byte> b){return hash::ComputeSha256Digest(b.data(),b.size());}
NativeFilespaceDirectoryResult Fail(E e){NativeFilespaceDirectoryResult r;r.error=e;return r;}
NativeFilespaceDirectoryChainResult ChainFail(E e){NativeFilespaceDirectoryChainResult r;r.error=e;return r;}
// Identity is exact equality; role and lifecycle state are NOT compared (owner 2026-12-06 Q2: the directory record is their authority, the member's
// stamp is informational and only has to be a registered code, which the bootstrap decode already requires). OLD: also role and state.
bool SameBootstrap(const disk::FilespaceBootstrap& a,const disk::FilespaceBootstrap& b){
  return a.database_uuid==b.database_uuid&&a.filespace_uuid==b.filespace_uuid&&a.page_size_profile_uuid==b.page_size_profile_uuid&&
    a.checksum_profile_uuid==b.checksum_profile_uuid&&a.encryption_profile_uuid==b.encryption_profile_uuid&&
    a.page_size_bytes==b.page_size_bytes&&a.durable_format_generation==b.durable_format_generation&&
    a.flags==b.flags;}
// One record's rules (the page's database binding is `database`).
E ValidateRecord(const NativeFilespaceDirectoryRecord& r,const Uuid& database){const auto& b=r.bootstrap;
  if(disk::ValidateFilespaceBootstrap(b)!=disk::FilespaceBootstrapError::none||b.database_uuid!=database)return E::invalid_record;
  const bool primary=b.filespace_role==1,shadow=b.filespace_role==2||b.filespace_role==15;
  if(!(r.locator_uuid.is_nil()?primary:V7(r.locator_uuid)))return E::invalid_record;
  if(!(r.creation_request_uuid.is_nil()?primary:V7(r.creation_request_uuid)))return E::invalid_record;
  if(shadow?(!V7(r.shadow_of_uuid)||r.shadow_of_uuid==b.filespace_uuid):!r.shadow_of_uuid.is_nil())return E::invalid_record;
  if(!V7(r.page_zero_uuid)||!r.page_zero_generation||!r.root_set_generation||!r.total_pages||!r.state_generation||
      r.total_pages>std::numeric_limits<u64>::max()/b.page_size_bytes||r.mirror_state>4||r.shadow_failure_flags>0xf)return E::invalid_record;
  if(r.operation&&!Ref(*r.operation))return E::invalid_reference;
  if(r.allocation_root)return E::invalid_reference;  // the sealed allocation-root binding is drift (SB_DRIFT_DIRECTORY_SEALED_IMAGE)
  return E::none;
}
template<class Directory> E ValidatePage(const Directory& d,std::span<Uuid> scratch,bool own){const auto& h=d.header;
  if(!disk::EncodeNativeCommonPageHeader(h).ok()||h.page_type!=9||h.flags)return E::invalid_header;
  const bool transaction=V7(d.creator_transaction_uuid)&&d.creator_local_transaction_id&&d.creator_operation_uuid.is_nil();
  const bool operation=V7(d.creator_operation_uuid)&&d.creator_transaction_uuid.is_nil()&&!d.creator_local_transaction_id;
  const auto slots=NativeDirectorySlotsPerPage(h.page_size_bytes);
  if(!V7(d.object_uuid)||!(transaction||operation)||!d.directory_generation||d.records.size()>slots)return E::invalid_family;
  const auto zero_next=Zero(d.next_sha256.data(),32);
  if(!zero_next)return E::invalid_reference;
  if(d.next&&(!Ref(*d.next)||(d.next->filespace_uuid==h.filespace_uuid&&
      (d.next->page_number==h.page_number||d.next->page_size_profile_uuid!=h.page_size_profile_uuid))))return E::invalid_reference;
  std::vector<Uuid> owning;
  if(own&&scratch.empty()){owning.resize(d.records.size());scratch=owning;}
  if(scratch.size()<d.records.size())return E::resource_exhausted;
  scratch=scratch.first(d.records.size());
  for(const auto& r:d.records)if(const auto e=ValidateRecord(r,h.database_uuid);e!=E::none)return e;
  // Uniqueness: page-zero UUIDs, then filespace UUIDs, then non-nil locator UUIDs (one scratch UUID per record, reused).
  const auto duplicate=[&](auto pick,std::size_t& count){count=0;for(const auto& r:d.records){const Uuid v=pick(r);if(!v.is_nil())scratch[count++]=v;}
    std::sort(scratch.begin(),scratch.begin()+static_cast<std::ptrdiff_t>(count));
    return std::adjacent_find(scratch.begin(),scratch.begin()+static_cast<std::ptrdiff_t>(count))!=scratch.begin()+static_cast<std::ptrdiff_t>(count);};
  std::size_t used=0;
  if(duplicate([](const auto& r){return r.bootstrap.filespace_uuid;},used))return E::duplicate_filespace;
  if(duplicate([](const auto& r){return r.locator_uuid;},used))return E::duplicate_locator;
  if(duplicate([](const auto& r){return r.page_zero_uuid;},used))return E::invalid_record;
  for(const auto& r:d.records)if(r.page_zero_uuid==h.page_uuid)return E::invalid_record;
  return E::none;
}
// Encodes one slot (256 bytes).
void PutSlot(byte* p,const NativeFilespaceDirectoryRecord& r){const auto& a=r.bootstrap;
  std::fill(p,p+kSlot,0);
  PutUuid(p,a.filespace_uuid);PutUuid(p+16,a.page_size_profile_uuid);PutUuid(p+32,a.checksum_profile_uuid);PutUuid(p+48,a.encryption_profile_uuid);
  PutUuid(p+64,r.locator_uuid);PutUuid(p+80,r.page_zero_uuid);StoreLittle64(p+96,r.page_zero_generation);StoreLittle64(p+104,r.root_set_generation);
  StoreLittle64(p+112,r.total_pages);StoreLittle64(p+120,r.verification_epoch);StoreLittle16(p+128,a.filespace_role);StoreLittle16(p+130,a.lifecycle_state);
  StoreLittle32(p+132,a.flags);StoreLittle32(p+136,a.page_size_bytes);StoreLittle32(p+140,a.durable_format_generation);if(r.operation)PutRef(p+144,*r.operation);
  PutUuid(p+192,r.creation_request_uuid);PutUuid(p+208,r.shadow_of_uuid);StoreLittle16(p+224,r.mirror_state);StoreLittle16(p+226,r.shadow_failure_flags);
  StoreLittle32(p+228,r.physical_filespace_id);StoreLittle64(p+232,r.state_generation);
  StoreLittle64(p+248,NativeDirectoryFnv1a64({p,248}));
}
// Decodes a slot whose FNV already matched (fields only).
void GetSlot(const byte* p,const Uuid& database,NativeFilespaceDirectoryRecord& r){auto& a=r.bootstrap;
  a.database_uuid=database;a.filespace_uuid=GetUuid(p);a.page_size_profile_uuid=GetUuid(p+16);a.checksum_profile_uuid=GetUuid(p+32);a.encryption_profile_uuid=GetUuid(p+48);
  r.locator_uuid=GetUuid(p+64);r.page_zero_uuid=GetUuid(p+80);r.page_zero_generation=LoadLittle64(p+96);r.root_set_generation=LoadLittle64(p+104);
  r.total_pages=LoadLittle64(p+112);r.verification_epoch=LoadLittle64(p+120);a.filespace_role=LoadLittle16(p+128);a.lifecycle_state=LoadLittle16(p+130);
  a.flags=LoadLittle32(p+132);a.page_size_bytes=LoadLittle32(p+136);a.durable_format_generation=LoadLittle32(p+140);
  r.operation.reset();if(!Zero(p+144,48))r.operation=GetRef(p+144);r.allocation_root.reset();
  r.creation_request_uuid=GetUuid(p+192);r.shadow_of_uuid=GetUuid(p+208);r.mirror_state=LoadLittle16(p+224);r.shadow_failure_flags=LoadLittle16(p+226);
  r.physical_filespace_id=LoadLittle32(p+228);r.state_generation=LoadLittle64(p+232);
}
// The family header of a page (bytes 128..383 of `b`, zeroed first by the caller).
void PutFamily(byte* b,std::size_t page_size,const Uuid& object,u64 generation,const Uuid& tx,u64 local,const Uuid& operation,const std::optional<disk::NativePageReference>& next){
  auto* f=b+kFamily;std::copy_n(kMagic,8,f);StoreLittle16(f+8,3);StoreLittle16(f+10,static_cast<u16>(kSlot));StoreLittle32(f+12,static_cast<u32>(NativeDirectorySlotsPerPage(page_size)));
  PutUuid(f+16,object);StoreLittle64(f+32,generation);PutUuid(f+40,tx);StoreLittle64(f+56,local);PutUuid(f+64,operation);if(next)PutRef(f+80,*next);
  StoreLittle64(b+kNativeDirectoryFamilyFnvOffset,NativeDirectoryFnv1a64({b+kFamily,kFamilyEnd-kFamily}));
}
template<class Directory> E EncodeValues(const Directory& d,std::span<byte> b){
    const auto common=disk::EncodeNativeCommonPageHeader(d.header);
    if(!common.ok())return E::invalid_header;
    std::fill(b.begin(),b.end(),0);std::copy(common.bytes->begin(),common.bytes->end(),b.begin());
    PutFamily(b.data(),b.size(),d.object_uuid,d.directory_generation,d.creator_transaction_uuid,d.creator_local_transaction_id,d.creator_operation_uuid,d.next);
    for(std::size_t i=0;i<d.records.size();++i)PutSlot(b.data()+NativeDirectorySlotOffset(i),d.records[i]);
    return E::none;
}
}

u64 NativeDirectoryFnv1a64(std::span<const byte> bytes) noexcept {
  u64 v=14695981039346656037ull;for(const auto b:bytes){v^=b;v*=1099511628211ull;}return v;
}
NativeDirectoryError EncodeNativeDirectorySlot(const NativeFilespaceDirectoryRecord& r,const Uuid& database,std::span<byte,kNativeDirectorySlotBytes> out) noexcept {
  if(const auto e=ValidateRecord(r,database);e!=E::none)return e;
  PutSlot(out.data(),r);return E::none;
}
NativeDirectoryError DecodeNativeDirectorySlot(std::span<const byte,kNativeDirectorySlotBytes> in,const Uuid& database,NativeFilespaceDirectoryRecord& r,bool& free) noexcept {
  free=Zero(in.data(),kSlot);if(free)return E::none;
  if(LoadLittle64(in.data()+248)!=NativeDirectoryFnv1a64({in.data(),248})||!Zero(in.data()+240,8))return E::slot_torn;
  NativeFilespaceDirectoryRecord out;GetSlot(in.data(),database,out);
  if(const auto e=ValidateRecord(out,database);e!=E::none)return e;
  r=out;return E::none;
}

NativeFilespaceDirectoryResult EncodeNativeFilespaceDirectory(const NativeFilespaceDirectory& d) noexcept {
  try{const auto valid=ValidatePage(d,{},true);if(valid!=E::none)return Fail(valid);
    std::vector<byte> b(d.header.page_size_bytes);
    const auto encoded=EncodeValues(d,b);if(encoded!=E::none)return Fail(encoded);
    NativeFilespaceDirectory out=d;out.total_records=d.records.size();out.first_record=0;
    return {E::none,std::move(out),std::move(b)};
  }catch(const std::bad_alloc&){return Fail(E::resource_exhausted);}catch(const std::length_error&){return Fail(E::resource_exhausted);}catch(...){return Fail(E::invalid_family);}
}
NativeFilespaceDirectoryEncoding EncodeNativeFilespaceDirectoryInto(
    const NativeFilespaceDirectoryConstView& d,std::span<byte> output,std::span<Uuid> scratch) noexcept {
  try{
    if(reinterpret_cast<std::uintptr_t>(d.records.data())%alignof(NativeFilespaceDirectoryRecord)||
       reinterpret_cast<std::uintptr_t>(scratch.data())%alignof(Uuid)||
       !detail::DisjointNativeDecodeRegions(std::span(&d,1),d.records,output,scratch))return {E::invalid_backing,{}};
    const auto valid=ValidatePage(d,scratch,false);if(valid!=E::none)return {valid,{}};
    if(output.size()<d.header.page_size_bytes)return {E::resource_exhausted,{}};
    auto bytes=output.first(d.header.page_size_bytes);
    const auto encoded=EncodeValues(d,bytes);if(encoded!=E::none)return {encoded,{}};
    return {E::none,bytes};
  }catch(const std::bad_alloc&){return {E::resource_exhausted,{}};}
   catch(const std::length_error&){return {E::resource_exhausted,{}};}
   catch(...){return {E::invalid_family,{}};}
}
namespace {
// Decodes a page. The page's records come back SORTED by filespace UUID (the slot order is not meaningful and not ascending).
template<class Directory,class Prepare> E DecodeValues(std::span<const byte> b,Directory& d,
    Prepare prepare,std::span<Uuid> uniqueness_scratch={}) {
    if(b.size()<kSlotsAt)return E::invalid_header;const auto h=disk::DecodeNativeCommonPageHeader(b.data(),128);
    if(!h.ok()||h.header->page_type!=9||h.header->flags||b.size()!=h.header->page_size_bytes)return E::invalid_header;
    const auto* f=b.data()+kFamily;
    const std::string_view magic(reinterpret_cast<const char*>(f),8);
    // The sealed images of the drift era are named, not misread: a distinct refusal (old files are unsupported).
    if(magic=="SBFDIR01"||magic=="SBFDIR02")return E::sealed_image_unsupported;
    if(magic!=kMagic)return E::invalid_family;
    if(LoadLittle64(b.data()+kNativeDirectoryFamilyFnvOffset)!=NativeDirectoryFnv1a64({b.data()+kFamily,kFamilyEnd-kFamily}))return E::invalid_integrity;
    const auto slots=NativeDirectorySlotsPerPage(b.size());
    if(LoadLittle16(f+8)!=3||LoadLittle16(f+10)!=kSlot||LoadLittle32(f+12)!=slots||!Zero(f+128,kNativeDirectoryFamilyFnvOffset-kFamily-128))return E::invalid_family;
    // Every byte between the family header and the first slot, and after the last slot, is zero.
    if(!Zero(b.data()+384,kSlotsAt-384)||!Zero(b.data()+NativeDirectorySlotOffset(slots),b.size()-NativeDirectorySlotOffset(slots)))return E::invalid_family;
    // First pass: classify every slot (free, valid, torn) before anything is published.
    std::size_t count=0;
    for(std::size_t i=0;i<slots;++i){const auto* p=b.data()+NativeDirectorySlotOffset(i);
      if(Zero(p,kSlot))continue;
      if(LoadLittle64(p+248)!=NativeDirectoryFnv1a64({p,248})||!Zero(p+240,8))return E::slot_torn;
      ++count;}
    if(!prepare(d,count))return E::resource_exhausted;
    d.header=*h.header;d.object_uuid=GetUuid(f+16);d.directory_generation=LoadLittle64(f+32);
    d.creator_transaction_uuid=GetUuid(f+40);d.creator_local_transaction_id=LoadLittle64(f+56);d.creator_operation_uuid=GetUuid(f+64);
    d.next.reset();if(!Zero(f+80,48))d.next=GetRef(f+80);d.next_sha256={};d.first_record=0;d.total_records=count;
    std::size_t at=0;
    for(std::size_t i=0;i<slots;++i){const auto* p=b.data()+NativeDirectorySlotOffset(i);
      if(Zero(p,kSlot))continue;
      NativeFilespaceDirectoryRecord r;GetSlot(p,h.header->database_uuid,r);d.records[at++]=std::move(r);}
    std::sort(d.records.begin(),d.records.end(),[](const auto& x,const auto& y){return x.bootstrap.filespace_uuid<y.bootstrap.filespace_uuid;});
    return ValidatePage(d,uniqueness_scratch,std::is_same_v<Directory,NativeFilespaceDirectory>);
}
} // namespace
NativeFilespaceDirectoryResult DecodeNativeFilespaceDirectory(const std::vector<byte>& b) noexcept {
  try{
    NativeFilespaceDirectory d;
    const auto valid=DecodeValues(b,d,[](auto& out,std::size_t count){out.records.resize(count);return true;});
    if(valid!=E::none)return Fail(valid);return {E::none,std::move(d),b};
  }catch(const std::bad_alloc&){return Fail(E::resource_exhausted);}catch(const std::length_error&){return Fail(E::resource_exhausted);}catch(...){return Fail(E::invalid_family);}
}

NativeFilespaceDirectoryViewResult DecodeNativeFilespaceDirectoryInto(std::span<const byte> b,
    std::span<NativeFilespaceDirectoryRecord> records,std::span<Uuid> scratch) noexcept {
  try{
    if(!detail::DisjointNativeDecodeRegions(b,records,scratch))return {E::invalid_backing,{}};
    NativeFilespaceDirectoryView d;
    const auto valid=DecodeValues(b,d,[&](auto& out,std::size_t count){
      if(count>records.size()||count>scratch.size())return false;
      out.records=records.first(count);return true;
    },scratch);
    if(valid!=E::none)return {valid,{}};return {E::none,std::move(d)};
  }catch(const std::bad_alloc&){return {E::resource_exhausted,{}};}
   catch(const std::length_error&){return {E::resource_exhausted,{}};}
   catch(...){return {E::invalid_family,{}};}
}

namespace {
// Edits on a page image: one 512-byte unit each. `unit` is the unit's offset inside the page.
NativeDirectoryEdit Unit(std::span<byte> image,std::uint32_t offset){NativeDirectoryEdit e;e.unit_offset=offset;
  std::copy_n(image.begin()+offset,kUnit,e.preimage.begin());return e;}
}
NativeDirectoryEdit WriteNativeDirectorySlot(std::span<byte> image,std::uint32_t slot,const NativeFilespaceDirectoryRecord& record) noexcept {
  NativeDirectoryEdit e;
  try{
    const auto h=disk::DecodeNativeCommonPageHeader(image.data(),image.size()<128?image.size():128);
    if(image.size()<kSlotsAt||!h.ok()||h.header->page_type!=9||image.size()!=h.header->page_size_bytes||
        std::string_view(reinterpret_cast<const char*>(image.data()+kFamily),8)!=kMagic){e.error=E::invalid_header;return e;}
    if(slot>=NativeDirectorySlotsPerPage(image.size())){e.error=E::slot_out_of_range;return e;}
    if(const auto v=ValidateRecord(record,h.header->database_uuid);v!=E::none){e.error=v;return e;}
    const auto at=NativeDirectorySlotOffset(slot);
    if(!Zero(image.data()+at,kSlot)){
      NativeFilespaceDirectoryRecord current;bool free=false;
      const auto d=DecodeNativeDirectorySlot(std::span<const byte,kSlot>(image.data()+at,kSlot),h.header->database_uuid,current,free);
      if(d!=E::none){e.error=d;return e;}
      if(current.bootstrap.filespace_uuid!=record.bootstrap.filespace_uuid){e.error=E::slot_occupied;return e;}
    }
    // The same filespace or locator UUID may not sit in another slot of this page.
    for(std::size_t i=0;i<NativeDirectorySlotsPerPage(image.size());++i){if(i==slot)continue;
      const auto* p=image.data()+NativeDirectorySlotOffset(i);if(Zero(p,kSlot))continue;
      if(std::equal(record.bootstrap.filespace_uuid.bytes.begin(),record.bootstrap.filespace_uuid.bytes.end(),p)){e.error=E::duplicate_filespace;return e;}
      if(!record.locator_uuid.is_nil()&&std::equal(record.locator_uuid.bytes.begin(),record.locator_uuid.bytes.end(),p+64)){e.error=E::duplicate_locator;return e;}
    }
    e=Unit(image,static_cast<std::uint32_t>(at/kUnit*kUnit));
    std::array<byte,kSlot> bytes;PutSlot(bytes.data(),record);
    e.changed=!std::equal(bytes.begin(),bytes.end(),image.begin()+at);
    std::copy(bytes.begin(),bytes.end(),image.begin()+at);e.error=E::none;return e;
  }catch(...){e.error=E::invalid_family;return e;}
}
NativeDirectoryEdit ClearNativeDirectorySlot(std::span<byte> image,std::uint32_t slot) noexcept {
  NativeDirectoryEdit e;
  if(image.size()<kSlotsAt||std::string_view(reinterpret_cast<const char*>(image.data()+kFamily),8)!=kMagic){e.error=E::invalid_header;return e;}
  if(slot>=NativeDirectorySlotsPerPage(image.size())){e.error=E::slot_out_of_range;return e;}
  const auto at=NativeDirectorySlotOffset(slot);
  if(Zero(image.data()+at,kSlot)){e=Unit(image,static_cast<std::uint32_t>(at/kUnit*kUnit));e.error=E::slot_free;return e;}
  e=Unit(image,static_cast<std::uint32_t>(at/kUnit*kUnit));std::fill(image.begin()+at,image.begin()+at+kSlot,0);e.changed=true;e.error=E::none;return e;
}
NativeDirectoryEdit SetNativeDirectoryNext(std::span<byte> image,const disk::NativePageReference& next) noexcept {
  NativeDirectoryEdit e;
  if(image.size()<kSlotsAt||std::string_view(reinterpret_cast<const char*>(image.data()+kFamily),8)!=kMagic){e.error=E::invalid_header;return e;}
  if(!Ref(next)){e.error=E::invalid_reference;return e;}
  e=Unit(image,0);
  byte* f=image.data()+kFamily;
  if(!Zero(f+80,48)){e.error=GetRef(f+80)==next?E::none:E::link_rewrite;return e;}
  PutRef(f+80,next);StoreLittle64(image.data()+kNativeDirectoryFamilyFnvOffset,NativeDirectoryFnv1a64({image.data()+kFamily,kFamilyEnd-kFamily}));
  e.changed=true;e.error=E::none;return e;
}
namespace {
NativeDirectoryUnitWrite ApplyUnit(disk::CarefulWriteSink& sink,u64 unit_offset,const std::array<byte,kUnit>& unit){
  NativeDirectoryUnitWrite w;w.unit_offset=static_cast<std::uint32_t>(unit_offset);
  const auto io=sink.WriteAt(unit_offset,unit);if(!io.ok()||io.bytes_transferred!=kUnit){w.io_ok=false;w.error=E::io_failure;return w;}
  const auto sync=sink.Sync();if(!sync.ok()){w.io_ok=false;w.error=E::io_failure;return w;}
  w.error=E::none;w.changed=true;return w;
}
}
NativeDirectoryUnitWrite UpdateNativeDirectorySlot(disk::CarefulWriteSink& sink,u64 page_offset,std::size_t page_size,std::uint32_t slot,
    const NativeFilespaceDirectoryRecord* record,const Uuid& database) noexcept {
  NativeDirectoryUnitWrite w;
  try{
    if(slot>=NativeDirectorySlotsPerPage(page_size)){w.error=E::slot_out_of_range;return w;}
    const auto at=NativeDirectorySlotOffset(slot);const u64 unit_offset=page_offset+at/kUnit*kUnit;
    std::array<byte,kUnit> unit{};
    const auto read=sink.ReadAt(unit_offset,unit);if(!read.ok()||read.bytes_transferred!=kUnit){w.io_ok=false;w.error=E::io_failure;return w;}
    byte* mine=unit.data()+(at%kUnit);
    if(!Zero(mine,kSlot)){
      NativeFilespaceDirectoryRecord current;bool free=false;
      const auto d=DecodeNativeDirectorySlot(std::span<const byte,kSlot>(mine,kSlot),database,current,free);
      if(d!=E::none){w.error=d;return w;}
      if(record&&current.bootstrap.filespace_uuid!=record->bootstrap.filespace_uuid){w.error=E::slot_occupied;return w;}
    }else if(!record){w.error=E::slot_free;return w;}
    if(record){if(const auto v=ValidateRecord(*record,database);v!=E::none){w.error=v;return w;}PutSlot(mine,*record);}
    else std::fill(mine,mine+kSlot,0);
    return ApplyUnit(sink,unit_offset,unit);
  }catch(...){w.error=E::invalid_family;return w;}
}
NativeDirectoryUnitWrite LinkNativeDirectoryNext(disk::CarefulWriteSink& sink,u64 page_offset,const disk::NativePageReference& next) noexcept {
  NativeDirectoryUnitWrite w;
  try{
    std::array<byte,kUnit> unit{};
    const auto read=sink.ReadAt(page_offset,unit);if(!read.ok()||read.bytes_transferred!=kUnit){w.io_ok=false;w.error=E::io_failure;return w;}
    const auto edit=SetNativeDirectoryNext(unit,next);
    if(!edit.ok()){w.error=edit.error;return w;}
    if(!edit.changed){w.error=E::none;return w;}
    return ApplyUnit(sink,page_offset,unit);
  }catch(...){w.error=E::invalid_family;return w;}
}
static NativeDirectoryChainView ReadDirectoryBacked(
    const Uuid& database_uuid,std::span<const disk::NativeFilespaceDevice> devices,
    const disk::FilespaceRootReference& head,u64 budget,
    const std::span<const NativeHistoricalFilespaceImageView>* history,
    const std::array<byte,32>* root_sha256,std::pmr::memory_resource& resource,
    std::span<disk::FileDevice::ReadLatencyBatch* const> observations,
    NativeDirectoryChainDeviceRead& receipt) noexcept {
  const auto fail=[](E e){NativeDirectoryChainView r;r.error=e;return r;};
  try{
    disk::detail::NativeMetadataScratch scratch{&resource};
    std::pmr::map<disk::FileDevice*,disk::FileDevice::ReadLatencyBatch*> batches(&resource);
    const auto read=[&](disk::FileDevice& device,u64 offset,void* bytes,std::size_t count){
      const auto it=batches.find(&device);
      auto io=it==batches.end()?device.ReadAt(offset,bytes,count):it->second->ReadAt(offset,bytes,count);
      receipt.io_status=io.status;receipt.io_diagnostic=std::move(io.diagnostic);
      if(io.bytes_transferred>std::numeric_limits<u64>::max()-receipt.physical_bytes_read)throw E::invalid_reference;
      receipt.physical_bytes_read+=io.bytes_transferred;return io;
    };
    const auto extent=[&](disk::FileDevice& device){auto io=device.Size();
      receipt.io_status=io.status;receipt.io_diagnostic=std::move(io.diagnostic);return io;};

    if(!V7(database_uuid)||!V7(head.object_uuid)||head.kind!=5||head.page_type!=9||devices.empty()||
        !Ref({head.filespace_uuid,head.page_number,head.page_generation,head.page_size_profile_uuid}))return fail(E::invalid_reference);
    if(history&&(!root_sha256||Zero(root_sha256->data(),root_sha256->size())||history->size()!=devices.size()))
      return fail(E::invalid_reference);
    if(!observations.empty()){
      if(observations.size()!=devices.size())return fail(E::invalid_reference);
      for(std::size_t i=0;i<devices.size();++i){
        if(!devices[i].device||!observations[i]||&observations[i]->device()!=devices[i].device)return fail(E::invalid_reference);
        batches.emplace(devices[i].device,observations[i]);
      }
    }
    std::pmr::vector<disk::NativeFilespaceDevice> ordered(devices.begin(),devices.end(),&resource);std::sort(ordered.begin(),ordered.end(),[](const auto& a,const auto& b){return a.filespace_uuid<b.filespace_uuid;});
    std::pmr::vector<std::unique_lock<std::recursive_mutex>> guards(&resource);std::pmr::vector<disk::FilespacePageZeroView> zeros(&resource);
    std::pmr::vector<u64> sizes(&resource);
    std::pmr::vector<const NativeHistoricalFilespaceImageView*> historical_images(&resource);
    u64 retained_bytes=0;
    guards.reserve(ordered.size());zeros.reserve(ordered.size());
    std::pmr::set<disk::FileDevice*> device_ids(&resource);Uuid prior;
    for(const auto& device:ordered){if(!V7(device.filespace_uuid)||!(prior<device.filespace_uuid)||!device.device||!device_ids.insert(device.device).second||
        !disk::FindCanonicalFilespacePageProfile(device.page_size_profile_uuid))return fail(E::invalid_filespace);
      guards.push_back(device.device->AcquireOperationGuard());prior=device.filespace_uuid;}
    if(history){
      sizes.reserve(ordered.size());historical_images.reserve(history->size());
      for(const auto& image:*history)historical_images.push_back(&image);
      std::sort(historical_images.begin(),historical_images.end(),[](const auto* a,const auto* b){return a->filespace_uuid<b->filespace_uuid;});
      for(std::size_t i=0;i<ordered.size();++i)
        if(historical_images[i]->filespace_uuid!=ordered[i].filespace_uuid)return fail(E::invalid_filespace);
    }
    for(const auto& device:ordered){const disk::FilespaceBootstrapBinding binding{database_uuid,device.filespace_uuid,device.page_size_profile_uuid};
      const std::span<const byte>* bytes=nullptr;
      if(history){
        bytes=&historical_images[zeros.size()]->page_zero;
        if(bytes->size()>budget-retained_bytes)return fail(E::resource_exhausted);
        retained_bytes+=bytes->size();
        if(disk::kFilespaceBootstrapBytes>budget-retained_bytes)return fail(E::resource_exhausted);
        retained_bytes+=disk::kFilespaceBootstrapBytes;
      }
      std::span<const byte> zero_image;
      auto zero=bytes?disk::DecodeFilespacePageZeroInto(scratch.Copy<byte>(*bytes),scratch.Array<disk::FilespaceRootReference>(32),&binding):
        disk::detail::ReadNativeMetadataPageZero(binding,scratch,
          [&](u64 offset,void* data,std::size_t count){return read(*device.device,offset,data,count);},
          [&]{return extent(*device.device);},zero_image);
      if(!zero.ok())return fail(zero.error==disk::FilespacePageZeroError::resource_exhausted?E::resource_exhausted:
        zero.error==disk::FilespacePageZeroError::hash_provider_failure?E::hash_failure:
        zero.error==disk::FilespacePageZeroError::io_failure?E::io_failure:E::invalid_filespace);
      if(history){
        auto prefix=scratch.Array<byte>(disk::kFilespaceBootstrapBytes);
        const auto io=read(*device.device,0,prefix.data(),prefix.size());
        if(!io.ok()||io.bytes_transferred!=prefix.size())return fail(E::io_failure);
        const auto actual=disk::DecodeFilespaceBootstrap(prefix.data(),prefix.size(),&binding);
        if(!actual.ok())return fail(actual.error==disk::FilespaceBootstrapError::resource_exhausted?E::resource_exhausted:
          actual.error==disk::FilespaceBootstrapError::hash_provider_failure?E::hash_failure:
          actual.error==disk::FilespaceBootstrapError::io_failure||actual.error==disk::FilespaceBootstrapError::device_not_open?E::io_failure:E::invalid_filespace);
        const auto size=extent(*device.device);if(!size.ok())return fail(E::io_failure);
        if(size.size_bytes<zero.record->total_pages*zero.record->bootstrap.page_size_bytes)return fail(E::invalid_filespace);
        sizes.push_back(size.size_bytes);
      }
      zeros.push_back(std::move(*zero.record));}
    std::pmr::vector<NativeDirectoryChainPageView> pages(&resource);NativeDirectoryChainView result;disk::NativePageReference next{head.filespace_uuid,head.page_number,head.page_generation,head.page_size_profile_uuid};
    result.retained_image_bytes=retained_bytes;
    std::pmr::set<std::pair<Uuid,u64>> slots(&resource);std::pmr::set<Uuid> page_ids(&resource);std::pmr::set<Uuid> locator_ids(&resource);
    while(true){const auto it=std::lower_bound(ordered.begin(),ordered.end(),next.filespace_uuid,[](const auto& a,const auto& b){return a.filespace_uuid<b;});
      if(it==ordered.end()||it->filespace_uuid!=next.filespace_uuid||it->page_size_profile_uuid!=next.page_size_profile_uuid)return fail(E::invalid_filespace);
      const auto& zero=zeros[static_cast<std::size_t>(it-ordered.begin())];const auto size=zero.bootstrap.page_size_bytes;
      if(zero.bootstrap.filespace_role>4||next.page_number>=zero.total_pages)return fail(E::invalid_filespace);
      if(!slots.insert({next.filespace_uuid,next.page_number}).second)return fail(E::chain_mismatch);
      if(size>budget-result.retained_image_bytes)return fail(E::resource_exhausted);
      auto bytes=scratch.Array<byte>(size);const auto io=read(*it->device,next.page_number*size,bytes.data(),size);
      if(!io.ok()||io.bytes_transferred!=size)return fail(E::io_failure);
      if(pages.empty()&&root_sha256){const auto digest=PageDigest(bytes);
        if(!digest.ok())return fail(E::hash_failure);
        if(digest.digest!=*root_sha256)return fail(E::invalid_integrity);}
      // OLD: the record count read from the sealed header. NEW: the occupied slots (a slot that is not 256 zero bytes), counted by a scan; the decode below
      // validates each of them (a damaged one is `slot_torn`).
      std::size_t count=0;for(std::size_t i=0,n=NativeDirectorySlotsPerPage(bytes.size());i<n;++i)if(!Zero(bytes.data()+NativeDirectorySlotOffset(i),kSlot))++count;
      auto loaded=DecodeNativeFilespaceDirectoryInto(bytes,scratch.Array<NativeFilespaceDirectoryRecord>(count),scratch.Array<Uuid>(count));
      if(!loaded.ok())return fail(loaded.error);const auto& d=*loaded.directory;const auto& h=d.header;
      if(h.database_uuid!=database_uuid||h.filespace_uuid!=next.filespace_uuid||h.page_size_profile_uuid!=next.page_size_profile_uuid||
          h.page_number!=next.page_number||h.page_generation!=next.page_generation||d.object_uuid!=head.object_uuid)return fail(E::binding_mismatch);
      if(!page_ids.insert(h.page_uuid).second)return fail(E::chain_mismatch);  // OLD: also ordinal and ascending order across pages (sealed family)
      if(!pages.empty()){const auto& first=pages.front().directory;const auto& prev=pages.back().directory;
        (void)prev;  // OLD: the previous page's next-image digest had to equal this page's digest (sealed family); NEW: the link is a written-once page reference
        if(d.directory_generation!=first.directory_generation||d.creator_transaction_uuid!=first.creator_transaction_uuid||
            d.creator_local_transaction_id!=first.creator_local_transaction_id||d.creator_operation_uuid!=first.creator_operation_uuid)return fail(E::chain_mismatch);}
      const auto successor=d.next;result.retained_image_bytes+=size;pages.push_back({d,bytes});
      if(!successor)break;next=*successor;
    }
    std::pmr::vector<const NativeFilespaceDirectoryRecord*> records(&resource);
    for(const auto& image:pages)for(const auto& r:image.directory.records){
      if(!page_ids.insert(r.page_zero_uuid).second)return fail(E::chain_mismatch);
      if(!r.locator_uuid.is_nil()&&!locator_ids.insert(r.locator_uuid).second)return fail(E::duplicate_locator);
      records.push_back(&r);}
    if(records.empty())return fail(E::empty_directory);
    // The slot order is not meaningful (SBFDIR03): the chain's records are looked up by filespace UUID, so sort them and refuse a UUID twice.
    std::sort(records.begin(),records.end(),[](const auto* a,const auto* b){return a->bootstrap.filespace_uuid<b->bootstrap.filespace_uuid;});
    for(std::size_t i=1;i<records.size();++i)if(records[i-1]->bootstrap.filespace_uuid==records[i]->bootstrap.filespace_uuid)return fail(E::duplicate_filespace);
    // The pages' own counts: each page reports the chain's total and its first record's ordinal.
    {u64 first=0;for(auto& image:pages){image.directory.first_record=first;image.directory.total_records=records.size();first+=image.directory.records.size();}}
    const auto lookup=[&](const Uuid& id){return std::lower_bound(records.begin(),records.end(),id,[](const auto* a,const auto& b){return a->bootstrap.filespace_uuid<b;});};
    for(const auto& zero:zeros){const auto it=lookup(zero.bootstrap.filespace_uuid);
      if(it==records.end()||(*it)->bootstrap.filespace_uuid!=zero.bootstrap.filespace_uuid)return fail(E::binding_mismatch);const auto& r=**it;
      // SB_CLARIFY_PAGE_ZERO_GENERATION_AT_MOST (native growth S5, owner decision 7). OLD: the directory record's page-zero generation, root-set
      // generation and total_pages had to EQUAL page zero's. NEW: the record is written once by the create (immutable); a growth advances page
      // zero (generation + 1, root-set generation + 1, a larger total_pages), so each recorded value must be no greater than page zero's.
      if(!SameBootstrap(r.bootstrap,zero.bootstrap)||r.page_zero_uuid!=zero.page_uuid||r.page_zero_generation>zero.page_generation||
          r.root_set_generation>zero.root_set_generation||r.total_pages>zero.total_pages)return fail(E::binding_mismatch);}
    for(const auto* r:records)if(r->operation){const auto it=lookup(r->operation->filespace_uuid);
      if(it!=records.end()&&(*it)->bootstrap.filespace_uuid==r->operation->filespace_uuid&&
          ((*it)->bootstrap.page_size_profile_uuid!=r->operation->page_size_profile_uuid||r->operation->page_number>=(*it)->total_pages))return fail(E::invalid_reference);}
    if(history)for(std::size_t i=0;i<ordered.size();++i){
      const auto size=extent(*ordered[i].device);if(!size.ok())return fail(E::io_failure);
      if(size.size_bytes!=sizes[i])return fail(E::physical_extent_changed);
    }
    result.pages=scratch.Copy<NativeDirectoryChainPageView>(pages);result.error=E::none;return result;
  }catch(E e){return fail(e);}catch(const std::bad_alloc&){return fail(E::resource_exhausted);}catch(const std::length_error&){return fail(E::resource_exhausted);}catch(...){return fail(E::io_failure);}
}


static NativeFilespaceDirectoryChainResult ReadDirectory(
    const Uuid& database,const std::vector<disk::NativeFilespaceDevice>& files,
    const disk::FilespaceRootReference& head,u64 budget,
    const std::vector<NativeHistoricalFilespaceImage>* history=nullptr,
    const std::array<byte,32>* root_sha256=nullptr) noexcept {
  try{
    disk::detail::NativeMetadataHeapMemory heap;std::pmr::monotonic_buffer_resource resource(&heap);
    disk::detail::NativeMetadataScratch scratch{&resource};
    std::span<NativeHistoricalFilespaceImageView> input;
    if(history){input=scratch.Array<NativeHistoricalFilespaceImageView>(history->size());
      for(std::size_t i=0;i<history->size();++i)input[i]={(*history)[i].filespace_uuid,(*history)[i].page_zero};}
    const std::span<const NativeHistoricalFilespaceImageView> retained=input;
    NativeDirectoryChainDeviceRead receipt;
    const auto view=ReadDirectoryBacked(database,files,head,budget,history?&retained:nullptr,
      root_sha256,resource,{},receipt);
    if(!view.ok())return ChainFail(view.error);
    NativeFilespaceDirectoryChainResult out;out.retained_image_bytes=view.retained_image_bytes;
    out.pages.reserve(view.pages.size());
    // Owning compatibility materializes only after complete source verification.
    for(const auto& image:view.pages){
      const auto& d=image.directory;NativeFilespaceDirectory copy;
      copy.header=d.header;copy.object_uuid=d.object_uuid;copy.directory_generation=d.directory_generation;
      copy.creator_transaction_uuid=d.creator_transaction_uuid;copy.creator_local_transaction_id=d.creator_local_transaction_id;
      copy.creator_operation_uuid=d.creator_operation_uuid;copy.total_records=d.total_records;
      copy.first_record=d.first_record;copy.next=d.next;copy.next_sha256=d.next_sha256;
      copy.records.assign(d.records.begin(),d.records.end());
      NativeFilespaceDirectoryResult page;page.error=E::none;page.directory=std::move(copy);
      page.bytes.assign(image.image.begin(),image.image.end());out.pages.push_back(std::move(page));
    }
    out.error=E::none;return out;
  }catch(const std::bad_alloc&){return ChainFail(E::resource_exhausted);}
   catch(const std::length_error&){return ChainFail(E::resource_exhausted);}
   catch(...){return ChainFail(E::io_failure);}
}
NativeDirectoryChainDeviceRead detail::ReadNativeDirectoryChainBacked(
    const Uuid& database,std::span<const disk::NativeFilespaceDevice> files,
    const disk::FilespaceRootReference& head,u64 budget,NativeDirectoryChainReadContext context,
    const std::array<byte,32>* root_sha256,std::span<const NativeHistoricalFilespaceImageView> history,
    std::span<disk::FileDevice::ReadLatencyBatch* const> batches,std::pmr::memory_resource& resource) noexcept {
  NativeDirectoryChainDeviceRead out;using C=NativeDirectoryChainReadContext;
  if((context!=C::current&&context!=C::historical)||
     (context==C::historical?(!root_sha256||history.size()!=files.size()):(root_sha256||!history.empty()))||
     files.empty()||files.size()!=batches.size())return out;
  out.chain=ReadDirectoryBacked(database,files,head,budget,context==C::historical?&history:nullptr,
    root_sha256,resource,batches,out);return out;
}
NativeDirectoryChainDeviceRead ReadNativeFilespaceDirectoryChainInto(
    const Uuid& database,std::span<const disk::NativeFilespaceDevice> files,
    const disk::FilespaceRootReference& head,u64 budget,NativeDirectoryChainReadContext context,
    const std::array<byte,32>* root_sha256,std::span<const NativeHistoricalFilespaceImageView> history,
    std::span<disk::FileDevice::ReadLatencyBatch* const> batches,std::span<byte> backing) noexcept {
  NativeDirectoryChainDeviceRead out;using C=NativeDirectoryChainReadContext;
  if((context!=C::current&&context!=C::historical)||
     (context==C::historical?(!root_sha256||history.size()!=files.size()):(root_sha256||!history.empty()))||
     files.empty()||files.size()!=batches.size())return out;
  for(std::size_t i=0;i<files.size();++i)if(!files[i].device||!batches[i]||&batches[i]->device()!=files[i].device)return out;
  const auto disjoint=[&](auto input){return disk::detail::DisjointNativeDecodeRegions(backing,input);};
  bool valid=disjoint(std::span{&database,1})&&disjoint(files)&&disjoint(std::span{&head,1})&&
    disjoint(history)&&disjoint(batches)&&(!root_sha256||disjoint(std::span{root_sha256,1}));
  for(std::size_t i=0;i<files.size();++i)valid=valid&&disjoint(std::span{files[i].device,1})&&disjoint(std::span{batches[i],1});
  for(const auto& entry:history)valid=valid&&disjoint(entry.page_zero);
  if(!valid){out.chain.error=E::invalid_backing;return out;}
  disk::detail::NativeMetadataMemory resource(backing);
  out=detail::ReadNativeDirectoryChainBacked(database,files,head,budget,context,root_sha256,history,batches,resource);
  if(out.ok())out.chain.backing_bytes_used=resource.used();return out;
}
NativeFilespaceDirectoryChainResult ReadNativeFilespaceDirectoryFromOpenDevices(
    const Uuid& database,const std::vector<disk::NativeFilespaceDevice>& devices,
    const disk::FilespaceRootReference& head,u64 budget) noexcept {
  return ReadDirectory(database,devices,head,budget);
}
NativeFilespaceDirectoryChainResult ReadNativeFilespaceDirectoryAtHistoricalRootFromOpenDevices(
    const Uuid& database,const std::vector<disk::NativeFilespaceDevice>& devices,
    const disk::FilespaceRootReference& head,const std::array<byte,32>& root_sha256,
    const std::vector<NativeHistoricalFilespaceImage>& history,u64 budget) noexcept {
  return ReadDirectory(database,devices,head,budget,&history,&root_sha256);
}
}  // namespace scratchbird::storage::page
