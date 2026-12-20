// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "catalog_identifier_profile.hpp"
#include "catalog_identifier_lookup_key.hpp"
#include "bootstrap_policy_fixture.hpp"
#include "native_creation_workspace.hpp"
#include "physical_mga_cow_store.hpp"
#include "../support/owned_temp_directory.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>

thread_local bool heap_denied=false;
thread_local unsigned allocations=0;
void* operator new(std::size_t size){if(heap_denied)throw std::bad_alloc();++allocations;if(auto* p=std::malloc(size?size:1))return p;throw std::bad_alloc();}
void* operator new[](std::size_t size){return ::operator new(size);}
void operator delete(void* p)noexcept{std::free(p);}void operator delete[](void* p)noexcept{std::free(p);}
void operator delete(void* p,std::size_t)noexcept{std::free(p);}void operator delete[](void* p,std::size_t)noexcept{std::free(p);}
namespace c=scratchbird::core::catalog;namespace p=scratchbird::core::platform;
namespace f=scratchbird::tests::bootstrap_policy;namespace db=scratchbird::storage::database;
namespace d=scratchbird::storage::disk;namespace u=scratchbird::core::uuid;namespace mga=scratchbird::transaction::mga;
// Freeze named wire values independently of the field roundtrip helper.
static_assert(static_cast<p::u64>(c::IdentifierEscapeRule::doubled_delimiter)==1&&
    static_cast<p::u64>(c::IdentifierEscapeRule::backslash)==2&&
    static_cast<p::u64>(c::IdentifierEscapeRule::doubled_or_backslash)==3&&
    static_cast<p::u64>(c::IdentifierEscapeRule::not_applicable)==4);
static_assert(static_cast<p::u64>(c::IdentifierFoldMode::none)==0&&
    static_cast<p::u64>(c::IdentifierFoldMode::upper_ascii)==1&&
    static_cast<p::u64>(c::IdentifierFoldMode::lower_ascii)==2&&
    static_cast<p::u64>(c::IdentifierFoldMode::resource_upper)==3&&
    static_cast<p::u64>(c::IdentifierFoldMode::resource_lower)==4);
static_assert(static_cast<p::u64>(c::IdentifierComparisonMode::exact)==1&&
    static_cast<p::u64>(c::IdentifierComparisonMode::folded)==2&&
    static_cast<p::u64>(c::IdentifierComparisonMode::case_insensitive)==3&&
    static_cast<p::u64>(c::IdentifierComparisonMode::profile_platform)==4);
static_assert(static_cast<p::u64>(c::IdentifierDisplayMode::preserve_user_text)==1&&
    static_cast<p::u64>(c::IdentifierDisplayMode::store_folded_display)==2&&
    static_cast<p::u64>(c::IdentifierDisplayMode::donor_projection)==3);
static_assert(static_cast<p::u64>(c::IdentifierReservedWordMode::reserved_requires_quote)==1&&
    static_cast<p::u64>(c::IdentifierReservedWordMode::contextual)==2&&
    static_cast<p::u64>(c::IdentifierReservedWordMode::parser_profile_specific)==3);
static_assert(static_cast<p::u64>(c::IdentifierLengthUnit::unicode_scalar_values)==1&&
    static_cast<p::u64>(c::IdentifierLengthUnit::encoded_octets)==2);
