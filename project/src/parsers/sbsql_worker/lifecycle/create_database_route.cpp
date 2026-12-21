// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
// SEARCH_KEY: SB_CREATE_TWO_PATHS / SB_CREATE_DATABASE_TEXT (owner 2026-12-20). See create_database_route.hpp.
#include "lifecycle/create_database_route.hpp"

#include "name_resolution/name_resolution.hpp"
#include "create_config/create_database_config.hpp"
#include "local_password_verifier.hpp"
#include "../../../core/catalog/catalog_language.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <filesystem>
#include <optional>

namespace scratchbird::parser::sbsql {
namespace {

void Refuse(MessageVectorSet* messages, const std::string& code, std::string message, std::string detail = {}) {
  std::vector<Field> fields;
  if (!detail.empty()) fields.push_back({"detail", std::move(detail)});
  messages->diagnostics.push_back(MakeDiagnostic(code, "ERROR", std::move(message), "sbp_sbsql.create_database", std::move(fields)));
}

void Scrub(std::string* secret) {
  std::fill(secret->begin(), secret->end(), '\0');
  secret->clear();
}

}  // namespace

DetachedCreateDatabaseOutcome RunPlannedCreate(const DetachedCreateDatabaseSpec& spec, const CreatePlanTransport& plan,
                                               const CreateWriteTransport& create) {
  namespace nr = scratchbird::parsers::name_resolution;
  DetachedCreateDatabaseOutcome out;
  // 1. The planned names (data; no file).
  auto planned = plan(spec);
  if (!planned.ok) {
    out.code = planned.code.empty() ? std::string("SBSQL.CREATE.PLAN_FAILED") : planned.code;
    out.messages = std::move(planned.messages);
    if (out.messages.diagnostics.empty()) Refuse(&out.messages, out.code, "database create refused by the engine's plan");
    return out;
  }
  // 2. The SBsql rule over them.
  std::vector<nr::PlannedCreateName> names;
  names.reserve(planned.names.size());
  for (const auto& e : planned.names) {
    nr::PlannedCreateName n;
    n.object = e.object;
    n.scope = e.scope;
    n.language = e.language;
    n.object_kind = e.object_kind;
    n.name = e.name;
    n.was_quoted = e.was_quoted;
    n.origin = static_cast<nr::PlannedNameOrigin>(e.origin);
    names.push_back(std::move(n));
  }
  const auto check = nr::CheckPlannedCreateNames(nr::SbsqlNameFoldRule(), names);
  if (check.status != nr::CreateNamesCheckStatus::none) {
    out.code = check.status == nr::CreateNamesCheckStatus::conflict ? check.code : std::string("SBSQL.CREATE.NAMES_CHECK_INVALID");
    std::vector<Field> fields;
    for (const auto& [key, value] : check.fields) fields.push_back({key, value});
    out.messages.diagnostics.push_back(MakeDiagnostic(out.code, "ERROR", "database create refused by the SBsql name rule",
                                                      "sbp_sbsql.create_database", std::move(fields)));
    return out;
  }
  // 3. The create: the server (or, on P1, this process's engine) writes and closes the file and returns.
  out.sent = true;
  auto made = create(spec);
  if (!made.ok) {
    out.code = made.code.empty() ? std::string("DATABASE.CREATE_FAILED") : made.code;
    out.messages = std::move(made.messages);
    if (out.messages.diagnostics.empty()) Refuse(&out.messages, out.code, "database create refused");
    return out;
  }
  out.ok = true;
  out.database_uuid = made.database_uuid;
  out.path = made.path;
  return out;
}

ipc::create_detached::Request ToCreateWireRequest(const DetachedCreateDatabaseSpec& spec) {
  ipc::create_detached::Request r;
  r.target_path = spec.target_path;
  r.database_name = spec.database_name;
  r.database_language = spec.database_language;
  r.page_size_bytes = spec.page_size_bytes;
  r.total_pages = spec.total_pages;
  r.bootstrap_principal_name = spec.bootstrap_principal_name;
  r.bootstrap_credential_fingerprint = spec.bootstrap_credential_fingerprint;
  r.internal_service_principal_name = spec.internal_service_principal_name;
  return r;
}

// ---- CREATE DATABASE text ---------------------------------------------------------------------------------------------------
namespace {
struct Token {
  enum Kind { word, string, number, equals, semicolon, end, bad } kind = end;
  std::string text;  // word: upper-cased; string: the literal's value; number: the digits
};
class Lexer {
 public:
  explicit Lexer(std::string_view s) : s_(s) {}
  Token Next() {
    while (at_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[at_]))) ++at_;
    Token t;
    if (at_ >= s_.size()) return t;
    const char c = s_[at_];
    if (c == ';') {
      ++at_;
      t.kind = Token::semicolon;
      return t;
    }
    if (c == '=') {
      ++at_;
      t.kind = Token::equals;
      return t;
    }
    if (c == '\'') {
      ++at_;
      std::string value;
      for (;;) {
        if (at_ >= s_.size()) {
          Scrub(&value);
          t.kind = Token::bad;
          t.text = "unterminated_string";
          return t;
        }
        if (s_[at_] == '\'') {
          if (at_ + 1 < s_.size() && s_[at_ + 1] == '\'') {
            value.push_back('\'');
            at_ += 2;
            continue;
          }
          ++at_;
          break;
        }
        value.push_back(s_[at_++]);
      }
      t.kind = Token::string;
      t.text = std::move(value);
      return t;
    }
    if (std::isdigit(static_cast<unsigned char>(c))) {
      while (at_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[at_]))) t.text.push_back(s_[at_++]);
      t.kind = Token::number;
      return t;
    }
    if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
      while (at_ < s_.size() && (std::isalnum(static_cast<unsigned char>(s_[at_])) || s_[at_] == '_'))
        t.text.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(s_[at_++]))));
      t.kind = Token::word;
      return t;
    }
    t.kind = Token::bad;
    t.text = "unexpected_character";
    return t;
  }

 private:
  std::string_view s_;
  std::size_t at_ = 0;
};

