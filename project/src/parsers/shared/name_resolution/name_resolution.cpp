// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_PARSER_NAME_RESOLUTION (Part B step S1). See the header for
// the rules and the engine source each one mirrors.

#include "name_resolution/name_resolution.hpp"

#include <algorithm>
#include <tuple>

namespace scratchbird::parsers::name_resolution {

namespace {

class SbsqlFold final : public NameFoldRule {
 public:
  std::string_view Label() const noexcept override { return "sbsql_v3"; }
  std::string Key(std::string_view spelling, bool quoted) const override {
    return SbsqlIdentifierKey(spelling, quoted);
  }
};

bool EqualsAsciiNoCase(std::string_view left, std::string_view right) {
  if (left.size() != right.size()) return false;
  for (std::size_t i = 0; i < left.size(); ++i) {
    char a = left[i];
    char b = right[i];
    if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
    if (a != b) return false;
  }
  return true;
}

void PushUnique(std::vector<Uuid16>* list, const Uuid16& value) {
  if (std::find(list->begin(), list->end(), value) == list->end()) list->push_back(value);
}

}  // namespace

const NameFoldRule& SbsqlNameFoldRule() noexcept {
  static const SbsqlFold rule;
  return rule;
}

// Mirrors server/ipc_server.cpp PsNameSplitPresentedName, line for line.
std::optional<std::vector<NameComponent>> SplitPresentedName(std::string_view presented_name,
                                                             bool request_quoted) {
  std::vector<NameComponent> parts;
  NameComponent current;
  bool in_quote = false;
  bool saw_quote = false;
  for (std::size_t i = 0; i < presented_name.size(); ++i) {
    const char ch = presented_name[i];
    if (ch == '"') {
      if (in_quote && i + 1 < presented_name.size() && presented_name[i + 1] == '"') {
        current.spelling.push_back('"');
        ++i;
        continue;
      }
      in_quote = !in_quote;
      saw_quote = true;
      current.quoted = true;
      continue;
    }
    if (ch == '.' && !in_quote) {
      if (current.spelling.empty()) return std::nullopt;
      current.quoted = current.quoted || request_quoted;
      parts.push_back(std::move(current));
      current = {};
      saw_quote = false;
      continue;
    }
    current.spelling.push_back(ch);
  }
  if (in_quote || current.spelling.empty()) return std::nullopt;
  current.quoted = current.quoted || request_quoted || saw_quote;
  parts.push_back(std::move(current));
  return parts;
}

std::string RenderPresentedName(const std::vector<NameComponent>& components) {
  std::string out;
  for (const auto& component : components) {
    if (!out.empty()) out.push_back('.');
    if (!component.quoted) {
      out.append(component.spelling);
      continue;
    }
    out.push_back('"');
    for (const char ch : component.spelling) {
      if (ch == '"') out.push_back('"');
      out.push_back(ch);
    }
    out.push_back('"');
  }
  return out;
}

PreparedWireName PrepareWireName(const NameFoldRule& rule, std::string_view presented_name, bool quoted,
                                 std::string_view object_class) {
  PreparedWireName prepared;
  prepared.presented_name = std::string(presented_name);
  prepared.quoted = quoted;
  prepared.original = std::string(presented_name);
  if (EqualsAsciiNoCase(object_class, "charset") || EqualsAsciiNoCase(object_class, "collation")) return prepared;
  auto components = SplitPresentedName(presented_name, quoted);
  if (!components) return prepared;
  for (auto& component : *components) component.spelling = rule.Key(component.spelling, component.quoted);
  prepared.presented_name = RenderPresentedName(*components);
  prepared.rewritten = prepared.presented_name != prepared.original;
  return prepared;
}

PreparedWireName PrepareSbsqlWireName(std::string_view presented_name, bool quoted, std::string_view object_class) {
  return PrepareWireName(SbsqlNameFoldRule(), presented_name, quoted, object_class);
}

std::string OwnLane(const NameFoldRule& rule, const NameEntry& entry) {
  return rule.Key(entry.raw_text, entry.was_quoted);
}

bool NamesCollide(const NameFoldRule& rule, const NameEntry& a, const NameEntry& b) {
  return OwnLane(rule, a) == OwnLane(rule, b);
}

const std::vector<NameEntry>& NameListCache::Page(const Uuid16& scope, const std::string& language) {
  const auto key = std::make_pair(scope, language);
  auto found = pages_.find(key);
  if (found == pages_.end()) {
    ++source_reads_;
    found = pages_.emplace(key, source_->List(scope, language)).first;
  }
  return found->second;
}

void NameListCache::ObserveGeneration(std::uint64_t generation) {
  if (generation_ && *generation_ != generation) pages_.clear();
  generation_ = generation;
}

std::vector<std::string> LanguageCandidates(const ResolutionContext& context) {
  const std::string default_language = context.default_language.empty() ? "en" : context.default_language;
  const std::string session_language = context.session_language.empty() ? default_language : context.session_language;
  std::vector<std::string> languages;
  for (const auto* value : {&session_language, &default_language}) {
    if (!value->empty() && std::find(languages.begin(), languages.end(), *value) == languages.end())
      languages.push_back(*value);
  }
  if (std::find(languages.begin(), languages.end(), "und") == languages.end()) languages.push_back("und");
  return languages;
}

std::vector<Uuid16> ScopeCandidates(const ResolutionContext& context) {
  std::vector<Uuid16> scopes;
  PushUnique(&scopes, context.target_schema);
  PushUnique(&scopes, context.current_schema);
  for (const auto& scope : context.search_path) PushUnique(&scopes, scope);
  PushUnique(&scopes, context.default_root);
  PushUnique(&scopes, Uuid16{});
  return scopes;
}

ResolveOutcome Resolve(const NameFoldRule& rule, NameListCache& names, const ResolutionContext& context,
                       const ResolveRequest& request) {
  ResolveOutcome outcome;
  if (request.path.empty() || request.path.back().spelling.empty()) {
    outcome.status = ResolveStatus::invalid_request;
    return outcome;
  }
  const auto languages = LanguageCandidates(context);
  for (const auto& step : request.path) outcome.keys.push_back(rule.Key(step.spelling, step.quoted));

  std::vector<Uuid16> scopes = ScopeCandidates(context);
  bool steps_unique = true;
  // The qualifier steps: schema entries of the current scopes, per language.
  for (std::size_t i = 0; i + 1 < request.path.size(); ++i) {
    if (request.path[i].spelling.empty()) return outcome;  // not_found
    std::vector<Uuid16> next;
    std::optional<NameEntry> step_entry;
    for (const auto& language : languages) {
      // SB_PARSER_QUOTED_FIRST (owner Q177 / Q183, applied in the parser 2026-12-17): the names stored QUOTED are
      // evaluated first; when any of them matches, the names stored unquoted that would also match are blocked.
      std::vector<Uuid16> quoted_next;
      std::optional<NameEntry> quoted_entry;
      for (const auto& scope : scopes) {
        for (const auto& entry : names.Page(scope, language)) {
          if (entry.object_class != "schema") continue;
          if (OwnLane(rule, entry) != outcome.keys[i]) continue;
          if (!IsNil(entry.object)) {
            PushUnique(&next, entry.object);
            if (!step_entry) step_entry = entry;
            if (entry.was_quoted) {
              PushUnique(&quoted_next, entry.object);
              if (!quoted_entry) quoted_entry = entry;
            }
          }
        }
      }
      if (!quoted_next.empty()) {
        next = std::move(quoted_next);
        step_entry = quoted_entry;
      }
      if (!next.empty()) break;
    }
    if (next.size() != 1) steps_unique = false;
    if (step_entry) outcome.steps.push_back(*step_entry);
    scopes = std::move(next);
    if (scopes.empty()) return outcome;  // not_found
  }

  // The leaf: per language, per scope; the first language with any match wins.
  // SB_PARSER_QUOTED_FIRST (owner Q177 / Q183, 2026-12-17): within that language the names stored quoted are evaluated
  // first and block the unquoted-stored names that match the same key (create-time conflicts already keep one
  // (scope, language) free of such pairs, so this decides only across search-path scopes). Several quoted matches of
  // different objects remain an ambiguity. OLD: every match counted alike (the same name in two scopes was ambiguous).
  const auto& leaf_key = outcome.keys.back();
  for (const auto& language : languages) {
    std::vector<Uuid16> quoted_objects;
    std::optional<NameEntry> quoted_entry;
    for (const auto& scope : scopes) {
      for (const auto& entry : names.Page(scope, language)) {
        if (request.accepts_class && !request.accepts_class(entry.object_class)) continue;
        if (OwnLane(rule, entry) != leaf_key) continue;
        if (std::find(outcome.objects.begin(), outcome.objects.end(), entry.object) == outcome.objects.end()) {
          if (outcome.objects.empty()) outcome.entry = entry;
          outcome.objects.push_back(entry.object);
        }
        if (entry.was_quoted && std::find(quoted_objects.begin(), quoted_objects.end(), entry.object) == quoted_objects.end()) {
          if (quoted_objects.empty()) quoted_entry = entry;
          quoted_objects.push_back(entry.object);
        }
      }
    }
    if (!quoted_objects.empty()) {
      outcome.objects = std::move(quoted_objects);
      outcome.entry = *quoted_entry;
    }
    if (!outcome.objects.empty()) {
      outcome.status = outcome.objects.size() == 1 ? ResolveStatus::found : ResolveStatus::ambiguous;
      outcome.steps.push_back(outcome.entry);
      outcome.steps_unique = steps_unique && outcome.objects.size() == 1;
      return outcome;
    }
  }
  return outcome;  // not_found
}

std::optional<std::string> StoredPresentedName(const ResolveOutcome& outcome) {
  if (outcome.status != ResolveStatus::found || !outcome.steps_unique || outcome.steps.empty()) return std::nullopt;
  // SB_ENGINE_NAME_BYTES_EXACT (owner 2026-12-17): the engine compares the bytes it receives exactly and folds nothing, so
  // every stored spelling is sent QUOTED (quoting only protects the bytes through the dotted text; it is not the stored
  // quoted datum). A bare component would be upper-folded by the wire preparation (PrepareSbsqlWireName) and miss a
  // camelCase name. "" cannot be carried (the splitter refuses an empty component).
  // OLD: an unquoted-stored step was sent bare (the engine folded it to its own lane), and one holding a dot or a quote,
  // or empty, could not be carried.
  std::vector<NameComponent> components;
  for (const auto& step : outcome.steps) {
    if (step.raw_text.empty()) return std::nullopt;
    components.push_back({step.raw_text, true});
  }
  return RenderPresentedName(components);
}

CreateConflictOutcome FindCreateConflict(const NameFoldRule& rule, NameListCache& names, const Uuid16& scope,
                                         const std::string& language, const NameComponent& name,
                                         const ListedNameSource* source) {
  CreateConflictOutcome out;
  if (name.spelling.empty() && !name.quoted) {  // an empty unquoted spelling is no SQL identifier
    out.status = CreateConflictStatus::invalid_request;
    return out;
  }
  const auto key = rule.Key(name.spelling, name.quoted);
  const auto& page = names.Page(scope, language);
  if (source && source->failed()) {  // a refused page is not "no names": the create must not proceed on it
    out.status = CreateConflictStatus::unavailable;
    return out;
  }
  for (const auto& entry : page) {
    if (OwnLane(rule, entry) != key) continue;
    out.status = CreateConflictStatus::conflict;
    out.existing = entry;
    return out;
  }
  out.status = CreateConflictStatus::none;
  return out;
}

namespace {
// SB_PARSER_PLANNED_CREATE_NAMES: a language UUID as the page key (the planned names carry UUIDs, not tags).
std::string PlannedLanguageKey(const Uuid16& id) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  for (const auto byte : id) {
    out.push_back(kHex[byte >> 4]);
    out.push_back(kHex[byte & 15]);
  }
  return out;
}
const char* PlannedOriginToken(PlannedNameOrigin origin) {
  switch (origin) {
    case PlannedNameOrigin::database_name: return "DATABASE_NAME";
    case PlannedNameOrigin::bootstrap_principal_name: return "BOOTSTRAP_PRINCIPAL_NAME";
    case PlannedNameOrigin::service_principal_name: return "SERVICE_PRINCIPAL_NAME";
    case PlannedNameOrigin::reserved_service_principal_name: return "RESERVED_NAME";  // SB_CREATE_RESERVED_ROOT_NAME
    case PlannedNameOrigin::built_in: break;
  }
  return "BUILT_IN_NAME";
}
// The planned vector as a name source: one (scope, language) page of it, without the asking name's own object (two
// names of one object never conflict), and, when `callers_only`, with the caller's names only.
// SB_CREATE_RESERVED_ROOT_NAME (owner 2026-12-19, C = 1): a reserved name is listed only when the asking name is the service
// principal's (`with_reserved`), and never in the caller-only pass. (Was: no reserved entries.)
class PlannedNameSource final : public NameSource {
 public:
  PlannedNameSource(const std::vector<PlannedCreateName>& planned, const Uuid16& own_object, bool callers_only,
                    bool with_reserved = false)
      : planned_(&planned), own_object_(own_object), callers_only_(callers_only), with_reserved_(with_reserved) {}
  std::vector<NameEntry> List(const Uuid16& scope, std::string_view language) override {
    std::vector<NameEntry> out;
    for (const auto& p : *planned_) {
      if (p.scope != scope || p.object == own_object_ || PlannedLanguageKey(p.language) != language) continue;
      if (callers_only_ && p.origin == PlannedNameOrigin::built_in) continue;
      if (p.origin == PlannedNameOrigin::reserved_service_principal_name && (callers_only_ || !with_reserved_)) continue;
      out.push_back(NameEntry{p.scope, p.object, std::string(language), std::to_string(p.object_kind), p.name, p.was_quoted});
    }
    return out;
  }

