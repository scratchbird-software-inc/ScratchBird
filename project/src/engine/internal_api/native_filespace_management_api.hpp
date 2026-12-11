// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_FILESPACE_MANAGEMENT_API (filespace catalog P4a, design 6.3; owner 2026-12-10). The engine's filespace management entry points.
// Input: the caller's authorization {principal UUID, role UUID} and a TYPED request descriptor (filespace_operation_request.v2: binary UUIDs, the locator and
// the names as DATA; no text identifier anywhere). Output: a MESSAGE VECTOR (code + UUIDs + numbers); the parser renders any text.
// The engine does not run the operation on the caller's thread: it posts the request to the database's filespace manager (FCMA), whose L4 worker runs the
// ADD in its own snapshot transaction; the caller waits only on its own command's result.
// Built in P4a: FilespaceAdd (offline admission: the member is admitted at the next open). The other entry points of design 6.3 (drop, state edits, shadow
// add, promote, show) are NOT built: they return FILESPACE.OPERATION_NOT_BUILT and their tests are RED-by-design (proof_r4_fs_unbuilt).
#include "native_filespace_add_request.hpp"
#include "uuid.hpp"

#include <future>

namespace scratchbird::engine::internal_api {

struct NativeFilespaceAuthorization {
  core::platform::Uuid principal_uuid;
  core::platform::Uuid role_uuid;  // the ONE role the caller acts in (nil = none)
};

// Implemented by the server (the database's agent frame); the engine API never sees a thread, a loop or a file.
class NativeFilespaceManagementPort {
 public:
  virtual ~NativeFilespaceManagementPort() = default;
  virtual core::platform::Uuid database_uuid() const noexcept = 0;
  virtual std::future<storage::database::FilespaceAddResult> SubmitFilespaceAdd(const NativeFilespaceAuthorization&,
                                                                                const storage::database::FilespaceAddRequest&) = 0;
};

// ADD FILESPACE: shape checks here (nothing posted when they fail), then the database's filespace manager runs it; this call waits for the result.
inline storage::database::FilespaceAddResult FilespaceAdd(NativeFilespaceManagementPort* port, const NativeFilespaceAuthorization& authorization,
                                                          const storage::database::FilespaceAddRequest& request) noexcept {
  using C = storage::database::FilespaceAddCode;
  storage::database::FilespaceAddResult out;
  out.request_uuid = request.request_uuid;
  if (!port) { out.code = C::database_unavailable; return out; }
  if (authorization.principal_uuid.is_nil()) { out.code = C::permission_denied; return out; }
  if (const auto shape = storage::database::CheckFilespaceAddRequestShape(request, port->database_uuid()); shape != C::none) { out.code = shape; return out; }
  try {
    auto future = port->SubmitFilespaceAdd(authorization, request);
    return future.get();
  } catch (...) {
    out.code = C::database_unavailable;  // the database closed before the manager ran the request (a broken promise)
    return out;
  }
}

// Declared entry points of design 6.3 that are not built (never stubbed as success).
inline storage::database::FilespaceAddCode FilespaceDrop(NativeFilespaceManagementPort*, const NativeFilespaceAuthorization&,
                                                         const core::platform::Uuid&) noexcept {
  return storage::database::FilespaceAddCode::operation_not_built;
}

}  // namespace scratchbird::engine::internal_api