std::optional<std::array<std::uint8_t, 16>> LanguageForTag(std::string_view tag) {
  for (const auto& language : scratchbird::core::catalog::kCatalogLanguages) {
    if (language.tag.size() != tag.size()) continue;
    bool same = true;
    for (std::size_t i = 0; i < tag.size() && same; ++i)
      same = std::tolower(static_cast<unsigned char>(tag[i])) == std::tolower(static_cast<unsigned char>(language.tag[i]));
    if (same) {
      std::array<std::uint8_t, 16> out{};
      std::copy(language.uuid.bytes.begin(), language.uuid.bytes.end(), out.begin());
      return out;
    }
  }
  return std::nullopt;
}
}  // namespace

bool IsCreateDatabaseText(std::string_view sql) {
  Lexer lexer(sql);
  const auto first = lexer.Next();
  if (first.kind != Token::word || first.text != "CREATE") return false;
  const auto second = lexer.Next();
  return second.kind == Token::word && second.text == "DATABASE";
}

CreateDatabaseText ParseCreateDatabaseText(std::string_view sql) {
  CreateDatabaseText out;
  std::string password;
  const auto fail = [&](std::string code, std::string detail) {
    Scrub(&password);
    Scrub(&out.spec.bootstrap_credential_fingerprint);
    out.ok = false;
    out.code = std::move(code);
    out.detail = std::move(detail);
    return out;
  };
  Lexer lexer(sql);
  auto t = lexer.Next();
  if (t.kind != Token::word || t.text != "CREATE") return fail("SBSQL.CREATE_DATABASE.SYNTAX", "create_expected");
  t = lexer.Next();
  if (t.kind != Token::word || t.text != "DATABASE") return fail("SBSQL.CREATE_DATABASE.SYNTAX", "database_expected");
  // SB_CREATE_DATABASE_CONFIG_FILE (owner 2026-12-20 ruling 4): the path literal may be omitted when a CONFIG clause supplies
  // [database] path. OLD: the path literal was always the next token.
  Lexer after_database = lexer;
  t = lexer.Next();
  if (t.kind == Token::bad) return fail("SBSQL.CREATE_DATABASE.SYNTAX", t.text);
  const auto is_clause_word = [](const std::string& w) {
    return w == "USER" || w == "PASSWORD" || w == "PAGE_SIZE" || w == "LENGTH" || w == "SERVICE" || w == "LANGUAGE" ||
           w == "CONFIG";
  };
  bool seen_path = false;
  if (t.kind == Token::word && is_clause_word(t.text)) {
    lexer = after_database;  // a clause, not a path: the clause loop reads it
  } else if (t.kind == Token::word) {
    return fail("SBSQL.CREATE_DATABASE.PATH_REQUIRED", "database_name_form_carries_no_file_path");
  } else if (t.kind != Token::string || t.text.empty()) {
    return fail("SBSQL.CREATE_DATABASE.PATH_REQUIRED", "path_string_literal_expected");
  } else {
    out.spec.target_path = t.text;
    seen_path = true;
  }
  bool seen_user = false, seen_password = false, seen_page_size = false, seen_length = false, seen_service = false, seen_language = false;
  bool seen_config = false;
  scratchbird::parsers::create_config::CreateDatabaseConfig conf;
  struct ScrubConf {
    scratchbird::parsers::create_config::CreateDatabaseConfig& c;
    ~ScrubConf() { c.ScrubPassword(); }
  } scrub_conf{conf};
  std::string language_tag = "en";
  out.spec.page_size_bytes = 16384;
  const auto number = [&](std::uint64_t* value) {
    auto n = lexer.Next();
    if (n.kind == Token::equals) n = lexer.Next();
    if (n.kind != Token::number) return false;
    const auto parsed = std::from_chars(n.text.data(), n.text.data() + n.text.size(), *value);
    return parsed.ec == std::errc{} && parsed.ptr == n.text.data() + n.text.size();
  };
  for (;;) {
    t = lexer.Next();
    if (t.kind == Token::end || t.kind == Token::semicolon) break;
    if (t.kind == Token::bad) return fail("SBSQL.CREATE_DATABASE.SYNTAX", t.text);
    if (t.kind != Token::word) return fail("SBSQL.CREATE_DATABASE.SYNTAX", "clause_keyword_expected");
    const auto clause = t.text;
    if (clause == "USER" || clause == "PASSWORD" || clause == "LANGUAGE") {
      bool* seen = clause == "USER" ? &seen_user : clause == "PASSWORD" ? &seen_password : &seen_language;
      if (*seen) return fail("SBSQL.CREATE_DATABASE.SYNTAX", "duplicate_clause_" + std::string(clause == "USER" ? "user" : clause == "PASSWORD" ? "password" : "language"));
      *seen = true;
      auto v = lexer.Next();
      if (v.kind != Token::string) {
        Scrub(&v.text);
        return fail("SBSQL.CREATE_DATABASE.SYNTAX", "string_literal_expected");
      }
      if (clause == "USER") out.spec.bootstrap_principal_name = std::move(v.text);
      else if (clause == "PASSWORD") password = std::move(v.text);
      else language_tag = std::move(v.text);
      continue;
    }
    if (clause == "CONFIG") {
      if (seen_config) return fail("SBSQL.CREATE_DATABASE.SYNTAX", "duplicate_clause_config");
      seen_config = true;
      auto v = lexer.Next();
      if (v.kind != Token::string || v.text.empty()) return fail("SBSQL.CREATE_DATABASE.SYNTAX", "string_literal_expected");
      auto loaded = scratchbird::parsers::create_config::LoadCreateDatabaseConfig(v.text);
      if (!loaded.ok) return fail(loaded.code, loaded.detail);
      // The packs are the server's (P2) or the embedded client's configuration (P1), never the statement's.
      if (loaded.config.policy_seed_pack_root || loaded.config.resource_seed_pack_root) {
        loaded.config.ScrubPassword();
        return fail("SBSQL.CREATE_CONFIG.KEY_NOT_APPLICABLE",
                    loaded.config.policy_seed_pack_root ? "packs.policy_seed_pack_root" : "packs.resource_seed_pack_root");
      }
      conf = std::move(loaded.config);
      continue;
    }
    if (clause == "SERVICE") {
      auto p = lexer.Next();
      if (p.kind != Token::word || p.text != "PRINCIPAL") return fail("SBSQL.CREATE_DATABASE.SYNTAX", "principal_expected");
      if (seen_service) return fail("SBSQL.CREATE_DATABASE.SYNTAX", "duplicate_clause_service_principal");
      seen_service = true;
      auto v = lexer.Next();
      if (v.kind != Token::string) return fail("SBSQL.CREATE_DATABASE.SYNTAX", "string_literal_expected");
      out.spec.internal_service_principal_name = std::move(v.text);
      continue;
    }
    if (clause == "PAGE_SIZE") {
      if (seen_page_size) return fail("SBSQL.CREATE_DATABASE.SYNTAX", "duplicate_clause_page_size");
      seen_page_size = true;
      std::uint64_t value = 0;
      if (!number(&value) || value == 0 || value > 0xffffffffull) return fail("SBSQL.CREATE_DATABASE.SYNTAX", "page_size_number_expected");
      out.spec.page_size_bytes = static_cast<std::uint32_t>(value);
      continue;
    }
    if (clause == "LENGTH") {
      if (seen_length) return fail("SBSQL.CREATE_DATABASE.SYNTAX", "duplicate_clause_length");
      seen_length = true;
      std::uint64_t value = 0;
      if (!number(&value) || value == 0) return fail("SBSQL.CREATE_DATABASE.SYNTAX", "length_number_expected");
      out.spec.total_pages = value;
      // the optional PAGE / PAGES word (Firebird's spelling)
      Lexer peek = lexer;
      const auto unit = peek.Next();
      if (unit.kind == Token::word && (unit.text == "PAGE" || unit.text == "PAGES")) lexer = peek;
      continue;
    }
    // The specification's options: refused, each with its token (never silently ignored).
    if (clause == "IF") return fail("SBSQL.CREATE_DATABASE.OPTION_NOT_SUPPORTED", "option_if_not_exists");
    if (clause == "OWNER") return fail("SBSQL.CREATE_DATABASE.OPTION_NOT_SUPPORTED", "option_owner");
    if (clause == "FILESPACE") return fail("SBSQL.CREATE_DATABASE.OPTION_NOT_SUPPORTED", "option_filespace");
    if (clause == "CHARACTER" || clause == "DEFAULT") return fail("SBSQL.CREATE_DATABASE.OPTION_NOT_SUPPORTED", "option_character_set");
    if (clause == "COLLATION") return fail("SBSQL.CREATE_DATABASE.OPTION_NOT_SUPPORTED", "option_collation");
    if (clause == "TEMPLATE") return fail("SBSQL.CREATE_DATABASE.OPTION_NOT_SUPPORTED", "option_template");
    return fail("SBSQL.CREATE_DATABASE.SYNTAX", "unknown_clause");
  }
  if (lexer.Next().kind != Token::end) return fail("SBSQL.CREATE_DATABASE.SYNTAX", "text_after_terminator");
  // Precedence (SB_CREATE_DATABASE_CONFIG_FILE): a clause, then the CONFIG file, then the default.
  if (!seen_path && conf.path) {
    out.spec.target_path = *conf.path;
    seen_path = true;
  }
  if (!seen_path || out.spec.target_path.empty()) return fail("SBSQL.CREATE_DATABASE.PATH_REQUIRED", "path_string_literal_expected");
  if (!seen_user && conf.user) {
    out.spec.bootstrap_principal_name = *conf.user;
    seen_user = true;
  }
  if (!seen_password && conf.password) {
    password = *conf.password;
    seen_password = true;
  }
  conf.ScrubPassword();
  if (!seen_page_size && conf.page_size) out.spec.page_size_bytes = *conf.page_size;
  if (!seen_length && conf.total_pages) {
    out.spec.total_pages = *conf.total_pages;
    seen_length = true;
  }
  if (!seen_service && conf.service_principal) {
    out.spec.internal_service_principal_name = *conf.service_principal;
    seen_service = true;
  }
  if (!seen_language && conf.language) language_tag = *conf.language;
  if (!seen_user || out.spec.bootstrap_principal_name.empty()) return fail("SBSQL.CREATE_DATABASE.CLAUSE_REQUIRED", "user");
  if (!seen_password || password.empty()) return fail("SBSQL.CREATE_DATABASE.CLAUSE_REQUIRED", "password");
  if (!seen_length) return fail("SBSQL.CREATE_DATABASE.CLAUSE_REQUIRED", "length");
  if (!seen_service || out.spec.internal_service_principal_name.empty())
    return fail("SBSQL.CREATE_DATABASE.CLAUSE_REQUIRED", "service_principal");
  const auto language = LanguageForTag(language_tag);
  if (!language) return fail("SBSQL.CREATE_DATABASE.LANGUAGE_UNKNOWN", "language_tag_has_no_constant");
  out.spec.database_language = *language;
  // OLD: always the file's stem. NEW: the CONFIG file's [database] name when given (the text has no NAME clause), else the stem.
  out.spec.database_name = conf.name ? *conf.name : std::filesystem::path(out.spec.target_path).stem().string();
  if (!scratchbird::core::crypto::DeriveLocalPasswordVerifier(password, &out.spec.bootstrap_credential_fingerprint))
    return fail("SBSQL.CREATE_DATABASE.VERIFIER_FAILED", "local_password_verifier_not_derived");
  Scrub(&password);
  out.ok = true;
  return out;
}

}  // namespace scratchbird::parser::sbsql
