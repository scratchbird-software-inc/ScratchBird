// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0
#pragma once

// SEARCH_KEY: SB_NATIVE_LOOP_GROWTH_KIT (native growth S9/S10; owner 2026-12-04: the agents are THREADS of the server process).
//
// What the agent frame (the L5 controller and its FCMA / PAMA / growth-worker threads) needs from one open native database, taken from the database loop
// ONCE (NativeDatabaseLoop::BuildGrowthKit) and read by agent threads afterwards. VALUES plus raw pointers into the loop's per-open state:
//   - `mailbox`: the growth mailbox the allocation index posts to (urgent/normal lane);
//   - `index`: the in-memory allocation index of the primary filespace (thread-safe: its own allocation mutex), whose envelope (reserve, low-water) PAMA installs;
//   - `issuer`: the loop's UUIDv7 issuer (internally locked), for the new pages' identities;
//   - `lease`: the route owner's storage lease: how an agent thread gets its OWN descriptor (FileDevice::OpenServed, then the management port's dup).
// LIFETIME: the pointers are valid from BuildGrowthKit until the loop closes. The agent frame therefore stops (cooperatively, every thread joined) BEFORE the loop
// closes; the owner of the frame holds the loop by shared_ptr so the loop object itself outlives its threads. Nothing here is serialized; nothing is a name.

#include "audit_chain.hpp"
#include "native_agent_principal_facts.hpp"
#include "allocation_map_writer.hpp"
#include "growth_mailbox.hpp"
#include "route_ownership_lease.hpp"
#include "uuid.hpp"
#include "node_uuid_issuer.hpp"

#include <cstdint>
#include <memory>

namespace scratchbird::server {

struct NativeLoopGrowthKit {
  core::platform::Uuid database_uuid, filespace_uuid, page_profile_uuid;
  core::platform::Uuid engine_instance_uuid, policy_snapshot_uuid;
  // L5's service principal, from the file (the runtime binding's principal).
  // OLD (audit P3/P4): "the ONE provisioned principal the open found; no per-agent-type principals exist in a native file yet". NEW: a native create provisions one
  // principal per pack agent type (measured by proof_r2_principals_in_created_file); `agents` below carries the ones the frame uses, found by UUID (the
  // agent_principal_binding rows), with the rights the engine's authorization projection gave each at open.
  core::platform::Uuid service_principal_uuid;
  NativeLoopAgentPrincipals agents;
  std::uint32_t page_size_bytes = 0;
  std::uint64_t total_pages_at_build = 0;
  // SB_GROWTH_LOW_WATER_DATA_USABLE (owner ruling C1, 2026-12-16): the filespace's STATIC resource-content extent (the stored initial resource pack,
  // SB_NATIVE_RESOURCE_ARTIFACTS), in pages; 0 when the filespace holds none. Those pages never become free, so the low-water percentage excludes them.
  std::uint64_t static_extent_pages = 0;
  bool read_only_database = false;
  storage::page::AllocationMapBinding map_binding;  // the allocation root; `index` is null here (the agent passes the index separately)
  storage::page::GrowthMailbox* mailbox = nullptr;
  storage::page::AllocationMapIndex* index = nullptr;
  // SB_AUDIT_CHAIN (durable writers P2): the database's ONE audit chain authority (loaded at open; null when the open found none to bind). Agents append
  // through it with their own ManagementPort (design-writer-threading.md); the pointer outlives the kit's use (the loop closes after the agents stop).
  storage::page::AuditChain* audit_chain = nullptr;
  core::uuid::StandaloneUuidV7Issuer* issuer = nullptr;
  std::shared_ptr<storage::disk::RouteOwnershipLease> lease;
};

}  // namespace scratchbird::server
