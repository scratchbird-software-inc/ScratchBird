// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_NATIVE_TEXT_DEFAULTS (text-defaults slice 1, owner decisions 2026-12-02 Q2 / Q9). The NATIVE text resource
// reader: answers the resolved text resource pair (charset + collation UUIDs and their name-less attributes: bytes per
// character, the collation's parent charset, the ordering identity) for a SERVED NATIVE context from the facts the open
// already captured (NativeServedDatabaseFacts::text_defaults). It never opens the file (no second open, no data-owner lock
// conflict), never calls the legacy OpenEngineResourceCatalog/OpenDatabaseFile, takes no lock (MGA: reads are snapshots) and
// costs O(1) per call. It compares UUIDs only: no name is read, compared or rendered here (names are parser data).
// First-cut precedence (SelectEngineTextResourcePairV1): bound profile > (session override: omitted in the first cut, the
// caller passes none) > schema default (no native storage for it exists: the level is skipped, the caller supplies none) >
// database default (the captured text_defaults). The parser carries and sends NO charset.
#include "catalog/name_resolution_api.hpp"
#include "catalog/text_resource_selection.hpp"
#include <optional>

namespace scratchbird::engine::internal_api {
// True when the context belongs to a served native database (it carries the open's facts).
bool IsNativeTextResourceContext(const EngineRequestContext& context) noexcept;
// The database-default selectors (level 4) of a native context: nullopt when the database is not bound for text (created
// without text defaults) or the context is not native. Never a guess, never UTF-8 by name.
std::optional<EngineTextResourceSelectorsV1> NativeDatabaseTextDefaultSelectors(const EngineRequestContext& context);
// The resolved pair for a native context, from the captured defaults only: `charset` must be the database default charset,
// `collation` (nil: the charset's registered default) the database default collation, else the identity is not found
// (this slice captures exactly the default pair). A context of another database is refused.
EngineTextResourcePairLookupResult LookupNativeTextResourcePair(
    const EngineRequestContext& context, const EngineUuid& charset_uuid, const EngineUuid& collation_uuid);
// Q9: the charset a collation belongs to (the collation's PARENT charset), for the character descriptor builder's consumers.
// nullopt: not native, not bound, another database, or not the captured collation.
std::optional<EngineUuid> NativeCharsetOfCollation(const EngineRequestContext& context, const EngineUuid& collation_uuid);
// Q9: completes a CHARACTER descriptor the character descriptor builder produced (it sets collation_uuid but has no charset
// input and RelationalTypeDescriptor has no charset field, and its encoded bytes are pinned): sets descriptor->charset_uuid from the
// collation's parent charset. encoded_descriptor and every other member are left exactly as they were. False (descriptor untouched):
// not native, not bound, another database, or the collation is not the captured one.
bool CompleteNativeCharacterDescriptorCharsetV1(const EngineRequestContext& context, EngineDescriptor* descriptor);
// The first-cut precedence for a native context: `bound_profile` (when the caller has one) first, then the database default.
EngineTextResourceSelectionResultV1 ResolveNativeTextResourcePairV1(
    const EngineRequestContext& context, const std::optional<EngineTextResourceSelectorsV1>& bound_profile = std::nullopt);
}  // namespace scratchbird::engine::internal_api