 private:
  const std::vector<PlannedCreateName>* planned_;
  Uuid16 own_object_;
  bool callers_only_;
  bool with_reserved_;
};
}  // namespace

CreateNamesCheckOutcome CheckPlannedCreateNames(const NameFoldRule& rule, const std::vector<PlannedCreateName>& planned) {
  CreateNamesCheckOutcome out;
  if (planned.empty()) return out;  // invalid_request: the engine always plans names; none is no answer
  const auto conflict = [&](std::size_t a, std::size_t b, std::string code) {
    out.status = CreateNamesCheckStatus::conflict;
    out.code = std::move(code);
    out.name = a;
    out.other = b;
    out.fields = {{"name_origin", PlannedOriginToken(planned[a].origin)},
                  {"other_origin", PlannedOriginToken(planned[b].origin)},
                  {"other_object_kind", std::to_string(planned[b].object_kind)},
                  {"scope_uuid", PlannedLanguageKey(planned[a].scope)},
                  {"language_uuid", PlannedLanguageKey(planned[a].language)}};
    return out;
  };
  const auto index_of = [&](const NameEntry& entry, std::size_t from) {
    for (std::size_t i = 0; i < planned.size(); ++i)
      if (i != from && planned[i].object == entry.object && planned[i].scope == entry.scope && planned[i].name == entry.raw_text &&
          planned[i].was_quoted == entry.was_quoted)
        return i;
    return planned.size();
  };
  // The caller's names, in the order the principal pair was always reported (bootstrap, service, then the database), each
  // first against the caller's other names, then against every planned name.
  for (const auto origin : {PlannedNameOrigin::bootstrap_principal_name, PlannedNameOrigin::service_principal_name,
                            PlannedNameOrigin::database_name}) {
    for (std::size_t i = 0; i < planned.size(); ++i) {
      const auto& mine = planned[i];
      if (mine.origin != origin) continue;
      for (const bool callers_only : {true, false}) {
        PlannedNameSource source(planned, mine.object, callers_only, origin == PlannedNameOrigin::service_principal_name);
        NameListCache cache(source);
        const auto language = PlannedLanguageKey(mine.language);
        std::optional<NameEntry> found;
        if (mine.name.empty() && !mine.was_quoted) {
          // "" is a valid name (data, owner Part B S6) but no SQL identifier (FindCreateConflict: invalid_request): under
          // any rule it is the same name only as another "".
          for (const auto& entry : cache.Page(mine.scope, language))
            if (OwnLane(rule, entry) == rule.Key(mine.name, mine.was_quoted)) { found = entry; break; }
        } else {
          const auto outcome = FindCreateConflict(rule, cache, mine.scope, language, NameComponent{mine.name, mine.was_quoted});
          if (outcome.status == CreateConflictStatus::conflict) found = outcome.existing;
          else if (outcome.status != CreateConflictStatus::none) return out;  // invalid_request
        }
        if (!found) continue;
        const auto other = index_of(*found, i);
        if (other == planned.size()) return out;
        // One code per cause (owner Q193): a built-in other name is named by its kind (the engine's u16 record kind: 2
        // filespace, 3 schema, 60 user account -- a built-in one is an agent principal --, 61 group, 62 role), as the
        // engine's create refusal distinguished group, role and agent principal before 2026-12-18.
        const char* other_token = PlannedOriginToken(planned[other].origin);
        if (planned[other].origin == PlannedNameOrigin::built_in) {
          switch (planned[other].object_kind) {
            case 2: other_token = "FILESPACE_NAME"; break;
            case 3: other_token = "SCHEMA_NAME"; break;
            case 60: other_token = "AGENT_PRINCIPAL_NAME"; break;
            case 61: other_token = "GROUP_NAME"; break;
            case 62: other_token = "ROLE_NAME"; break;
            default: break;  // BUILT_IN_NAME
          }
        }
        return conflict(i, other, std::string("SBSQL.CREATE.") + PlannedOriginToken(origin) + "_IS_" + other_token);
      }
    }
  }
  // The pack's and the engine's own names, against each other, per (scope, language) under the same rule (owner Q184).
  std::map<std::tuple<Uuid16, Uuid16, std::string>, std::size_t> seen;
  for (std::size_t i = 0; i < planned.size(); ++i) {
    const auto& p = planned[i];
    if (p.origin != PlannedNameOrigin::built_in) continue;
    const NameEntry entry{p.scope, p.object, {}, {}, p.name, p.was_quoted};
    const auto [at, inserted] = seen.emplace(std::make_tuple(p.scope, p.language, OwnLane(rule, entry)), i);
    if (!inserted && planned[at->second].object != p.object)
      return conflict(i, at->second, "SBSQL.CREATE.BUILT_IN_NAMES_COLLIDE");
  }
  out.status = CreateNamesCheckStatus::none;
  return out;
}