namespace {
unsigned checks=0;
void Check(bool ok,const char* why){++checks;if(!ok){heap_denied=false;throw std::runtime_error(why);}}
c::CatalogIdentifierResolutionProfile Profile(){
  c::CatalogIdentifierResolutionProfile r;r.profile_uuid=f::Id(100);r.database_uuid=f::Id(1);r.generation=1;
  r.quote_styles=1;r.escape_rule=c::IdentifierEscapeRule::doubled_delimiter;
  r.unquoted_fold_mode=c::IdentifierFoldMode::upper_ascii;r.quoted_preserves_case=true;r.comparison_mode=c::IdentifierComparisonMode::folded;
  r.storage_display_mode=c::IdentifierDisplayMode::preserve_user_text;r.reserved_word_behavior=c::IdentifierReservedWordMode::reserved_requires_quote;
  r.maximum_identifier_length=0;r.length_unit=c::IdentifierLengthUnit::unicode_scalar_values;
  r.origin_transaction_uuid={p::UuidKind::transaction,f::Id(5)};r.origin_local_transaction_id=1;return r;
}
std::string Golden(const c::CatalogIdentifierResolutionProfile& r,unsigned resource_mask=15,unsigned platform_mask=3){
  // 3b: schema version 2; tag 4 (the version-1 profile name) is gone.
  f::Golden g(65617,2);g.Identity(1,r.profile_uuid);g.Integer(2,r.generation);g.Identity(3,r.database_uuid);
  g.Integer(5,r.quote_styles);g.Integer(6,static_cast<p::u64>(r.escape_rule));g.Integer(7,static_cast<p::u64>(r.unquoted_fold_mode));
  g.Boolean(8,r.quoted_preserves_case);g.Integer(9,static_cast<p::u64>(r.comparison_mode));g.Integer(10,static_cast<p::u64>(r.storage_display_mode));
  g.Integer(11,static_cast<p::u64>(r.reserved_word_behavior));g.Integer(12,r.maximum_identifier_length);g.Integer(13,static_cast<p::u64>(r.length_unit));g.Integer(14,r.dialect_mode_flags);
  if(r.resources){if(resource_mask&1)g.Identity(15,r.resources->charset_uuid);if(resource_mask&2)g.Integer(16,r.resources->charset_generation);
    if(resource_mask&4)g.Identity(17,r.resources->collation_uuid);if(resource_mask&8)g.Integer(18,r.resources->collation_generation);}
  if(r.platform){if(platform_mask&1)g.Identity(19,r.platform->profile_uuid);if(platform_mask&2)g.Integer(20,r.platform->generation);}
  g.Identity(21,r.origin_transaction_uuid.value);g.Integer(22,r.origin_local_transaction_id);return g.Finish();
}
// 3b: the retired version-1 layout, built independently: version 1 and a tag-4
// name. Used only to prove that the old version refuses. `name_version` lets a
// version-2 header carry the retired tag (an unknown field in version 2).
std::string GoldenV1(const c::CatalogIdentifierResolutionProfile& r,unsigned version=1){
  f::Golden g(65617,version);g.Identity(1,r.profile_uuid);g.Integer(2,r.generation);g.Identity(3,r.database_uuid);
  g.Field(4,3,"display_data_not_an_algorithm");
  g.Integer(5,r.quote_styles);g.Integer(6,static_cast<p::u64>(r.escape_rule));g.Integer(7,static_cast<p::u64>(r.unquoted_fold_mode));
  g.Boolean(8,r.quoted_preserves_case);g.Integer(9,static_cast<p::u64>(r.comparison_mode));g.Integer(10,static_cast<p::u64>(r.storage_display_mode));
  g.Integer(11,static_cast<p::u64>(r.reserved_word_behavior));g.Integer(12,r.maximum_identifier_length);g.Integer(13,static_cast<p::u64>(r.length_unit));g.Integer(14,r.dialect_mode_flags);
  g.Identity(21,r.origin_transaction_uuid.value);g.Integer(22,r.origin_local_transaction_id);return g.Finish();
}
c::CatalogMetadataVersion Metadata(const c::CatalogIdentifierResolutionProfile& r){
  auto m=f::Metadata(0,r.origin_transaction_uuid,f::Id(60),Golden(r));m.record.header.kind=c::CatalogRecordKind::config_profile;
  m.record.header.object_uuid={p::UuidKind::object,r.profile_uuid};m.record.header.row_uuid={p::UuidKind::row,f::Id(101)};
  m.object_subtype=scratchbird::core::catalog::CatalogObjectSubtype::identifier_resolution_profile;m.definition_version=r.generation;return m;
}
void Roundtrip(const c::CatalogIdentifierResolutionProfile& r){
  const auto expected=Golden(r);std::array<p::byte,1024> backing;backing.fill(0x5a);
  heap_denied=true;const auto size=c::CatalogIdentifierProfileEncodedBytes(r);
  const auto encoded=c::EncodeCatalogIdentifierProfileInto(r,backing);const auto decoded=c::DecodeCatalogIdentifierProfile(expected);heap_denied=false;
  Check(size&&*size==expected.size()&&encoded.ok()&&decoded.ok()&&encoded.bytes.size()==expected.size()&&
      std::equal(encoded.bytes.begin(),encoded.bytes.end(),reinterpret_cast<const p::byte*>(expected.data()))&&Golden(*decoded.record)==expected,
      "heap-free first-use exact full independent native profile byte oracle");
  Check(std::all_of(backing.begin()+expected.size(),backing.end(),[](auto b){return b==0x5a;}),"unused output tail retained");
  // 3b: the decoded record borrows nothing (no name text); the borrowed-name
  // extent check that stood here has no subject any more.
  allocations=0;const auto owned=c::EncodeCatalogIdentifierProfile(r);const auto allocated=allocations;
  Check(owned.ok()&&allocated==1&&owned.bytes==std::vector<p::byte>(encoded.bytes.begin(),encoded.bytes.end()),"owning encoding makes only its final payload allocation");
  for(std::size_t n=0;n<expected.size();++n){backing.fill(0x5a);heap_denied=true;
    const auto short_out=c::EncodeCatalogIdentifierProfileInto(r,std::span<p::byte>(backing).first(n));
    const auto short_in=c::DecodeCatalogIdentifierProfile(std::string_view(expected).substr(0,n));heap_denied=false;
    Check(!short_out.ok()&&short_out.bytes.empty()&&!short_in.ok()&&!short_in.record&&
        std::all_of(backing.begin(),backing.end(),[](auto b){return b==0x5a;}),"every short input/output refuses atomically without heap");}
  auto changed=expected;changed.push_back(0);heap_denied=true;const auto trailing=c::DecodeCatalogIdentifierProfile(changed);heap_denied=false;
  Check(!trailing.ok()&&!trailing.record,"exact profile extent, no trailing bytes");
}
void Refuse(const c::CatalogIdentifierResolutionProfile& r,bool check_wire=true){
  std::array<p::byte,1024> backing;backing.fill(0x5a);const auto expected=check_wire?Golden(r):std::string{};
  heap_denied=true;const auto size=c::CatalogIdentifierProfileEncodedBytes(r);
  const auto encoded=c::EncodeCatalogIdentifierProfileInto(r,backing);const auto decoded=check_wire?c::DecodeCatalogIdentifierProfile(expected):c::CatalogIdentifierProfileResult{};heap_denied=false;
  Check(!size&&!encoded.ok()&&encoded.bytes.empty()&&std::all_of(backing.begin(),backing.end(),[](auto b){return b==0x5a;}),"bad profile refuses before output or allocation");
  if(check_wire)Check(!decoded.ok()&&!decoded.record,"independently framed invalid profile refuses decode");
}
void Values(){
  const auto original=Profile();Roundtrip(original);
  // 3b: the version-1 layout (tag-4 name) refuses, and so does the retired
  // tag inside a version-2 header; the profile's name is in the names table.
  for(const auto& old:{GoldenV1(original),GoldenV1(original,2)}){heap_denied=true;const auto decoded=c::DecodeCatalogIdentifierProfile(old);heap_denied=false;
    auto m=Metadata(original);m.record.payload=old;const auto view=c::BorrowCatalogMetadataVersion(m);
    Check(!decoded.ok()&&!decoded.record&&!c::CatalogIdentifierProfileMatchesMetadata(view)&&!c::CatalogMetadataVersionEncodedBytes(view),
        "3b: version-1 profile (and its name tag) refuses, also through the common metadata dispatcher");}
  Check(c::IsCatalogIdentifierProfilePayload(GoldenV1(original)),"3b: a version-1 payload is still recognized as this family, so it refuses rather than passing as foreign");
  const auto framed=Golden(original);
  for(const auto at:{0u,4u,6u,8u,12u,16u,20u,22u,24u,26u,27u,28u}){
    auto malformed=framed;malformed[at]^=1;heap_denied=true;const auto decoded=c::DecodeCatalogIdentifierProfile(malformed);heap_denied=false;
    Check(!decoded.ok()&&!decoded.record,"bad framing/version/schema/field tag/type/extent refuses without heap");}
  for(unsigned mask=0;mask<16;++mask)for(unsigned escape=1;escape<=4;++escape){auto r=original;r.quote_styles=mask;r.escape_rule=static_cast<c::IdentifierEscapeRule>(escape);
    if((mask==0)==(escape==4))Roundtrip(r);else Refuse(r);}
  for(unsigned fold=0;fold<=4;++fold)for(unsigned compare=1;compare<=4;++compare){auto r=original;
    r.unquoted_fold_mode=static_cast<c::IdentifierFoldMode>(fold);r.comparison_mode=static_cast<c::IdentifierComparisonMode>(compare);
    if(fold>=3||compare==3)r.resources=c::CatalogIdentifierResourceBinding{f::Id(200),f::Id(201),2,3};
    if(compare==4)r.platform=c::CatalogIdentifierPlatformBinding{f::Id(202),4};
    if(fold==0&&compare==2)Refuse(r);else Roundtrip(r);}
  for(unsigned display=1;display<=3;++display)for(unsigned words=1;words<=3;++words)for(unsigned unit=1;unit<=2;++unit){auto r=original;
    r.storage_display_mode=static_cast<c::IdentifierDisplayMode>(display);r.reserved_word_behavior=static_cast<c::IdentifierReservedWordMode>(words);
    r.length_unit=static_cast<c::IdentifierLengthUnit>(unit);r.quoted_preserves_case=false;Roundtrip(r);}
  auto maximum=original;
  maximum.generation=maximum.origin_local_transaction_id=maximum.maximum_identifier_length=maximum.dialect_mode_flags=std::numeric_limits<p::u64>::max();
  maximum.resources=c::CatalogIdentifierResourceBinding{f::Id(200),f::Id(201),UINT64_MAX,UINT64_MAX};
  maximum.comparison_mode=c::IdentifierComparisonMode::profile_platform;maximum.platform=c::CatalogIdentifierPlatformBinding{f::Id(202),UINT64_MAX};Roundtrip(maximum);
  for(unsigned mask=1;mask<15;++mask){const auto wire=Golden(maximum,mask);heap_denied=true;const auto r=c::DecodeCatalogIdentifierProfile(wire);heap_denied=false;Check(!r.ok()&&!r.record,"partial resource UUID/generation quartet refuses");}
  for(unsigned mask=1;mask<3;++mask){const auto wire=Golden(maximum,15,mask);heap_denied=true;const auto r=c::DecodeCatalogIdentifierProfile(wire);heap_denied=false;Check(!r.ok()&&!r.record,"partial platform UUID/generation pair refuses");}
  for(unsigned n=0;n<33;++n){auto r=maximum;
    // 3b: cases 7-10 and 31 mutated the retired name; the field is gone and the
    // version-1 refusal above stands in for them.
    if(n==7||n==8||n==9||n==10||n==31)continue;
    if(n==0)r.profile_uuid={};if(n==1)r.database_uuid.bytes[6]=0x40;if(n==2)r.generation=0;
    if(n==3)r.profile_uuid=r.database_uuid;if(n==4)r.origin_transaction_uuid.value=r.profile_uuid;
    if(n==5)r.origin_transaction_uuid.kind=p::UuidKind::object;if(n==6)r.origin_local_transaction_id=0;
    if(n==11)r.quote_styles=16;if(n==12)r.escape_rule=static_cast<c::IdentifierEscapeRule>(5);
    if(n==13)r.unquoted_fold_mode=static_cast<c::IdentifierFoldMode>(5);if(n==14)r.comparison_mode=static_cast<c::IdentifierComparisonMode>(5);
    if(n==15)r.storage_display_mode=static_cast<c::IdentifierDisplayMode>(0);if(n==16)r.reserved_word_behavior=static_cast<c::IdentifierReservedWordMode>(4);
    if(n==17)r.length_unit=static_cast<c::IdentifierLengthUnit>(3);if(n==18)r.resources->charset_uuid={};
    if(n==19)r.resources->collation_uuid=r.resources->charset_uuid;if(n==20)r.resources->charset_generation=0;
    if(n==21)r.resources->collation_generation=0;if(n==22)r.platform->generation=0;
    if(n==23)r.platform->profile_uuid=r.profile_uuid;if(n==24)r.platform.reset();
    if(n==25)r.comparison_mode=c::IdentifierComparisonMode::exact;
    if(n==26){r.resources.reset();r.unquoted_fold_mode=c::IdentifierFoldMode::resource_upper;}
    if(n==27)r.platform->profile_uuid=r.resources->collation_uuid;
    if(n==28)r.resources->charset_uuid=r.database_uuid;if(n==29)r.resources->collation_uuid=r.origin_transaction_uuid.value;
    if(n==30)r.origin_transaction_uuid.value=r.database_uuid;
    if(n==32){r.platform.reset();r.resources.reset();r.comparison_mode=c::IdentifierComparisonMode::case_insensitive;}
    Refuse(r,n!=5);
  }
  // Every byte of the input object and borrowed text is protected from aliasing
  // destination writes, including scalar/padding bytes not directly serialized.
  auto value=original;std::array<p::byte,sizeof(value)> before,after;std::memcpy(before.data(),&value,sizeof(value));
  for(std::size_t at=0;at<sizeof(value);++at){heap_denied=true;const auto r=c::EncodeCatalogIdentifierProfileInto(value,{reinterpret_cast<p::byte*>(&value)+at,1});heap_denied=false;
    std::memcpy(after.data(),&value,sizeof(value));Check(!r.ok()&&r.error==c::CatalogValueError::invalid_backing&&after==before,"whole-object input overlap is refused unchanged");}
  // 3b: no borrowed name backing exists to alias any more.
}
void Bindings(){
  const auto r=Profile();const auto m=Metadata(r);const auto view=c::BorrowCatalogMetadataVersion(m);
  Check(c::CatalogIdentifierProfileMatchesMetadata(view)&&c::CatalogMetadataVersionEncodedBytes(view)&&
      c::CatalogIdentifierProfileMatchesDatabase(view,f::Id(1))&&!c::CatalogIdentifierProfileMatchesDatabase(view,f::Id(2)),"full native common and owning database binding");
  for(unsigned n=0;n<17;++n){auto bad=m;
    if(n==0)bad.record.header.kind=c::CatalogRecordKind::policy;if(n==1)bad.record.header.object_uuid.value=f::Id(102);
    if(n==2)bad.object_subtype=scratchbird::core::catalog::CatalogObjectSubtype::schema_application;if(n==3)bad.authority_scope=c::CatalogAuthorityScope::cluster;
    if(n==4)bad.definition_version=2;if(n==5)bad.owning_schema_uuid.kind=p::UuidKind::object;
    if(n==6)bad.record.header.parent_uuid.value=f::Id(61);if(n==7)bad.owner_uuid={};if(n==8)bad.audit_uuid={};
    if(n==9)bad.creator_transaction_uuid.value=f::Id(6);if(n==10)bad.creator_local_transaction_id=2;
    if(n==11)f::Put(bad.record.payload,16,65618,4);if(n==12)bad.record.payload="not a native family";
    if(n==13)bad.record.header.object_uuid.kind=p::UuidKind::schema;
    if(n==14)bad.security_policy_uuid={};if(n==15||n==16)continue;/* (Was: the name-vector fault; Q261(b) = 1 removed the field, 2026-11-18) */
    const auto b=c::BorrowCatalogMetadataVersion(bad);Check(!c::CatalogIdentifierProfileMatchesMetadata(b)&&!c::CatalogMetadataVersionEncodedBytes(b),"common dispatcher cannot bypass profile kind/subtype/origin checks");}
  auto next=r;next.generation=2;auto successor=Metadata(next);successor.creator_transaction_uuid.value=f::Id(6);successor.creator_local_transaction_id=2;
  Check(c::CatalogMetadataPreservesFamilyOrigin(m,successor),"successor preserves original profile/database/construction identity");
  for(unsigned n=0;n<4;++n){auto changed=next;if(n==0)changed.profile_uuid=f::Id(102);if(n==1)changed.database_uuid=f::Id(2);
    if(n==2)changed.origin_transaction_uuid.value=f::Id(6);if(n==3)changed.origin_local_transaction_id=2;
    auto bad=Metadata(changed);bad.creator_transaction_uuid=successor.creator_transaction_uuid;bad.creator_local_transaction_id=2;
    Check(!c::CatalogMetadataPreservesFamilyOrigin(m,bad),"successor cannot rebind durable origin/database/profile");}
}
void LookupKeys(){
  using E=c::CatalogIdentifierKeyError;
  const auto bytes=[](std::string_view value){return std::span<const p::byte>(reinterpret_cast<const p::byte*>(value.data()),value.size());};
  auto profile=Profile();
  const std::string raw=" Aa_\xc3\xa9\xf0\x9f\x90\xa6 ";
  const std::array<std::string,3> expected{raw," AA_\xc3\xa9\xf0\x9f\x90\xa6 "," aa_\xc3\xa9\xf0\x9f\x90\xa6 "};
  c::CatalogIdentifierKeyRequest request{&profile,raw};std::array<p::byte,256> output;
  for(unsigned fold=0;fold<3;++fold){
    profile.unquoted_fold_mode=static_cast<c::IdentifierFoldMode>(fold);profile.comparison_mode=c::IdentifierComparisonMode::exact;
    output.fill(0x5a);heap_denied=true;const auto result=c::DeriveCatalogIdentifierLookupKeysInto(request,output);heap_denied=false;
    // SB_ENGINE_NAME_BYTES_EXACT (owner 2026-12-17, Q1 = 1): the profile's fold is parser data the engine ignores; both lanes
    // are the bytes as given. OLD: normalized == expected[fold] ("explicit fold fields derive exact UTF-8 lanes ...").
    (void)expected;
    Check(result.ok()&&std::ranges::equal(result.normalized,bytes(raw))&&std::ranges::equal(result.exact,bytes(raw))&&
        std::all_of(output.begin()+2*raw.size(),output.end(),[](auto b){return b==0x5a;}),
        "whatever the stored fold field, both lanes are the name bytes as given (non-ASCII and spaces kept)");
    // SB_NATIVE_NAME_ROW_V4 (owner Q147 = 1): the entry stores the raw text;
    // its lanes and display are derived, heap-free, and equal the lanes
    // version 3 stored (DeriveCatalogIdentifierLookupKeysInto, its producer).
    // (Was: the stored normalized lane checked, and a missing or altered
    // stored key refused key_mismatch, an altered display display_mismatch:
    // a version 4 row has neither to alter.)
    c::CatalogNameEntryView entry;entry.identifier_profile_uuid={p::UuidKind::object,profile.profile_uuid};
    entry.raw_name_text=raw;
    heap_denied=true;const auto derived=c::DeriveCatalogNameEntryKeys(profile,entry);
    const auto checked=c::CheckCatalogIdentifierLookupKeys(profile,entry);heap_denied=false;
    Check(checked==E::none&&derived.ok()&&derived.normalized.Equals(result.normalized)&&derived.exact.Equals(result.exact)&&
        derived.own.Equals(result.normalized)&&derived.display.Equals(bytes(raw)),
        "derived lanes equal the version 3 producer's, without heap");
    {auto wrong=entry;wrong.identifier_profile_uuid.value=f::Id(9);
      heap_denied=true;const auto e=c::CheckCatalogIdentifierLookupKeys(profile,wrong);heap_denied=false;
      Check(e==E::invalid_profile,"an entry of another profile refuses exactly");}
  }
  profile=Profile();profile.quote_styles=15;request={&profile,raw,true,c::CatalogNameQuoteStyle::double_quote,true};
  for(unsigned style=0;style<=5;++style)for(bool preserve:{false,true}){
    profile.quoted_preserves_case=preserve;request.quote_style=static_cast<c::CatalogNameQuoteStyle>(style);
    output.fill(0x5a);heap_denied=true;const auto result=c::DeriveCatalogIdentifierLookupKeysInto(request,output);heap_denied=false;
    // SB_ENGINE_NAME_BYTES_EXACT: the quote style, quoted_preserves_case and the fold are parser data; nothing is refused or
    // folded by them. OLD: styles 0 and 4 refused invalid_quote_mode ("concrete admitted quote mode required"); normalized ==
    // expected[1], exact == (preserve ? raw : expected[1]) ("quoted exact lane follows explicitly supplied preservation rule").
    Check(result.ok()&&std::ranges::equal(result.normalized,bytes(raw))&&std::ranges::equal(result.exact,bytes(raw)),
        "a quoted name's lanes are its bytes as given, whatever the quote style or preservation field");
    c::CatalogNameEntryView entry;entry.identifier_profile_uuid={p::UuidKind::object,profile.profile_uuid};
    entry.raw_name_text=raw;entry.was_quoted=entry.requires_exact_match=true;entry.quote_style=request.quote_style;
    heap_denied=true;const auto derived=c::DeriveCatalogNameEntryKeys(profile,entry);heap_denied=false;
    Check(derived.ok()&&derived.exact.Equals(result.exact)&&derived.own.Equals(bytes(raw))&&derived.normalized.Equals(result.normalized),
        "a quoted entry's derived lanes are its bytes as given");
    profile.storage_display_mode=c::IdentifierDisplayMode::store_folded_display;
    // OLD: display == (preserve ? raw : expected[1]) ("quoted display follows actual exact spelling").
    Check(c::DeriveCatalogNameEntryKeys(profile,entry).display.Equals(bytes(raw)),
        "the display is the stored bytes, whatever the display mode field (parser data)");
    profile.storage_display_mode=c::IdentifierDisplayMode::preserve_user_text;
  }
  profile=Profile();request={&profile,raw};
  request.requires_exact_match=true;profile.storage_display_mode=c::IdentifierDisplayMode::store_folded_display;
  const auto fixed=c::DeriveCatalogIdentifierLookupKeysInto(request,output);
  c::CatalogNameEntryView fixed_entry;fixed_entry.identifier_profile_uuid={p::UuidKind::object,profile.profile_uuid};
  fixed_entry.raw_name_text=raw;fixed_entry.requires_exact_match=true;
  const auto fixed_keys=c::DeriveCatalogNameEntryKeys(profile,fixed_entry);
  Check(fixed.ok()&&fixed_keys.ok()&&fixed_keys.own.Equals(fixed.exact)&&fixed_keys.own.Equals(bytes(raw))&&
      fixed_keys.display.Equals(bytes(raw)),
      "fixed unquoted identifier retains its exact spelling despite the profile's unquoted fold (derived; was: stored)");
  // SB_NATIVE_NAME_ROW_V4 (plan 35 S1): every admitted combination of fold
  // mode, quoting, quote style, exact match, quoted-case preservation and
  // display mode, over texts with ASCII letters of both cases, digits, 0x7f
  // and non-ASCII: the derived lanes (CatalogNameDerivedText) equal the
  // version 3 producer's (DeriveCatalogIdentifierLookupKeysInto, a separate
  // code path), the own lane is the lane the old tree key used, and the
  // display is the raw text (preserve_user_text) or the own lane
  // (store_folded_display); and each refusal of one is a refusal of the other.
  {
    std::size_t combinations=0;
    for(const std::string text:{std::string("Hello_World9"),std::string("aZ\x7f\xc3\x89\xc3\xa9"),std::string("q"),raw})
    for(unsigned fold=0;fold<3;++fold)for(bool preserve:{false,true})for(unsigned display=1;display<=2;++display)
    for(bool quoted:{false,true})for(unsigned style=0;style<=5;++style)for(bool exact:{false,true}){
      auto pr=Profile();pr.quote_styles=15;pr.unquoted_fold_mode=static_cast<c::IdentifierFoldMode>(fold);pr.quoted_preserves_case=preserve;
      pr.comparison_mode=fold?c::IdentifierComparisonMode::folded:c::IdentifierComparisonMode::exact;  // no fold: exact comparison
      pr.storage_display_mode=static_cast<c::IdentifierDisplayMode>(display);
      const c::CatalogIdentifierKeyRequest rq{&pr,text,quoted,static_cast<c::CatalogNameQuoteStyle>(style),exact};
      std::array<p::byte,256> out{};const auto old=c::DeriveCatalogIdentifierLookupKeysInto(rq,out);
      c::CatalogNameEntryView en;en.identifier_profile_uuid={p::UuidKind::object,pr.profile_uuid};en.raw_name_text=text;
      en.was_quoted=quoted;en.quote_style=rq.quote_style;en.requires_exact_match=exact;
      const auto now=c::DeriveCatalogNameEntryKeys(pr,en);
      Check(old.ok()==now.ok()&&(old.ok()||old.error==now.error),"derived lanes admit exactly what the version 3 producer admitted");
      if(!old.ok())continue;
      // SB_ENGINE_NAME_BYTES_EXACT (2026-12-17): every lane of every combination is the text as given. OLD: own =
      // exact ? old.exact : old.normalized and display = (display==1 ? text : own), with the folds applied.
      Check(now.normalized.Equals(old.normalized)&&now.exact.Equals(old.exact)&&now.own.Equals(bytes(text))&&
          now.normalized.Equals(bytes(text))&&now.exact.Equals(bytes(text))&&now.display.Equals(bytes(text)),
          "each derived lane is the name bytes as given");
      ++combinations;
    }
    // 4 texts x 3 folds x 2 preservations x 2 display modes x 2 quoted x 6 styles x 2 exact: every combination is admitted
    // now (the quote fields are parser data). OLD: 4*3*2*2*(2+4), the quote-mode refusals excluded.
    Check(combinations==4*3*2*2*2*6*2,"every combination is admitted and exercised");
  }
  profile=Profile();request={&profile,raw};
  for(std::size_t n=0;n<2*raw.size();++n){output.fill(0x5a);heap_denied=true;
    const auto result=c::DeriveCatalogIdentifierLookupKeysInto(request,std::span(output).first(n));heap_denied=false;
    Check(result.error==E::size_limit&&result.normalized.empty()&&result.exact.empty()&&
        std::all_of(output.begin(),output.end(),[](auto b){return b==0x5a;}),"both complete lanes admitted before any destination write");}
  const auto refuse=[&](E expected_error){output.fill(0x5a);heap_denied=true;
    const auto result=c::DeriveCatalogIdentifierLookupKeysInto(request,output);heap_denied=false;
    Check(result.error==expected_error&&result.normalized.empty()&&result.exact.empty()&&
        std::all_of(output.begin(),output.end(),[](auto b){return b==0x5a;}),"invalid key request refuses unchanged without allocating");};
  // Part B S6 (owner 2026-11-22/23): the text rule has one code per cause. Was: every malformed text, and the EMPTY text,
  // refused as E::invalid_text; now NUL is text_contains_nul, ill-formed UTF-8 is text_invalid_utf8, a name over the 4096-byte
  // engine capacity is text_too_long, a NULL name (null pointer, size 1) stays invalid_text, and the empty name "" is a name.
  request.text="";{const auto empty=c::DeriveCatalogIdentifierLookupKeysInto(request,output);
    Check(empty.ok()&&empty.normalized.empty()&&empty.exact.empty(),"S6: the empty name is admitted and derives two empty lanes");}
  request.text=std::string("bad\0name",8);refuse(E::text_contains_nul);
  for(const std::string malformed:{std::string("\xc0\xaf",2),std::string("\xed\xa0\x80",3),
      std::string("\xf4\x90\x80\x80",4),std::string("\xe2\x82",2)}){
    request.text=malformed;refuse(E::text_invalid_utf8);}
  request.text={static_cast<const char*>(nullptr),1};refuse(E::invalid_text);
  {const std::string over(c::kCatalogNameCapacityBytes+1,'a');request.text=over;refuse(E::text_too_long);}
  request.text="\xc3\xa9\xf0\x9f\x90\xa6";profile.maximum_identifier_length=2;
  Check(c::DeriveCatalogIdentifierLookupKeysInto(request,output).ok(),"two Unicode scalars have six encoded octets");
  // S6: was refuse(E::identifier_too_long): the profile's maximum_identifier_length is stored data and is NOT enforced by the
  // engine's key derivation any more (the engine's one capacity is 4096 bytes); a value that was too small now admits.
  profile.length_unit=c::IdentifierLengthUnit::encoded_octets;
  Check(c::DeriveCatalogIdentifierLookupKeysInto(request,output).ok(),"S6: a profile maximum below the name length is no longer enforced (was identifier_too_long)");
  profile.maximum_identifier_length=6;Check(c::DeriveCatalogIdentifierLookupKeysInto(request,output).ok(),"explicit octet limit admits exact encoded length");
  profile.length_unit=c::IdentifierLengthUnit::unicode_scalar_values;profile.maximum_identifier_length=1;
  Check(c::DeriveCatalogIdentifierLookupKeysInto(request,output).ok(),"S6: likewise in scalar values (was identifier_too_long)");
  // SB_ENGINE_NAME_BYTES_EXACT (owner 2026-12-17, Q1 = 1): the quote, dialect and resource fields are parser data; the engine
  // takes no admission decision from them. OLD: refuse(E::invalid_quote_mode) x3, refuse(E::dialect_admission_required),
  // refuse(E::resource_admission_required) x2 for these requests.
  const auto admits=[&](const char* why){output.fill(0x5a);const auto result=c::DeriveCatalogIdentifierLookupKeysInto(request,output);
    Check(result.ok()&&std::ranges::equal(result.normalized,bytes(request.text))&&std::ranges::equal(result.exact,bytes(request.text)),why);};
  profile=Profile();request={&profile,raw,true,c::CatalogNameQuoteStyle::double_quote,false};admits("quoted without exact match: admitted as given");
  request.requires_exact_match=true;request.quote_style=c::CatalogNameQuoteStyle::backtick;admits("a quote style outside the mask: admitted as given");
  request.was_quoted=false;admits("unquoted with a quote style: admitted as given");
  request={&profile,raw};profile.dialect_mode_flags=1;
  if(c::CatalogIdentifierProfileEncodedBytes(profile))admits("dialect flags: admitted as given");else refuse(E::invalid_profile);
  profile=Profile();profile.resources=c::CatalogIdentifierResourceBinding{f::Id(200),f::Id(201),1,1};
  if(c::CatalogIdentifierProfileEncodedBytes(profile))admits("resource binding: admitted as given");else refuse(E::invalid_profile);
  profile=Profile();profile.storage_display_mode=c::IdentifierDisplayMode::donor_projection;
  if(c::CatalogIdentifierProfileEncodedBytes(profile))admits("donor projection display: admitted as given");else refuse(E::invalid_profile);
  profile=Profile();profile.generation=0;refuse(E::invalid_profile);
  profile=Profile();request={&profile,raw};
  for(const auto range:std::array<std::pair<void*,std::size_t>,2>{{{&profile,sizeof(profile)},{&request,sizeof(request)}}}){
    std::vector<p::byte> before(range.second),after(range.second);std::memcpy(before.data(),range.first,range.second);
    for(std::size_t at=0;at<range.second;++at){heap_denied=true;
      const auto result=c::DeriveCatalogIdentifierLookupKeysInto(request,{reinterpret_cast<p::byte*>(range.first)+at,1});heap_denied=false;
      std::memcpy(after.data(),range.first,range.second);Check(result.error==E::invalid_backing&&before==after,"whole request and profile objects cannot alias output");}
  }
  std::array<p::byte,256> text_backing{};std::copy(raw.begin(),raw.end(),text_backing.begin());
  request.text={reinterpret_cast<const char*>(text_backing.data()),raw.size()};auto before=text_backing;
  heap_denied=true;const auto text_alias=c::DeriveCatalogIdentifierLookupKeysInto(request,text_backing);heap_denied=false;
  Check(text_alias.error==E::invalid_backing&&text_backing==before,"input text cannot be overwritten by key derivation");
  // 3b: the profile carries no label backing; the label-alias check is gone.
}
void Physical(){
  scratchbird::tests::OwnedTempDirectory artifacts;const auto value=Profile();const auto meta=Metadata(value);
  for(const auto& profile:d::kCanonicalFilespacePageProfiles){
    const auto path=(artifacts.path()/std::to_string(profile.page_size_bytes)).string();d::FileDevice device;
    Check(device.Open(path,d::FileOpenMode::create_new,d::DatabaseFileOwnership::native_data_file).ok(),"private real profile construction file");
    db::NativeCreationCatalogSeed seed;seed[0].push_back({meta,{}});db::NativeCreationCatalogIndexes indexes;
    scratchbird::storage::page::NativeBtreeDependencies deps;deps.index_uuid=f::Id(8010);deps.descriptor_generation=deps.storage_generation=1;
    deps.key_profile_uuid=f::Id(8020);deps.visibility_profile_uuid=f::Id(8030);deps.dependency_map_uuid=f::Id(8040);deps.dependency_map_sha256.fill(1);
    indexes[0]=db::NativeCreationCatalogIndexBinding{f::Id(8000),deps};
    db::NativeFilespaceInitializationRequest request;
    request.bootstrap={f::Id(1),f::Id(2),profile.uuid,d::kNativeBootstrapIntegrityProfile,{},profile.page_size_bytes,1,0,1,7};
    request.operation_uuid=f::Id(3);request.writer_uuid=f::Id(4);request.policy_snapshot_uuid=f::Id(10);
    request.creator.transaction_uuid=value.origin_transaction_uuid;request.creator.local_id=mga::MakeLocalTransactionId(1);request.creator.scope=mga::TransactionScope::local_node;
    request.total_pages=64;request.creation_utc_millis=1789357072000ULL;const auto budget=128*p::u64{profile.page_size_bytes};
    u::StandaloneUuidV7Issuer issuer({f::Id(1),f::Id(10)},{{},0,1000});
    auto wrong=value;wrong.database_uuid=f::Id(9);seed[0][0].metadata=Metadata(wrong);
    const auto refused=db::InitializeIndexedNativeCreationWorkspaceOnOpenDevice(device,request,seed,indexes,budget,issuer);
    const auto extent=device.Size();Check(!refused.ok()&&!refused.receipt&&extent.ok()&&extent.size_bytes==0,"foreign database profile refuses before physical effects");
    seed[0][0].metadata=meta;
    auto resource=value;resource.profile_uuid=f::Id(110);resource.unquoted_fold_mode=c::IdentifierFoldMode::resource_upper;
    resource.comparison_mode=c::IdentifierComparisonMode::case_insensitive;resource.resources=c::CatalogIdentifierResourceBinding{f::Id(200),f::Id(201),2,3};
    auto platform=value;platform.profile_uuid=f::Id(120);platform.comparison_mode=c::IdentifierComparisonMode::profile_platform;
    platform.platform=c::CatalogIdentifierPlatformBinding{f::Id(202),4};platform.resources=resource.resources;
    platform.maximum_identifier_length=platform.dialect_mode_flags=UINT64_MAX;
    for(const auto& extra:{resource,platform}){
      auto m=Metadata(extra);const auto index=seed[0].size();m.record.header.row_uuid.value=f::Id(101+10*index);
      /* (was m.default_name_uuid [Q248], then m.name_vector_uuid [Q261(b) = 1] set here) */seed[0].push_back({m,{}});
    }
    const auto made=db::InitializeIndexedNativeCreationWorkspaceOnOpenDevice(device,request,seed,indexes,budget,issuer);
    Check(made.ok(),"actual typed profile persists through native indexed construction");
    Check(device.Close().ok()&&device.Open(path,d::FileOpenMode::open_existing,d::DatabaseFileOwnership::native_data_file).ok(),"independent actual native profile reopen");
    const std::vector<d::NativeFilespaceDevice> devices{{f::Id(2),profile.uuid,&device}};
    const auto rows=db::ReadNativeCommittedCatalogVersionsFromOpenDevices(f::Id(1),devices,db::NativeCatalogSource::PageZero(made.receipt->filespace_uuid),2,1,{indexes[0]->relation_uuid,deps},budget);
    Check(rows.ok()&&rows.rows.size()==3,"all actual profile definitions survive indexed committed read/reopen");
    for(const auto& expected:{value,resource,platform}){
      const auto row=std::find_if(rows.rows.begin(),rows.rows.end(),[&](const auto& row){return row.metadata.record.header.object_uuid.value==expected.profile_uuid;});
      Check(row!=rows.rows.end()&&row->metadata.record.payload==Golden(expected)&&
          c::CatalogIdentifierProfileMatchesDatabase(c::BorrowCatalogMetadataVersion(row->metadata),f::Id(1)),
          "complete scalar/optional resource/platform bytes and raw identities survive independent native reopen");
    }
    const auto zero=d::ReadFilespacePageZeroFromOpenDevice(device);Check(zero.ok()&&zero.record->bootstrap.lifecycle_state==1,"stored profile is not naming/source/security/serving admission: page zero stays as the create wrote it, an online filespace (owner 2026-11-07); serving is the server's act at open");
    Check(device.Close().ok(),"actual private construction device released");
  }
}
}
int main()try{LookupKeys();Values();Bindings();Physical();std::cout<<"PASS identifier profile "<<checks<<" checks\n";return 0;}
catch(const std::exception& e){heap_denied=false;std::cerr<<e.what()<<'\n';return 1;}
