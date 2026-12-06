// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_METRIC_CREATION_PUBLICATION (rewritten on the production create, 2027-01-29; owner 2026-12-01 items 1 and 5).
//
// PURPOSE (what the original test was FOR, written down before it was replaced). A database creation publishes the metric DEFINITIONS the server's policy
// configuration selects (config/templates/metric-policy-families.conf: one family per section; defaults in metric-policy-defaults.conf), as catalog rows, so that
// the catalog, not the in-process registry, is the authority for what a database measures (owner 2026-10-31: "publish at create, resolve definitions from the
// catalog"). It checked:
//   P1  a creation with a bad configuration is refused BEFORE any storage effect: only one of the two files supplied, a missing file, an unknown family, a
//       duplicate family (and the file is not left behind);
//   P2  a configured creation persists ONE definition bundle per selected family: a metric descriptor, its retention policy and its visibility policy (and a
//       label schema when the family has labels);
//   P3  every bundle's identities are distinct native v7 identities; descriptor, retention and visibility generations are the creation generation (1); the
//       bindings agree (policy uuids, visibility.metric_uuid, database uuid) and the three rows share ONE coherent creation origin (transaction uuid and local id);
//   P4  the sb_mga_row_versions_reclaimed_total (MGA) definition is among them;
//   P5  after the input files are removed, a reopen reads the same definitions and identities (nothing depends on the configuration files), and the creation
//       did not touch the process-global metric registry;
//   P6  the live registry surface (sys.metrics registry) lists exactly the persisted definitions, every one with readiness `unvalidated` (publication asserts no
//       producer activation); an empty authorization context, a foreign authority and an expired security epoch each disclose nothing;
//   P7  catalog corruption is refused as a whole, never partly exposed: an orphan descriptor (its policy rows without it), a changed catalog manifest format, the
//       sys.metrics schema's identity / parent / header parent changed (3), a reused identity, a retention generation bump, a foreign origin transaction, a foreign
//       retention policy, and the four rate-source dependency cases (foreign counter, wrong generation, a gauge as the source: refused; a valid counter: accepted);
//   P8  a read with another node's identity is refused, and a corrupted header exposes no definition.
//
// WHAT CHANGED. OLD: the test built its database with the legacy CreateDatabaseFile (the SBDBV001 header, the legacy bootstrap catalog pages and
// ReadDatabaseBootstrapMetricCatalog), which the native open refuses (DATABASE.OPEN_BOOTSTRAP_FRAMING_INVALID): the legacy create is drift (owner 2026-11-12/16) and
// is removed, so the test could not run at all. NEW: the database is created by the PRODUCTION create (CreateNativeFixtureDatabase -> EngineCreateLifecycle, native
// format, one file) at the page size under test, and P1.. are asked of THAT file.
//
// WHAT IS BUILT AND WHAT IS NOT. The native create writes NO metric catalog: native_database_create.hpp ("Not yet content parity with legacy create (no resource
// seed, datatype descriptors, domains, metric catalog or system tables)", updated 2026-11-05 for the datatype descriptors and domains only: "Still missing: the
// resource seed, metric catalog and system tables"), and NativeDatabaseCreateRequest has no metric policy input (the create fixture states it: "Legacy inputs with no
// native counterpart are not passed: ... metric policy files"). The metric VALUE store (type-7 metric pages, step P5) is not built either. So:
//   * C.1 (EXECUTED, passes): the production create at this page size succeeds and the file is one file.
//   * C.2 = P2 (EXECUTED, RED): the file's catalog holds one metric_descriptor per selected family. It holds none.
//   * P1, P3..P8 are written above and stay RED behind C.2: each needs the definitions to exist (P1 additionally needs a metric-policy input on the create request),
//     and P6/P7 their readers. They are listed here, as failing lines, so that nothing about them is lost; they are rewritten against the production create
//     when the metric catalog publication is built. The original bodies are kept (outside git) in Claude-temp-directory/2027-01-29-restart-and-enrollment/
//     metric_creation_publication_conformance.OLD.cpp.
// FIRST FAILING LINE: C.2 metric definitions published by the production create.
#include "lifecycle/engine_lifecycle_api.hpp"
#include "native_catalog_leaf_page.hpp"
#include "catalog_record_codec.hpp"
#include "../support/native_database_create_fixture.hpp"
#include "../support/owned_temp_directory.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace db = scratchbird::storage::database;
namespace catalog = scratchbird::core::catalog;

