// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0
#pragma once

#include "uuid.hpp"

namespace scratchbird::server {

// SEARCH_KEY: SB_NATIVE_AGENT_PRINCIPAL_FACTS (audit P4). One agent TYPE's provisioned principal, as the open read it from the file's committed security rows:
// the principal UUID (found through the agent_principal_binding row of the type's primary policy: UUIDs only, never a name), the catalog agent-type constant's UUID
// (nil for a type with no constant), and the four rights the frame decides on, each evaluated by the engine's authorization projection (memberships, grants, denies)
// for THIS principal. A snapshot taken at open: a later security change is seen at the next open (reported limit).
struct NativeAgentPrincipalFact {
  core::platform::Uuid principal_uuid;   // nil = not found by UUID (AGENT.PRINCIPAL_NOT_PROVISIONED)
  core::platform::Uuid agent_type_uuid;  // nil = the type has no catalog constant
  bool right_evidence_append = false;    // OBS_AGENT_EVIDENCE_APPEND
  bool right_lifecycle_control = false;  // FILESPACE_LIFECYCLE_CONTROL
  bool right_control_internal = false;   // OBS_AGENT_CONTROL_INTERNAL
  bool right_action_approve = false;     // OBS_AGENT_ACTION_APPROVE (reported only: no code path requires it)
};
// The L4 growth worker has NO binding row and no catalog constant (database_lifecycle.cpp: worker and reader types are principal-only), so its principal has no UUID
// path: it acts under its parent FCMA's principal (same task-group role) and its entries carry a nil agent type. Reported as a RED line (U.4), never papered over.
struct NativeLoopAgentPrincipals {
  NativeAgentPrincipalFact l5, fcma, pama;
  // NEW (filespace catalog P4a, SB_AGENT_WORKER_TYPE_BINDING): the L4 filespace_capacity_growth_worker's OWN principal (its binding row targets the worker
  // TYPE's constant UUID). OLD: the worker acted under FCMA's principal. Growth and ADD FILESPACE (a task kind of this worker) run under it.
  NativeAgentPrincipalFact growth_worker;
};

}  // namespace scratchbird::server