bool ListedNameSource::Probe(const Uuid16& scope, std::string_view language, std::uint64_t* digest) {
  const auto language_uuid = language_of_tag_ ? language_of_tag_(language) : std::nullopt;
  if (!language_uuid) return false;
  ++pages_fetched_;
  const auto page = fetch_(scope, *language_uuid, std::string(), 1);
  if (!page.ok) return false;
  last_digest_ = page.names_digest;
  *digest = page.names_digest;
  return true;
}

std::vector<NameEntry> ListedNameSource::List(const Uuid16& scope, std::string_view language) {
  std::vector<NameEntry> out;
  if (IsNil(scope)) return out;  // the nil scope (ScopeCandidates ends with it, as the engine's does) holds no names: nobody is asked
  const auto language_uuid = language_of_tag_ ? language_of_tag_(language) : std::nullopt;
  if (!language_uuid) return out;  // a language with no constant has no names
  std::string continuation;
  for (;;) {
    ++pages_fetched_;
    const auto page = fetch_(scope, *language_uuid, continuation, page_entries_);
    if (!page.ok) {
      failed_ = true;
      refusal_code_ = page.refusal_code;
      return {};
    }
    last_digest_ = page.names_digest;
    for (const auto& listed : page.entries) {
      if (listed.is_fallback) continue;
      out.push_back({scope, listed.object, std::string(language), class_of_kind_ ? class_of_kind_(listed.object_kind) : std::string(),
                     listed.name, listed.was_quoted});
    }
    if (!page.more) break;
    continuation = page.next_continuation;
  }
  return out;
}

}  // namespace scratchbird::parsers::name_resolution
