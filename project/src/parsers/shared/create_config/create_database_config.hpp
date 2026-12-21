// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_CREATE_DATABASE_CONFIG_FILE (owner 2026-12-20, round-9 ruling 4). The dbcreate conf file: every setting a
// database create takes, in one file, read by the SBsql client side only (the `SBsql create` command and the SBsql parser's
// CREATE DATABASE ... CONFIG '<file>' clause). Never sent to a server: the parser reads it, derives the password verifier and
// scrubs the password.
//
// Syntax: the SBsrv configuration file's syntax (src/server/config.cpp ParseConfigFile; that reader is server-internal and the
// parser worker may not link the server, so this is a separate, standard-library-only reader of the same form):
//   # comment (to end of line)      [section]      key = value      key = "value" (double quotes; \" and \\ escapes)
// Every key belongs to a section; the canonical key is <section>.<key>, lower case. Unknown and duplicate keys are refused.
// Required: [config] format = "SBDBC1".
//   [database]  path               the new file (relative: against the conf file's directory)
//               name               the database's name (data; default: the file's stem)
//               language           a catalog language tag (default en)
//               page_size          bytes (default 16384)
//               total_pages        the file's size in pages (the LENGTH clause / --total-pages)
//   [principal] user               the bootstrap principal
//               password           its password (see the permission rule)
//               service_principal  the internal service principal
//   [packs]     policy_seed_pack_root, resource_seed_pack_root   (relative: against the conf file's directory). The create's
//               server-side inputs: honoured by `SBsql create` (it stands in for the hosting server); the CREATE DATABASE text
//               refuses them (SBSQL.CREATE_CONFIG.KEY_NOT_APPLICABLE), its packs being the server's (P2) or the embedded
//               client's configuration (P1).
// Precedence: an explicit command-line option / positional or statement clause, then the conf file, then the default.
// Permission rule: a conf file that holds [principal] password is refused when the file grants ANY permission to group or
// other (st_mode & 077), with SBSQL.CREATE_CONFIG.PERMISSIONS_TOO_OPEN, and the value is never read into a diagnostic.
// Codes (one per cause, owner Q193): SBSQL.CREATE_CONFIG.UNREADABLE, NOT_A_REGULAR_FILE, MALFORMED (detail line_<n>),
// FORMAT_MISSING, FORMAT_UNSUPPORTED, KEY_UNKNOWN (detail = the canonical key), KEY_DUPLICATE (key), VALUE_INVALID (key),
// PERMISSIONS_TOO_OPEN. A diagnostic carries a key or a line number, never a value.
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace scratchbird::parsers::create_config {

inline constexpr std::string_view kCreateDatabaseConfigFormat = "SBDBC1";

struct CreateDatabaseConfig {
  std::optional<std::string> path, name, language, user, password, service_principal;
  std::optional<std::uint32_t> page_size;
  std::optional<std::uint64_t> total_pages;
  std::optional<std::string> policy_seed_pack_root, resource_seed_pack_root;
  // Overwrite the password's bytes and drop it.
  void ScrubPassword() noexcept {
    if (password) {
      volatile char* p = password->data();
      for (std::size_t i = 0; i < password->size(); ++i) p[i] = 0;
      password.reset();
    }
  }
};
struct CreateDatabaseConfigResult {
  bool ok = false;
  std::string code, detail;  // when !ok
  CreateDatabaseConfig config;
};

namespace detail {
inline std::string Trim(std::string_view s) {
  std::size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) ++a;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
  return std::string(s.substr(a, b - a));
}
inline void Scrub(std::string* s) noexcept {
  volatile char* p = s->data();
  for (std::size_t i = 0; i < s->size(); ++i) p[i] = 0;
  s->clear();
}
// A '#' outside double quotes starts a comment.
inline std::string StripComment(const std::string& line) {
  bool quoted = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    if (quoted && line[i] == '\\') {
      ++i;
      continue;
    }
    if (line[i] == '"') quoted = !quoted;
    else if (line[i] == '#' && !quoted) return line.substr(0, i);
  }
  return line;
}
// value or "value" (\" and \\ escapes); false = malformed.
inline bool Unquote(const std::string& raw, std::string* out) {
  out->clear();
  if (raw.empty() || raw.front() != '"') {
    if (raw.find('"') != std::string::npos) return false;
    *out = raw;
    return true;
  }
  if (raw.size() < 2 || raw.back() != '"') return false;
  for (std::size_t i = 1; i + 1 < raw.size(); ++i) {
    char c = raw[i];
    if (c == '\\') {
      if (i + 2 >= raw.size()) return false;
      c = raw[++i];
      if (c != '"' && c != '\\') return false;
    } else if (c == '"') {
      return false;
    }
    out->push_back(c);
  }
  return true;
}
inline std::string Lower(std::string s) {
  for (auto& c : s)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return s;
}
}  // namespace detail

