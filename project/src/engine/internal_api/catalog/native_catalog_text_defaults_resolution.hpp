// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_NATIVE_TEXT_DEFAULTS (text-defaults slice 1, owner decisions 2026-12-02 Q1 a). Resolves the database's TEXT
// DEFAULT of an opened database from its captured catalog: the database record V3 `text_defaults` and the two name-less
// definition rows it cites (subtypes text_charset_definition / text_collation_definition, relation role 1). The open reads
// them ONCE here; the engine's native resource reader answers from the result (no second open, no lock: MGA, reads are
// snapshots). A file with NO text row at all and a database record without `text_defaults` is "not yet bound" (created
// before text defaults existed): an accepted state, reported as bound=false, never an error; text then stays refused.
// Every other inconsistency refuses the open with its own cause (owner Q193: one distinct code per cause).
#include "native_catalog_cohort_capture.hpp"
#include "native_served_database_facts.hpp"
#include "catalog_bootstrap_policy.hpp"
#include "catalog_database_record_codec.hpp"
#include "catalog_text_definitions.hpp"
#include <algorithm>
#include <optional>

namespace scratchbird::engine::internal_api {
enum class NativeTextDefaultsError {
  none,source_required,database_record_missing,database_record_invalid,rows_without_defaults,charset_missing,
  collation_missing,charset_wrong_subtype,collation_wrong_subtype,row_invalid,ambiguous,wrong_database,
  origin_not_committed,parent_mismatch,epoch_mismatch,source_missing,source_mismatch
};
inline const char* NativeTextDefaultsErrorName(NativeTextDefaultsError e) noexcept {
  using E=NativeTextDefaultsError;
  switch(e){
    case E::none:return "none";case E::source_required:return "source_required";
    case E::database_record_missing:return "database_record_missing";case E::database_record_invalid:return "database_record_invalid";
    case E::rows_without_defaults:return "rows_without_defaults";case E::charset_missing:return "charset_missing";
    case E::collation_missing:return "collation_missing";case E::charset_wrong_subtype:return "charset_wrong_subtype";
    case E::collation_wrong_subtype:return "collation_wrong_subtype";case E::row_invalid:return "row_invalid";
    case E::ambiguous:return "ambiguous";case E::wrong_database:return "wrong_database";
    case E::origin_not_committed:return "origin_not_committed";case E::parent_mismatch:return "parent_mismatch";
    case E::epoch_mismatch:return "epoch_mismatch";case E::source_missing:return "source_missing";
    case E::source_mismatch:return "source_mismatch";
  }
  return "unknown";
}
struct NativeTextDefaultsResolution {
  NativeTextDefaultsError error=NativeTextDefaultsError::source_required;
  core::platform::Uuid object_uuid,referenced_uuid;
  NativeServedTextDefaults defaults;  // defaults.bound=false: not yet bound
  bool ok()const noexcept{return error==NativeTextDefaultsError::none;}
};
inline NativeTextDefaultsResolution ResolveNativeTextDefaults(const storage::database::NativeCatalogCapture& capture) noexcept {
  namespace c=core::catalog;namespace mga=transaction::mga;using E=NativeTextDefaultsError;
  using core::platform::Uuid;using core::platform::u64;
  const auto fail=[&](E error,Uuid object={},Uuid reference={}){
    NativeTextDefaultsResolution r;r.error=error;r.object_uuid=object;r.referenced_uuid=reference;return r;};
  if(!capture.ok()||!capture.inventory()||!capture.source())return fail(E::source_required);
  try {
    const auto database=capture.source()->database_uuid;
    const auto inventory=capture.inventory()->inventory;
    const auto committed=[&](const c::TypedUuid& origin_uuid,u64 origin_local){
      const auto at=std::lower_bound(inventory.entries.begin(),inventory.entries.end(),origin_local,
          [](const auto& entry,u64 n){return entry.identity.local_id.value<n;});
      return at!=inventory.entries.end()&&at->identity.local_id.value==origin_local&&
          at->identity.transaction_uuid.value==origin_uuid.value&&
          at->identity.scope==mga::TransactionScope::local_node&&mga::HasCommittedInventoryOutcome(*at);
    };
    // The database record (the one live, unprovisional row of kind database keyed by the database UUID).
    std::optional<c::CatalogDatabaseRecord> record;
    for(const auto& captured:capture.rows()){
      const auto& m=captured.row.metadata;
      if(captured.row.provisional||m.record.header.deleted||m.record.header.kind!=c::CatalogRecordKind::database||
          m.record.header.object_uuid.value!=database)continue;
      const auto decoded=c::DecodeCatalogDatabaseRecord(m.record.payload);
      if(!decoded.ok())return fail(E::database_record_invalid,database);
      if(record)return fail(E::database_record_invalid,database);
      record=*decoded.record;
    }
    if(!record)return fail(E::database_record_missing,database);
    // Every definition row of the capture, any object (a row citing a missing object is not silently a different one).
    std::size_t charset_rows=0,collation_rows=0;
    for(const auto& captured:capture.rows()){
      const auto& m=captured.row.metadata;
      if(m.record.header.deleted)continue;
      if(m.object_subtype==c::CatalogObjectSubtype::text_charset_definition)++charset_rows;
      else if(m.object_subtype==c::CatalogObjectSubtype::text_collation_definition)++collation_rows;
    }
    NativeTextDefaultsResolution out;
    if(!record->text_defaults) {
      if(charset_rows||collation_rows)return fail(E::rows_without_defaults);
      out.error=E::none;out.defaults.bound=false;return out;
    }
    const auto& defaults=*record->text_defaults;
    // The object a default cites: its live rows, by object UUID, whatever their subtype.
    struct Found {const c::CatalogMetadataVersionView* metadata=nullptr;unsigned role=0;std::size_t count=0;bool provisional=false;
                  bool named=false;};
    const auto find=[&](const Uuid& object){
      Found f;
      for(const auto& captured:capture.rows()){
        const auto& m=captured.row.metadata;
        if(m.record.header.deleted||m.record.header.object_uuid.value!=object)continue;
        if(m.record.header.kind==c::CatalogRecordKind::localized_name)continue;
        ++f.count;f.metadata=&m;f.role=captured.role;f.provisional=captured.row.provisional;f.named=captured.row.name_payload.has_value();
      }
      return f;
    };
    const auto charset=find(defaults.charset_uuid.value),collation=find(defaults.collation_uuid.value);
    if(!charset.count)return fail(E::charset_missing,defaults.charset_uuid.value);
    if(!collation.count)return fail(E::collation_missing,defaults.collation_uuid.value);
    if(charset.count!=1)return fail(E::ambiguous,defaults.charset_uuid.value);
    if(collation.count!=1)return fail(E::ambiguous,defaults.collation_uuid.value);
    if(charset.metadata->object_subtype!=c::CatalogObjectSubtype::text_charset_definition||
        charset.metadata->record.header.kind!=c::CatalogRecordKind::charset)
      return fail(E::charset_wrong_subtype,defaults.charset_uuid.value);
    if(collation.metadata->object_subtype!=c::CatalogObjectSubtype::text_collation_definition||
        collation.metadata->record.header.kind!=c::CatalogRecordKind::collation)
      return fail(E::collation_wrong_subtype,defaults.collation_uuid.value);
    if(charset_rows!=1||collation_rows!=1)return fail(E::ambiguous);
    if(charset.role!=1||collation.role!=1||charset.provisional||collation.provisional||charset.named||collation.named||
        !c::CatalogTextDefinitionMatchesMetadata(*charset.metadata)||
        !c::CatalogTextDefinitionMatchesMetadata(*collation.metadata))
      return fail(E::row_invalid,defaults.charset_uuid.value,defaults.collation_uuid.value);
    const auto cs=c::DecodeCatalogTextCharsetDefinition(charset.metadata->record.payload);
    const auto co=c::DecodeCatalogTextCollationDefinition(collation.metadata->record.payload);
    if(!cs.ok())return fail(E::row_invalid,defaults.charset_uuid.value);
    if(!co.ok())return fail(E::row_invalid,defaults.collation_uuid.value);
    if(cs.record->database_uuid!=database)return fail(E::wrong_database,defaults.charset_uuid.value,cs.record->database_uuid);
    if(co.record->database_uuid!=database)return fail(E::wrong_database,defaults.collation_uuid.value,co.record->database_uuid);
    if(!committed(cs.record->origin_transaction_uuid,cs.record->origin_local_transaction_id))
      return fail(E::origin_not_committed,defaults.charset_uuid.value);
    if(!committed(co.record->origin_transaction_uuid,co.record->origin_local_transaction_id))
      return fail(E::origin_not_committed,defaults.collation_uuid.value);
    if(co.record->charset_uuid!=defaults.charset_uuid.value)
      return fail(E::parent_mismatch,defaults.collation_uuid.value,co.record->charset_uuid);
    if(cs.record->resource_epoch!=defaults.resource_activation_epoch||co.record->resource_epoch!=defaults.resource_activation_epoch||
        cs.record->family_epoch!=defaults.charset_family_epoch||co.record->family_epoch!=defaults.collation_family_epoch)
      return fail(E::epoch_mismatch,defaults.charset_uuid.value,defaults.collation_uuid.value);
    // The source object: a creation-policy default names the policy pack row and its generation.
    if(defaults.source==c::CatalogDatabaseTextDefaultSource::creation_policy) {
      const auto source=find(defaults.source_object_uuid.value);
      if(!source.count)return fail(E::source_missing,defaults.source_object_uuid.value);
      if(source.count!=1||source.metadata->object_subtype!=c::CatalogObjectSubtype::bootstrap_policy_pack)
        return fail(E::source_mismatch,defaults.source_object_uuid.value);
      const auto pack=c::DecodeCatalogBootstrapPolicyPack(source.metadata->record.payload);
      if(!pack.ok()||pack.record->generation!=defaults.source_generation)
        return fail(E::source_mismatch,defaults.source_object_uuid.value);
    }
    auto& d=out.defaults;
    d.bound=true;d.charset_uuid=defaults.charset_uuid.value;d.collation_uuid=defaults.collation_uuid.value;
    d.min_bytes=cs.record->min_bytes;d.max_bytes=cs.record->max_bytes;d.variable_width=cs.record->variable_width;
    d.encoding_class=static_cast<std::uint8_t>(cs.record->encoding);d.charset_default_collation_uuid=cs.record->default_collation_uuid;
    d.charset_resource_epoch=cs.record->resource_epoch;d.charset_family_epoch=cs.record->family_epoch;
    d.collation_parent_charset_uuid=co.record->charset_uuid;d.comparison_profile=static_cast<u64>(co.record->comparison_profile);
    d.default_for_charset=co.record->default_for_charset;d.case_insensitive=co.record->case_insensitive;
    d.accent_insensitive=co.record->accent_insensitive;d.collation_resource_epoch=co.record->resource_epoch;
    d.collation_family_epoch=co.record->family_epoch;d.resource_activation_epoch=defaults.resource_activation_epoch;
    d.source=static_cast<std::uint8_t>(defaults.source);d.source_object_uuid=defaults.source_object_uuid.value;
    d.source_generation=defaults.source_generation;
    out.error=E::none;return out;
  } catch(...) {return fail(E::source_required);}
}
} // namespace scratchbird::engine::internal_api