// The distributed selection: one family per section. Counted, not frozen.
static std::size_t SelectedFamilyCount() {
  std::ifstream families(std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
                         "config/templates/metric-policy-families.conf");
  std::size_t count = 0;
  for (std::string line; std::getline(families, line);)
    if (line.rfind("[sb_", 0) == 0) ++count;
  return count;
}

int main(int argc, char** argv) {
  const unsigned page_size = argc == 2 ? static_cast<unsigned>(std::strtoul(argv[1], nullptr, 10)) : 16384u;
  std::printf("metric_creation_publication page_size=%u (production native create)\n", page_size);
  int failures = 0;
  const auto red = [&](const char* id, const char* what, const std::string& cause) {
    std::printf("C FAIL %s %s: %s\n", id, what, cause.c_str());
    ++failures;
  };
  try {
    scratchbird::tests::OwnedTempDirectory temporary;
    scratchbird::tests::NativeFixtureCreateRequest request;
    request.path = temporary.path() / "node.sbdb";
    request.page_size = page_size;
    const auto created = scratchbird::tests::CreateNativeFixtureDatabase(request);
    if (!created.ok) {
      red("C.1", "the production create at this page size", created.diagnostic_code + " " + created.diagnostic_detail);
    } else {
      std::printf("C.1 PASS the production create at page size %u succeeded\n", page_size);
      // C.2: read every page of the produced file; count the catalog rows that are metric descriptors.
      std::ifstream file(request.path, std::ios::binary | std::ios::ate);
      const auto bytes = static_cast<std::uint64_t>(file.tellg());
      file.seekg(0);
      std::vector<scratchbird::core::platform::byte> image(page_size);
      std::size_t leaves = 0, descriptors = 0, policies = 0;
      for (std::uint64_t at = 0; at + page_size <= bytes; at += page_size) {
        file.read(reinterpret_cast<char*>(image.data()), page_size);
        if (!file.good()) break;
        const auto leaf = db::DecodeNativeCatalogLeaf(image);
        if (!leaf.ok()) continue;
        ++leaves;
        for (const auto& [version, metadata] : leaf.metadata) {
          (void)version;
          if (metadata.record.header.kind == catalog::CatalogRecordKind::metric_descriptor) ++descriptors;
          if (metadata.record.header.kind == catalog::CatalogRecordKind::policy) ++policies;
        }
      }
      const auto wanted = SelectedFamilyCount();
      std::printf("C.2 measured: catalog leaf pages=%zu metric_descriptor rows=%zu policy rows=%zu, selected families=%zu\n", leaves, descriptors, policies, wanted);
      if (leaves == 0) red("C.2", "the produced file's catalog is readable", "no catalog leaf page decoded");
      else if (descriptors != wanted)
        red("C.2", "metric definitions published by the production create (P2)",
            "found " + std::to_string(descriptors) + " metric_descriptor rows for " + std::to_string(wanted) +
                " selected families: the native create writes no metric catalog (native_database_create.hpp: 'Still missing: the resource seed, metric catalog and system tables')");
    }
    temporary.Cleanup();
  } catch (const std::exception& error) {
    red("C.0", "the test ran", error.what());
  }
  // The purposes that cannot be exercised until C.2 holds (each needs the definitions to exist; P1 also a metric-policy input on the create request).
  red("P1", "bad metric configuration refused before any storage effect", "NativeDatabaseCreateRequest has no metric policy input (native create ignores the configuration files)");
  red("P3/P4", "bundle identities, generations, bindings and one coherent creation origin; the MGA definition present", "blocked by C.2: no definition rows to inspect");
  red("P5", "reopen independent of the input files; the process-global registry untouched", "blocked by C.2");
  red("P6", "sys.metrics registry lists the persisted definitions as unvalidated; unauthorized/foreign/expired authority disclose nothing", "blocked by C.2 (and the native served read of the registry)");
  red("P7", "catalog corruption refused as a whole (orphan descriptor, manifest, schema identity, reused identity, generations, origin, rate source)", "blocked by C.2: needs the rows to corrupt and the native reader of them");
  red("P8", "a foreign node identity and a corrupted header expose no definition", "blocked by C.2 (the reader of the definitions)");
  std::printf("PROOF_RED metric_creation_publication page_size=%u failures=%d\n", page_size, failures);
  std::printf("FIRST_FAILING_LINE C.2 metric definitions published by the production create: the native create writes no metric catalog\n");
  return failures == 0 ? 0 : 1;
}
