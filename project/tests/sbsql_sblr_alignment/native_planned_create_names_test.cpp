// SPDX-License-Identifier: MPL-2.0
// SEARCH_KEY: SB_ENGINE_PLAN_CREATE_NAMES (owner 2026-12-18, Q2 = option 1).
//
// The engine's "planned create names" (EnginePlanCreateNames) against the file the create then writes: every name the
// vector lists is a name row of the created database, and every live name row of the database is in the vector, byte for
// byte (the name bytes, the quoted datum, the u16 kind, the language, the name class), with each name's scope matched
// through the scope object's own names. The two calls are two plans, so each issues its own UUIDs: a UUID is compared
// within its own answer only, and a name the plan spells from its own object's UUID (the catalog index rows,
// uuid_text(object)) is compared as "the object's own UUID text" (a known property of those names, not a difference).
// The read is the production offline reader of native_name_resolve_test.cpp (ReadOffline), included as the harness.
#define SB_PLANNED_CREATE_NAMES_TEST 1
#define main name_resolve_driver_main
#include "native_name_resolve_test.cpp"
#undef main

#include "uuid.hpp"

namespace {

// One comparable line per name: everything but the UUIDs, the scope by its own names.
struct Canonical {
  std::multiset<std::string> lines;
  std::size_t own_uuid_names = 0;
};
template <typename Entry, typename Project>
Canonical Canonicalize(const std::vector<Entry>& entries, Project fields) {
  std::map<p::Uuid, std::vector<std::string>> names_of;
  for (const auto& e : entries) {
    const auto f = fields(e);
    names_of[f.object].push_back(f.text == scratchbird::core::uuid::UuidToString(f.object) ? std::string("<own-uuid>") : f.text);
  }
  for (auto& [object, names] : names_of) std::sort(names.begin(), names.end());
  Canonical out;
  for (const auto& e : entries) {
    const auto f = fields(e);
    const bool own = f.text == scratchbird::core::uuid::UuidToString(f.object);
    if (own) ++out.own_uuid_names;
    std::string scope = "<unnamed scope>";
    if (const auto it = names_of.find(f.scope); it != names_of.end()) {
      scope.clear();
      for (const auto& n : it->second) scope += n + "|";
    }
    out.lines.insert(std::to_string(f.kind) + "\x1f" + Hex(f.language) + "\x1f" + (f.quoted ? "q" : "u") + "\x1f" +
                     std::to_string(f.name_class) + "\x1f" + (own ? std::string("<own-uuid>") : f.text) + "\x1f" + scope);
  }
  return out;
}
struct Fields {
  p::Uuid object, scope, language;
  std::uint16_t kind = 0;
  bool quoted = false;
  unsigned name_class = 1;
  std::string text;
};
p::Uuid FromEngine(const eng::EngineUuid& id) {
  p::Uuid out;
  std::copy(id.bytes.begin(), id.bytes.end(), out.bytes.begin());
  return out;
}

int PlannedNamesMain() {
  scratchbird::tests::OwnedTempDirectory artifacts;
  const auto path = artifacts.path() / "planned.sdb";
  eng::EngineCreateLifecycleRequest request;
  request.context.request_id = "native-planned-create-names";
  request.context.database_path = path.string();
  request.context.security_context_present = true;
  request.context.server_policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
  request.context.server_resource_seed_pack_root = scratchbird::tests::DefaultNativeFixtureResourcePackRoot();
  request.database_format = eng::EngineDatabaseFormat::native;
  request.database_name = "Planned \xc3\xa9 Names";  // camel case and a two-byte scalar: bytes as given
  request.database_language = cat::kCatalogLanguage_en;
  request.option_envelopes = {"page_size:16384",
                              "total_pages:" + std::to_string(scratchbird::tests::NativeFixtureDefaultTotalPages(16384)),
                              "bootstrap_principal_name:plannedOwner",
                              "bootstrap_credential_fingerprint:" +
                                  std::string(scratchbird::tests::kNativeFixtureCredentialFingerprint),
                              "internal_service_principal_name:PlannedService"};

  const auto planned = eng::EnginePlanCreateNames(request);
  Check(planned.ok, "the planned-names call answers");
  Check(!fs::exists(path), "the planned-names call makes no file");
  const auto created = eng::EngineCreateLifecycle(request);
  if (!created.ok)
    for (const auto& diagnostic : created.diagnostics) std::cerr << diagnostic.code << ':' << diagnostic.detail << '\n';
  Check(created.ok && fs::exists(path), "the create of the same request makes the file");
  // The offline reader binds its workspaces to the process memory manager, configured as the server configures it.
  {
    srv::ServerBootstrapConfig config;
    config.database_policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
    config.memory_enable_platform_memory_probe = false;
    const auto policy = srv::ResolveServerMemoryAllocationPolicy(config);
    Check(policy.ok() && mem::ConfigureDefaultMemoryManager(policy.policy, config.memory_policy_provenance).ok(),
          "the process memory manager is configured");
  }
  const auto offline = ReadOffline(path);

  // SB_CREATE_RESERVED_ROOT_NAME (owner 2026-12-19, C = 1): the vector carries ONE reserved name the create never writes ("ROOT", nil object,
  // the service principal's scope, language and kind); it is checked here and left out of the byte-for-byte comparison with the file.
  // (Was: every entry was a written row; planned.names was compared whole.)
  using RO = eng::EnginePlannedCreateNameOrigin;
  std::vector<eng::EnginePlannedCreateName> written;
  std::vector<eng::EnginePlannedCreateName> reserved;
  for (const auto& n : planned.names) (n.origin == RO::reserved_service_principal_name ? reserved : written).push_back(n);
  {
    const eng::EnginePlannedCreateName* service = nullptr;
    for (const auto& n : planned.names)
      if (n.origin == RO::service_principal_name) service = &n;
    Check(reserved.size() == 1 && reserved[0].name == "ROOT" && !reserved[0].was_quoted && reserved[0].object_uuid == eng::EngineUuid{} &&
              service != nullptr && reserved[0].scope_uuid == service->scope_uuid && reserved[0].language_uuid == service->language_uuid &&
              reserved[0].object_kind == service->object_kind,
          "the vector carries exactly one reserved name, ROOT, unquoted, nil object, in the service principal's scope, language and kind");
  }
  const auto from_plan = Canonicalize(written, [](const eng::EnginePlannedCreateName& n) {
    return Fields{FromEngine(n.object_uuid), FromEngine(n.scope_uuid), FromEngine(n.language_uuid), n.object_kind, n.was_quoted,
                  n.name_class, n.name};
  });
  const auto from_file = Canonicalize(offline.names, [](const NameFact& n) {
    return Fields{n.object, n.scope, n.language, n.kind, n.quoted, static_cast<unsigned>(n.name_class), n.text};
  });
  // OLD: Check(planned.names.size() == offline.names.size(), ... std::to_string(planned.names.size()) ...
  Check(written.size() == offline.names.size(),
        "the vector's written entries are as many as the file's live name rows (" + std::to_string(written.size()) + " / " +
            std::to_string(offline.names.size()) + ")");
  std::size_t only_plan = 0, only_file = 0;
  for (const auto& line : from_plan.lines)
    if (from_plan.lines.count(line) != from_file.lines.count(line)) ++only_plan;
  for (const auto& line : from_file.lines)
    if (from_plan.lines.count(line) != from_file.lines.count(line)) ++only_file;
  if (only_plan || only_file) {
    for (const auto& line : from_plan.lines)
      if (!from_file.lines.contains(line)) std::cerr << "plan only: " << line << '\n';
    for (const auto& line : from_file.lines)
      if (!from_plan.lines.contains(line)) std::cerr << "file only: " << line << '\n';
  }
  Check(only_plan == 0 && only_file == 0,
        "every planned name is a name row of the created file and every live name row is planned, byte for byte (bytes, "
        "quoted datum, kind, language, class, scope by its names)");
  Check(from_plan.own_uuid_names == from_file.own_uuid_names,
        "the names the plan spells from their own object's UUID are the same in number (" +
            std::to_string(from_plan.own_uuid_names) + ")");
  // The caller's names: the exact bytes, once each, on the objects the receipt names.
  p::Uuid database{}, bootstrap{}, service{};
  Check(scratchbird::tests::NativeFixtureReceiptUuid(created, "database_uuid", &database) &&
            scratchbird::tests::NativeFixtureReceiptUuid(created, "bootstrap_principal_uuid", &bootstrap) &&
            scratchbird::tests::NativeFixtureReceiptUuid(created, "service_principal_uuid", &service),
        "the receipt names the database and the two principals");
  const auto file_has = [&](const p::Uuid& object, std::string_view text) {
    return std::count_if(offline.names.begin(), offline.names.end(),
                         [&](const NameFact& n) { return n.object == object && n.text == text; }) >= 1;
  };
  using O = eng::EnginePlannedCreateNameOrigin;
  const auto plan_has = [&](O origin, std::string_view text) {
    return std::count_if(planned.names.begin(), planned.names.end(),
                         [&](const auto& n) { return n.origin == origin && n.name == text; }) == 1;
  };
  Check(plan_has(O::database_name, request.database_name) && file_has(database, request.database_name) &&
            plan_has(O::bootstrap_principal_name, "plannedOwner") && file_has(bootstrap, "plannedOwner") &&
            plan_has(O::service_principal_name, "PlannedService") && file_has(service, "PlannedService"),
        "the caller's names are in the vector once each, marked, and on the created objects, bytes as given");
  artifacts.Cleanup();
  std::printf("native_planned_create_names: %d checks passed\n", checks);
  return 0;
}

}  // namespace

int main() { return PlannedNamesMain(); }
