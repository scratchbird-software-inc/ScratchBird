// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_STRUCTURE_PROOF_R10_RESOURCE_SERVED_CHILD (collation in the database, owner 2026-12-15 Q1).
//
// The served child of the r10 resource proofs: a NEW process that runs the PRODUCTION serving open (StartHostedEngine on the file, no
// resource pack root configured), reads what the open loaded from the facts the loop serves, and resolves the database's text default
// through the engine's lookup (LookupEngineTextResourcePair) with a served native context, the way a statement does. It prints one
// RESOURCES line of values; `with_table` hands the collation table the LOOKUP returned to the caller (the collation oracle).
#pragma once

#include "engine/internal_api/catalog/name_resolution_api.hpp"
#include "engine/internal_api/native_served_database_facts.hpp"
#include "memory.hpp"
#include "memory_policy_config.hpp"
#include "server/config.hpp"
#include "server/engine_host.hpp"
#include "server/native_database_loop.hpp"
#include "server/process_crypto_owner.hpp"
#include "unicode_collation.hpp"

#include <cstdio>
#include <filesystem>
#include <functional>
#include <optional>

namespace scratchbird::tests::resource_proof {

// `with_context` (default-collation proof, owner ruling B1 2026-12-16) receives the served native context the lookup used.
inline int ServedChild(const std::filesystem::path& path,
                       const std::function<int(const core::resources::UnicodeCollationData&)>& with_table = {},
                       const std::function<int(const engine::internal_api::EngineRequestContext&)>& with_context = {}) {
  namespace srv = scratchbird::server;
  namespace eng = scratchbird::engine::internal_api;
  srv::ServerBootstrapConfig config;
  config.database_policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
  config.memory_enable_platform_memory_probe = false;
  const auto policy = srv::ResolveServerMemoryAllocationPolicy(config);
  srv::ServerProcessCryptoOwner crypto;
  if (!policy.ok() || !scratchbird::core::memory::ConfigureDefaultMemoryManager(policy.policy, config.memory_policy_provenance).ok() ||
      !crypto.Start(config, policy).ok()) {
    std::printf("CHILD_FAILED process setup\n");
    return 3;
  }
  config.database_default_path = path;
  auto started = srv::StartHostedEngine(config, nullptr, &crypto);
  if (!started.ok()) {
    std::string fields;
    if (!started.diagnostics.empty())
      for (const auto& f : started.diagnostics.front().fields) fields += " " + f.key + "=" + f.value;
    std::printf("REFUSED code=%s%s\n", started.diagnostics.empty() ? "none" : started.diagnostics.front().code.c_str(), fields.c_str());
    return 4;
  }
  if (started.state.database_runtimes.empty() || !started.state.database_runtimes.front() ||
      !started.state.database_runtimes.front()->native_loop) {
    std::printf("CHILD_FAILED no native loop\n");
    return 5;
  }
  auto& loop = *started.state.database_runtimes.front()->native_loop;
  std::optional<srv::NativeLoopServingFacts> facts;
  if (!loop.RunOnLoopThreadForTest([&] { facts = loop.FactsOnLoopThread(); }) || !facts || !facts->served_facts) {
    std::printf("CHILD_FAILED no facts\n");
    return 6;
  }
  const auto marker = facts->served_facts;
  const auto& defaults = marker->text_defaults;
  eng::EngineRequestContext context;
  context.native_served_facts = marker;
  context.database_uuid = marker->database_uuid;
  context.request_id = "r10-resource-served-child";
  if (marker->receipt_source) {
    const auto epochs = marker->receipt_source->ReadCatalogEpochs();
    if (epochs.ok()) context.resource_epoch = epochs.resource_epoch;
  }
  const auto pair = eng::LookupEngineTextResourcePair(context, defaults.charset_uuid, defaults.collation_uuid);
  const bool tables = defaults.unicode_normalization != nullptr && defaults.unicode_collation != nullptr;
  const bool lookup_table = pair.ok && pair.collation.unicode_collation != nullptr &&
                            pair.collation.unicode_collation.get() == defaults.unicode_collation.get();
  std::printf("RESOURCES present=%d bound=%d artifacts=%zu tables=%d lookup_ok=%d lookup_table=%d lookup_code=%s\n",
              defaults.resource_artifacts != nullptr ? 1 : 0, defaults.bound ? 1 : 0,
              defaults.resource_artifacts ? defaults.resource_artifacts->size() : std::size_t{0}, tables ? 1 : 0, pair.ok ? 1 : 0,
              lookup_table ? 1 : 0, pair.ok ? "none" : pair.diagnostic.message_key.c_str());
  std::fflush(stdout);
  int rc = 0;
  if (with_table) rc = lookup_table ? with_table(*pair.collation.unicode_collation) : 7;
  if (rc == 0 && with_context) rc = with_context(context);
  (void)loop.Close();
  return rc;
}

}  // namespace scratchbird::tests::resource_proof