inline CreateDatabaseConfigResult LoadCreateDatabaseConfig(const std::filesystem::path& file) {
  CreateDatabaseConfigResult out;
  std::string value;
  const auto fail = [&](std::string code, std::string what) {
    detail::Scrub(&value);
    out.config.ScrubPassword();
    out.ok = false;
    out.code = std::move(code);
    out.detail = std::move(what);
    return out;
  };
  std::error_code error;
  const auto status = std::filesystem::status(file, error);
  if (error || !std::filesystem::exists(status)) return fail("SBSQL.CREATE_CONFIG.UNREADABLE", "conf_file_not_found");
  if (!std::filesystem::is_regular_file(status)) return fail("SBSQL.CREATE_CONFIG.NOT_A_REGULAR_FILE", "conf_file_not_regular");
  std::ifstream input(file, std::ios::binary);
  if (!input) return fail("SBSQL.CREATE_CONFIG.UNREADABLE", "conf_file_open_failed");
  const auto base = std::filesystem::absolute(file, error).parent_path();
  const auto resolve = [&](const std::string& p) {
    std::filesystem::path given(p);
    return (given.is_absolute() ? given : base / given).lexically_normal().string();
  };
  std::string section, line;
  std::set<std::string> seen;
  std::optional<std::string> format;
  std::uint64_t number = 0;
  while (std::getline(input, line)) {
    ++number;
    auto text = detail::Trim(detail::StripComment(line));
    detail::Scrub(&line);
    if (text.empty()) continue;
    if (text.front() == '[') {
      if (text.back() != ']') return fail("SBSQL.CREATE_CONFIG.MALFORMED", "line_" + std::to_string(number));
      section = detail::Lower(detail::Trim(std::string_view(text).substr(1, text.size() - 2)));
      if (section.empty()) return fail("SBSQL.CREATE_CONFIG.MALFORMED", "line_" + std::to_string(number));
      continue;
    }
    const auto eq = text.find('=');
    if (eq == std::string::npos || section.empty()) {
      detail::Scrub(&text);
      return fail("SBSQL.CREATE_CONFIG.MALFORMED", "line_" + std::to_string(number));
    }
    const auto key = detail::Lower(section + "." + detail::Trim(std::string_view(text).substr(0, eq)));
    const auto raw = detail::Trim(std::string_view(text).substr(eq + 1));
    detail::Scrub(&text);
    static const std::set<std::string> kKeys{
        "config.format",         "database.path",           "database.name",          "database.language",
        "database.page_size",    "database.total_pages",    "principal.user",         "principal.password",
        "principal.service_principal", "packs.policy_seed_pack_root", "packs.resource_seed_pack_root"};
    if (!kKeys.contains(key)) return fail("SBSQL.CREATE_CONFIG.KEY_UNKNOWN", key);
    if (!seen.insert(key).second) return fail("SBSQL.CREATE_CONFIG.KEY_DUPLICATE", key);
    {
      std::string copy = raw;
      const bool unquoted = detail::Unquote(copy, &value);
      detail::Scrub(&copy);
      if (!unquoted) return fail("SBSQL.CREATE_CONFIG.MALFORMED", "line_" + std::to_string(number));
    }
    if (value.empty()) return fail("SBSQL.CREATE_CONFIG.VALUE_INVALID", key);
    auto& c = out.config;
    if (key == "config.format") format = value;
    else if (key == "database.path") c.path = resolve(value);
    else if (key == "database.name") c.name = value;
    else if (key == "database.language") c.language = value;
    else if (key == "principal.user") c.user = value;
    else if (key == "principal.password") c.password = value;
    else if (key == "principal.service_principal") c.service_principal = value;
    else if (key == "packs.policy_seed_pack_root") c.policy_seed_pack_root = resolve(value);
    else if (key == "packs.resource_seed_pack_root") c.resource_seed_pack_root = resolve(value);
    else if (key == "database.page_size" || key == "database.total_pages") {
      std::uint64_t n = 0;
      const auto parsed = std::from_chars(value.data(), value.data() + value.size(), n);
      if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || n == 0)
        return fail("SBSQL.CREATE_CONFIG.VALUE_INVALID", key);
      if (key == "database.page_size") {
        if (n > 0xffffffffull) return fail("SBSQL.CREATE_CONFIG.VALUE_INVALID", key);
        c.page_size = static_cast<std::uint32_t>(n);
      } else {
        c.total_pages = n;
      }
    }
    detail::Scrub(&value);
  }
  if (!format) return fail("SBSQL.CREATE_CONFIG.FORMAT_MISSING", "config.format");
  if (*format != kCreateDatabaseConfigFormat) return fail("SBSQL.CREATE_CONFIG.FORMAT_UNSUPPORTED", "config.format");
#if !defined(_WIN32)
  if (out.config.password) {
    struct stat st {};
    if (::stat(file.c_str(), &st) != 0) return fail("SBSQL.CREATE_CONFIG.UNREADABLE", "conf_file_stat_failed");
    if ((st.st_mode & 077) != 0) return fail("SBSQL.CREATE_CONFIG.PERMISSIONS_TOO_OPEN", "principal.password");
  }
#endif
  out.ok = true;
  return out;
}

}  // namespace scratchbird::parsers::create_config
