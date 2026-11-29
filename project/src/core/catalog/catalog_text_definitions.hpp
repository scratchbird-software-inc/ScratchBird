// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_NATIVE_TEXT_DEFAULTS (text-defaults slice 1, owner decisions 2026-12-02 Q1 a / Q2 / Q9).
// The native charset and collation DEFINITION rows (kind charset 20 / collation 22; subtypes text_charset_definition 60 /
// text_collation_definition 61; payload schemas 65679 / 65680; relation role 1, under sys.catalog, as the datatype rows).
// They hold IDENTITIES, constants and counters only: NO NAME of any kind (not the canonical name, aliases, description,
// IANA name, language, pack path or version: all of those are DATA in the name catalog or the pack, never in a definition;
// owner Q248, definitions-hold-no-names). The legacy CatalogCharsetRecord / CatalogCollationRecord (names inside) are
// NOT used for a native database. NOT YET CONFIRMED by the owner: the subtype codes, UUIDs and schema ids.
#include "catalog_record_codec.hpp"
#include "catalog_value_codec.hpp"
#include "../resources/collation_profile.hpp"
#include <optional>
#include <span>
#include <string_view>

namespace scratchbird::core::catalog {
enum class CatalogTextEncodingClass : u64 {single_byte=1,multi_byte=2,unicode=3};
struct CatalogTextCharsetDefinition {
  Uuid charset_uuid;
  Uuid database_uuid;
  u64 min_bytes=0,max_bytes=0;
  bool variable_width=false;
  CatalogTextEncodingClass encoding=CatalogTextEncodingClass::unicode;
  // The charset's registered default collation (a collation definition row of this database).
  Uuid default_collation_uuid;
  u64 resource_epoch=0,family_epoch=0;
  TypedUuid origin_transaction_uuid;
  u64 origin_local_transaction_id=0;
};
inline constexpr u64 kCatalogTextCollationDefaultForCharset=1,kCatalogTextCollationCaseInsensitive=2,
    kCatalogTextCollationAccentInsensitive=4;
struct CatalogTextCollationDefinition {
  Uuid collation_uuid;
  Uuid database_uuid;
  Uuid charset_uuid;  // the parent charset
  resources::CollationProfile comparison_profile=resources::CollationProfile::unbound;
  bool default_for_charset=false,case_insensitive=false,accent_insensitive=false;
  u64 resource_epoch=0,family_epoch=0;
  TypedUuid origin_transaction_uuid;
  u64 origin_local_transaction_id=0;
};
template<class T> struct CatalogTextDefinitionResult {
  CatalogValueError error=CatalogValueError::invalid_value;
  std::optional<T> record;
  bool ok() const noexcept{return error==CatalogValueError::none&&record.has_value();}
};
inline constexpr u32 kCatalogTextCharsetSchemaId=65679,kCatalogTextCollationSchemaId=65680;
CatalogValueEncodeIntoResult EncodeCatalogTextCharsetDefinitionInto(const CatalogTextCharsetDefinition&,std::span<byte>);
CatalogValueEncodeIntoResult EncodeCatalogTextCollationDefinitionInto(const CatalogTextCollationDefinition&,std::span<byte>);
CatalogTextDefinitionResult<CatalogTextCharsetDefinition> DecodeCatalogTextCharsetDefinition(std::string_view);
CatalogTextDefinitionResult<CatalogTextCollationDefinition> DecodeCatalogTextCollationDefinition(std::string_view);
bool IsCatalogTextCharsetDefinitionPayload(std::string_view);
bool IsCatalogTextCollationDefinitionPayload(std::string_view);
bool CatalogTextDefinitionMatchesHeader(const CatalogTypedRecordView&);
bool CatalogTextDefinitionMatchesMetadata(const CatalogMetadataVersionView&);
// A definition is immutable in this slice: a successor version of the same object is refused unless byte-identical.
bool CatalogTextDefinitionPreservesOrigin(const CatalogMetadataVersionView&,const CatalogMetadataVersionView&);
// Workspace admission (create): true for a row that is not a text definition; for one, its database matches.
bool CatalogTextDefinitionMatchesDatabase(const CatalogMetadataVersionView&,const Uuid&);
} // namespace scratchbird::core::catalog
