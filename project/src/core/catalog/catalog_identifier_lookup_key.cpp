// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#include "catalog_identifier_lookup_key.hpp"
#include "../datatypes/canonical_utf8.hpp"
#include <algorithm>
#include <limits>

namespace scratchbird::core::catalog {
// SEARCH_KEY: SB_CATALOG_IDENTIFIER_TEXT_RULE (owner Q122 = 1, 2026-11-14).
// The one copy of the profile-independent text rule is
// AdmitCatalogIdentifierText in catalog_identifier_text_rule.hpp (moved
// there unchanged, header-only, for Q128 = 1); Admit below applies it after
// the profile checks, and callers that must refuse a name before any profile
// exists (native CREATE DATABASE, the SBLR create descriptor codec) call it
// directly.
// SEARCH_KEY: SB_CATALOG_IDENTIFIER_PROFILE_LENGTH_RULE (owner Q127 = 3).
CatalogIdentifierKeyError AdmitCatalogIdentifierProfileLength(std::string_view text,u64 scalar_count,
    u64 maximum_identifier_length,IdentifierLengthUnit length_unit) noexcept {
  if(maximum_identifier_length&&
      (length_unit==IdentifierLengthUnit::encoded_octets?text.size():scalar_count)>maximum_identifier_length)
    return CatalogIdentifierKeyError::identifier_too_long;
  return CatalogIdentifierKeyError::none;
}
namespace {
using E=CatalogIdentifierKeyError;
// SEARCH_KEY: SB_ENGINE_NAME_BYTES_EXACT (owner 2026-12-17: "Parser handles names - some parsers have different rules for name
// case"; Q1 = 1: the identifier profile's fields and the name rows' quote flags stay as stored data the ENGINE IGNORES).
// The engine stores a name's bytes as given and compares them exactly: no fold, no normalized lane, no display transform,
// and no admission decision taken from the profile's fold, comparison, display, dialect or quote fields (those are the
// parser's rules). It keeps the one text rule (AdmitCatalogIdentifierText: canonical UTF-8, no NUL, the 4096-byte
// capacity, "" valid) and the profile's own structural validity (the stored row must encode).
// OLD (retained for the record; drift since 2026-12-17):
//   if(p.dialect_mode_flags)return E::dialect_admission_required;
//   if(p.resources||p.platform||p.unquoted_fold_mode==resource_upper/resource_lower||comparison_mode==case_insensitive||
//       comparison_mode==profile_platform||storage_display_mode==donor_projection)return E::resource_admission_required;
//   ...text rule...; then the quote checks (was_quoted requires requires_exact_match and a quote style the profile's
//   quote_styles mask admits, else invalid_quote_mode; unquoted requires quote style none);
//   byte Fold(b,mode): upper_ascii a-z -> A-Z, lower_ascii A-Z -> a-z;
//   byte Value(r,at,exact): exact&&(!was_quoted||quoted_preserves_case) ? b : Fold(b,unquoted_fold_mode).
E Admit(const CatalogIdentifierKeyRequest& r) noexcept {
  if(!r.profile||!CatalogIdentifierProfileEncodedBytes(*r.profile))return E::invalid_profile;
  u64 scalars=0;
  return AdmitCatalogIdentifierText(r.text,&scalars);
}
bool Overlap(std::span<byte> output,const void* input,std::size_t size) noexcept {
  const auto a=reinterpret_cast<std::uintptr_t>(output.data()),b=reinterpret_cast<std::uintptr_t>(input);
  if((output.size()&&!a)||(size&&!b)||output.size()>UINTPTR_MAX-a||size>UINTPTR_MAX-b)return true;
  return output.size()&&size&&a<b+size&&b<a+output.size();
}
}
CatalogIdentifierKeyResult DeriveCatalogIdentifierLookupKeysInto(
    const CatalogIdentifierKeyRequest& request,std::span<byte> output) noexcept {
  const auto error=Admit(request);if(error!=E::none)return {error,{},{}};
  const auto& p=*request.profile;
  // 3b: the profile carries no borrowed name text any more.
  if(Overlap(output,&request,sizeof(request))||Overlap(output,&p,sizeof(p))||
      Overlap(output,request.text.data(),request.text.size()))
    return {E::invalid_backing,{},{}};
  const auto size=request.text.size();if(output.size()/2<size)return {E::size_limit,{},{}};
  // SB_ENGINE_NAME_BYTES_EXACT: both lanes are the bytes as given. (OLD: Value(request,i,false) / Value(request,i,true).)
  for(std::size_t i=0;i<size;++i){output[i]=static_cast<byte>(request.text[i]);output[size+i]=static_cast<byte>(request.text[i]);}
  return {E::none,output.first(size),output.subspan(size,size)};
}
// SEARCH_KEY: SB_NATIVE_NAME_ROW_V4 (owner Q147 = 1). The lanes of a stored entry, derived from the row. Since
// SB_ENGINE_NAME_BYTES_EXACT (2026-12-17) every lane is the raw text. (OLD: the folds Value() applied, per lane.)
std::vector<byte> CatalogNameDerivedText::Bytes() const {
  std::vector<byte> out(size());
  for(std::size_t i=0;i<out.size();++i)out[i]=(*this)[i];
  return out;
}
std::string CatalogNameDerivedText::String() const {
  std::string out(size(),'\0');
  for(std::size_t i=0;i<out.size();++i)out[i]=static_cast<char>((*this)[i]);
  return out;
}
bool CatalogNameDerivedText::Equals(std::span<const byte> bytes) const noexcept {
  if(bytes.size()!=size())return false;
  for(std::size_t i=0;i<bytes.size();++i)if(bytes[i]!=(*this)[i])return false;
  return true;
}
int CompareCatalogNameDerivedText(const CatalogNameDerivedText& x,const CatalogNameDerivedText& y) noexcept {
  const auto n=std::min(x.size(),y.size());
  for(std::size_t i=0;i<n;++i){const auto a=x[i],b=y[i];if(a!=b)return a<b?-1:1;}
  return x.size()==y.size()?0:(x.size()<y.size()?-1:1);
}
CatalogNameEntryKeys DeriveCatalogNameEntryKeys(
    const CatalogIdentifierResolutionProfile& profile,const CatalogNameEntryView& entry) noexcept {
  CatalogNameEntryKeys out;
  const CatalogIdentifierKeyRequest request{&profile,entry.raw_name_text,entry.was_quoted,entry.quote_style,entry.requires_exact_match};
  if(const auto error=Admit(request);error!=E::none){out.error=error;return out;}
  if(entry.identifier_profile_uuid.kind!=UuidKind::object||entry.identifier_profile_uuid.value!=profile.profile_uuid){
    out.error=E::invalid_profile;return out;}
  // SB_ENGINE_NAME_BYTES_EXACT (owner 2026-12-17): every lane is the name bytes as given; the case-fold and quoted-identifier
  // supplements, the fold, the quoted flags and the display mode are parser data the engine ignores.
  // OLD: case_fold_profile_uuid / quoted_identifier_profile_uuid refused (resource_admission_required); normalized = the raw
  // text folded by unquoted_fold_mode; exact = raw unless quoted under a profile not preserving case; own = exact for an
  // exact-match entry else normalized; display = raw (preserve_user_text) or own (store_folded_display).
  out.normalized={entry.raw_name_text};
  out.exact={entry.raw_name_text};
  out.own={entry.raw_name_text};
  out.display={entry.raw_name_text};
  out.error=E::none;return out;
}
CatalogIdentifierKeyError CheckCatalogIdentifierLookupKeys(
    const CatalogIdentifierResolutionProfile& profile,const CatalogNameEntryView& entry) noexcept {
  return DeriveCatalogNameEntryKeys(profile,entry).error;
}
} // namespace scratchbird::core::catalog
