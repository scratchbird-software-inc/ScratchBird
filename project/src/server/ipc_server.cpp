#include "../wire/projection_fields.hpp"
#include "../wire/parser_server_ipc/public_relation_projection_codec.hpp"
// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_SERVER_IPC_FOUNDATION_ENDPOINT

#include "ipc_server.hpp"
#include "startup_trace.hpp"
#include "public_relation_decimal_profile.hpp"
#include "ipc_client_io.hpp"
#include "../core/uuid/uuid.hpp"
#include "public_name_resolution_trace.hpp"
#include <set>
#include <stdexcept>
#include "../wire/parser_server_ipc/binary_identity_io.hpp"
#include "../wire/parser_server_ipc/create_database_detached_codec.hpp"
#include "native_database_loop.hpp"

#include "parser_server_event_frame_dispatcher.hpp"
#include "listener_orchestrator.hpp"
#include "manager_control.hpp"
#include "maintenance_coordinator.hpp"
#include "parser_package_registry.hpp"
#include "sbps.hpp"
#include "server_daemon_lifecycle.hpp"
#include "server_agent_runtime.hpp"
#include "server_ipc_lifecycle.hpp"
#include "server_observability.hpp"
#include "session_registry.hpp"
#include "session_metadata_context.hpp"
#include "sblr_dispatch_server.hpp"

#include "catalog/name_registry.hpp"
#include "catalog/column_metadata_codec.hpp"
#include "catalog/name_resolution_api.hpp"
#include "catalog/name_list_api.hpp"
#include "catalog/global_aggregate_view.hpp"
#include "catalog/relation_projection_view.hpp"
#include "catalog/relation_descriptor_projection.hpp"
#include "catalog/sys_information_projection.hpp"
#include "dml/global_aggregate_projection.hpp"
#include "mga_relation_store/mga_relation_store.hpp"
#include "datatype_catalog_manifest.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <ctime>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <malloc.h>
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include <io.h>
#else
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace scratchbird::server {

namespace {

namespace engine_api = scratchbird::engine::internal_api;

std::atomic_bool g_stop_requested{false};

// The session registry and server observability projections below still have
// one serialized mutation boundary.  An ordinary std::mutex is not a fair
// admission gate: a busy parser channel can repeatedly reacquire it while a
// second ready channel waits through its complete authentication deadline.
// Keep the exact single-frame serialization contract, but admit ready client
// threads in arrival order.
class FairClientDispatchGate {
 public:
  void lock() {
    std::unique_lock<std::mutex> lock(mutex_);
    const std::uint64_t ticket = next_ticket_++;
    ready_.wait(lock, [&] { return ticket == serving_ticket_; });
  }

  void unlock() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      ++serving_ticket_;
    }
    ready_.notify_all();
  }

 private:
  std::mutex mutex_;
  std::condition_variable ready_;
  std::uint64_t next_ticket_ = 0;
  std::uint64_t serving_ticket_ = 0;
};

std::string CurrentUtcTimestampText() {
  const auto now = std::chrono::system_clock::now();
  const auto time = std::chrono::system_clock::to_time_t(now);
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &time);
#else
  gmtime_r(&time, &tm);
#endif
  std::ostringstream out;
  out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
  return out.str();
}

std::string CurrentMonotonicNsText() {
  return std::to_string(std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count());
}

void HandleStopSignal(int) {
  g_stop_requested.store(true, std::memory_order_release);
}

ServerDiagnostic EndpointDiagnostic(std::string code,
                                    std::string message,
                                    std::vector<ServerDiagnosticField> fields = {}) {
  return ServerDiagnostic{std::move(code),
                          std::move(code),
                          ServerDiagnosticSeverity::kError,
                          std::move(message),
                          std::move(fields)};
}

std::string StatePath(const ServerBootstrapConfig& config) {
  return config.lifecycle_state_file.string();
}

bool WriteEndpointDescriptor(const ServerBootstrapConfig& config,
                             const HostedEngineState& engine_state,
                             const ServerLifecycleArtifacts& artifacts,
                             std::vector<ServerDiagnostic>* diagnostics) {
  return WriteServerIpcEndpointDescriptor(
      BuildParserServerEndpointDescriptor(config, artifacts, engine_state),
      diagnostics);
}

void WriteServingState(const ServerBootstrapConfig& config,
                       const ServerLifecycleArtifacts& artifacts,
                       const ServerDaemonLifecycleSnapshot& daemon_lifecycle) {
  std::error_code ec;
  std::filesystem::create_directories(config.lifecycle_state_file.parent_path(), ec);
  std::ofstream out(StatePath(config), std::ios::trunc);
  if (!out) return;
  out << "format=SB_SERVER_LIFECYCLE_STATE_V1\n";
  out << "state_file_format_version=" << kServerLifecycleStateFileFormatCurrent << "\n";
  out << "state_file_supported_min=" << kServerLifecycleStateFileFormatMinSupported << "\n";
  out << "state_file_supported_max=" << kServerLifecycleStateFileFormatMaxSupported << "\n";
  out << "generation=" << artifacts.generation << "\n";
  out << "config_source_epoch=" << config.config_source_epoch << "\n";
  out << "config_reload_generation=" << config.config_reload_generation << "\n";
  out << "capability_policy_generation=" << config.capability_policy_generation << "\n";
  out << "policy_generation=" << config.security_policy_generation << "\n";
  out << "security_epoch=" << config.security_epoch << "\n";
  out << "cache_invalidation_epoch=" << config.cache_invalidation_epoch << "\n";
  out << "state=service_ready\n";
  out << "service_ready=" << (daemon_lifecycle.service_ready ? "true" : "false") << "\n";
  out << "daemon_scope=" << daemon_lifecycle.daemon_scope << "\n";
  out << "hosted_database_count=" << daemon_lifecycle.hosted_database_count << "\n";
  out << "open_database_count=" << daemon_lifecycle.open_database_count << "\n";
  // SB_LIFECYCLE_RESTRICTED (owner Q296 = yes, 2026-11-19): NEW lines. `state` and `service_ready` above keep
  // their meaning (the daemon is serving connections); a database that is open but restricted (a native
  // restart found committing / recovering slots) shows here. database_serving_state is the worst state across
  // the hosted databases: failed > restricted > serving ("none" when no hosted database reports one).
  {
    bool any_failed = false, any_serving = false;
    for (const auto& database : daemon_lifecycle.databases) {
      any_failed = any_failed || database.serving_state == "failed";
      any_serving = any_serving || database.serving_state == "serving";
    }
    out << "restricted_database_count=" << daemon_lifecycle.restricted_database_count << "\n";
    out << "database_serving_state="
        << (any_failed ? "failed" : daemon_lifecycle.restricted_database_count != 0 ? "restricted"
                                   : any_serving ? "serving" : "none") << "\n";
  }
  out << "sbps_endpoint=" << config.sbps_endpoint.string() << "\n";
  out.close();
#ifndef _WIN32
  (void)::chmod(StatePath(config).c_str(), S_IRUSR | S_IWUSR);
#endif
}

#ifdef _WIN32
using IpcSocketHandle = SOCKET;
constexpr IpcSocketHandle kInvalidIpcSocket = INVALID_SOCKET;

bool EnsureWinsockInitialized() {
  static const bool initialized = [] {
    WSADATA data{};
    return ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  return initialized;
}

std::string LastIpcSocketErrorString() {
  return "WSA error " + std::to_string(::WSAGetLastError());
}

bool IpcSocketInterrupted() {
  return ::WSAGetLastError() == WSAEINTR;
}

#else
using IpcSocketHandle = int;
constexpr IpcSocketHandle kInvalidIpcSocket = -1;

std::string LastIpcSocketErrorString() {
  return std::strerror(errno);
}

bool IpcSocketInterrupted() {
  return errno == EINTR;
}

#endif

std::string PlatformEndpointPath(const std::filesystem::path& path) {
#ifdef _WIN32
  return std::filesystem::absolute(path).string();
#else
  return path.string();
#endif
}

void RemoveEndpointPath(const std::string& endpoint) {
  std::error_code ec;
  std::filesystem::remove(endpoint, ec);
}

// The path string outlives this owner. Binding is recorded only after success:
// a failed bind must never unlink someone else's endpoint. Native cleanup does
// not allocate, so a pre-cohort bad_alloc cannot strand the listening socket.
// Path removal is best effort, as on the existing explicit cleanup paths; this
// guard is resource ownership, not a durable shutdown or recovery receipt.
class OwnedListeningEndpoint {
 public:
  OwnedListeningEndpoint(IpcSocketHandle fd, const std::string& path) noexcept
      : socket_(fd), path_(path) {}
  OwnedListeningEndpoint(const OwnedListeningEndpoint&) = delete;
  OwnedListeningEndpoint& operator=(const OwnedListeningEndpoint&) = delete;
  ~OwnedListeningEndpoint() { Reset(); }
  void Bound() noexcept { bound_ = true; }
  void Reset() noexcept {
    socket_.Reset();
    if (!std::exchange(bound_, false)) return;
#ifdef _WIN32
    ::_unlink(path_.c_str());
#else
    ::unlink(path_.c_str());
#endif
  }
 private:
  ipc_detail::OwnedSocket socket_;
  const std::string& path_;
  bool bound_ = false;
};

void ReleaseIdleConnectionHeap(const ServerBootstrapConfig& config,
                               ServerObservabilityState* observability) {
  if (!config.memory_trim_heap_on_disconnect) {
    IncrementServerMetric(observability,
                          "sys.metrics.server.memory.heap_trim_skipped_total",
                          1,
                          {{"reason", "policy_retains_adaptive_cache"}});
    return;
  }
#if defined(__GLIBC__)
  const int trimmed = ::malloc_trim(0);
  if (trimmed != 0) {
    IncrementServerMetric(observability,
                          "sys.metrics.server.memory.heap_trim_total",
                          1,
                          {{"reason", "disconnect"}});
  }
#else
  (void)config;
  (void)observability;
#endif
}

bool WriteRawAll(IpcSocketHandle fd, const std::vector<std::uint8_t>& data) {
  return ipc_detail::WriteAll(fd, data, g_stop_requested);
}

bool WriteAll(IpcSocketHandle fd, const std::vector<std::uint8_t>& data) {
  const auto decoded =
      sbps::DecodeFrameBytes(data, std::numeric_limits<std::uint32_t>::max());
  if (!decoded.ok() || !decoded.frame.has_value()) {
    return WriteRawAll(fd, data);
  }
  constexpr std::uint64_t kDefaultPhysicalFrameLimit = 1024 * 1024;
  for (const auto& physical :
       sbps::EncodeFrameSequence(decoded.frame->header,
                                 decoded.frame->payload,
                                 kDefaultPhysicalFrameLimit)) {
    if (!WriteRawAll(fd, physical)) return false;
  }
  return true;
}

bool ReadExact(IpcSocketHandle fd, std::vector<std::uint8_t>* data, std::size_t bytes) {
  data->resize(bytes);
  return ipc_detail::ReadExact(fd, *data, g_stop_requested);
}

std::uint32_t PhysicalFrameLimit(const ServerBootstrapConfig& config) {
  return static_cast<std::uint32_t>(
      std::min<std::uint64_t>(config.sbps_max_frame_bytes,
                              std::numeric_limits<std::uint32_t>::max()));
}

bool ReadPhysicalFrame(IpcSocketHandle client_fd,
                       const ServerBootstrapConfig& config,
                       sbps::Frame* frame,
                       std::vector<ServerDiagnostic>* diagnostics) {
  std::vector<std::uint8_t> header_bytes;
  if (!ReadExact(client_fd, &header_bytes, sbps::kHeaderBytes)) {
    diagnostics->push_back(sbps::IpcDiagnostic(
        "PARSER_SERVER_IPC.FRAME_LENGTH_INVALID",
        "parser_server_ipc.frame_length_invalid",
        "The SBPS frame header is incomplete."));
    return false;
  }
  const auto payload_len = sbps::PayloadLengthFromHeader(header_bytes).value_or(0);
  if (payload_len > config.sbps_max_frame_bytes) {
    diagnostics->push_back(sbps::IpcDiagnostic(
        "PARSER_SERVER_IPC.FRAME_LENGTH_INVALID",
        "parser_server_ipc.frame_length_invalid",
        "The SBPS physical frame exceeds the negotiated frame limit."));
    return false;
  }
  std::vector<std::uint8_t> payload;
  if (payload_len > 0 && !ReadExact(client_fd, &payload, payload_len)) {
    diagnostics->push_back(sbps::IpcDiagnostic(
        "PARSER_SERVER_IPC.FRAME_LENGTH_INVALID",
        "parser_server_ipc.frame_length_invalid",
        "The SBPS payload is incomplete."));
    return false;
  }
  std::vector<std::uint8_t> full = header_bytes;
  full.insert(full.end(), payload.begin(), payload.end());
  auto decoded = sbps::DecodeFrameBytes(full, PhysicalFrameLimit(config));
  if (!decoded.ok()) {
    *diagnostics = std::move(decoded.diagnostics);
    return false;
  }
  *frame = std::move(*decoded.frame);
  return true;
}

bool CompatibleChunk(const sbps::Frame& first,
                     const sbps::Frame& next,
                     std::uint64_t expected_sequence) {
  return (next.header.flags & sbps::kFlagPayloadChunk) != 0 &&
         next.header.message_type == first.header.message_type &&
         next.header.payload_schema_id == first.header.payload_schema_id &&
         next.header.stream_id == first.header.stream_id &&
         next.header.sequence_number == expected_sequence &&
         next.header.request_uuid == first.header.request_uuid &&
         next.header.connection_uuid == first.header.connection_uuid &&
         next.header.session_uuid == first.header.session_uuid;
}

bool AssembleChunkedFrame(IpcSocketHandle client_fd,
                          const ServerBootstrapConfig& config,
                          sbps::Frame* frame,
                          std::vector<ServerDiagnostic>* diagnostics) {
  if ((frame->header.flags & sbps::kFlagPayloadChunk) == 0) return true;
  if (frame->header.stream_id == 0 || frame->header.sequence_number == 0) {
    diagnostics->push_back(sbps::IpcDiagnostic(
        "PARSER_SERVER_IPC.CHUNK_SEQUENCE_INVALID",
        "parser_server_ipc.chunk_sequence_invalid",
        "The SBPS chunk sequence header is invalid."));
    return false;
  }
  const auto max_chunks = std::max<std::uint64_t>(1, config.sbps_max_streams);
  const auto max_total = config.sbps_max_frame_bytes >
                                 std::numeric_limits<std::uint64_t>::max() / max_chunks
                             ? std::numeric_limits<std::uint64_t>::max()
                             : config.sbps_max_frame_bytes * max_chunks;
  std::vector<sbps::Frame> chunks{*frame};
  sbps::Frame last = chunks.front();
  std::uint64_t expected_sequence = frame->header.sequence_number + 1;
  while ((last.header.flags & sbps::kFlagFinal) == 0) {
    if (expected_sequence > frame->header.sequence_number + max_chunks) {
      diagnostics->push_back(sbps::IpcDiagnostic(
          "PARSER_SERVER_IPC.PAYLOAD_TOO_LARGE",
          "parser_server_ipc.payload_too_large",
          "The SBPS chunk sequence exceeds the configured stream limit."));
      return false;
    }
    sbps::Frame next;
    if (!ReadPhysicalFrame(client_fd, config, &next, diagnostics)) return false;
    if (!CompatibleChunk(chunks.front(), next, expected_sequence)) {
      diagnostics->push_back(sbps::IpcDiagnostic(
          "PARSER_SERVER_IPC.CHUNK_SEQUENCE_INVALID",
          "parser_server_ipc.chunk_sequence_invalid",
          "The SBPS chunk sequence is not contiguous."));
      return false;
    }
    chunks.push_back(std::move(next));
    last = chunks.back();
    ++expected_sequence;
  }
  const auto assembled = sbps::AssembleDecodedChunkSequence(chunks, max_total);
  if (!assembled.ok()) {
    *diagnostics = assembled.diagnostics;
    return false;
  }
  *frame = std::move(*assembled.frame);
  return true;
}

bool ClientSocketReady(IpcSocketHandle client_fd) {
#ifdef _WIN32
  fd_set read_set;
  FD_ZERO(&read_set);
  FD_SET(client_fd, &read_set);
  timeval timeout{};
  timeout.tv_sec = 0;
  timeout.tv_usec = 100000;
  const int rc = ::select(0, &read_set, nullptr, nullptr, &timeout);
  return rc > 0 && FD_ISSET(client_fd, &read_set);
#else
  pollfd client{};
  client.fd = client_fd;
  client.events = POLLIN;
  const int rc = ::poll(&client, 1, 100);
  if (rc <= 0) return false;
  if ((client.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) return true;
  return (client.revents & POLLIN) != 0;
#endif
}

std::vector<std::uint8_t> ErrorFrame(const std::vector<ServerDiagnostic>& diagnostics,
                                     const std::array<std::uint8_t, 16>& request_uuid,
                                     std::uint64_t sequence_number,
                                     std::uint16_t message_type =
                                         static_cast<std::uint16_t>(sbps::MessageType::kDiagnostic)) {
  const auto payload = sbps::EncodeMessageVectorSet(diagnostics, request_uuid);
  sbps::FrameHeader header;
  header.message_type = message_type;
  header.flags = sbps::kFlagResponse | sbps::kFlagError | sbps::kFlagFinal;
  header.payload_schema_id = sbps::kSchemaMessageVectorSetV1;
  header.sequence_number = sequence_number;
  header.request_uuid = request_uuid;
  return sbps::EncodeFrame(header, payload);
}

void PutU16(std::vector<std::uint8_t>* out, std::uint16_t value) {
  out->push_back(static_cast<std::uint8_t>(value & 0xffu));
  out->push_back(static_cast<std::uint8_t>((value >> 8u) & 0xffu));
}

std::uint16_t GetU16(const std::vector<std::uint8_t>& data, std::size_t offset) {
  return static_cast<std::uint16_t>(data[offset]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[offset + 1]) << 8u);
}

void PutString(std::vector<std::uint8_t>* out, const std::string& value) {
  PutU16(out, static_cast<std::uint16_t>(value.size()));
  out->insert(out->end(), value.begin(), value.end());
}

bool ReadString(const std::vector<std::uint8_t>& data, std::size_t* offset, std::string* out) {
  if (*offset + 2 > data.size()) return false;
  const auto length = GetU16(data, *offset);
  *offset += 2;
  if (*offset + length > data.size()) return false;
  out->assign(reinterpret_cast<const char*>(data.data() + *offset), length);
  *offset += length;
  return true;
}

struct ClientNegotiationState {
  bool hello_admitted = false;
  bool connection_authenticated = false;
  std::array<std::uint8_t, 16> server_channel_uuid{};
  std::array<std::uint8_t, 32> accepted_capability_bitmap{};
  std::uint16_t admitted_protocol_major = 0;
  std::uint16_t admitted_protocol_minor = 0;
  std::vector<std::uint8_t> admitted_hello_payload;
};

std::vector<std::uint8_t> AcceptFrame(
    const sbps::Frame& request,
    const ServerBootstrapConfig& config,
    const ServerLifecycleArtifacts& artifacts,
    const ParserPackageRegistry& parser_registry,
    ClientNegotiationState* negotiation_state) {
  sbps::HelloAccept accept;
  accept.server_uuid = artifacts.server_uuid.bytes;
  accept.channel_uuid =
      negotiation_state != nullptr && negotiation_state->hello_admitted
          ? negotiation_state->server_channel_uuid
          : sbps::MakeUuidV7Bytes();
  accept.max_frame_bytes = static_cast<std::uint32_t>(config.sbps_max_frame_bytes);
  accept.max_streams = static_cast<std::uint32_t>(config.sbps_max_streams);
  if (const auto hello = sbps::DecodeHelloRequest(request.payload)) {
    if (negotiation_state != nullptr && negotiation_state->hello_admitted) {
      accept.accepted_capability_bitmap =
          negotiation_state->accepted_capability_bitmap;
    } else {
      accept.accepted_capability_bitmap[0] =
          hello->capability_bitmap[0] & sbps::kKnownCapabilityByte0;
    }
  }
  if (negotiation_state != nullptr) {
    const bool first_hello = !negotiation_state->hello_admitted;
    negotiation_state->hello_admitted = true;
    negotiation_state->server_channel_uuid = accept.channel_uuid;
    negotiation_state->accepted_capability_bitmap =
        accept.accepted_capability_bitmap;
    if (first_hello) {
      negotiation_state->admitted_protocol_major =
          request.header.protocol_major;
      negotiation_state->admitted_protocol_minor =
          request.header.protocol_minor;
      negotiation_state->admitted_hello_payload = request.payload;
    }
  }
  accept.registry_snapshot_uuid = parser_registry.snapshot_uuid.bytes;
  accept.server_policy_generation = parser_registry.capability_policy_generation;
  const auto payload = sbps::EncodeHelloAccept(accept);
  sbps::FrameHeader header;
  header.message_type = static_cast<std::uint16_t>(sbps::MessageType::kHelloAccept);
  header.flags = sbps::kFlagResponse | sbps::kFlagFinal;
  header.payload_schema_id = sbps::kSchemaHelloAcceptV1;
  header.stream_id = request.header.stream_id;
  header.sequence_number = request.header.sequence_number;
  header.request_uuid = request.header.request_uuid;
  return sbps::EncodeFrame(header, payload);
}

std::uint32_t EventSchemaFor(std::uint16_t message_type) {
  if (message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventSubscribeRequest)) return sbps::kSchemaEventSubscribeRequestV1;
  if (message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventSubscribeResult)) return sbps::kSchemaEventSubscribeResultV1;
  if (message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventUnsubscribeRequest)) return sbps::kSchemaEventUnsubscribeRequestV1;
  if (message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventUnsubscribeResult)) return sbps::kSchemaEventUnsubscribeResultV1;
  if (message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventNotification)) return sbps::kSchemaEventNotificationV1;
  if (message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventAck)) return sbps::kSchemaEventAckV1;
  if (message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventBackpressure)) return sbps::kSchemaEventBackpressureV1;
  return sbps::kSchemaNone;
}

std::optional<ParserServerEventFields> DecodeEventFieldPayload(
    const std::vector<std::uint8_t>& payload) {
  ParserServerEventFields fields;
  if (payload.size() < 2) return std::nullopt;
  std::size_t offset = 0;
  const auto count = GetU16(payload, offset);
  offset += 2;
  std::set<std::string> keys;
  for (std::uint16_t i = 0; i < count; ++i) {
    std::string key;
    std::string value;
    if (!ReadString(payload, &offset, &key) || !ReadString(payload, &offset, &value) ||
        key.empty() || !keys.insert(key).second) return std::nullopt;
    if (key.ends_with("_uuid")) {
      ParserServerEventUuidRef id;
      if (value.size() != id.bytes.size()) return std::nullopt;
      std::copy(value.begin(), value.end(), id.bytes.begin());
      if (!id.is_nil() && !scratchbird::core::uuid::IsEngineIdentityUuid(id)) return std::nullopt;
      fields.emplace_back(std::move(key), id);
    } else {
      fields.emplace_back(std::move(key), std::move(value));
    }
  }
  if (offset != payload.size()) return std::nullopt;
  return fields;
}

std::vector<std::uint8_t> EncodeEventFieldPayload(
    const ParserServerEventFields& fields,
    const std::vector<ParserServerMessageVector>& vectors = {}) {
  ParserServerEventFields all = fields;
  for (const auto& vector : vectors) {
    all.push_back({"message_class", vector.message_class});
    all.push_back({"diagnostic_code", vector.diagnostic_code});
    all.push_back({"safe_message_key", vector.safe_message_key});
    all.push_back({"detail", vector.detail});
    for (const auto& field : vector.fields) {
      all.push_back({"message_vector." + field.first, field.second});
    }
  }
  if (all.size() > UINT16_MAX) throw std::length_error("event_field_count_limit");
  std::vector<std::uint8_t> out;
  PutU16(&out, static_cast<std::uint16_t>(all.size()));
  for (const auto& field : all) {
    if (field.first.size() > UINT16_MAX) throw std::length_error("event_field_name_limit");
    PutString(&out, field.first);
    if (const auto* id = std::get_if<ParserServerEventUuidRef>(&field.second)) {
      PutU16(&out, static_cast<std::uint16_t>(id->bytes.size()));
      out.insert(out.end(), id->bytes.begin(), id->bytes.end());
    } else {
      const auto& value = std::get<std::string>(field.second);
      if (value.size() > UINT16_MAX) throw std::length_error("event_field_value_limit");
      PutString(&out, value);
    }
  }
  return out;
}

std::optional<ServerSessionRecord> FindServerSession(ServerSessionRegistry* registry,
                                                     const std::array<std::uint8_t, 16>& session_uuid) {
  const auto found = registry->sessions_by_uuid.find(scratchbird::core::platform::Uuid{session_uuid});
  if (found == registry->sessions_by_uuid.end()) return std::nullopt;
  return found->second;
}

}  // namespace

// SB_NATIVE_FAMILY_GUARD (S4g part 1): the production builder of the parser event context, declared in ipc_server.hpp so a test can build the
// context through the REAL path (it was file-local before; behaviour unchanged).
ParserServerEventEngineContext EventEngineContextFromSession(
    const ServerSessionRecord& session,
    const HostedEngineState& engine_state,
    const sbps::Frame& request) {
  ParserServerEventEngineContext context;
  context.trust_mode = session.embedded_in_process
                           ? ParserServerEventTrustMode::embedded_in_process
                           : ParserServerEventTrustMode::server_isolated;
  context.request_id.assign(reinterpret_cast<const char*>(request.header.request_uuid.data()), request.header.request_uuid.size());
  context.database_path = session.database_path;
  context.database_uuid = session.database_uuid;
  if (context.database_path.empty()) {
    for (const auto& database : engine_state.databases) {
      if (database.database_open) {
        context.database_path = database.database_path;
        context.database_uuid = database.database_uuid;
        context.database_page_size_bytes = database.page_size_bytes;
        break;
      }
    }
  } else {
    for (const auto& database : engine_state.databases) {
      if (!database.database_open) continue;
      const bool path_matches = database.database_path == context.database_path;
      const bool uuid_matches = !context.database_uuid.is_nil() &&
                                database.database_uuid == context.database_uuid;
      if (path_matches || uuid_matches) {
        context.database_page_size_bytes = database.page_size_bytes;
        break;
      }
    }
  }
  // SB_NATIVE_FAMILY_GUARD (S4g part 1): the marker is the session's facts; when the context's database was chosen from the engine
  // state (the session names no path) the facts of THAT served database are used, so a path-chosen database is marked too.
  context.native_served_facts = session.native_served_facts != nullptr
                                    ? session.native_served_facts
                                    : ServedNativeFactsFor(engine_state, context.database_path);
  context.principal_uuid.bytes = session.effective_user_uuid;
  context.session_uuid.bytes = session.session_uuid;
  context.transaction_uuid = session.transaction_uuid;
  context.statement_uuid.bytes = request.header.request_uuid;
  context.local_transaction_id = session.local_transaction_id;
  context.snapshot_visible_through_local_transaction_id = session.snapshot_visible_through_local_transaction_id;
  context.statement_timestamp = CurrentUtcTimestampText();
  context.transaction_timestamp = session.transaction_timestamp;
  context.current_timestamp = context.statement_timestamp;
  context.current_monotonic_ns = CurrentMonotonicNsText();
  context.application_name = session.application_name;
  context.security_context_present = true;
  context.cluster_authority_available = false;
  context.catalog_generation_id = session.catalog_generation;
  context.security_epoch = session.security_epoch;
  context.resource_epoch = session.resource_epoch;
  context.name_resolution_epoch = session.name_resolution_epoch;
  const auto language = ServerLanguageContextForSession(session);
  context.language_context.language_profile_id = language.language_profile_id;
  context.language_context.language_tag = language.language_tag;
  context.language_context.default_language_tag = language.default_language_tag;
  context.language_context.input_syntax_profile = language.input_syntax_profile;
  context.language_context.input_language_fallback_tag =
      language.input_language_fallback_tag;
  context.language_context.common_resource_hash = language.common_resource_hash;
  context.language_context.language_resource_epoch =
      language.language_resource_epoch;
  context.language_context.localized_name_epoch = language.localized_name_epoch;
  context.language_context.message_resource_epoch = language.message_resource_epoch;
  context.language_context.resource_compatibility_identity =
      language.resource_compatibility_identity;
  context.language_context.resource_version_identity =
      language.resource_version_identity;
  context.trace_tags.push_back("sb_server.event_notification");
  context.served_route_owner = ServedRouteOwnerFor(engine_state, context.database_path);
  engine_api::EngineRequestContext authority;
  authority.database_path = context.database_path;
  authority.served_route_owner = context.served_route_owner;
  authority.database_uuid = context.database_uuid;
  authority.native_served_facts = context.native_served_facts;  // SB_NATIVE_FAMILY_GUARD (S4g part 1): no legacy bootstrap read
  authority.principal_uuid = context.principal_uuid;
  authority.session_uuid = context.session_uuid;
  authority.transaction_uuid = context.transaction_uuid;
  authority.local_transaction_id = context.local_transaction_id;
  authority.snapshot_visible_through_local_transaction_id = context.snapshot_visible_through_local_transaction_id;
  authority.security_context_present = context.security_context_present;
  authority.catalog_generation_id = context.catalog_generation_id;
  authority.security_epoch = context.security_epoch;
  authority.resource_epoch = context.resource_epoch;
  authority.name_resolution_epoch = context.name_resolution_epoch;
  context.authorization_context = std::make_shared<const engine_api::EngineMaterializedAuthorizationContext>(
      MaterializeDurableManagementAuthorizationContext(session, authority));
  return context;
}

// SB_CREATE_DETACHED_SBPS_WIRE (owner 2026-12-20): defined after the detached-create functions, below.
std::vector<std::uint8_t> CreateDetachedSbpsFrame(const sbps::Frame& frame, const ServerSessionRegistry* session_registry,
                                                  const HostedEngineState& engine_state);

namespace {

std::optional<ParserServerEventSession> EventSessionFromFrame(
    ServerSessionRegistry* registry,
    const HostedEngineState& engine_state,
    const sbps::Frame& request) {
  if (sbps::IsZeroUuid(request.header.session_uuid)) return std::nullopt;
  const auto session = FindServerSession(registry, request.header.session_uuid);
  if (!session) return std::nullopt;
  ParserServerEventSession event_session;
  event_session.parser_channel_uuid = sbps::IsZeroUuid(request.header.connection_uuid)
                                          ? ParserServerEventUuidRef{request.header.session_uuid}
                                          : ParserServerEventUuidRef{request.header.connection_uuid};
  event_session.engine_context = EventEngineContextFromSession(*session, engine_state, request);
  event_session.session_bound = true;
  event_session.draining =
      session->channel_state == ServerChannelState::kDraining;
  return event_session;
}

std::vector<std::uint8_t> EventOutboundFrameBytes(const sbps::Frame& request,
                                                  const ParserServerEventOutboundFrame& outbound) {
  const auto message_type = static_cast<std::uint16_t>(outbound.message_type);
  const auto payload = EncodeEventFieldPayload(outbound.fields, outbound.message_vector_set);
  sbps::FrameHeader header;
  header.message_type = message_type;
  header.flags = sbps::kFlagResponse | sbps::kFlagFinal;
  for (const auto& vector : outbound.message_vector_set) {
    if (vector.error) {
      header.flags |= sbps::kFlagError;
      break;
    }
  }
  header.payload_schema_id = EventSchemaFor(message_type);
  header.stream_id = request.header.stream_id;
  header.sequence_number = request.header.sequence_number;
  header.request_uuid = request.header.request_uuid;
  header.connection_uuid = request.header.connection_uuid;
  header.session_uuid = request.header.session_uuid;
  return sbps::EncodeFrame(header, payload);
}

bool WriteEventDispatchResult(IpcSocketHandle client_fd,
                              const sbps::Frame& request,
                              const ParserServerEventDispatchResult& dispatch) {
  if (dispatch.outbound_frames.empty()) {
    const auto frame = ErrorFrame(
        {sbps::IpcDiagnostic("PARSER_SERVER_IPC.EVENT_RUNTIME_EMPTY_RESULT",
                             "parser_server_ipc.event_runtime_empty_result",
                             "The event runtime produced no response frame.")},
        request.header.request_uuid,
        request.header.sequence_number);
    return WriteAll(client_fd, frame);
  }
  bool ok = true;
  for (const auto& outbound : dispatch.outbound_frames) {
    ok = WriteAll(client_fd, EventOutboundFrameBytes(request, outbound)) && ok;
  }
  return ok;
}

bool PumpEventNotifications(IpcSocketHandle client_fd,
                            const sbps::Frame& request,
                            const HostedEngineState& engine_state,
                            ServerSessionRegistry* session_registry,
                            ParserEventNotificationRouter* event_router) {
  const auto event_session = EventSessionFromFrame(session_registry, engine_state, request);
  if (!event_session) return true;
  ParserServerEventIpcRuntime runtime(event_router);
  ParserServerEventFrameDispatcher dispatcher(&runtime);
  PsEventDeliveryPumpRequest pump;
  pump.request_uuid = ParserServerEventUuidRef{request.header.request_uuid};
  pump.session = *event_session;
  pump.max_events = 64;
  const auto dispatch = dispatcher.PumpCommittedEvents(pump);
  if (dispatch.outbound_frames.empty()) return true;
  return WriteEventDispatchResult(client_fd, request, dispatch);
}

bool HandleEventFrame(IpcSocketHandle client_fd,
                      const sbps::Frame& request,
                      const HostedEngineState& engine_state,
                      ServerSessionRegistry* session_registry,
                      ParserEventNotificationRouter* event_router) {
  const auto event_session = EventSessionFromFrame(session_registry, engine_state, request);
  if (!event_session) {
    WriteAll(client_fd, ErrorFrame(
                           {sbps::IpcDiagnostic("PARSER_SERVER_IPC.SESSION_NOT_BOUND",
                                                "parser_server_ipc.session_not_bound",
                                                "Event subscription IPC requires a bound server session.")},
                           request.header.request_uuid, request.header.sequence_number));
    return false;
  }
  ParserServerEventFrame event_frame;
  event_frame.message_type = static_cast<ParserServerEventMessageType>(request.header.message_type);
  event_frame.request_uuid = ParserServerEventUuidRef{request.header.request_uuid};
  event_frame.session = *event_session;
  const auto event_fields = DecodeEventFieldPayload(request.payload);
  if (!event_fields) {
    WriteAll(client_fd, ErrorFrame({sbps::IpcDiagnostic(
        "PARSER_SERVER_IPC.INVALID_EVENT_FIELDS", "parser_server_ipc.invalid_event_fields",
        "Event payload requires complete fields and binary16 identities.")},
        request.header.request_uuid, request.header.sequence_number));
    return false;
  }
  event_frame.fields = *event_fields;
  ParserServerEventIpcRuntime runtime(event_router);
  ParserServerEventFrameDispatcher dispatcher(&runtime);
  const auto dispatch = dispatcher.DispatchParserFrame(event_frame);
  WriteEventDispatchResult(client_fd, request, dispatch);
  return dispatch.ok;
}

std::vector<std::uint8_t> PongFrame(const sbps::Frame& request, const HostedEngineState& engine_state) {
  auto payload = request.payload;
  const std::string request_text(request.payload.begin(), request.payload.end());
  if (request_text == "database_status") {
    const auto status = HostedEngineStatusJson(engine_state);
    payload.assign(status.begin(), status.end());
  }
  sbps::FrameHeader header;
  header.message_type = static_cast<std::uint16_t>(sbps::MessageType::kPong);
  header.flags = sbps::kFlagResponse | sbps::kFlagFinal;
  header.payload_schema_id = request.header.payload_schema_id;
  header.stream_id = request.header.stream_id;
  header.sequence_number = request.header.sequence_number;
  header.request_uuid = request.header.request_uuid;
  return sbps::EncodeFrame(header, payload);
}

std::vector<std::uint8_t> SessionOperationFrame(const sbps::Frame& request,
                                                const SessionOperationResult& operation) {
  std::vector<std::uint8_t> payload = operation.payload;
  auto schema = operation.response_schema_id;
  auto flags = operation.frame_flags;
  if (!operation.diagnostics.empty() && (flags & sbps::kFlagError) != 0) {
    payload = sbps::EncodeMessageVectorSet(operation.diagnostics, request.header.request_uuid);
    schema = sbps::kSchemaMessageVectorSetV1;
  }
  sbps::FrameHeader header;
  header.message_type = operation.response_message_type;
  header.flags = flags;
  header.payload_schema_id = schema;
  header.stream_id = request.header.stream_id;
  header.sequence_number = request.header.sequence_number;
  header.request_uuid = request.header.request_uuid;
  header.connection_uuid = request.header.connection_uuid;
  header.session_uuid = operation.session_uuid;
  return sbps::EncodeFrame(header, payload);
}

std::vector<std::uint8_t> ManagementOperationFrame(const sbps::Frame& request,
                                                   const ServerManagementResponse& operation) {
  sbps::FrameHeader header;
  header.message_type = operation.response_message_type;
  header.flags = sbps::kFlagResponse | sbps::kFlagFinal;
  if (operation.error) header.flags |= sbps::kFlagError;
  header.payload_schema_id = operation.response_schema_id;
  header.stream_id = request.header.stream_id;
  header.sequence_number = request.header.sequence_number;
  header.request_uuid = request.header.request_uuid;
  header.connection_uuid = request.header.connection_uuid;
  header.session_uuid = operation.session_uuid;
  return sbps::EncodeFrame(header, operation.payload);
}

void PsNamePutU8(std::vector<std::uint8_t>* out, std::uint8_t value) {
  out->push_back(value);
}

void PsNamePutU16(std::vector<std::uint8_t>* out, std::uint16_t value) {
  out->push_back(static_cast<std::uint8_t>(value & 0xffu));
  out->push_back(static_cast<std::uint8_t>((value >> 8u) & 0xffu));
}

void PsNamePutU32(std::vector<std::uint8_t>* out, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    out->push_back(static_cast<std::uint8_t>((value >> shift) & 0xffu));
  }
}

void PsNamePutU64(std::vector<std::uint8_t>* out, std::uint64_t value) {
  for (int shift = 0; shift < 64; shift += 8) {
    out->push_back(static_cast<std::uint8_t>((value >> shift) & 0xffu));
  }
}

void PsNamePutUuid(std::vector<std::uint8_t>* out,
                   const std::array<std::uint8_t, 16>& uuid) {
  out->insert(out->end(), uuid.begin(), uuid.end());
}

void PsNamePutString(std::vector<std::uint8_t>* out, std::string_view value) {
  const auto len = static_cast<std::uint16_t>(value.size() > 65535 ? 65535 : value.size());
  PsNamePutU16(out, len);
  out->insert(out->end(), value.begin(), value.begin() + len);
}

std::uint16_t PsNameGetU16(const std::vector<std::uint8_t>& data, std::size_t offset) {
  return static_cast<std::uint16_t>(data[offset]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[offset + 1]) << 8u);
}

bool PsNameReadU64(const std::vector<std::uint8_t>& data,
                   std::size_t* offset,
                   std::uint64_t* out) {
  if (offset == nullptr || out == nullptr || *offset + 8 > data.size()) {
    return false;
  }
  std::uint64_t value = 0;
  for (std::size_t index = 0; index < 8; ++index) {
    value |= static_cast<std::uint64_t>(data[*offset + index]) << (index * 8u);
  }
  *offset += 8;
  *out = value;
  return true;
}

bool PsNameReadString(const std::vector<std::uint8_t>& data,
                      std::size_t* offset,
                      std::string* out) {
  if (offset == nullptr || out == nullptr || *offset > data.size() ||
      data.size() - *offset < 2) {
    return false;
  }
  const auto length = PsNameGetU16(data, *offset);
  *offset += 2;
  if (*offset > data.size() || length > data.size() - *offset) return false;
  out->assign(reinterpret_cast<const char*>(data.data() + *offset), length);
  *offset += length;
  return true;
}

bool PsNameReadBoundedString(const std::vector<std::uint8_t>& data,
                             std::size_t* offset,
                             std::string* out,
                             std::size_t max_bytes) {
  if (offset == nullptr || out == nullptr || *offset > data.size() ||
      data.size() - *offset < 2) {
    return false;
  }
  const auto length = PsNameGetU16(data, *offset);
  *offset += 2;
  if (length > max_bytes || *offset > data.size() ||
      length > data.size() - *offset) {
    return false;
  }
  out->assign(reinterpret_cast<const char*>(data.data() + *offset), length);
  *offset += length;
  return true;
}

std::array<std::uint8_t, 16> PsNameGetUuid(const std::vector<std::uint8_t>& data,
                                           std::size_t offset) {
  std::array<std::uint8_t, 16> uuid{};
  if (offset + uuid.size() <= data.size()) {
    std::copy_n(data.data() + offset, uuid.size(), uuid.data());
  }
  return uuid;
}

std::optional<std::array<std::uint8_t, 16>> PsNameUuidFromIdentity(
    const engine_api::EngineUuid& identity) {
  if (!scratchbird::core::uuid::IsEngineIdentityUuid(identity)) {
    return std::nullopt;
  }
  return identity.bytes;
}

std::string PsNameLower(std::string value) {
  for (char& ch : value) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
  }
  return value;
}

std::array<std::uint8_t, 16> PsNameSyntheticUuid(std::string_view normalized_name) {
  std::uint64_t hash = 14695981039346656037ull;
  for (const unsigned char ch : normalized_name) {
    hash ^= static_cast<std::uint64_t>(ch);
    hash *= 1099511628211ull;
  }
  std::array<std::uint8_t, 16> uuid{};
  for (int i = 0; i < 8; ++i) {
    uuid[static_cast<std::size_t>(i)] =
        static_cast<std::uint8_t>((hash >> (i * 8)) & 0xffu);
    uuid[static_cast<std::size_t>(8 + i)] =
        static_cast<std::uint8_t>(((hash ^ 0xa5a5a5a5a5a5a5a5ull) >> (i * 8)) & 0xffu);
  }
  uuid[6] = static_cast<std::uint8_t>((uuid[6] & 0x0fu) | 0x70u);
  uuid[8] = static_cast<std::uint8_t>((uuid[8] & 0x3fu) | 0x80u);
  return uuid;
}

std::string PsNameVirtualSystemName(std::string normalized_name) {
  if (normalized_name == "sys.version" ||
      normalized_name == "sys.metrics" ||
      normalized_name == "sys.catalog") {
    return normalized_name;
  }
  const std::string canonical_name =
      engine_api::SysInformationCanonicalViewPath(normalized_name);
  if (engine_api::FindSysInformationProjectionDefinition(canonical_name) != nullptr) {
    return canonical_name;
  }
  return {};
}

std::optional<std::string> PsNameRenderedVirtualSystemName(
    const std::array<std::uint8_t, 16>& uuid) {
  if (uuid == PsNameSyntheticUuid("sys.version")) return "sys.version";
  if (uuid == PsNameSyntheticUuid("sys.metrics")) return "sys.metrics";
  if (uuid == PsNameSyntheticUuid("sys.catalog")) return "sys.catalog";
  for (const auto& definition : engine_api::BuiltinSysInformationProjectionDefinitions()) {
    if (uuid == PsNameSyntheticUuid(definition.view_path)) return definition.view_path;
    static constexpr std::string_view kCanonicalPrefix = "sys.information.";
    if (definition.view_path.rfind(kCanonicalPrefix, 0) == 0) {
      const std::string legacy_alias =
          "sys.information_schema." + definition.view_path.substr(kCanonicalPrefix.size());
      if (uuid == PsNameSyntheticUuid(legacy_alias)) return definition.view_path;
    }
  }
  return std::nullopt;
}

bool PsNameHasOpenDatabase(const HostedEngineState& engine_state) {
  for (const auto& database : engine_state.databases) {
    if (database.database_open) return true;
  }
  return false;
}

struct PsNamePart {
  std::string text;
  bool quoted = false;
};

std::optional<std::vector<PsNamePart>> PsNameSplitPresentedName(std::string_view presented_name,
                                                                bool request_quoted) {
  std::vector<PsNamePart> parts;
  PsNamePart current;
  bool in_quote = false;
  bool saw_quote = false;
  for (std::size_t i = 0; i < presented_name.size(); ++i) {
    const char ch = presented_name[i];
    if (ch == '"') {
      if (in_quote && i + 1 < presented_name.size() && presented_name[i + 1] == '"') {
        current.text.push_back('"');
        ++i;
        continue;
      }
      in_quote = !in_quote;
      saw_quote = true;
      current.quoted = true;
      continue;
    }
    if (ch == '.' && !in_quote) {
      if (current.text.empty()) return std::nullopt;
      current.quoted = current.quoted || request_quoted;
      parts.push_back(std::move(current));
      current = {};
      saw_quote = false;
      continue;
    }
    current.text.push_back(ch);
  }
  if (in_quote || current.text.empty()) return std::nullopt;
  current.quoted = current.quoted || request_quoted || saw_quote;
  parts.push_back(std::move(current));
  return parts;
}

engine_api::EngineIdentifierAtom PsNameIdentifierAtom(const PsNamePart& part,
                                                      std::string_view identifier_profile) {
  engine_api::EngineIdentifierAtom atom;
  atom.raw_text = part.text;
  atom.was_quoted = part.quoted;
  atom.quote_style = part.quoted ? "double_quote" : "none";
  atom.requires_exact_match = part.quoted;
  atom.identifier_profile_uuid = identifier_profile.empty() ? "sbsql_v3" : std::string(identifier_profile);
  return atom;
}

engine_api::EngineRequestContext PsNameEngineContextFromSession(
    const ServerSessionRecord& session,
    const HostedEngineState& engine_state,
    const sbps::Frame& frame,
    std::string_view language) {
  engine_api::EngineRequestContext context;
  context.trust_mode = session.embedded_in_process
                           ? engine_api::EngineTrustMode::embedded_in_process
                           : engine_api::EngineTrustMode::server_isolated;
  context.request_id.assign(reinterpret_cast<const char*>(frame.header.request_uuid.data()), frame.header.request_uuid.size());
  context.database_path = session.database_path;
  // SB_NATIVE_FAMILY_GUARD (2026-12-04): the session's native marker rides every engine context built from the session.
  context.native_served_facts = session.native_served_facts;
  context.database_uuid = session.database_uuid;
  if (context.database_path.empty()) {
    for (const auto& database : engine_state.databases) {
      if (!database.database_open) continue;
      context.database_path = database.database_path;
      context.database_uuid = database.database_uuid;
      context.database_page_size_bytes = database.page_size_bytes;
      break;
    }
  } else {
    for (const auto& database : engine_state.databases) {
      if (!database.database_open) continue;
      const bool path_matches = database.database_path == context.database_path;
      const bool uuid_matches = !context.database_uuid.is_nil() &&
                                database.database_uuid == context.database_uuid;
      if (path_matches || uuid_matches) {
        context.database_page_size_bytes = database.page_size_bytes;
        break;
      }
    }
  }
  context.principal_uuid.bytes = session.effective_user_uuid;
  context.session_uuid.bytes = session.session_uuid;
  if (!sbps::IsZeroUuid(session.active_role_uuid)) {
    context.current_role_uuid.bytes = session.active_role_uuid;
  }
  context.transaction_uuid = session.transaction_uuid;
  context.statement_uuid.bytes = frame.header.request_uuid;
  context.local_transaction_id = session.local_transaction_id;
  context.snapshot_visible_through_local_transaction_id =
      session.snapshot_visible_through_local_transaction_id;
  context.statement_timestamp = CurrentUtcTimestampText();
  context.transaction_timestamp = session.transaction_timestamp;
  context.application_name = session.application_name;
  context.current_timestamp = context.statement_timestamp;
  context.current_monotonic_ns = CurrentMonotonicNsText();
  context.security_context_present = true;
  context.cluster_authority_available = false;
  context.catalog_generation_id = session.catalog_generation;
  context.security_epoch = session.security_epoch;
  context.resource_epoch = session.resource_epoch;
  context.name_resolution_epoch = session.name_resolution_epoch;
  auto language_session = session;
  if (!language.empty()) {
    ApplyRequestedLanguageProfile(&language_session, language);
  }
  PopulateEngineLanguageContextFromSession(language_session,
                                           &context.language_context);
  context.trace_tags = session.engine_authorization_trace_tags;
  context.served_route_owner = ServedRouteOwnerFor(engine_state, context.database_path);
  return context;
}

bool PsNameObjectClassMatches(std::string_view requested, std::string_view actual) {
  if (requested.empty()) return true;
  if (requested == actual) return true;
  if (requested == "relation") {
    return actual == "table" || actual == "view" || actual == "materialized_view" ||
           actual == "external_table" || actual == "foreign_table";
  }
  if (requested == "role") {
    return actual == "security_role" || actual == "principal";
  }
  if (requested == "group") {
    return actual == "security_group" || actual == "principal";
  }
  if (requested == "principal") {
    return actual == "user" || actual == "security_role" ||
           actual == "security_group" || actual == "role" || actual == "group";
  }
  if (requested == "policy") {
    return actual == "security_policy";
  }
  if (requested == "mask" || requested == "rls") {
    return actual == "security_policy";
  }
  return false;
}

std::string PsNameCanonicalIdentifierProfile(std::string value) {
  value = PsNameLower(std::move(value));
  if (value.empty() || value == "default" || value == "native" || value == "sbsql" ||
      value == "embedded" || value == "local_ipc" || value == "local-ipc" ||
      value == "inet" || value == "inet_listener" || value == "managed" ||
      value == "sbsql.syntax.standard" ||
      value == "sif.test") {
    return "sbsql_v3";
  }
  return value;
}

std::optional<engine_api::NameRegistryEntry> PsNameResolveUniqueRegistryLeaf(
    const engine_api::EngineRequestContext& context,
    const PsNamePart& leaf,
    std::string_view object_class,
    std::string_view identifier_profile,
    bool require_transaction_context) {
  auto load_context = context;
  const std::uint64_t observer_tx =
      context.snapshot_visible_through_local_transaction_id != 0
          ? context.snapshot_visible_through_local_transaction_id
          : context.local_transaction_id;
  auto loaded = engine_api::LoadNameRegistryState(load_context, observer_tx);
  if (!loaded.ok && load_context.local_transaction_id != 0 &&
      !require_transaction_context) {
    load_context.local_transaction_id = 0;
    loaded = engine_api::LoadNameRegistryState(load_context, observer_tx);
  }
  if (!loaded.ok) return std::nullopt;
  const std::string profile =
      PsNameCanonicalIdentifierProfile(std::string(identifier_profile));
  const std::string lookup_key =
      engine_api::NameRegistryLookupKey(leaf.text, profile, leaf.quoted);
  std::optional<engine_api::NameRegistryEntry> match;
  for (const auto& entry : loaded.state.entries) {
    if (entry.deleted || entry.lifecycle_state != "active") continue;
    if (!PsNameObjectClassMatches(object_class, entry.object_class)) continue;
    const std::string entry_profile = entry.identifier_profile_uuid.empty()
                                          ? "sbsql_v3"
                                          : entry.identifier_profile_uuid;
    if (PsNameCanonicalIdentifierProfile(entry_profile) != profile) continue;
    // SB_CATALOG_IDENTIFIER_CASE_FOLD (owner Q177, Q180-Q183, 2026-11-14):
    // the registry's one matching rule, the lookup key against the entry's
    // own-lane key. (Was: an unquoted leaf skipped every quoted entry and a
    // quoted leaf compared every entry's exact key.)
    if (!engine_api::NameRegistryEntryMatchesLookupKey(entry, lookup_key)) continue;
    if (match && match->object_uuid != entry.object_uuid) return std::nullopt;
    match = entry;
  }
  return match;
}

bool PsNameRegistryMatchVisibleForSession(
    const engine_api::EngineRequestContext& context,
    const engine_api::NameRegistryEntry& match) {
  if (match.object_class != "table" && match.object_class != "relation") {
    return true;
  }
  const auto visibility =
      engine_api::CheckMgaTemporaryTableVisibility(context, match.object_uuid);
  if (!visibility.ok) return false;
  if (visibility.hidden_by_temporary_visibility) return false;
  if (visibility.known_temporary && !visibility.visible_to_session) return false;
  return true;
}

bool PsNameResolutionCacheable(const engine_api::EngineRequestContext& context,
                               std::string_view object_class,
                               const engine_api::EngineUuid& object_uuid) {
  if (object_uuid.is_nil()) return false;
  if (object_class == "charset" || object_class == "collation") return false;
  if (object_class != "table" && object_class != "relation") {
    return true;
  }
  const auto visibility =
      engine_api::CheckMgaTemporaryTableVisibility(context, object_uuid);
  if (!visibility.ok) return false;
  if (visibility.hidden_by_temporary_visibility) return false;
  if (visibility.known_temporary) return false;
  return true;
}

bool PsNameRelationLikeObjectClass(std::string_view object_class) {
  return object_class == "relation" ||
         object_class == "table" ||
         object_class == "view" ||
         object_class == "materialized_view" ||
         object_class == "external_table" ||
         object_class == "foreign_table";
}

bool PsNameStableResolutionCacheable(
    const engine_api::EngineRequestContext& context,
    std::string_view object_class,
    const engine_api::EngineUuid& object_uuid) {
  return PsNameRelationLikeObjectClass(object_class) &&
         PsNameResolutionCacheable(context, object_class, object_uuid);
}

bool PsNameSessionBound(const ServerSessionRegistry* registry,
                        const std::array<std::uint8_t, 16>& session_uuid) {
  if (registry == nullptr || sbps::IsZeroUuid(session_uuid)) return false;
  return registry->sessions_by_uuid.find(scratchbird::core::platform::Uuid{session_uuid}) !=
         registry->sessions_by_uuid.end();
}

std::vector<std::uint8_t> PsNameResponseFrame(const sbps::Frame& request,
                                              std::uint16_t response_type,
                                              std::uint32_t schema,
                                              const std::vector<std::uint8_t>& payload,
                                              bool error = false) {
  sbps::FrameHeader header;
  header.message_type = response_type;
  header.flags = sbps::kFlagResponse | sbps::kFlagFinal | (error ? sbps::kFlagError : 0);
  header.payload_schema_id = schema;
  header.stream_id = request.header.stream_id;
  header.sequence_number = request.header.sequence_number;
  header.request_uuid = request.header.request_uuid;
  header.connection_uuid = request.header.connection_uuid;
  header.session_uuid = request.header.session_uuid;
  return sbps::EncodeFrame(header, payload);
}

struct PsNameResolveRequest {
  std::array<std::uint8_t, 16> session_uuid{};
  std::string presented_name;
  bool quoted = false;
  scratchbird::core::platform::Uuid dialect_profile;
  std::string language;
  std::string search_path;
  std::string object_class;
  bool bypass_cache = false;
  bool transaction_routed = false;
  std::uint64_t local_transaction_id = 0;
  scratchbird::core::platform::Uuid transaction_uuid;
  std::uint8_t projection_flags = 0;
  bool include_persisted_relation_descriptor = false;
};

constexpr std::uint8_t kPsNameProjectionRelationDescriptorV1 = 0x01u;
constexpr std::uint8_t kPsRelationDescriptorExtensionKind = 0x02u;
constexpr std::uint8_t kPsRelationDescriptorExtensionVersion = 0x03u;
constexpr std::size_t kMaxPsRelationProjectionBytes = 512u * 1024u;
constexpr std::uint32_t kMaxPsRelationProjectionColumns = 4096;
constexpr std::size_t kMaxPsRelationMetadataTextBytes = 4096;
constexpr std::size_t kMaxPsEncodedTypeDescriptorBytes = 65534;

std::optional<PsNameResolveRequest> DecodePsNameResolveRequest(
    const std::vector<std::uint8_t>& payload,
    std::uint32_t schema) {
  if (schema != sbps::kSchemaResolveNameRequestV1 &&
      schema != sbps::kSchemaResolveNameRequestV2 &&
      schema != sbps::kSchemaResolveNameRequestV3) {
    return std::nullopt;
  }
  PsNameResolveRequest request;
  std::size_t offset = 0;
  const bool v3 = schema == sbps::kSchemaResolveNameRequestV3;
  auto read_request_string = [&](std::string* value,
                                 std::size_t max_bytes) {
    return v3 ? PsNameReadBoundedString(payload,
                                        &offset,
                                        value,
                                        max_bytes)
              : PsNameReadString(payload, &offset, value);
  };
  if (!read_request_string(&request.presented_name,
                           kMaxPsRelationMetadataTextBytes)) {
    return std::nullopt;
  }
  if (offset >= payload.size()) return std::nullopt;
  const std::uint8_t quoted = payload[offset++];
  if (v3 && quoted > 1) return std::nullopt;
  request.quoted = quoted != 0;
  if (!scratchbird::wire::parser_server_ipc::ReadEngineIdentityUuid(
          payload, &offset, &request.dialect_profile) ||
      !read_request_string(&request.language,
                           kMaxPsRelationMetadataTextBytes) ||
      !read_request_string(&request.search_path,
                           kMaxPsRelationMetadataTextBytes) ||
      !read_request_string(&request.object_class, 128)) {
    return std::nullopt;
  }
  if (schema == sbps::kSchemaResolveNameRequestV1) {
    if (offset < payload.size()) {
      request.bypass_cache = payload[offset++] != 0;
    }
    // Preserve the V1 decoder's historical tolerance of trailing extension
    // bytes.  V2 is exact and fail-closed below.
    return request;
  }
  if (offset >= payload.size()) return std::nullopt;
  const std::uint8_t bypass_cache = payload[offset++];
  if (v3 && bypass_cache > 1) return std::nullopt;
  request.bypass_cache = bypass_cache != 0;
  if (offset + 16 > payload.size()) return std::nullopt;
  request.session_uuid = PsNameGetUuid(payload, offset);
  offset += 16;
  if (!PsNameReadU64(payload, &offset, &request.local_transaction_id)) {
    return std::nullopt;
  }
  // OLD: local id 0 refused. NEW (SU-1 item 5): (0, UUID) is the memory_simulated selector; the handler checks the mode against the
  // session's transaction (a normal transaction never has number 0).
  if (!scratchbird::wire::parser_server_ipc::ReadEngineIdentityUuid(
          payload, &offset, &request.transaction_uuid)) {
    return std::nullopt;
  }
  if (schema == sbps::kSchemaResolveNameRequestV2) {
    if (offset != payload.size()) return std::nullopt;
  } else {
    if (offset >= payload.size()) return std::nullopt;
    request.projection_flags = payload[offset++];
    if ((request.projection_flags &
         ~kPsNameProjectionRelationDescriptorV1) != 0 ||
        offset != payload.size()) {
      return std::nullopt;
    }
    request.include_persisted_relation_descriptor =
        (request.projection_flags &
         kPsNameProjectionRelationDescriptorV1) != 0;
    const std::string object_class = PsNameLower(request.object_class);
    if (request.include_persisted_relation_descriptor &&
        object_class != "relation" && object_class != "table") {
      return std::nullopt;
    }
  }
  request.transaction_routed = true;
  // Transaction-routed resolution must never consult or populate a
  // session/global cache because visibility belongs to this exact snapshot.
  request.bypass_cache = true;
  return request;
}

std::uint64_t PsNameTraceElapsedMicros(std::chrono::steady_clock::time_point begin) {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now() - begin)
          .count());
}

void WritePsNameResolutionTrace(const PsNameResolveRequest& request,
                                const ServerSessionRecord* session,
                                std::string_view outcome,
                                std::string_view detail,
                                const engine_api::EngineUuid& object_uuid,
                                std::string_view object_class,
                                const std::optional<ServerPublicNameResolutionCacheKey>& cache_key,
                                const std::optional<ServerPublicNameResolutionCacheKey>& stable_cache_key,
                                bool normal_cache_checked,
                                bool normal_cache_hit,
                                bool stable_cache_checked,
                                bool stable_cache_hit,
                                std::uint64_t elapsed_us,
                                const ServerSessionRegistry* registry) {
  const char* trace_path = std::getenv("SCRATCHBIRD_PUBLIC_NAME_RESOLUTION_TRACE_FILE");
  if (trace_path == nullptr || *trace_path == '\0') return;
  (void)registry;
  namespace trace = name_resolution_trace;
  std::vector<trace::packet::Field> fields{
      trace::Text("format", "ps.name.resolution.trace.v3"),
      trace::Text("outcome", outcome), trace::Text("detail", detail),
      trace::Text("presented_name", request.presented_name),
      trace::Text("requested_object_class", request.object_class),
      trace::Text("object_class", object_class),
      trace::Identity("object_uuid", object_uuid),
      trace::Number("quoted", request.quoted),
      trace::Number("bypass_cache", request.bypass_cache),
      trace::Identity("dialect_profile_uuid", request.dialect_profile),
      trace::Text("language", request.language), trace::Text("search_path", request.search_path),
      trace::Number("normal_cache_checked", normal_cache_checked),
      trace::Number("normal_cache_hit", normal_cache_hit),
      trace::Number("stable_cache_checked", stable_cache_checked),
      trace::Number("stable_cache_hit", stable_cache_hit),
      trace::Number("elapsed_us", elapsed_us)};
  if (cache_key) fields.push_back({"cache_key", trace::packet::Kind::row,
                                   PublicNameResolutionCacheKeyTrace(*cache_key)});
  if (stable_cache_key) fields.push_back({"stable_cache_key", trace::packet::Kind::row,
                                          PublicNameResolutionCacheKeyTrace(*stable_cache_key)});
  if (session) {
    fields.push_back(trace::Identity("database_uuid", session->database_uuid));
    fields.push_back(trace::Identity("effective_user_uuid",
        scratchbird::core::platform::Uuid{session->effective_user_uuid}));
  }
  (void)trace::Append(fields);
}

ServerPublicNameResolutionCacheKey PsNameResolutionCacheKey(
    const ServerSessionRecord& session, const PsNameResolveRequest& request,
    std::string_view identifier_profile) {
  return MakeServerPublicNameResolutionCacheKey(session, request.presented_name,
      request.quoted, request.dialect_profile, identifier_profile, request.language,
      request.search_path, request.object_class, false);
}

ServerPublicNameResolutionCacheKey PsNameStableResolutionCacheKey(
    const ServerSessionRecord& session, const PsNameResolveRequest& request,
    std::string_view identifier_profile) {
  return MakeServerPublicNameResolutionCacheKey(session, request.presented_name,
      request.quoted, request.dialect_profile, identifier_profile, request.language,
      request.search_path, request.object_class, true);
}

bool PsNameCachedRecordValid(const ServerPublicNameResolutionCacheRecord& record,
                             const ServerSessionRecord& session) {
  return scratchbird::core::uuid::IsEngineIdentityUuid(record.object_uuid) &&
         record.cache_key.HasValidIdentity() && !record.cache_key.stable &&
         record.database_uuid == session.database_uuid &&
         record.effective_user_uuid == session.effective_user_uuid &&
         record.catalog_generation == session.catalog_generation &&
         record.security_epoch == session.security_epoch &&
         record.descriptor_epoch == session.descriptor_epoch &&
         record.grant_epoch == session.grant_epoch &&
         record.policy_generation == session.policy_generation &&
         record.name_resolution_epoch == session.name_resolution_epoch &&
         record.language_resource_epoch == session.language_resource_epoch &&
         record.localized_name_epoch == session.localized_name_epoch &&
         record.message_resource_epoch == session.message_resource_epoch &&
         record.role_set_hash == session.role_set_hash &&
         record.group_set_hash == session.group_set_hash &&
         record.search_path_hash == session.search_path_hash &&
         record.language_profile == session.language_profile &&
         record.language_tag == session.language_tag &&
         record.input_syntax_profile == session.input_syntax_profile &&
         record.input_language_fallback_tag == session.input_language_fallback_tag &&
         record.common_resource_hash == session.common_resource_hash &&
         record.resource_compatibility_identity == session.resource_compatibility_identity &&
         record.resource_version_identity == session.resource_version_identity;
}

bool PsNameStableCachedRecordValid(
    const ServerPublicNameResolutionCacheRecord& record,
    const ServerSessionRecord& session) {
  return scratchbird::core::uuid::IsEngineIdentityUuid(record.object_uuid) &&
         record.cache_key.HasValidIdentity() && record.cache_key.stable &&
         record.database_uuid == session.database_uuid &&
         record.effective_user_uuid == session.effective_user_uuid &&
         record.security_epoch == session.security_epoch &&
         record.grant_epoch == session.grant_epoch &&
         record.policy_generation == session.policy_generation &&
         record.language_resource_epoch == session.language_resource_epoch &&
         record.localized_name_epoch == session.localized_name_epoch &&
         record.message_resource_epoch == session.message_resource_epoch &&
         record.role_set_hash == session.role_set_hash &&
         record.group_set_hash == session.group_set_hash &&
         (record.cache_key.qualified ||
          record.search_path_hash == session.search_path_hash) &&
         record.language_profile == session.language_profile &&
         record.language_tag == session.language_tag &&
         record.input_syntax_profile == session.input_syntax_profile &&
         record.input_language_fallback_tag == session.input_language_fallback_tag &&
         record.common_resource_hash == session.common_resource_hash &&
         record.resource_compatibility_identity == session.resource_compatibility_identity &&
         record.resource_version_identity == session.resource_version_identity;
}

std::optional<ServerPublicNameResolutionCacheRecord> LookupPsNameCache(
    ServerSessionRegistry* registry,
    const ServerSessionRecord& session,
    const ServerPublicNameResolutionCacheKey& cache_key) {
  if (registry == nullptr || !cache_key.HasValidIdentity()) return std::nullopt;
  auto found = registry->public_name_resolution_cache_by_key.find(cache_key);
  if (found == registry->public_name_resolution_cache_by_key.end()) {
    return std::nullopt;
  }
  if (found->second.cache_key != cache_key ||
      !PsNameCachedRecordValid(found->second, session)) {
    registry->public_name_resolution_cache_by_key.erase(found);
    registry->public_name_resolution_cache_lru.erase(
        std::remove(registry->public_name_resolution_cache_lru.begin(),
                    registry->public_name_resolution_cache_lru.end(),
                    cache_key),
        registry->public_name_resolution_cache_lru.end());
    return std::nullopt;
  }
  ++found->second.hit_count;
  registry->public_name_resolution_cache_lru.erase(
      std::remove(registry->public_name_resolution_cache_lru.begin(),
                  registry->public_name_resolution_cache_lru.end(),
                  cache_key),
      registry->public_name_resolution_cache_lru.end());
  registry->public_name_resolution_cache_lru.push_back(cache_key);
  return found->second;
}

std::optional<ServerPublicNameResolutionCacheRecord> LookupPsNameStableCache(
    ServerSessionRegistry* registry,
    const ServerSessionRecord& session,
    const ServerPublicNameResolutionCacheKey& cache_key) {
  if (registry == nullptr || !cache_key.HasValidIdentity()) return std::nullopt;
  auto found = registry->stable_public_name_resolution_cache_by_key.find(cache_key);
  if (found == registry->stable_public_name_resolution_cache_by_key.end()) {
    return std::nullopt;
  }
  if (found->second.cache_key != cache_key ||
      !PsNameStableCachedRecordValid(found->second, session)) {
    registry->stable_public_name_resolution_cache_by_key.erase(found);
    registry->stable_public_name_resolution_cache_lru.erase(
        std::remove(registry->stable_public_name_resolution_cache_lru.begin(),
                    registry->stable_public_name_resolution_cache_lru.end(),
                    cache_key),
        registry->stable_public_name_resolution_cache_lru.end());
    return std::nullopt;
  }
  ++found->second.hit_count;
  registry->stable_public_name_resolution_cache_lru.erase(
      std::remove(registry->stable_public_name_resolution_cache_lru.begin(),
                  registry->stable_public_name_resolution_cache_lru.end(),
                  cache_key),
      registry->stable_public_name_resolution_cache_lru.end());
  registry->stable_public_name_resolution_cache_lru.push_back(cache_key);
  return found->second;
}

void StorePsNameCache(ServerSessionRegistry* registry,
                      const ServerSessionRecord& session,
                      const ServerPublicNameResolutionCacheKey& cache_key,
                      const engine_api::EngineUuid& object_uuid,
                      std::string_view canonical_name,
                      std::string_view object_class,
                      std::uint64_t catalog_epoch,
                      std::uint64_t security_epoch) {
  if (registry == nullptr || !cache_key.HasValidIdentity() || cache_key.stable ||
      !scratchbird::core::uuid::IsEngineIdentityUuid(object_uuid) ||
      cache_key.database_uuid != session.database_uuid ||
      cache_key.effective_user_uuid.bytes != session.effective_user_uuid) return;
  (void)catalog_epoch;
  (void)security_epoch;
  constexpr std::size_t kMaxServerPublicNameResolutionCacheEntries = 8192;
  ServerPublicNameResolutionCacheRecord record;
  record.cache_key = cache_key;
  record.effective_user_uuid = session.effective_user_uuid;
  record.database_uuid = session.database_uuid;
  record.object_uuid = object_uuid;
  record.canonical_name = std::string(canonical_name);
  record.object_class = std::string(object_class);
  record.catalog_generation = session.catalog_generation;
  record.security_epoch = session.security_epoch;
  record.descriptor_epoch = session.descriptor_epoch;
  record.grant_epoch = session.grant_epoch;
  record.policy_generation = session.policy_generation;
  record.name_resolution_epoch = session.name_resolution_epoch;
  record.language_resource_epoch = session.language_resource_epoch;
  record.localized_name_epoch = session.localized_name_epoch;
  record.message_resource_epoch = session.message_resource_epoch;
  record.role_set_hash = session.role_set_hash;
  record.group_set_hash = session.group_set_hash;
  record.search_path_hash = session.search_path_hash;
  record.language_profile = session.language_profile;
  record.language_tag = session.language_tag;
  record.input_syntax_profile = session.input_syntax_profile;
  record.input_language_fallback_tag = session.input_language_fallback_tag;
  record.common_resource_hash = session.common_resource_hash;
  record.resource_compatibility_identity = session.resource_compatibility_identity;
  record.resource_version_identity = session.resource_version_identity;
  record.generation = registry->next_public_name_resolution_cache_generation++;
  registry->public_name_resolution_cache_by_key[cache_key] = std::move(record);
  registry->public_name_resolution_cache_lru.erase(
      std::remove(registry->public_name_resolution_cache_lru.begin(),
                  registry->public_name_resolution_cache_lru.end(),
                  cache_key),
      registry->public_name_resolution_cache_lru.end());
  registry->public_name_resolution_cache_lru.push_back(cache_key);
  while (registry->public_name_resolution_cache_by_key.size() >
             kMaxServerPublicNameResolutionCacheEntries &&
         !registry->public_name_resolution_cache_lru.empty()) {
    registry->public_name_resolution_cache_by_key.erase(
        registry->public_name_resolution_cache_lru.front());
    registry->public_name_resolution_cache_lru.pop_front();
  }
}

void StorePsNameStableCache(ServerSessionRegistry* registry,
                            const ServerSessionRecord& session,
                            const ServerPublicNameResolutionCacheKey& cache_key,
                            const engine_api::EngineUuid& object_uuid,
                            std::string_view canonical_name,
                            std::string_view object_class) {
  if (registry == nullptr || !cache_key.HasValidIdentity() || !cache_key.stable ||
      !scratchbird::core::uuid::IsEngineIdentityUuid(object_uuid) ||
      cache_key.database_uuid != session.database_uuid ||
      cache_key.effective_user_uuid.bytes != session.effective_user_uuid) return;
  constexpr std::size_t kMaxServerStablePublicNameResolutionCacheEntries = 8192;
  ServerPublicNameResolutionCacheRecord record;
  record.cache_key = cache_key;
  record.effective_user_uuid = session.effective_user_uuid;
  record.database_uuid = session.database_uuid;
  record.object_uuid = object_uuid;
  record.canonical_name = std::string(canonical_name);
  record.object_class = std::string(object_class);
  record.catalog_generation = session.catalog_generation;
  record.security_epoch = session.security_epoch;
  record.descriptor_epoch = session.descriptor_epoch;
  record.grant_epoch = session.grant_epoch;
  record.policy_generation = session.policy_generation;
  record.name_resolution_epoch = session.name_resolution_epoch;
  record.language_resource_epoch = session.language_resource_epoch;
  record.localized_name_epoch = session.localized_name_epoch;
  record.message_resource_epoch = session.message_resource_epoch;
  record.role_set_hash = session.role_set_hash;
  record.group_set_hash = session.group_set_hash;
  record.search_path_hash = cache_key.search_path_hash;
  record.language_profile = session.language_profile;
  record.language_tag = session.language_tag;
  record.input_syntax_profile = session.input_syntax_profile;
  record.input_language_fallback_tag = session.input_language_fallback_tag;
  record.common_resource_hash = session.common_resource_hash;
  record.resource_compatibility_identity = session.resource_compatibility_identity;
  record.resource_version_identity = session.resource_version_identity;
  record.generation = registry->next_public_name_resolution_cache_generation++;
  registry->stable_public_name_resolution_cache_by_key[cache_key] = std::move(record);
  registry->stable_public_name_resolution_cache_lru.erase(
      std::remove(registry->stable_public_name_resolution_cache_lru.begin(),
                  registry->stable_public_name_resolution_cache_lru.end(),
                  cache_key),
      registry->stable_public_name_resolution_cache_lru.end());
  registry->stable_public_name_resolution_cache_lru.push_back(cache_key);
  while (registry->stable_public_name_resolution_cache_by_key.size() >
             kMaxServerStablePublicNameResolutionCacheEntries &&
         !registry->stable_public_name_resolution_cache_lru.empty()) {
    registry->stable_public_name_resolution_cache_by_key.erase(
        registry->stable_public_name_resolution_cache_lru.front());
    registry->stable_public_name_resolution_cache_lru.pop_front();
  }
}

void StorePsNameCacheVariants(ServerSessionRegistry* registry,
                              const ServerSessionRecord& session,
                              const PsNameResolveRequest& request,
                              std::string_view identifier_profile,
                              const engine_api::EngineRequestContext& context,
                              const engine_api::EngineUuid& object_uuid,
                              std::string_view canonical_name,
                              std::string_view object_class,
                              std::uint64_t catalog_epoch,
                              std::uint64_t security_epoch) {
  if (registry == nullptr || object_uuid.is_nil()) return;
  std::vector<PsNameResolveRequest> requests;
  requests.push_back(request);
  if (!object_class.empty() && object_class != request.object_class) {
    auto actual = request;
    actual.object_class = std::string(object_class);
    requests.push_back(std::move(actual));
  }
  if (PsNameRelationLikeObjectClass(object_class) && request.object_class != "relation") {
    auto relation = request;
    relation.object_class = "relation";
    requests.push_back(std::move(relation));
  }
  for (const auto& cache_request : requests) {
    const auto cache_key =
        PsNameResolutionCacheKey(session, cache_request, identifier_profile);
    StorePsNameCache(registry,
                     session,
                     cache_key,
                     object_uuid,
                     canonical_name,
                     object_class,
                     catalog_epoch,
                     security_epoch);
    if (PsNameStableResolutionCacheable(context, object_class, object_uuid)) {
      StorePsNameStableCache(
          registry,
          session,
          PsNameStableResolutionCacheKey(session, cache_request, identifier_profile),
          object_uuid,
          canonical_name,
          object_class);
    }
  }
}

std::vector<std::uint8_t> EncodePsNameResolvePayload(std::string_view outcome,
                                                     const std::array<std::uint8_t, 16>& object_uuid,
                                                     std::string_view canonical_name,
                                                     std::string_view object_class,
                                                     std::uint64_t catalog_epoch,
                                                     std::uint64_t security_epoch,
                                                     std::string_view detail,
                                                     const engine_api::EngineResolvedResourceDescriptor*
                                                         resource_descriptor = nullptr) {
  std::vector<std::uint8_t> payload;
  PsNamePutString(&payload, outcome);
  PsNamePutUuid(&payload, object_uuid);
  PsNamePutString(&payload, canonical_name);
  PsNamePutString(&payload, object_class);
  PsNamePutU64(&payload, catalog_epoch);
  PsNamePutU64(&payload, security_epoch);
  PsNamePutString(&payload, detail);
  if (resource_descriptor != nullptr && resource_descriptor->present) {
    constexpr std::uint8_t kResourceDescriptorExtensionV1 = 1;
    PsNamePutU8(&payload, kResourceDescriptorExtensionV1);
    PsNamePutString(&payload, resource_descriptor->resource_family);
    PsNamePutString(&payload, resource_descriptor->canonical_name);
    PsNamePutUuid(&payload,
                  resource_descriptor->parent_resource_uuid.bytes);
    PsNamePutString(&payload, resource_descriptor->parent_canonical_name);
    PsNamePutUuid(&payload,
                  resource_descriptor->default_collation_uuid.bytes);
    PsNamePutString(&payload, resource_descriptor->default_collation_name);
    PsNamePutU64(&payload, resource_descriptor->resource_epoch);
    PsNamePutU64(&payload, resource_descriptor->family_epoch);
    PsNamePutString(&payload, resource_descriptor->family_version);
    PsNamePutU32(&payload, resource_descriptor->min_bytes);
    PsNamePutU32(&payload, resource_descriptor->max_bytes);
    std::uint8_t attributes = 0;
    if (resource_descriptor->variable_width) attributes |= 0x01u;
    if (resource_descriptor->default_for_parent) attributes |= 0x02u;
    if (resource_descriptor->case_insensitive) attributes |= 0x04u;
    if (resource_descriptor->accent_insensitive) attributes |= 0x08u;
    PsNamePutU8(&payload, attributes);
  }
  return payload;
}

struct PsPublicRelationColumnProjection {
  std::array<std::uint8_t, 16> column_uuid{};
  std::uint32_t ordinal = 0;
  std::string canonical_name_key;
  std::array<std::uint8_t, 16> type_descriptor_uuid{};
  std::string type_descriptor_kind;
  std::string canonical_type_name;
  std::string encoded_type_descriptor;
  parser::ipc::PublicRelationTypeShapeV1 type_shape;
  core::platform::Uuid datatype_descriptor_uuid;
  bool nullable = true;
  bool generated = false;
  bool identity_column = false;
  std::array<std::uint8_t, 16> charset_uuid{};
  std::string charset_canonical_name;
  std::array<std::uint8_t, 16> collation_uuid{};
  std::string collation_canonical_name;
  std::uint32_t character_length = 0;
  std::uint32_t charset_min_bytes = 0;
  std::uint32_t charset_max_bytes = 0;
  bool charset_variable_width = false;
  bool datatype_identity_present = false;
  std::uint64_t datatype_descriptor_generation = 0;
  std::array<std::uint8_t, 16> datatype_type_uuid{};
  std::uint64_t datatype_type_generation = 0;
  std::string datatype_codec_id;
  std::uint16_t datatype_codec_version = 0;
  std::uint64_t datatype_codec_generation = 0;
  std::uint32_t datatype_canonical_value_bytes = 0;
  std::uint8_t datatype_null_encoding = 0;
};

struct PsPublicRelationProjection {
  std::array<std::uint8_t, 16> descriptor_uuid{};
  std::array<std::uint8_t, 16> relation_uuid{};
  std::array<std::uint8_t, 16> schema_uuid{};
  std::uint64_t descriptor_generation = 0;
  std::uint64_t validated_resource_epoch = 0;
  std::array<std::uint8_t, 16> datatype_catalog_snapshot_uuid{};
  std::uint64_t datatype_catalog_generation = 0;
  std::uint64_t datatype_registry_generation = 0;
  std::vector<PsPublicRelationColumnProjection> columns;
};

struct PsPublicRelationProjectionResult {
  bool ok = false;
  PsPublicRelationProjection projection;
  ServerDiagnostic diagnostic;
};

ServerDiagnostic PsRelationProjectionDiagnostic(
    std::string code,
    std::string key,
    std::string safe_message,
    std::string reason = {}) {
  std::vector<ServerDiagnosticField> fields;
  if (!reason.empty()) fields.push_back({"reason", std::move(reason)});
  return sbps::IpcDiagnostic(std::move(code),
                             std::move(key),
                             std::move(safe_message),
                             std::move(fields));
}

ServerDiagnostic PsRelationProjectionEngineDiagnostic(
    const engine_api::EngineApiDiagnostic& diagnostic,
    std::string_view fallback_code,
    std::string_view fallback_key,
    std::string_view safe_message) {
  return PsRelationProjectionDiagnostic(
      diagnostic.code.empty() ? std::string(fallback_code) : diagnostic.code,
      diagnostic.message_key.empty() ? std::string(fallback_key)
                                     : diagnostic.message_key,
      std::string(safe_message),
      diagnostic.detail);
}

bool PsEncodedDescriptorHasExactField(std::string_view descriptor,
                                      std::string_view key,
                                      std::string_view expected_value) {
  engine_api::CatalogColumnMetadata fields;
  if (!engine_api::DecodeCatalogColumnMetadata(descriptor, &fields)) return false;
  const auto found = fields.text.find(std::string(key));
  return found != fields.text.end() && found->second == expected_value;
}

std::optional<std::string> PsPublicScalarMetadata(std::string_view descriptor) {
  engine_api::CatalogColumnMetadata fields;
  if (!engine_api::DecodeCatalogColumnMetadata(descriptor, &fields)) return std::nullopt;
  std::string scalar;
  // Only these non-identity shape fields belong in the scalar projection.
  // Catalog, column, datatype, charset and collation UUIDs stay in native fields.
  for (const auto key : {"canonical", "type", "width", "precision", "scale",
                         "timezone_profile_id", "nullable", "nullability", "dimension",
                         "element_type", "text_resource_storage", "character_length",
                         "encoding", "storage"}) {
    const auto found = fields.text.find(key);
    if (found == fields.text.end()) continue;
    if (found->second.empty() || found->second.find(';') != std::string::npos ||
        found->second.find('\0') != std::string::npos) return std::nullopt;
    if (!scalar.empty()) scalar += ';';
    scalar += key;
    scalar += '=';
    scalar += found->second;
  }
  if (!parser::ipc::relation_projection_detail::ScalarMetadata(scalar)) return std::nullopt;
  return scalar;
}

PsPublicRelationProjectionResult BuildPsPublicRelationProjection(
    const engine_api::EngineRequestContext& context,
    const engine_api::EngineUuid& resolved_relation_uuid) {
  PsPublicRelationProjectionResult result;
  if (context.local_transaction_id == 0 ||
      context.transaction_uuid.is_nil() ||
      context.resource_epoch == 0 ||
      !scratchbird::core::uuid::IsEngineIdentityUuid(resolved_relation_uuid)) {
    result.diagnostic = PsRelationProjectionDiagnostic(
        "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_REQUEST_INVALID",
        "parser_server_ipc.relation_descriptor_request_invalid",
        "Persisted relation projection requires an exact active transaction and current resource epoch.",
        "exact_transaction_and_resource_epoch_required");
    return result;
  }
  const auto loaded = engine_api::LoadMgaRelationStorageDescriptor(
      context, resolved_relation_uuid);
  if (!loaded.ok) {
    result.diagnostic = PsRelationProjectionEngineDiagnostic(
        loaded.diagnostic,
        "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_REQUIRED",
        "parser_server_ipc.relation_descriptor_required",
        "The persisted MGA relation descriptor is unavailable at the selected transaction snapshot.");
    return result;
  }
  const auto descriptor_uuid = PsNameUuidFromIdentity(
      loaded.descriptor.descriptor_uuid);
  const auto relation_uuid = PsNameUuidFromIdentity(
      loaded.descriptor.relation_uuid);
  const auto schema_uuid = PsNameUuidFromIdentity(
      loaded.descriptor.schema_uuid);
  if (!descriptor_uuid || !relation_uuid || !schema_uuid ||
      loaded.descriptor.relation_uuid != resolved_relation_uuid ||
      loaded.descriptor.descriptor_generation == 0 ||
      loaded.descriptor.columns.empty()) {
    result.diagnostic = PsRelationProjectionDiagnostic(
        loaded.descriptor.relation_uuid != resolved_relation_uuid
            ? "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_RELATION_MISMATCH"
            : "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_INVALID",
        loaded.descriptor.relation_uuid != resolved_relation_uuid
            ? "parser_server_ipc.relation_descriptor_relation_mismatch"
            : "parser_server_ipc.relation_descriptor_invalid",
        "The persisted MGA relation descriptor failed neutral projection validation.",
        "descriptor_identity_invalid");
    return result;
  }
  if (loaded.descriptor.columns.size() >
      kMaxPsRelationProjectionColumns) {
    result.diagnostic = PsRelationProjectionDiagnostic(
        "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_TOO_LARGE",
        "parser_server_ipc.relation_descriptor_too_large",
        "The persisted MGA relation descriptor exceeds the public projection limit.",
        "column_count_limit_exceeded");
    return result;
  }
  result.projection.descriptor_uuid = *descriptor_uuid;
  result.projection.relation_uuid = *relation_uuid;
  result.projection.schema_uuid = *schema_uuid;
  result.projection.descriptor_generation =
      loaded.descriptor.descriptor_generation;
  result.projection.validated_resource_epoch = context.resource_epoch;
  const auto datatype_catalog_snapshot_uuid =
      PsNameUuidFromIdentity(context.datatype_catalog_snapshot_uuid);
  if (!datatype_catalog_snapshot_uuid ||
      context.datatype_catalog_generation == 0 ||
      context.datatype_registry_generation == 0) {
    result.diagnostic = PsRelationProjectionDiagnostic(
        "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_INVALID",
        "parser_server_ipc.relation_descriptor_invalid",
        "The engine datatype registry snapshot identity is invalid.",
        "datatype_registry_snapshot_invalid");
    return result;
  }
  result.projection.datatype_catalog_snapshot_uuid =
      *datatype_catalog_snapshot_uuid;
  result.projection.datatype_catalog_generation =
      context.datatype_catalog_generation;
  result.projection.datatype_registry_generation =
      context.datatype_registry_generation;
  result.projection.columns.reserve(loaded.descriptor.columns.size());
  std::set<engine_api::EngineUuid> column_uuids;
  std::set<std::uint32_t> ordinals;
  for (const auto& source : loaded.descriptor.columns) {
    const auto column_uuid =
        PsNameUuidFromIdentity(source.column_uuid);
    const auto type_descriptor_uuid = PsNameUuidFromIdentity(
        source.value_descriptor.descriptor_uuid);
    if (!column_uuid || !type_descriptor_uuid ||
        source.canonical_name_key.empty() ||
        source.canonical_name_key.size() >
            kMaxPsRelationMetadataTextBytes ||
        source.value_descriptor.descriptor_kind.empty() ||
        source.value_descriptor.descriptor_kind.size() >
            kMaxPsRelationMetadataTextBytes ||
        source.value_descriptor.canonical_type_name.empty() ||
        source.value_descriptor.canonical_type_name.size() >
            kMaxPsRelationMetadataTextBytes ||
        source.value_descriptor.encoded_descriptor.empty() ||
        source.value_descriptor.encoded_descriptor.size() >
            kMaxPsEncodedTypeDescriptorBytes ||
        !column_uuids.insert(source.column_uuid).second ||
        !ordinals.insert(source.ordinal).second) {
      result.diagnostic = PsRelationProjectionDiagnostic(
          "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_INVALID",
          "parser_server_ipc.relation_descriptor_invalid",
          "A persisted MGA relation column failed neutral projection validation.",
          "column_descriptor_invalid");
      return result;
    }
    PsPublicRelationColumnProjection column;
    column.column_uuid = *column_uuid;
    column.ordinal = source.ordinal;
    column.canonical_name_key = source.canonical_name_key;
    column.type_descriptor_uuid = *type_descriptor_uuid;
    column.type_descriptor_kind =
        source.value_descriptor.descriptor_kind;
    column.canonical_type_name =
        source.value_descriptor.canonical_type_name;
    column.encoded_type_descriptor =
        source.value_descriptor.encoded_descriptor;
    column.datatype_descriptor_uuid = source.value_descriptor.datatype_descriptor_uuid;
    column.nullable = source.nullable;
    column.generated = source.generated;
    column.identity_column = source.identity_column;
    column.character_length = source.character_length;

    if (!scratchbird::core::uuid::IsEngineIdentityUuid(source.value_descriptor.datatype_descriptor_uuid) ||
        source.value_descriptor.datatype_descriptor_generation == 0 ||
        source.value_descriptor.datatype_cohort != engine_api::EngineDatatypeCohort{
            context.datatype_catalog_snapshot_uuid, context.datatype_catalog_generation,
            context.datatype_registry_generation} ||
        !scratchbird::core::uuid::IsEngineIdentityUuid(source.value_descriptor.type_uuid)) {
      result.diagnostic = PsRelationProjectionDiagnostic(
          "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_INVALID",
          "parser_server_ipc.relation_descriptor_invalid",
          "A persisted datatype descriptor has no exact binary catalog binding.",
          "binary_datatype_binding_required");
      return result;
    }
    const auto* datatype_identity =
        scratchbird::core::datatypes::FindDatatypeTypeCodecIdentityV3(
            context.datatype_catalog_snapshot_uuid,
            context.datatype_catalog_generation,
            context.datatype_registry_generation,
            source.value_descriptor.datatype_descriptor_uuid,
            source.value_descriptor.datatype_descriptor_generation);
    if (!datatype_identity || datatype_identity->legacy_fields.type_uuid != source.value_descriptor.type_uuid) {
      result.diagnostic = PsRelationProjectionDiagnostic(
          "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_INVALID",
          "parser_server_ipc.relation_descriptor_invalid",
          "The persisted datatype binding is unavailable in the exact catalog snapshot.",
          "datatype_catalog_binding_mismatch");
      return result;
    }
    engine_api::CatalogColumnMetadata stored_fields;
    if (!engine_api::DecodeCatalogColumnMetadata(source.value_descriptor.encoded_descriptor,
                                                 &stored_fields) ||
        !ProjectStoredDecimalCodecProfile(stored_fields,
            datatype_identity->legacy_fields.canonical_binary_type_code,
            &column.type_shape.decimal_codec_profile)) {
      result.diagnostic = PsRelationProjectionDiagnostic(
          "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_INVALID",
          "parser_server_ipc.relation_descriptor_invalid",
          "A persisted parameterized codec binding is incomplete or contradictory.",
          "decimal_codec_profile_invalid");
      return result;
    }
    if (datatype_identity) {
      const bool exact_variable_width_text = scratchbird::core::datatypes::
          IsExactCanonicalTextTypeCodecIdentityV1(datatype_identity->legacy_fields);
      const auto type_uuid =
          PsNameUuidFromIdentity(datatype_identity->legacy_fields.type_uuid);
      if (!type_uuid || datatype_identity->legacy_fields.descriptor_generation == 0 ||
          datatype_identity->legacy_fields.type_generation == 0 ||
          datatype_identity->legacy_fields.codec_id.empty() ||
          datatype_identity->legacy_fields.codec_id.size() >
              kMaxPsRelationMetadataTextBytes ||
          datatype_identity->legacy_fields.codec_version == 0 ||
          datatype_identity->legacy_fields.codec_generation == 0 ||
          (datatype_identity->legacy_fields.canonical_value_bytes == 0 &&
           !datatype_identity->legacy_fields.canonical_value_variable_width &&
           !(datatype_identity->legacy_fields.canonical_value_exact_zero_is_width_marker &&
             datatype_identity->legacy_fields.canonical_value_minimum_bytes != 0 &&
             datatype_identity->legacy_fields.canonical_value_minimum_bytes ==
                 datatype_identity->legacy_fields.canonical_value_maximum_bytes)) ||
          (datatype_identity->legacy_fields.null_encoding_code != 1 &&
           datatype_identity->legacy_fields.null_encoding_code != 2)) {
        result.diagnostic = PsRelationProjectionDiagnostic(
            "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_INVALID",
            "parser_server_ipc.relation_descriptor_invalid",
            "A datatype registry row failed exact public projection validation.",
            "datatype_registry_row_invalid");
        return result;
      }
      column.datatype_identity_present = true;
      column.datatype_descriptor_generation =
          datatype_identity->legacy_fields.descriptor_generation;
      column.datatype_type_uuid = *type_uuid;
      column.datatype_type_generation =
          datatype_identity->legacy_fields.type_generation;
      column.datatype_codec_id = datatype_identity->legacy_fields.codec_id;
      column.datatype_codec_version = datatype_identity->legacy_fields.codec_version;
      column.datatype_codec_generation =
          datatype_identity->legacy_fields.codec_generation;
      column.datatype_canonical_value_bytes =
          datatype_identity->legacy_fields.canonical_value_bytes;
      column.datatype_null_encoding =
          datatype_identity->legacy_fields.null_encoding_code;
    }

    if (!source.charset_uuid.is_nil()) {
      const auto charset_uuid = PsNameUuidFromIdentity(source.charset_uuid);
      if (!charset_uuid) {
        result.diagnostic = PsRelationProjectionDiagnostic(
            "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_RESOURCE_MISMATCH",
            "parser_server_ipc.relation_descriptor_resource_mismatch",
            "A persisted relation column has an invalid charset identity.",
            "charset_uuid_invalid");
        return result;
      }
      const auto charset = engine_api::LookupEngineResourceDescriptorByUuid(
          context, source.charset_uuid, "charset");
      if (!charset.ok) {
        result.diagnostic = PsRelationProjectionEngineDiagnostic(
            charset.diagnostic,
            "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_RESOURCE_MISMATCH",
            "parser_server_ipc.relation_descriptor_resource_mismatch",
            "The persisted relation charset identity is not valid at the selected transaction snapshot.");
        return result;
      }
      const auto& resource = charset.resource_descriptor;
      const bool text_large_object = PsEncodedDescriptorHasExactField(
          source.value_descriptor.encoded_descriptor,
          "text_resource_storage",
          "large_object");
      if (!resource.present || resource.resource_family != "charset" ||
          resource.resource_uuid != source.charset_uuid ||
          resource.canonical_name.empty() ||
          resource.canonical_name.size() >
              kMaxPsRelationMetadataTextBytes ||
          resource.resource_epoch != context.resource_epoch ||
          resource.min_bytes == 0 ||
          resource.max_bytes < resource.min_bytes ||
          (text_large_object ? source.character_length != 0
                             : source.character_length == 0)) {
        result.diagnostic = PsRelationProjectionDiagnostic(
            "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_RESOURCE_MISMATCH",
            "parser_server_ipc.relation_descriptor_resource_mismatch",
            "The persisted relation charset descriptor is inconsistent with resource authority.",
            "charset_descriptor_mismatch");
        return result;
      }
      column.charset_uuid = *charset_uuid;
      column.charset_canonical_name = resource.canonical_name;
      column.charset_min_bytes = resource.min_bytes;
      column.charset_max_bytes = resource.max_bytes;
      column.charset_variable_width = resource.variable_width;
    } else if (!source.collation_uuid.is_nil() ||
               source.character_length != 0) {
      result.diagnostic = PsRelationProjectionDiagnostic(
          "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_RESOURCE_MISMATCH",
          "parser_server_ipc.relation_descriptor_resource_mismatch",
          "A persisted relation column has incomplete text resource identity.",
          "charset_identity_required");
      return result;
    }

    if (!source.collation_uuid.is_nil()) {
      const auto collation_uuid =
          PsNameUuidFromIdentity(source.collation_uuid);
      if (!collation_uuid || source.charset_uuid.is_nil()) {
        result.diagnostic = PsRelationProjectionDiagnostic(
            "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_RESOURCE_MISMATCH",
            "parser_server_ipc.relation_descriptor_resource_mismatch",
            "A persisted relation column has an invalid collation identity.",
            "collation_uuid_invalid");
        return result;
      }
      const auto collation = engine_api::LookupEngineResourceDescriptorByUuid(
          context, source.collation_uuid, "collation");
      if (!collation.ok) {
        result.diagnostic = PsRelationProjectionEngineDiagnostic(
            collation.diagnostic,
            "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_RESOURCE_MISMATCH",
            "parser_server_ipc.relation_descriptor_resource_mismatch",
            "The persisted relation collation identity is not valid at the selected transaction snapshot.");
        return result;
      }
      const auto& resource = collation.resource_descriptor;
      if (!resource.present || resource.resource_family != "collation" ||
          resource.resource_uuid != source.collation_uuid ||
          resource.parent_resource_uuid != source.charset_uuid ||
          resource.canonical_name.empty() ||
          resource.canonical_name.size() >
              kMaxPsRelationMetadataTextBytes ||
          resource.resource_epoch != context.resource_epoch) {
        result.diagnostic = PsRelationProjectionDiagnostic(
            "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_RESOURCE_MISMATCH",
            "parser_server_ipc.relation_descriptor_resource_mismatch",
            "The persisted relation collation descriptor is inconsistent with resource authority.",
            "collation_charset_relationship_mismatch");
        return result;
      }
      column.collation_uuid = *collation_uuid;
      column.collation_canonical_name = resource.canonical_name;
    }
    result.projection.columns.push_back(std::move(column));
  }
  result.ok = true;
  return result;
}

std::optional<std::vector<std::uint8_t>>
EncodePsNameResolvePayloadV3(
    std::string_view outcome,
    const std::array<std::uint8_t, 16>& object_uuid,
    std::string_view canonical_name,
    std::string_view object_class,
    std::uint64_t catalog_epoch,
    std::uint64_t security_epoch,
    std::string_view detail,
    const PsPublicRelationProjection* relation_projection) {
  if (canonical_name.size() > kMaxPsRelationMetadataTextBytes ||
      object_class.size() > kMaxPsRelationMetadataTextBytes ||
      detail.size() > kMaxPsRelationMetadataTextBytes) {
    return std::nullopt;
  }
  auto payload = EncodePsNameResolvePayload(outcome,
                                            object_uuid,
                                            canonical_name,
                                            object_class,
                                            catalog_epoch,
                                            security_epoch,
                                            detail);
  PsNamePutU8(&payload, relation_projection == nullptr ? 0 : 1);
  if (relation_projection == nullptr) return payload;

  parser::ipc::PublicRelationProjectionV4 projection;
  projection.descriptor_uuid = core::platform::Uuid{relation_projection->descriptor_uuid};
  projection.relation_uuid = core::platform::Uuid{relation_projection->relation_uuid};
  projection.schema_uuid = core::platform::Uuid{relation_projection->schema_uuid};
  projection.datatype_catalog_snapshot_uuid = core::platform::Uuid{relation_projection->datatype_catalog_snapshot_uuid};
  projection.descriptor_generation = relation_projection->descriptor_generation;
  projection.validated_resource_epoch = relation_projection->validated_resource_epoch;
  projection.datatype_catalog_generation = relation_projection->datatype_catalog_generation;
  projection.datatype_registry_generation = relation_projection->datatype_registry_generation;
  for (const auto& column : relation_projection->columns) {
    parser::ipc::PublicRelationProjectionColumnV4 target;
    target.column_uuid = core::platform::Uuid{column.column_uuid};
    target.ordinal = column.ordinal;
    target.canonical_name = column.canonical_name_key;
    target.descriptor_uuid = core::platform::Uuid{column.type_descriptor_uuid};
    target.descriptor_kind = column.type_descriptor_kind;
    target.canonical_type_name = column.canonical_type_name;
    const auto scalar_metadata = PsPublicScalarMetadata(column.encoded_type_descriptor);
    if (!scalar_metadata) return std::nullopt;
    target.scalar_metadata = *scalar_metadata;
    target.shape.decimal_codec_profile = column.type_shape.decimal_codec_profile;
    target.datatype_descriptor_uuid = column.datatype_descriptor_uuid;
    target.nullable = column.nullable;
    target.generated = column.generated;
    target.identity_column = column.identity_column;
    target.charset_uuid = core::platform::Uuid{column.charset_uuid};
    target.charset_name = column.charset_canonical_name;
    target.collation_uuid = core::platform::Uuid{column.collation_uuid};
    target.collation_name = column.collation_canonical_name;
    target.character_length = column.character_length;
    target.charset_min_bytes = column.charset_min_bytes;
    target.charset_max_bytes = column.charset_max_bytes;
    target.charset_variable_width = column.charset_variable_width;
    target.descriptor_generation = column.datatype_descriptor_generation;
    target.type_uuid = core::platform::Uuid{column.datatype_type_uuid};
    target.type_generation = column.datatype_type_generation;
    target.codec_id = column.datatype_codec_id;
    target.codec_version = column.datatype_codec_version;
    target.codec_generation = column.datatype_codec_generation;
    target.canonical_value_width = column.datatype_canonical_value_bytes;
    target.null_encoding = column.datatype_null_encoding;
    if (!parser::ipc::relation_projection_detail::ScalarMetadata(target.scalar_metadata))
      return std::nullopt;
    // Descriptor shape is scalar metadata; identities are separate native fields.
    std::string_view remaining = target.scalar_metadata;
    while (!remaining.empty()) {
      const auto delimiter = remaining.find(';');
      const auto field = remaining.substr(0, delimiter);
      const auto equal = field.find('=');
      const auto key = field.substr(0, equal), value = field.substr(equal + 1);
      std::optional<std::uint32_t>* number = nullptr;
      if (key == "width") number = &target.shape.width;
      else if (key == "precision") number = &target.shape.precision;
      else if (key == "scale") number = &target.shape.scale;
      if (number) {
        std::uint32_t parsed = 0;
        const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), parsed);
        if (error != std::errc{} || end != value.data() + value.size()) return std::nullopt;
        *number = parsed;
      } else if (key == "timezone_profile_id") target.shape.timezone_profile_id = value;
      else if (key == "nullable" && value != (column.nullable ? "true" : "false")) return std::nullopt;
      else if (key == "nullability" && value != (column.nullable ? "nullable" : "non_null")) return std::nullopt;
      if (delimiter == std::string_view::npos) break;
      remaining.remove_prefix(delimiter + 1);
    }
    if (target.shape.scale && (!target.shape.precision || *target.shape.scale > *target.shape.precision))
      return std::nullopt;
    projection.columns.push_back(std::move(target));
  }
  std::vector<std::uint8_t> extension;
  if (!parser::ipc::EncodePublicRelationProjectionV4(projection,
          kMaxPsRelationProjectionBytes, &extension)) return std::nullopt;
  PsNamePutU8(&payload, parser::ipc::kPublicRelationProjectionKindV4);
  PsNamePutU8(&payload, parser::ipc::kPublicRelationProjectionVersionV4);
  PsNamePutU32(&payload, static_cast<std::uint32_t>(extension.size()));
  payload.insert(payload.end(), extension.begin(), extension.end());
  return payload;
}

struct PsNameV3PayloadResult {
  bool ok = false;
  std::vector<std::uint8_t> payload;
  ServerDiagnostic diagnostic;
};

struct PsNameSemanticDetailResult {
  bool ok = true;
  std::string detail;
  ServerDiagnostic diagnostic;
};

// SB_SERVER_GLOBAL_AGGREGATE_VIEW_SEMANTIC_DETAIL_V1_BEGIN
std::optional<std::string> EncodeGlobalAggregateViewSemanticDetail(
    const engine_api::EngineResolvedSemanticProjection& projection) {
  const auto expected_result =
      engine_api::EngineGlobalAggregateAvgIntegerResultDescriptor();
  if (!projection.present ||
      projection.marker != engine_api::kEngineGlobalAggregateViewMarkerV1 ||
      projection.projection_descriptor.descriptor_uuid.is_nil() ||
      projection.projection_descriptor.descriptor_kind !=
          "global_aggregate_view" ||
      projection.projection_descriptor.canonical_type_name !=
          engine_api::kEngineGlobalAggregateViewMarkerV1 ||
      projection.projection_descriptor.encoded_descriptor.empty() ||
      projection.descriptor_generation == 0 ||
      projection.result_alias.empty() ||
      projection.result_descriptor.descriptor_kind !=
          expected_result.descriptor_kind ||
      projection.result_descriptor.canonical_type_name !=
          expected_result.canonical_type_name ||
      projection.result_descriptor.encoded_descriptor !=
          expected_result.encoded_descriptor) {
    return std::nullopt;
  }

  namespace fields = scratchbird::wire::projection_fields;
  return fields::Encode({"gavs1", projection.marker,
      fields::Identity(projection.projection_descriptor.descriptor_uuid),
      std::to_string(projection.descriptor_generation),
      projection.projection_descriptor.descriptor_kind,
      projection.projection_descriptor.canonical_type_name,
      projection.projection_descriptor.encoded_descriptor,
      projection.result_alias, projection.result_descriptor.descriptor_kind,
      projection.result_descriptor.canonical_type_name,
      projection.result_descriptor.encoded_descriptor});
}

std::optional<std::string> EncodeRelationProjectionViewSemanticDetail(
    const engine_api::EngineResolvedSemanticProjection& projection) {
  const bool v1 = projection.marker ==
                  engine_api::kEngineRelationProjectionViewMarkerV1;
  const bool v2 = projection.marker ==
                  engine_api::kEngineRelationProjectionViewMarkerV2;
  const std::size_t expected_output_count = v1 ? 2u : 1u;
  if (!projection.present ||
      (!v1 && !v2) ||
      projection.projection_descriptor.descriptor_uuid.is_nil() ||
      projection.projection_descriptor.descriptor_kind !=
          "relation_projection_view" ||
      projection.projection_descriptor.canonical_type_name !=
          projection.marker ||
      projection.projection_descriptor.encoded_descriptor.empty() ||
      projection.descriptor_generation == 0 ||
      projection.ordered_outputs.size() != expected_output_count) {
    return std::nullopt;
  }

  std::set<engine_api::EngineUuid> identities = {
      projection.projection_descriptor.descriptor_uuid};
  std::set<std::string> names;
  for (std::size_t index = 0; index < projection.ordered_outputs.size();
       ++index) {
    const auto& output = projection.ordered_outputs[index];
    if (output.ordinal != index || output.output_name.empty() ||
        output.output_column_uuid.is_nil() ||
        output.output_type.type_descriptor_uuid.is_nil() ||
        output.output_type.descriptor_kind.empty() ||
        output.output_type.canonical_type_name.empty() ||
        output.output_type.encoded_descriptor.empty() ||
        !identities.insert(output.output_column_uuid).second ||
        !identities.insert(
             output.output_type.type_descriptor_uuid).second ||
        !names.insert(output.output_name).second) {
      return std::nullopt;
    }
  }

  namespace fields = scratchbird::wire::projection_fields;
  std::vector<std::string> packed = {
      v1 ? "rpvs1" : "rpvd2", projection.marker,
      fields::Identity(projection.projection_descriptor.descriptor_uuid),
      std::to_string(projection.descriptor_generation),
      std::to_string(expected_output_count)};
  for (const auto& output : projection.ordered_outputs) {
    const std::vector<std::string> item = {
        std::to_string(output.ordinal), output.output_name,
        fields::Identity(output.output_column_uuid),
        fields::Identity(output.output_type.type_descriptor_uuid),
        output.output_type.descriptor_kind, output.output_type.canonical_type_name,
        output.output_type.encoded_descriptor, output.nullable ? "1" : "0"};
    packed.insert(packed.end(), item.begin(), item.end());
  }
  return fields::Encode(packed);
}
// SB_SERVER_GLOBAL_AGGREGATE_VIEW_SEMANTIC_DETAIL_V1_END

PsNameSemanticDetailResult BuildPsNameSemanticDetail(
    const engine_api::EngineRequestContext& context,
    const engine_api::EngineUuid& object_uuid,
    std::string_view object_class,
    std::string_view ordinary_detail,
    const engine_api::EngineResolvedSemanticProjection*
        resolved_semantic_projection) {
  PsNameSemanticDetailResult result;
  result.detail = std::string(ordinary_detail);
  if (PsNameLower(std::string(object_class)) != "view") return result;

  if (resolved_semantic_projection != nullptr &&
      resolved_semantic_projection->present) {
    const auto encoded =
        (resolved_semantic_projection->marker ==
                 engine_api::kEngineRelationProjectionViewMarkerV1 ||
         resolved_semantic_projection->marker ==
                 engine_api::kEngineRelationProjectionViewMarkerV2)
            ? EncodeRelationProjectionViewSemanticDetail(
                  *resolved_semantic_projection)
            : resolved_semantic_projection->marker ==
                      engine_api::kEngineGlobalAggregateViewMarkerV1
                  ? EncodeGlobalAggregateViewSemanticDetail(
                        *resolved_semantic_projection)
                  : std::optional<std::string>{};
    if (!encoded) {
      result.ok = false;
      result.detail.clear();
      result.diagnostic = PsRelationProjectionDiagnostic(
          "PARSER_SERVER_IPC.VIEW_DESCRIPTOR_INVALID",
          "parser_server_ipc.view_descriptor_invalid",
          "The exact engine-owned persisted view semantic descriptor is invalid.",
          "engine_view_semantic_descriptor_invalid");
      return result;
    }
    result.detail = *encoded;
    return result;
  }

  const auto aggregate_view =
      engine_api::DescribeEngineGlobalAggregateView(
          context, object_uuid);
  if (aggregate_view.diagnostic.error) {
    result.ok = false;
    result.detail.clear();
    result.diagnostic = PsRelationProjectionEngineDiagnostic(
        aggregate_view.diagnostic,
        "PARSER_SERVER_IPC.VIEW_DESCRIPTOR_INVALID",
        "parser_server_ipc.view_descriptor_invalid",
        "The exact engine-owned persisted view descriptor is invalid or not visible.");
    return result;
  }
  if (aggregate_view.present) {
    engine_api::EngineResolvedSemanticProjection projection;
    projection.present = true;
    projection.marker = engine_api::kEngineGlobalAggregateViewMarkerV1;
    projection.projection_descriptor =
        engine_api::EngineGlobalAggregateViewSemanticDescriptor(
            aggregate_view);
    projection.descriptor_generation =
        aggregate_view.view_descriptor_generation;
    projection.result_alias = aggregate_view.result_alias;
    projection.result_descriptor = aggregate_view.result_descriptor;
    const auto encoded =
        EncodeGlobalAggregateViewSemanticDetail(projection);
    if (!encoded) {
      result.ok = false;
      result.detail.clear();
      result.diagnostic = PsRelationProjectionDiagnostic(
          "PARSER_SERVER_IPC.VIEW_DESCRIPTOR_INVALID",
          "parser_server_ipc.view_descriptor_invalid",
          "The exact engine-owned persisted view semantic descriptor is invalid.",
          "global_aggregate_view_semantic_descriptor_invalid");
      return result;
    }
    result.detail = *encoded;
    return result;
  }

  const auto relation_view =
      engine_api::DescribeEngineRelationProjectionView(
          context, object_uuid);
  if (relation_view.diagnostic.error) {
    result.ok = false;
    result.detail.clear();
    result.diagnostic = PsRelationProjectionEngineDiagnostic(
        relation_view.diagnostic,
        "PARSER_SERVER_IPC.VIEW_DESCRIPTOR_INVALID",
        "parser_server_ipc.view_descriptor_invalid",
        "The exact engine-owned persisted relation-view descriptor is invalid or not visible.");
    return result;
  }
  if (relation_view.present) {
    engine_api::EngineResolvedSemanticProjection projection;
    projection.present = true;
    projection.marker = relation_view.marker;
    projection.projection_descriptor =
        engine_api::EngineRelationProjectionViewSemanticDescriptor(
            relation_view);
    projection.descriptor_generation =
        relation_view.view_descriptor_generation;
    projection.ordered_outputs =
        engine_api::EngineRelationProjectionViewSemanticOutputs(
            relation_view);
    const auto encoded =
        EncodeRelationProjectionViewSemanticDetail(projection);
    if (!encoded) {
      result.ok = false;
      result.detail.clear();
      result.diagnostic = PsRelationProjectionDiagnostic(
          "PARSER_SERVER_IPC.VIEW_DESCRIPTOR_INVALID",
          "parser_server_ipc.view_descriptor_invalid",
          "The exact engine-owned persisted relation-view semantic descriptor is invalid.",
          "relation_projection_view_semantic_descriptor_invalid");
      return result;
    }
    result.detail = *encoded;
    return result;
  }

  const auto descriptor =
      engine_api::DescribeEngineCatalogRelationProjectionView(
          context, object_uuid);
  if (descriptor.diagnostic.error) {
    result.ok = false;
    result.detail.clear();
    result.diagnostic = PsRelationProjectionEngineDiagnostic(
        descriptor.diagnostic,
        "PARSER_SERVER_IPC.VIEW_DESCRIPTOR_INVALID",
        "parser_server_ipc.view_descriptor_invalid",
        "The exact engine-owned persisted view descriptor is invalid or not visible.");
    return result;
  }
  if (!descriptor.present) return result;

  const bool supported_variant =
      descriptor.semantic_variant ==
          engine_api::kRelationDescriptorProjectionTypeInventoryVariantV1 ||
      descriptor.semantic_variant ==
          engine_api::kRelationDescriptorProjectionCharsetInventoryVariantV1;
  if (!supported_variant) {
    result.ok = false;
    result.detail.clear();
    result.diagnostic = PsRelationProjectionDiagnostic(
        "PARSER_SERVER_IPC.VIEW_DESCRIPTOR_INVALID",
        "parser_server_ipc.view_descriptor_invalid",
        "The exact engine-owned persisted view descriptor has an unsupported semantic variant.",
        "semantic_variant_unsupported");
    return result;
  }
  result.detail =
      std::string(engine_api::kRelationDescriptorProjectionMarkerV1) + ":" +
      descriptor.semantic_variant;
  return result;
}

PsNameV3PayloadResult BuildPsNameResolvedPayloadV3(
    const PsNameResolveRequest& decoded,
    const engine_api::EngineRequestContext& context,
    const std::array<std::uint8_t, 16>& object_uuid,
    std::string_view canonical_name,
    std::string_view object_class,
    std::uint64_t catalog_epoch,
    std::uint64_t security_epoch,
    std::string_view detail) {
  PsNameV3PayloadResult result;
  std::optional<PsPublicRelationProjection> projection;
  if (decoded.include_persisted_relation_descriptor) {
    engine_api::EngineUuid relation_uuid;
    relation_uuid.bytes = object_uuid;
    const auto built = BuildPsPublicRelationProjection(
        context, relation_uuid);
    if (!built.ok) {
      result.diagnostic = built.diagnostic;
      return result;
    }
    projection = built.projection;
  }
  auto encoded = EncodePsNameResolvePayloadV3(
      "resolved",
      object_uuid,
      canonical_name,
      object_class,
      catalog_epoch,
      security_epoch,
      detail,
      projection ? &*projection : nullptr);
  if (!encoded) {
    result.diagnostic = PsRelationProjectionDiagnostic(
        "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_TOO_LARGE",
        "parser_server_ipc.relation_descriptor_too_large",
        "The persisted MGA relation descriptor exceeds the public projection limit.",
        "encoded_projection_limit_exceeded");
    return result;
  }
  result.ok = true;
  result.payload = std::move(*encoded);
  return result;
}

std::vector<std::uint8_t> ResolveNamePublicFrame(const sbps::Frame& frame,
                                                 const HostedEngineState& engine_state,
                                                 ServerSessionRegistry* session_registry) {
  const auto trace_begin = std::chrono::steady_clock::now();
  const bool transaction_routed =
      frame.header.payload_schema_id == sbps::kSchemaResolveNameRequestV2 ||
      frame.header.payload_schema_id == sbps::kSchemaResolveNameRequestV3;
  const bool relation_projection_schema =
      frame.header.payload_schema_id == sbps::kSchemaResolveNameRequestV3;
  const std::uint32_t response_schema =
      relation_projection_schema
          ? sbps::kSchemaResolveNameResultV3
          : transaction_routed ? sbps::kSchemaResolveNameResultV2
                               : sbps::kSchemaResolveNameResultV1;
  if (!PsNameSessionBound(session_registry, frame.header.session_uuid)) {
    return ErrorFrame({sbps::IpcDiagnostic("PARSER_SERVER_IPC.SESSION_REQUIRED",
                                           "parser_server_ipc.session_required",
                                           "Public name resolution requires a bound server session.")},
                      frame.header.request_uuid,
                      frame.header.sequence_number,
                      static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
  }
  if (!PsNameHasOpenDatabase(engine_state)) {
    return ErrorFrame({sbps::IpcDiagnostic("PARSER_SERVER_IPC.ATTACH_DATABASE_UNAVAILABLE",
                                           "parser_server_ipc.attach_database_unavailable",
                                           "No hosted database is available for public name resolution.")},
                      frame.header.request_uuid,
                      frame.header.sequence_number,
                      static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
  }
  const auto decoded = DecodePsNameResolveRequest(frame.payload,
                                                  frame.header.payload_schema_id);
  if (!decoded || decoded->presented_name.empty()) {
    return ErrorFrame({sbps::IpcDiagnostic(
                          relation_projection_schema
                              ? "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_REQUEST_INVALID"
                              : "PARSER_SERVER_IPC.RESOLVE_NAME_INVALID",
                          relation_projection_schema
                              ? "parser_server_ipc.relation_descriptor_request_invalid"
                              : "parser_server_ipc.resolve_name_invalid",
                          "The public name-resolution request is malformed.")},
                      frame.header.request_uuid,
                      frame.header.sequence_number,
                      static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
  }
  std::optional<ServerSessionRecord> session;
  std::unique_lock<std::mutex> transaction_lock;
  if (session_registry != nullptr) {
    const auto found = session_registry->sessions_by_uuid.find(
        scratchbird::core::platform::Uuid{frame.header.session_uuid});
    if (found != session_registry->sessions_by_uuid.end()) {
      // PART B S3 (owner 2026-11-20..26: the engine stores and uses names as given; splitting dotted text, folding, quoting, search
      // paths and language fallback are the PARSER's, and the engine uses names only in the exact UUID<->path.name procedures): the
      // dotted-TEXT name-resolve frame (7001-7008) carries ONE presented text that the server would have to split, quote-parse and
      // fold (PsNameLower, the virtual sys.* match, PsNameSplitPresentedName, the profile canonicalisation, the name caches), and
      // whose language is the session's, not an explicit one. On a NATIVE session it is refused FIRST, before any of that runs
      // (and before the legacy default-transaction gating): a native parser resolves by ListNames (list-and-compare in its own
      // rules) and sends the stored spelling or UUIDs; the wire for that is S5 (ListNames over the wire; the frame will carry atoms
      // and an explicit language). When the frame asked for the persisted relation descriptor, the old path built a native context
      // (EngineContextForSessionProjection sets native_served_facts) and reached the exact matcher with the server's FOLDED text;
      // that no longer happens. The legacy text path below is unchanged and is legacy-cut work.
      if (found->second.native_served_facts != nullptr) {
        return ErrorFrame(
            {PsRelationProjectionDiagnostic(
                "ENGINE.NATIVE.WIRE_NAME_RESOLVE_S5",
                "engine.native.wire_name_resolve_s5",
                "A native session resolves names by listing a scope's names, not by dotted text.",
                "dotted_text_name_resolve_refused_on_native_session")},
            frame.header.request_uuid,
            frame.header.sequence_number,
            static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
      }
      if (found->second.detached_recovery_quarantined) {
        return ErrorFrame(
            {sbps::IpcDiagnostic(
                "PARSER_SERVER_IPC.SESSION_RECOVERY_QUARANTINED",
                "parser_server_ipc.session_recovery_quarantined",
                "Name resolution is blocked while detached transaction finality awaits engine recovery.")},
            frame.header.request_uuid,
            frame.header.sequence_number,
            static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
      }
      if (found->second.transaction_mutex != nullptr) {
        transaction_lock =
            std::unique_lock<std::mutex>(*found->second.transaction_mutex);
      }
      const bool exact_frame_binding =
          !sbps::IsZeroUuid(frame.header.connection_uuid) &&
          !sbps::IsZeroUuid(frame.header.session_uuid) &&
          !sbps::IsZeroUuid(found->second.connection_uuid) &&
          frame.header.session_uuid == found->second.session_uuid &&
          frame.header.connection_uuid == found->second.connection_uuid;
      if (!exact_frame_binding) {
        return ErrorFrame(
            {sbps::IpcDiagnostic(
                "PARSER_SERVER_IPC.ROUTE_ASSOCIATION_MISMATCH",
                "parser_server_ipc.route_association_mismatch",
                "Name resolution requires exact connection, header, and session binding.")},
            frame.header.request_uuid,
            frame.header.sequence_number,
            static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
      }
      if (transaction_routed) {
        const bool exact_binding =
            !sbps::IsZeroUuid(decoded->session_uuid) &&
            frame.header.session_uuid == decoded->session_uuid &&
            found->second.session_uuid == decoded->session_uuid;
        if (!exact_binding) {
          return ErrorFrame(
              {sbps::IpcDiagnostic(
                  "PARSER_SERVER_IPC.ROUTE_ASSOCIATION_MISMATCH",
                  "parser_server_ipc.route_association_mismatch",
                  "Transaction-routed name resolution requires exact connection, header, payload, and session binding.")},
              frame.header.request_uuid,
              frame.header.sequence_number,
              static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
        }
        if (!found->second.transaction_routing_v2_negotiated) {
          return ErrorFrame(
              {sbps::IpcDiagnostic(
                  "PARSER_SERVER_IPC.TRANSACTION_ROUTING_V2_NOT_NEGOTIATED",
                  "parser_server_ipc.transaction_routing_v2_not_negotiated",
                  "Transaction-routed name resolution was not negotiated for this server session.")},
              frame.header.request_uuid,
              frame.header.sequence_number,
              static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
        }
        if (relation_projection_schema &&
            !found->second.relation_descriptor_projection_v3_negotiated) {
          return ErrorFrame(
              {sbps::IpcDiagnostic(
                  "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_V3_NOT_NEGOTIATED",
                  "parser_server_ipc.relation_descriptor_v3_not_negotiated",
                  "Persisted relation projection was not negotiated for this server session.")},
              frame.header.request_uuid,
              frame.header.sequence_number,
              static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
        }
        const auto selected = found->second.transactions_by_local_id.find(
            decoded->local_transaction_id);
        // OLD: decoded id 0 always refused. NEW (SU-1 item 5): 0 only, and always, for a memory_simulated transaction.
        if (decoded->transaction_uuid.is_nil() ||
            selected == found->second.transactions_by_local_id.end() ||
            selected->second.memory_simulated != (decoded->local_transaction_id == 0) ||
            selected->second.transaction_uuid != decoded->transaction_uuid ||
            selected->second.lifecycle_state !=
                ServerTransactionLifecycleState::kActive) {
          return ErrorFrame(
              {sbps::IpcDiagnostic(
                  "PARSER_SERVER_IPC.TRANSACTION_SELECTOR_INVALID",
                  "parser_server_ipc.transaction_selector_invalid",
                  "The transaction selector is not active and owned by this session.")},
              frame.header.request_uuid,
              frame.header.sequence_number,
              static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
        }
        session = found->second;
        session->local_transaction_id =
            selected->second.local_transaction_id;
        session->snapshot_visible_through_local_transaction_id =
            selected->second.snapshot_visible_through_local_transaction_id;
        session->transaction_uuid = selected->second.transaction_uuid;
        session->transaction_timestamp = selected->second.transaction_timestamp;
        session->native_memory_simulated = selected->second.memory_simulated;  // SB_SIMULATED_READ_ONLY_TXN
      } else {
        const std::uint64_t default_id =
            found->second.default_local_transaction_id != 0
                ? found->second.default_local_transaction_id
                : found->second.local_transaction_id;
        const auto default_transaction =
            found->second.transactions_by_local_id.find(default_id);
        if (default_transaction !=
                found->second.transactions_by_local_id.end() &&
            default_transaction->second.lifecycle_state ==
                ServerTransactionLifecycleState::kFinalityUnknown) {
          return ErrorFrame(
              {sbps::IpcDiagnostic(
                  "PARSER_SERVER_IPC.DEFAULT_TRANSACTION_FINALITY_UNKNOWN",
                  "parser_server_ipc.default_transaction_finality_unknown",
                  "Legacy name resolution is blocked while default transaction finality is unknown.")},
              frame.header.request_uuid,
              frame.header.sequence_number,
              static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
        }
        const auto* active_default =
            AdoptAndFindExactActiveDefaultTransaction(&found->second);
        if (active_default == nullptr) {
          return ErrorFrame(
              {sbps::IpcDiagnostic(
                  "PARSER_SERVER_IPC.DEFAULT_TRANSACTION_NOT_ACTIVE",
                  "parser_server_ipc.default_transaction_not_active",
                  "Legacy name resolution requires one exact active default transaction.")},
              frame.header.request_uuid,
              frame.header.sequence_number,
              static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
        }
        session = found->second;
      }
    }
  }
  if (!session) {
    return ErrorFrame({sbps::IpcDiagnostic("PARSER_SERVER_IPC.SESSION_REQUIRED",
                                           "parser_server_ipc.session_required",
                                           "Public name resolution requires a bound server session.")},
                      frame.header.request_uuid,
                      frame.header.sequence_number,
                      static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
  }
  // Name resolution must use the dialect identity admitted on this session's
  // physical channel. The symbolic folding profile comes from the bound
  // server language context, never from a UUID spelling supplied by a parser.
  if (decoded->dialect_profile.bytes != session->admitted_dialect_profile_uuid) {
    return ErrorFrame({sbps::IpcDiagnostic(
                          "PARSER_SERVER_IPC.DIALECT_PROFILE_MISMATCH",
                          "parser_server_ipc.dialect_profile_mismatch",
                          "Name resolution requires the session's admitted dialect identity.")},
                      frame.header.request_uuid, frame.header.sequence_number,
                      static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
  }
  const auto normalized = PsNameLower(decoded->presented_name);
  const std::string virtual_system_name = PsNameVirtualSystemName(normalized);
  if (!virtual_system_name.empty()) {
    if (decoded->include_persisted_relation_descriptor) {
      return ErrorFrame(
          {PsRelationProjectionDiagnostic(
              "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_REQUIRED",
              "parser_server_ipc.relation_descriptor_required",
              "A virtual system relation has no persisted MGA relation descriptor.",
              "persisted_descriptor_required")},
          frame.header.request_uuid,
          frame.header.sequence_number,
          static_cast<std::uint16_t>(
              sbps::MessageType::kResolveNameResult));
    }
    WritePsNameResolutionTrace(*decoded,
                               &*session,
                               "resolved",
                               "virtual_system_object",
                               {},
                               decoded->object_class.empty() ? "relation" : decoded->object_class,
                               std::nullopt,
                               std::nullopt,
                               false,
                               false,
                               false,
                               false,
                               PsNameTraceElapsedMicros(trace_begin),
                               session_registry);
    const auto virtual_uuid = PsNameSyntheticUuid(virtual_system_name);
    const auto virtual_payload = relation_projection_schema
        ? EncodePsNameResolvePayloadV3(
              "resolved",
              virtual_uuid,
              virtual_system_name,
              decoded->object_class.empty() ? "relation"
                                            : decoded->object_class,
              1,
              1,
              "public virtual system object",
              nullptr)
        : std::optional<std::vector<std::uint8_t>>(
              EncodePsNameResolvePayload(
                  "resolved",
                  virtual_uuid,
                  virtual_system_name,
                  decoded->object_class.empty() ? "relation"
                                                : decoded->object_class,
                  1,
                  1,
                  "public virtual system object"));
    if (!virtual_payload) {
      return ErrorFrame(
          {PsRelationProjectionDiagnostic(
              "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_TOO_LARGE",
              "parser_server_ipc.relation_descriptor_too_large",
              "The public relation result exceeds the V3 projection limit.")},
          frame.header.request_uuid,
          frame.header.sequence_number,
          static_cast<std::uint16_t>(
              sbps::MessageType::kResolveNameResult));
    }
    return PsNameResponseFrame(
        frame,
        static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult),
        response_schema,
        *virtual_payload,
        false);
  }
  const auto parts = PsNameSplitPresentedName(decoded->presented_name, decoded->quoted);
  if (session && parts && !parts->empty()) {
    const std::string identifier_profile =
        PsNameCanonicalIdentifierProfile(session->input_syntax_profile);
    const auto cache_key =
        PsNameResolutionCacheKey(*session, *decoded, identifier_profile);
    const auto stable_cache_key =
        PsNameStableResolutionCacheKey(*session, *decoded, identifier_profile);
    const bool resource_resolution_request =
        PsNameLower(decoded->object_class) == "charset" ||
        PsNameLower(decoded->object_class) == "collation";
    // A marked view's semantic variant is engine-owned, transaction-visible
    // metadata. Generic name caches do not retain that descriptor, so view
    // resolution remains uncached and is classified on the exact selector.
    const bool semantic_view_resolution_request =
        relation_projection_schema &&
        PsNameLower(decoded->object_class) == "view";
    // A V3 persisted-relation-descriptor request is also transaction-visible
    // engine metadata.  Ordinary name-cache entries carry only the V1 name
    // payload; returning one under a V3 response schema would omit the
    // required descriptor and can expose stale relation identity.  Resolve
    // these requests against the exact engine/MGA context instead.
    const bool descriptor_resolution_request =
        relation_projection_schema &&
        decoded->include_persisted_relation_descriptor;
    bool normal_cache_checked =
        !decoded->bypass_cache && !resource_resolution_request &&
        !semantic_view_resolution_request &&
        !descriptor_resolution_request;
    bool normal_cache_hit = false;
    bool stable_cache_checked = false;
    bool stable_cache_hit = false;
    if (!decoded->bypass_cache && !resource_resolution_request &&
        !semantic_view_resolution_request &&
        !descriptor_resolution_request) {
      if (const auto cached =
              LookupPsNameCache(session_registry, *session, cache_key)) {
        if (const auto object_uuid = PsNameUuidFromIdentity(cached->object_uuid)) {
          normal_cache_hit = true;
          WritePsNameResolutionTrace(*decoded,
                                     &*session,
                                     "resolved",
                                     "normal_cache",
                                     cached->object_uuid,
                                     cached->object_class,
                                     cache_key,
                                     stable_cache_key,
                                     normal_cache_checked,
                                     normal_cache_hit,
                                     stable_cache_checked,
                                     stable_cache_hit,
                                     PsNameTraceElapsedMicros(trace_begin),
                                     session_registry);
          return PsNameResponseFrame(
              frame,
              static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult),
              response_schema,
              EncodePsNameResolvePayload("resolved",
                                         *object_uuid,
                                         cached->canonical_name,
                                         cached->object_class,
                                         cached->catalog_generation,
                                         cached->security_epoch,
                                         "server public name resolution cache"),
              false);
        }
      }
      stable_cache_checked = true;
      if (const auto stable_cached = LookupPsNameStableCache(
              session_registry,
              *session,
              stable_cache_key)) {
        if (const auto object_uuid = PsNameUuidFromIdentity(stable_cached->object_uuid)) {
          stable_cache_hit = true;
          WritePsNameResolutionTrace(*decoded,
                                     &*session,
                                     "resolved",
                                     "stable_relation_cache",
                                     stable_cached->object_uuid,
                                     stable_cached->object_class,
                                     cache_key,
                                     stable_cache_key,
                                     normal_cache_checked,
                                     normal_cache_hit,
                                     stable_cache_checked,
                                     stable_cache_hit,
                                     PsNameTraceElapsedMicros(trace_begin),
                                     session_registry);
          return PsNameResponseFrame(
              frame,
              static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult),
              response_schema,
              EncodePsNameResolvePayload("resolved",
                                         *object_uuid,
                                         stable_cached->canonical_name,
                                         stable_cached->object_class,
                                         session->catalog_generation,
                                         session->security_epoch,
                                         "server stable relation name resolution cache"),
              false);
        }
      }
    }
    engine_api::EngineResolveNameRequest request;
    request.context = PsNameEngineContextFromSession(*session, engine_state, frame, decoded->language);
    struct MetadataReceiptLease {
      scratchbird::server_engine_bridge::StatementContextReceiptHandle receipt;
      ~MetadataReceiptLease() {
        if (receipt) (void)scratchbird::server_engine_bridge::ReleaseStatementContextReceipt(receipt);
      }
    } metadata;
    if (decoded->include_persisted_relation_descriptor) {
      auto metadata_session = *session;
      if (!decoded->language.empty())
        ApplyRequestedLanguageProfile(&metadata_session, decoded->language);
      ServerDiagnostic diagnostic;
      if (!AcquireServerMetadataContext(session_registry, std::move(metadata_session),
              engine_state, frame, &request.context, &metadata.receipt, &diagnostic))
        return ErrorFrame({std::move(diagnostic)}, frame.header.request_uuid,
            frame.header.sequence_number,
            static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult));
    }
    // Registry bootstrap entries are materialized under the request's
    // identifier profile.  Keep the engine context and identifier atoms on
    // the same profile so one parser-family request cannot be compared
    // against another profile's cached registry image.
    request.context.identifier_profile_uuid = identifier_profile;
    request.sql_object_reference.expected_object_type =
        decoded->object_class == "relation" ? std::string{} : decoded->object_class;
    request.sql_object_reference.path_type = parts->size() > 1 ? "qualified" : "unqualified";
    request.sql_object_reference.no_search_path = parts->size() > 1;
    for (std::size_t i = 0; i + 1 < parts->size(); ++i) {
      request.sql_object_reference.path_components.push_back(
          PsNameIdentifierAtom((*parts)[i], identifier_profile));
    }
    request.sql_object_reference.object_name =
        PsNameIdentifierAtom(parts->back(), identifier_profile);
    const auto resolved = engine_api::EngineResolveName(request);
    if (resolved.ok && !resolved.primary_object.uuid.is_nil()) {
      const auto object_uuid = PsNameUuidFromIdentity(resolved.primary_object.uuid);
      if (object_uuid) {
        const auto catalog_epoch =
            resolved.bound_object_identity.catalog_generation_id != 0
                ? resolved.bound_object_identity.catalog_generation_id
                : session->catalog_generation;
        const auto security_epoch =
            resolved.bound_object_identity.security_epoch != 0
                ? resolved.bound_object_identity.security_epoch
                : session->security_epoch;
        const std::string resolved_object_class =
            resolved.primary_object.object_kind.empty()
                ? decoded->object_class
                : resolved.primary_object.object_kind;
        if (!decoded->bypass_cache && !resource_resolution_request &&
            !semantic_view_resolution_request &&
            !descriptor_resolution_request &&
            PsNameResolutionCacheable(request.context,
                                      resolved_object_class,
                                      resolved.primary_object.uuid)) {
          StorePsNameCacheVariants(session_registry,
                                   *session,
                                   *decoded,
                                   identifier_profile,
                                   request.context,
                                   resolved.primary_object.uuid,
                                   decoded->presented_name,
                                   resolved_object_class,
                                   catalog_epoch,
                                   security_epoch);
        }
        WritePsNameResolutionTrace(*decoded,
                                   &*session,
                                   "resolved",
                                   "engine_catalog_resolver",
                                   resolved.primary_object.uuid,
                                   resolved_object_class,
                                   cache_key,
                                   stable_cache_key,
                                   normal_cache_checked,
                                   normal_cache_hit,
                                   stable_cache_checked,
                                   stable_cache_hit,
                                   PsNameTraceElapsedMicros(trace_begin),
                                   session_registry);
        const std::string response_name =
            resolved.resource_descriptor.present
                ? resolved.resource_descriptor.canonical_name
                : decoded->presented_name;
        PsNameSemanticDetailResult semantic_detail;
        semantic_detail.detail = "engine catalog resolver";
        if (relation_projection_schema) {
          semantic_detail = BuildPsNameSemanticDetail(
              request.context,
              resolved.primary_object.uuid,
              resolved_object_class,
              semantic_detail.detail,
              &resolved.semantic_projection);
        }
        if (!semantic_detail.ok) {
          return ErrorFrame(
              {semantic_detail.diagnostic},
              frame.header.request_uuid,
              frame.header.sequence_number,
              static_cast<std::uint16_t>(
                  sbps::MessageType::kResolveNameResult));
        }
        std::vector<std::uint8_t> response_payload;
        if (relation_projection_schema) {
          const auto projected = BuildPsNameResolvedPayloadV3(
              *decoded,
              request.context,
              *object_uuid,
              response_name,
              resolved_object_class,
              catalog_epoch,
              security_epoch,
              semantic_detail.detail);
          if (!projected.ok) {
            return ErrorFrame(
                {projected.diagnostic},
                frame.header.request_uuid,
                frame.header.sequence_number,
                static_cast<std::uint16_t>(
                    sbps::MessageType::kResolveNameResult));
          }
          response_payload = projected.payload;
        } else {
          response_payload = EncodePsNameResolvePayload(
              "resolved",
              *object_uuid,
              response_name,
              resolved_object_class,
              catalog_epoch,
              security_epoch,
              semantic_detail.detail,
              resolved.resource_descriptor.present
                  ? &resolved.resource_descriptor
                  : nullptr);
        }
        return PsNameResponseFrame(
            frame,
            static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult),
            response_schema,
            response_payload,
            false);
      }
    }
    if (parts->size() == 1 && !resource_resolution_request) {
      const auto registry_match = PsNameResolveUniqueRegistryLeaf(
          request.context,
          parts->back(),
          decoded->object_class,
          identifier_profile,
          transaction_routed);
      if (registry_match &&
          PsNameRegistryMatchVisibleForSession(request.context, *registry_match)) {
        const auto object_uuid = PsNameUuidFromIdentity(registry_match->object_uuid);
        if (object_uuid) {
          if (!decoded->bypass_cache &&
              !semantic_view_resolution_request &&
              !descriptor_resolution_request &&
              PsNameResolutionCacheable(request.context,
                                        registry_match->object_class,
                                        registry_match->object_uuid)) {
            StorePsNameCacheVariants(session_registry,
                                     *session,
                                     *decoded,
                                     identifier_profile,
                                     request.context,
                                     registry_match->object_uuid,
                                     decoded->presented_name,
                                     registry_match->object_class,
                                     registry_match->catalog_generation_id == 0
                                         ? session->catalog_generation
                                         : registry_match->catalog_generation_id,
                                     session->security_epoch);
          }
          WritePsNameResolutionTrace(*decoded,
                                     &*session,
                                     "resolved",
                                     "engine_name_registry_resolver",
                                     registry_match->object_uuid,
                                     registry_match->object_class,
                                     cache_key,
                                     stable_cache_key,
                                     normal_cache_checked,
                                     normal_cache_hit,
                                     stable_cache_checked,
                                     stable_cache_hit,
                                     PsNameTraceElapsedMicros(trace_begin),
                                     session_registry);
          const auto registry_catalog_epoch =
              registry_match->catalog_generation_id == 0
                  ? session->catalog_generation
                  : registry_match->catalog_generation_id;
          PsNameSemanticDetailResult semantic_detail;
          semantic_detail.detail = "engine name registry resolver";
          if (relation_projection_schema) {
            semantic_detail = BuildPsNameSemanticDetail(
                request.context,
                registry_match->object_uuid,
                registry_match->object_class,
                semantic_detail.detail,
                nullptr);
          }
          if (!semantic_detail.ok) {
            return ErrorFrame(
                {semantic_detail.diagnostic},
                frame.header.request_uuid,
                frame.header.sequence_number,
                static_cast<std::uint16_t>(
                    sbps::MessageType::kResolveNameResult));
          }
          std::vector<std::uint8_t> response_payload;
          if (relation_projection_schema) {
            const auto projected = BuildPsNameResolvedPayloadV3(
                *decoded,
                request.context,
                *object_uuid,
                decoded->presented_name,
                registry_match->object_class,
                registry_catalog_epoch,
                session->security_epoch,
                semantic_detail.detail);
            if (!projected.ok) {
              return ErrorFrame(
                  {projected.diagnostic},
                  frame.header.request_uuid,
                  frame.header.sequence_number,
                  static_cast<std::uint16_t>(
                      sbps::MessageType::kResolveNameResult));
            }
            response_payload = projected.payload;
          } else {
            response_payload = EncodePsNameResolvePayload(
                "resolved",
                *object_uuid,
                decoded->presented_name,
                registry_match->object_class,
                registry_catalog_epoch,
                session->security_epoch,
                semantic_detail.detail);
          }
          return PsNameResponseFrame(
              frame,
              static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult),
              response_schema,
              response_payload,
              false);
        }
      }
    }
    WritePsNameResolutionTrace(*decoded,
                               &*session,
                               "not_found_or_not_visible",
                               "public_resolver_returned_no_uuid",
                               {},
                               decoded->object_class,
                               cache_key,
                               stable_cache_key,
                               normal_cache_checked,
                               normal_cache_hit,
                               stable_cache_checked,
                               stable_cache_hit,
                               PsNameTraceElapsedMicros(trace_begin),
                               session_registry);
  }
  if (!session || !parts || parts->empty()) {
    WritePsNameResolutionTrace(*decoded,
                               nullptr,
                               "not_found_or_not_visible",
                               "missing_session_or_invalid_parts",
                               {},
                               decoded->object_class,
                               std::nullopt,
                               std::nullopt,
                               false,
                               false,
                               false,
                               false,
                               PsNameTraceElapsedMicros(trace_begin),
                               session_registry);
  }
  const auto not_found_payload = relation_projection_schema
      ? EncodePsNameResolvePayloadV3(
            "not_found_or_not_visible",
            {},
            "",
            decoded->object_class,
            1,
            1,
            "public resolver returned no UUID",
            nullptr)
      : std::optional<std::vector<std::uint8_t>>(
            EncodePsNameResolvePayload(
                "not_found_or_not_visible",
                {},
                "",
                decoded->object_class,
                1,
                1,
                "public resolver returned no UUID"));
  if (!not_found_payload) {
    return ErrorFrame(
        {PsRelationProjectionDiagnostic(
            "PARSER_SERVER_IPC.RELATION_DESCRIPTOR_TOO_LARGE",
            "parser_server_ipc.relation_descriptor_too_large",
            "The public relation result exceeds the V3 projection limit.")},
        frame.header.request_uuid,
        frame.header.sequence_number,
        static_cast<std::uint16_t>(
            sbps::MessageType::kResolveNameResult));
  }
  return PsNameResponseFrame(
      frame,
      static_cast<std::uint16_t>(sbps::MessageType::kResolveNameResult),
      response_schema,
      *not_found_payload,
      false);
}

std::vector<std::uint8_t> RenderUuidPublicFrame(const sbps::Frame& frame,
                                                const ServerSessionRegistry* session_registry) {
  if (!PsNameSessionBound(session_registry, frame.header.session_uuid)) {
    return ErrorFrame({sbps::IpcDiagnostic("PARSER_SERVER_IPC.SESSION_REQUIRED",
                                           "parser_server_ipc.session_required",
                                           "Public UUID rendering requires a bound server session.")},
                      frame.header.request_uuid,
                      frame.header.sequence_number,
                      static_cast<std::uint16_t>(sbps::MessageType::kRenderUuidResult));
  }
  const auto session = session_registry->sessions_by_uuid.find(
      scratchbird::core::platform::Uuid{frame.header.session_uuid});
  const bool exact_binding =
      session != session_registry->sessions_by_uuid.end() &&
      !sbps::IsZeroUuid(frame.header.connection_uuid) &&
      !sbps::IsZeroUuid(session->second.connection_uuid) &&
      frame.header.connection_uuid == session->second.connection_uuid;
  if (!exact_binding) {
    return ErrorFrame(
        {sbps::IpcDiagnostic(
            "PARSER_SERVER_IPC.ROUTE_ASSOCIATION_MISMATCH",
            "parser_server_ipc.route_association_mismatch",
            "UUID rendering requires exact connection and session binding.")},
        frame.header.request_uuid,
        frame.header.sequence_number,
        static_cast<std::uint16_t>(sbps::MessageType::kRenderUuidResult));
  }
  if (session->second.transaction_routing_v2_negotiated) {
    return ErrorFrame(
        {sbps::IpcDiagnostic(
            "PARSER_SERVER_IPC.TRANSACTIONAL_UUID_RENDER_UNSUPPORTED",
            "parser_server_ipc.transactional_uuid_render_unsupported",
            "Shared V1 UUID rendering is prohibited for transaction-routed sessions.")},
        frame.header.request_uuid,
        frame.header.sequence_number,
        static_cast<std::uint16_t>(sbps::MessageType::kRenderUuidResult));
  }
  if (frame.payload.size() < 16) {
    return ErrorFrame({sbps::IpcDiagnostic("PARSER_SERVER_IPC.RENDER_UUID_INVALID",
                                           "parser_server_ipc.render_uuid_invalid",
                                           "The public UUID-rendering request is malformed.")},
                      frame.header.request_uuid,
                      frame.header.sequence_number,
                      static_cast<std::uint16_t>(sbps::MessageType::kRenderUuidResult));
  }
  const auto uuid = PsNameGetUuid(frame.payload, 0);
  const auto name = PsNameRenderedVirtualSystemName(uuid);
  if (!name) {
    return PsNameResponseFrame(
        frame,
        static_cast<std::uint16_t>(sbps::MessageType::kRenderUuidResult),
        sbps::kSchemaRenderUuidResultV1,
        EncodePsNameResolvePayload("not_found_or_not_visible",
                                   {},
                                   "",
                                   "",
                                   1,
                                   1,
                                   "public renderer returned no name"),
        false);
  }
  return PsNameResponseFrame(
      frame,
      static_cast<std::uint16_t>(sbps::MessageType::kRenderUuidResult),
      sbps::kSchemaRenderUuidResultV1,
      EncodePsNameResolvePayload("rendered",
                                 uuid,
                                 *name,
                                 "relation",
                                 1,
                                 1,
                                 "public virtual system object"),
      false);
}

struct IparProjectionSourceContext {
  ServerAgentRuntime* agent_runtime = nullptr;
  ServerObservabilityState* observability = nullptr;
};

ServerIparProjectionSources BuildIparProjectionSourcesForServer(void* opaque_context) {
  ServerIparProjectionSources sources;
  auto* context = static_cast<IparProjectionSourceContext*>(opaque_context);
  if (context == nullptr) {
    return sources;
  }
  if (context->agent_runtime != nullptr) {
    sources.agent_lifecycle.push_back(
        BuildIparAgentLifecycleProjectionSource(context->agent_runtime->Snapshot()));
  }
  if (context->observability != nullptr) {
    sources.metric_counters =
        BuildIparMetricCounterProjectionSources(*context->observability);
    sources.telemetry_controls =
        BuildIparTelemetryControlProjectionSources(*context->observability);
    sources.slow_path_reasons =
        BuildIparSlowPathReasonProjectionSources(*context->observability);
  }
  return sources;
}

bool HandleClientFrame(IpcSocketHandle client_fd,
                       const ServerBootstrapConfig& config,
                       const ServerLifecycleArtifacts& artifacts,
                       const HostedEngineState& engine_state,
                       ServerSessionRegistry* session_registry,
                       const ParserPackageRegistry& parser_registry,
                       ParserEventNotificationRouter* event_router,
                       ServerListenerOrchestrator* listener_orchestrator,
                       ServerMaintenanceCoordinator* maintenance_coordinator,
                       ServerAgentRuntime* agent_runtime,
                       ServerObservabilityState* observability,
                       ClientNegotiationState* negotiation_state,
                       bool* release_heap_after_close) {
  sbps::Frame frame;
  std::vector<ServerDiagnostic> frame_diagnostics;
  if (!ReadPhysicalFrame(client_fd, config, &frame, &frame_diagnostics) ||
      !AssembleChunkedFrame(client_fd, config, &frame, &frame_diagnostics)) {
    IncrementServerMetric(observability,
                          "sys.metrics.ipc.parser_server.frame.invalid_total",
                          1,
                          {{"reason", frame_diagnostics.empty() ? "decode" : frame_diagnostics.front().code}});
    RecordServerAuditEvent(observability,
                           "server.ipc.frame_decode",
                           "refused",
                           "invalid parser-server IPC frame",
                           frame_diagnostics.empty() ? "" : frame_diagnostics.front().code);
    WriteAll(client_fd, ErrorFrame(frame_diagnostics, frame.header.request_uuid, frame.header.sequence_number));
    return false;
  }
  const bool session_bound_message =
      // SB_CREATE_DETACHED_SBPS_WIRE (owner 2026-12-20): the detached create's plan and create requests are session-bound.
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCreatePlanNamesRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCreateDatabaseDetachedRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kResolveNameRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kRenderUuidRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kAcquireStatementContextRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kQueryNarrowBindingIssueRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kContextualTextLiteralProfileIssueRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kNegotiateLiteralDescriptorsRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kPrepareSblr) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kExecuteSblr) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kFetch) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCloseCursor) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kClosePreparedSblr) ||
      frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kBeginParameterExecutionCoordinationRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kBeginVariableFrameRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kNegotiateVariableDescriptorsRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kFinalizeVariableBindingRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kCloseVariableFrameRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kAssignVariableValuesRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kIssueSourceMapRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kIssueErrorVectorRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kReserveSavepointRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kReserveAutonomousFrameRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kCoordinateReservationReleaseRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateTemporaryInstanceCleanupRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateCursorOpenRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateReadByKeyRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAccessCursorOpenRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAccessCursorFetchRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAccessCursorCloseRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateInsertRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateUpdateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDeleteRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateMergeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateTableTruncateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateTableAnalyzeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kBulkImportStreamBind) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kBulkImportStreamChunk) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kBulkImportStreamSeal) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kStmtPrepareBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kStmtExecuteDirectBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kStmtExecuteRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kStmtFreeBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kStmtCancelBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kParameterBindPrivateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateBulkImportStreamRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateBulkExportStreamRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateStatementBatchRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAtomicCasRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAtomicRmwRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAdvisoryLockRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAdvisoryLockReleaseRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateFunctionCallRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateOperatorCallRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateCastRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateCompareRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDomainOperationRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateUdrInvokeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateProcedureInvokeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateFunctionInvokeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAggregateInvokeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSequenceNextvalRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSequenceCurrvalRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSequenceSetvalRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateQueryNumericRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAdvancedDatatypeFamilyRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateProjectRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateCatalogIntrospectRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAggregateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateGroupRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSortRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateLimitRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateWindowRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateReturnResultSetRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateKvStructuredReadRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateKvStructuredMutateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateKvStructuredScanRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateKvStructuredStreamReadRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateKvStructuredStreamAppendRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateKvStructuredTimeseriesRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSystemConfigSetRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateDomainRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateSchemaRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateTableRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateIndexRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropIndexRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterDomainRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDmlDeleteRowsBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDmlUpdateRowsBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDmlPlanImportRowsBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateViewRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreatePublicationRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterPublicationRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropPublicationRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateSubscriptionRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterSubscriptionRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropSubscriptionRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateOperatorRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropOperatorRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateOperatorClassRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropOperatorClassRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateOperatorFamilyRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterOperatorFamilyRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropOperatorFamilyRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateExtensionRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterExtensionRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropExtensionRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateClusterCreatePlacementPolicyRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateClusterAlterPlacementPolicyRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateClusterDropPlacementPolicyRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedBranchCreateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedBranchDeleteRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedDiffRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedTagRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedRevertRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedResetRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateBitemporalAsOfRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVerifiableHistoryProveRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVerifyProofDescriptorRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedMergeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedHashReadRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedStatusReadRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAccelLlvmPolicySetRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAccelLlvmCompileRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAccelLlvmInspectRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropCastRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateMaterializedViewRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterViewRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropViewRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlRefreshMaterializedViewRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropMaterializedViewRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateTypeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterTypeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropTypeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateTableAsQueryWithDataRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateTableAsQueryWithNoDataRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropTableRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateTriggerRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterTriggerRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropTriggerRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateProcedureRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterProcedureRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropProcedureRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateFunctionRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterFunctionRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropFunctionRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreatePackageRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateSynonymRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateForeignTableRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateFdwRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropFdwRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropForeignTableRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropSynonymRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropPackageRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterPackageRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterSequenceRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropSequenceRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateTemporaryTableRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropTemporaryTableRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlRenameObjectVectorRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlRenameObjectRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateOrReplaceSrsRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropSrsRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateRewriteRuleRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterRewriteRuleRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropRewriteRuleRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlValidateConstraintRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityCreatePrivilegeTemplateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityCreateUserRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityAlterUserRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityCreateRoleRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityCreatePolicyRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityDropPolicyRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityAlterRoleRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityCreateGroupMappingRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityDropGroupMappingRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityGrantRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityRevokeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kSecurityAlterPolicyBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityDropUserRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityAuthenticateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityDeauthenticateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kSessionRoleSwitchRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kSessionSettingSetRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kSessionSettingResetRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kSessionSettingGetRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kSessionDefaultQualifierSetRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kSessionDiscardRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kSessionSnapshotHandleRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kContextSetRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kContextUnsetRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kContextGetRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kStmtPrepareRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kStmtExecuteDirectRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kStmtExecuteRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kStmtFreeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kStmtCancelRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kParameterBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kResultPageRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kQueryExplainBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kQueryExplainRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kNameResolveBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kNameResolveRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kParseTextBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kParseTextRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCatalogEpochCheckBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCatalogEpochCheckRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kDatabaseAttachBindRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kSourceArtifactRetainRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kDdlCreateSchemaRecoveryRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kDatabaseAttachRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kOptimizerStatsReadRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kOptimizerStatsDropRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityDropRoleRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityAlterPrivilegeTemplateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateSecurityDropPrivilegeTemplateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDatabaseCreateTemplateCloneRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateAggregateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterAggregateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropAggregateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlPurgeSystemHistoryRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlSetIndexOptimizerEligibilityRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlSetTableTypeEnforcementRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDatabaseSerializeLogicalSnapshotRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDatabaseDeserializeLogicalSnapshotRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateMacroRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropMacroRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateDictionaryRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropDictionaryRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterDictionaryRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateContinuousViewRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterContinuousViewRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropContinuousViewRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDmlAsyncInsertSubmitRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDmlAsyncInsertStatusRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDmlAsyncInsertCancelRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDmlCounterAddRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDmlConditionalMutateRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDmlTimeseriesSchemaWriteRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlTimeseriesSeriesCardinalityPolicyRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateTimeseriesValueCacheRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterTimeseriesValueCacheRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropTimeseriesValueCacheRequest) ||
      frame.header.message_type == 276 ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAdminRegisterExternalRelationResolverRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAdminUnregisterExternalRelationResolverRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kDisconnectNotice) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kManagementRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventSubscribeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventUnsubscribeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventAck) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventNotification) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventBackpressure) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventSubscriptionInvalidate) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventChannelClosed);
  if (!sbps::IsZeroUuid(frame.header.session_uuid) && !session_bound_message) {
    WriteAll(client_fd, ErrorFrame(
                           {sbps::IpcDiagnostic("PARSER_SERVER_IPC.SESSION_BOUND_TOO_EARLY",
                                                "parser_server_ipc.session_bound_too_early",
                                                "A pre-authentication SBPS frame carried a session UUID.")},
                           frame.header.request_uuid, frame.header.sequence_number));
    return false;
  }
  if (session_bound_message && sbps::IsZeroUuid(frame.header.session_uuid)) {
    WriteAll(client_fd,
             ErrorFrame(
                 {sbps::IpcDiagnostic(
                     "PARSER_SERVER_IPC.SESSION_REQUIRED",
                     "parser_server_ipc.session_required",
                     "A session-bound frame requires an exact nonzero session UUID.")},
                 frame.header.request_uuid,
                 frame.header.sequence_number));
    return false;
  }
  if (session_bound_message) {
    bool exact_physical_binding = false;
    if (session_registry != nullptr && negotiation_state != nullptr &&
        negotiation_state->hello_admitted &&
        !sbps::IsZeroUuid(negotiation_state->server_channel_uuid) &&
        !sbps::IsZeroUuid(frame.header.connection_uuid)) {
      const auto session_it = session_registry->sessions_by_uuid.find(
          scratchbird::core::platform::Uuid{frame.header.session_uuid});
      const auto owner_it =
          session_registry->physical_channel_by_connection_uuid.find(
              scratchbird::core::platform::Uuid{frame.header.connection_uuid});
      exact_physical_binding =
          session_it != session_registry->sessions_by_uuid.end() &&
          owner_it !=
              session_registry->physical_channel_by_connection_uuid.end() &&
          owner_it->second == negotiation_state->server_channel_uuid &&
          session_it->second.server_channel_uuid ==
              negotiation_state->server_channel_uuid &&
          session_it->second.connection_uuid == frame.header.connection_uuid;
    }
    if (!exact_physical_binding) {
      WriteAll(client_fd,
               ErrorFrame(
                   {sbps::IpcDiagnostic(
                       "PARSER_SERVER_IPC.ROUTE_ASSOCIATION_MISMATCH",
                       "parser_server_ipc.route_association_mismatch",
                       "The session-bound frame does not belong to this physical parser channel.")},
                   frame.header.request_uuid,
                   frame.header.sequence_number));
      return false;
    }
  }
  if (frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kHello)) {
    auto hello = sbps::DecodeHelloRequest(frame.payload);
    if (hello && sbps::HasUnknownCapabilityBits(hello->capability_bitmap)) {
      WriteAll(client_fd, ErrorFrame(
                             {sbps::IpcDiagnostic("PARSER_SERVER_IPC.FEATURE_UNKNOWN_REQUIRED",
                                                  "parser_server_ipc.feature_unknown_required",
                                                  "The parser hello advertised an unknown required capability bit.")},
                             frame.header.request_uuid, frame.header.sequence_number,
                             static_cast<std::uint16_t>(sbps::MessageType::kHelloReject)));
      IncrementServerMetric(observability,
                            "sys.metrics.ipc.parser_server.channel.open_total",
                            1,
                            {{"parser_family", "unknown"}, {"outcome", "rejected"}});
      RecordServerAuditEvent(observability,
                             "server.parser.hello",
                             "rejected",
                             "parser hello rejected",
                             "PARSER_SERVER_IPC.FEATURE_UNKNOWN_REQUIRED");
      return false;
    }
    if (!hello || !sbps::IsBuiltInTestHello(*hello)) {
      WriteAll(client_fd, ErrorFrame(
                             {sbps::IpcDiagnostic("PARSER_SERVER_IPC.PARSER_PROFILE_MISMATCH",
                                                  "parser_server_ipc.parser_profile_mismatch",
                                                  "The parser profile is not accepted by this endpoint.")},
                             frame.header.request_uuid, frame.header.sequence_number,
                             static_cast<std::uint16_t>(sbps::MessageType::kHelloReject)));
      IncrementServerMetric(observability,
                            "sys.metrics.ipc.parser_server.channel.open_total",
                            1,
                            {{"parser_family", "unknown"}, {"outcome", "rejected"}});
      RecordServerAuditEvent(observability,
                             "server.parser.hello",
                             "rejected",
                             "parser hello rejected",
                             "PARSER_SERVER_IPC.PARSER_PROFILE_MISMATCH");
      return false;
    }
    const bool repeated_hello =
        negotiation_state != nullptr && negotiation_state->hello_admitted;
    std::array<std::uint8_t, 32> requested_capabilities{};
    requested_capabilities[0] =
        hello->capability_bitmap[0] & sbps::kKnownCapabilityByte0;
    const bool capabilities_unchanged =
        !repeated_hello ||
        requested_capabilities ==
            negotiation_state->accepted_capability_bitmap;
    const bool hello_identity_unchanged =
        !repeated_hello ||
        (frame.header.protocol_major ==
             negotiation_state->admitted_protocol_major &&
         frame.header.protocol_minor ==
             negotiation_state->admitted_protocol_minor &&
         frame.payload == negotiation_state->admitted_hello_payload);
    if (!ParserChannelHelloMayBeAdmittedForTest(
            repeated_hello,
            capabilities_unchanged,
            hello_identity_unchanged,
            negotiation_state != nullptr &&
                negotiation_state->connection_authenticated)) {
      WriteAll(client_fd,
               ErrorFrame(
                   {sbps::IpcDiagnostic(
                       "PARSER_SERVER_IPC.HELLO_RENEGOTIATION_REFUSED",
                       "parser_server_ipc.hello_renegotiation_refused",
                       "An admitted physical parser channel cannot change its negotiated capabilities.")},
                   frame.header.request_uuid,
                   frame.header.sequence_number,
                   static_cast<std::uint16_t>(
                       sbps::MessageType::kHelloReject)));
      return false;
    }
    const auto admission = AdmitParserPackage(
        parser_registry, *hello, frame.header.protocol_major, frame.header.protocol_minor);
    if (!admission.admitted) {
      WriteAll(client_fd, ErrorFrame(
                             admission.diagnostics.empty()
                                 ? std::vector<ServerDiagnostic>{sbps::IpcDiagnostic(
                                       "SERVER.PARSER.PACKAGE_REJECTED",
                                       "server.parser.package_rejected",
                                       "The parser package was rejected by registry policy.")}
                                 : admission.diagnostics,
                             frame.header.request_uuid, frame.header.sequence_number,
                             static_cast<std::uint16_t>(sbps::MessageType::kHelloReject)));
      IncrementServerMetric(observability,
                            "sys.metrics.ipc.parser_server.channel.open_total",
                            1,
                            {{"parser_family", "registry"}, {"outcome", "rejected"}});
      RecordServerAuditEvent(observability,
                             "server.parser.hello",
                             "rejected",
                             "parser package admission rejected",
                             admission.diagnostics.empty() ? "SERVER.PARSER.PACKAGE_REJECTED" : admission.diagnostics.front().code);
      return false;
    }
    IncrementServerMetric(observability,
                          "sys.metrics.ipc.parser_server.channel.open_total",
                          1,
                          {{"parser_family", "accepted"}, {"outcome", "accepted"}});
    RecordServerAuditEvent(observability,
                           "server.parser.hello",
                           "accepted",
                           "parser package admitted");
    WriteAll(client_fd, AcceptFrame(frame, config, artifacts, parser_registry,
                                  negotiation_state));
    return true;
  }
  if (frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kPing)) {
    const std::string request_text(frame.payload.begin(), frame.payload.end());
    if (request_text == "session_registry_status") {
      const auto status = SessionRegistryStatusJson(*session_registry);
      sbps::FrameHeader header;
      header.message_type = static_cast<std::uint16_t>(sbps::MessageType::kPong);
      header.flags = sbps::kFlagResponse | sbps::kFlagFinal;
      header.payload_schema_id = frame.header.payload_schema_id;
      header.stream_id = frame.header.stream_id;
      header.sequence_number = frame.header.sequence_number;
      header.request_uuid = frame.header.request_uuid;
      std::vector<std::uint8_t> status_payload(status.begin(), status.end());
      WriteAll(client_fd, sbps::EncodeFrame(header, status_payload));
    } else if (request_text == "parser_registry_status") {
      const auto status = ParserPackageRegistryStatusJson(parser_registry);
      sbps::FrameHeader header;
      header.message_type = static_cast<std::uint16_t>(sbps::MessageType::kPong);
      header.flags = sbps::kFlagResponse | sbps::kFlagFinal;
      header.payload_schema_id = frame.header.payload_schema_id;
      header.stream_id = frame.header.stream_id;
      header.sequence_number = frame.header.sequence_number;
      header.request_uuid = frame.header.request_uuid;
      std::vector<std::uint8_t> status_payload(status.begin(), status.end());
      WriteAll(client_fd, sbps::EncodeFrame(header, status_payload));
    } else if (request_text == "notification_router_status") {
      std::ostringstream status;
      status << "{\"notification_router\":{\"active_subscriptions\":"
             << event_router->ActiveSubscriptionCount() << "}}\n";
      sbps::FrameHeader header;
      header.message_type = static_cast<std::uint16_t>(sbps::MessageType::kPong);
      header.flags = sbps::kFlagResponse | sbps::kFlagFinal;
      header.payload_schema_id = frame.header.payload_schema_id;
      header.stream_id = frame.header.stream_id;
      header.sequence_number = frame.header.sequence_number;
      header.request_uuid = frame.header.request_uuid;
      const auto text = status.str();
      std::vector<std::uint8_t> status_payload(text.begin(), text.end());
      WriteAll(client_fd, sbps::EncodeFrame(header, status_payload));
    } else if (request_text == "listener_orchestrator_status") {
      const auto status = ListenerOrchestratorStatusJson(*listener_orchestrator);
      sbps::FrameHeader header;
      header.message_type = static_cast<std::uint16_t>(sbps::MessageType::kPong);
      header.flags = sbps::kFlagResponse | sbps::kFlagFinal;
      header.payload_schema_id = frame.header.payload_schema_id;
      header.stream_id = frame.header.stream_id;
      header.sequence_number = frame.header.sequence_number;
      header.request_uuid = frame.header.request_uuid;
      std::vector<std::uint8_t> status_payload(status.begin(), status.end());
      WriteAll(client_fd, sbps::EncodeFrame(header, status_payload));
    } else if (request_text == "server_management_rights") {
      const auto status = ServerManagementRightsMatrixJson();
      sbps::FrameHeader header;
      header.message_type = static_cast<std::uint16_t>(sbps::MessageType::kPong);
      header.flags = sbps::kFlagResponse | sbps::kFlagFinal;
      header.payload_schema_id = frame.header.payload_schema_id;
      header.stream_id = frame.header.stream_id;
      header.sequence_number = frame.header.sequence_number;
      header.request_uuid = frame.header.request_uuid;
      std::vector<std::uint8_t> status_payload(status.begin(), status.end());
      WriteAll(client_fd, sbps::EncodeFrame(header, status_payload));
    } else {
      WriteAll(client_fd, PongFrame(frame, engine_state));
    }
    return true;
  }
  if (frame.header.message_type ==
      static_cast<std::uint16_t>(sbps::MessageType::kAuthHandoff)) {
    if (session_registry == nullptr || negotiation_state == nullptr ||
        !negotiation_state->hello_admitted ||
        sbps::IsZeroUuid(negotiation_state->server_channel_uuid) ||
        sbps::IsZeroUuid(frame.header.connection_uuid)) {
      WriteAll(client_fd,
               ErrorFrame(
                   {sbps::IpcDiagnostic(
                       "PARSER_SERVER_IPC.HELLO_REQUIRED",
                       "parser_server_ipc.hello_required",
                       "Authentication requires an admitted hello on this physical parser channel.")},
                   frame.header.request_uuid,
                   frame.header.sequence_number,
                   static_cast<std::uint16_t>(sbps::MessageType::kAuthResult)));
      return false;
    }
    const auto connection_key =
        scratchbird::core::platform::Uuid{frame.header.connection_uuid};
    const auto existing_owner =
        session_registry->physical_channel_by_connection_uuid.find(
            connection_key);
    if (existing_owner !=
            session_registry->physical_channel_by_connection_uuid.end() &&
        existing_owner->second != negotiation_state->server_channel_uuid) {
      WriteAll(client_fd,
               ErrorFrame(
                   {sbps::IpcDiagnostic(
                       "PARSER_SERVER_IPC.CONNECTION_REPLAY_REFUSED",
                       "parser_server_ipc.connection_replay_refused",
                       "The connection UUID is already owned by another physical parser channel.")},
                   frame.header.request_uuid,
                   frame.header.sequence_number,
                   static_cast<std::uint16_t>(sbps::MessageType::kAuthResult)));
      return false;
    }
    const auto admitted_hello = sbps::DecodeHelloRequest(
        negotiation_state->admitted_hello_payload);
    const auto identity = admitted_hello
        ? RetainAdmittedParserChannelIdentity(*admitted_hello)
        : std::nullopt;
    if (!identity) {
      WriteAll(client_fd, ErrorFrame(
          {sbps::IpcDiagnostic("PARSER_SERVER_IPC.HELLO_REQUIRED",
              "parser_server_ipc.hello_required",
              "Authentication requires the retained native parser HELLO binding.")},
          frame.header.request_uuid, frame.header.sequence_number,
          static_cast<std::uint16_t>(sbps::MessageType::kAuthResult)));
      return false;
    }
    session_registry->physical_channel_by_connection_uuid.insert_or_assign(
        connection_key, negotiation_state->server_channel_uuid);
    session_registry->negotiated_capabilities_by_connection_uuid
        .insert_or_assign(connection_key,
                          negotiation_state->accepted_capability_bitmap);
    session_registry->admitted_parser_identity_by_connection_uuid
        .insert_or_assign(connection_key, *identity);
    const auto result = HandleAuthHandoff(session_registry, engine_state, frame);
    if (result.accepted && negotiation_state != nullptr) {
      negotiation_state->connection_authenticated = true;
    }
    if (!result.accepted) {
      const auto owner =
          session_registry->physical_channel_by_connection_uuid.find(
              connection_key);
      if (owner !=
              session_registry->physical_channel_by_connection_uuid.end() &&
          owner->second == negotiation_state->server_channel_uuid) {
        session_registry->physical_channel_by_connection_uuid.erase(owner);
        session_registry->negotiated_capabilities_by_connection_uuid.erase(
            connection_key);
        session_registry->admitted_parser_identity_by_connection_uuid.erase(
            connection_key);
      }
    }
    IncrementServerMetric(observability,
                          "sys.metrics.ipc.parser_server.auth.latency_microseconds",
                          1,
                          {{"provider_class", "local"}, {"outcome", result.accepted ? "accepted" : "rejected"}});
    RecordServerAuditEvent(observability,
                           "server.auth_handoff",
                           result.accepted ? "accepted" : "rejected",
                           "authentication handoff processed",
                           result.diagnostics.empty() ? "" : result.diagnostics.front().code);
    WriteAll(client_fd, SessionOperationFrame(frame, result));
    return true;
  }
  if (frame.header.message_type ==
      static_cast<std::uint16_t>(sbps::MessageType::kAttachDatabase)) {
    bool exact_attach_channel = false;
    if (session_registry != nullptr && negotiation_state != nullptr &&
        negotiation_state->hello_admitted &&
        !sbps::IsZeroUuid(negotiation_state->server_channel_uuid) &&
        !sbps::IsZeroUuid(frame.header.connection_uuid)) {
      const auto owner =
          session_registry->physical_channel_by_connection_uuid.find(
              scratchbird::core::platform::Uuid{frame.header.connection_uuid});
      exact_attach_channel =
          owner !=
              session_registry->physical_channel_by_connection_uuid.end() &&
          owner->second == negotiation_state->server_channel_uuid;
    }
    if (!exact_attach_channel) {
      WriteAll(client_fd,
               ErrorFrame(
                   {sbps::IpcDiagnostic(
                       "PARSER_SERVER_IPC.ROUTE_ASSOCIATION_MISMATCH",
                       "parser_server_ipc.route_association_mismatch",
                       "Attach does not belong to the physical parser channel that authenticated the connection.")},
                   frame.header.request_uuid,
                   frame.header.sequence_number,
                   static_cast<std::uint16_t>(sbps::MessageType::kAttachResult)));
      return false;
    }
    if (maintenance_coordinator != nullptr && !MaintenanceAllowsAttach(*maintenance_coordinator)) {
      WriteAll(client_fd, ErrorFrame(
                             {MaintenanceAdmissionDiagnostic(*maintenance_coordinator,
                                                             "attach_database",
                                                             "attach_admission_fenced")},
                             frame.header.request_uuid, frame.header.sequence_number,
                             static_cast<std::uint16_t>(sbps::MessageType::kAttachResult)));
      RecordServerAuditEvent(observability,
                             "server.attach_database",
                             "refused",
                             "database attach refused by maintenance coordinator",
                             "SERVER.MAINTENANCE.ADMISSION_DENIED");
      return true;
    }
    const auto result = HandleAttachDatabase(session_registry, engine_state, frame);
    SetServerMetric(observability,
                    "sys.metrics.server.session.active",
                    static_cast<std::uint64_t>(session_registry->sessions_by_uuid.size()));
    RecordServerAuditEvent(observability,
                           "server.attach_database",
                           result.accepted ? "accepted" : "rejected",
                           "database attach processed",
                           result.diagnostics.empty() ? "" : result.diagnostics.front().code);
    WriteAll(client_fd, SessionOperationFrame(frame, result));
    return true;
  }
  // Route a wrong half of the dedicated pair through the same terminal
  // refusal path before any ordinary session operation can claim schema
  // 7707.  No generic result wrapper or alternate success message is
  // permitted for this raw-carrier operation.
  if (frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kQueryNarrowBindingIssueRequest) ||
      frame.header.payload_schema_id ==
          sbps::kSchemaQueryNarrowBindingIssueRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleQueryNarrowBindingIssue(
                   session_registry, engine_state, frame)));
    return true;
  }
  // The contextual-TEXT coordination pair is success-only and raw-carrier.
  // Route either an exact request message or a schema-7711 lookalike to the
  // same closed handler so no ordinary TLV operation can claim the payload.
  if (frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kContextualTextLiteralProfileIssueRequest) ||
      frame.header.payload_schema_id ==
          sbps::kSchemaContextualTextLiteralProfileIssueRequestV2) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleIssueContextualTextLiteralProfiles(
                   session_registry, engine_state, frame)));
    return true;
  }
  if (frame.header.message_type ==
      static_cast<std::uint16_t>(sbps::MessageType::kDisconnectNotice)) {
    if (release_heap_after_close != nullptr) {
      *release_heap_after_close = true;
    }
    if (const auto event_session = EventSessionFromFrame(session_registry, engine_state, frame)) {
      ParserServerEventIpcRuntime runtime(event_router);
      PsEventDisconnectRequest disconnect;
      disconnect.session = *event_session;
      disconnect.disconnect_reason = "parser_disconnect_notice";
      runtime.HandleDisconnect(disconnect);
    }
    const auto result = HandleDisconnectNotice(session_registry, frame);
    SetServerMetric(observability,
                    "sys.metrics.server.session.active",
                    static_cast<std::uint64_t>(session_registry->sessions_by_uuid.size()));
    RecordServerAuditEvent(observability,
                           "server.disconnect_notice",
                           result.accepted ? "completed" : "not_found",
                           "parser disconnect notice processed");
    WriteAll(client_fd, SessionOperationFrame(frame, result));
    return false;
  }
  if (frame.header.message_type ==
      static_cast<std::uint16_t>(sbps::MessageType::kResolveNameRequest)) {
    WriteAll(client_fd, ResolveNamePublicFrame(frame, engine_state, session_registry));
    return true;
  }
  if (frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kAcquireStatementContextRequest)) {
    WriteAll(client_fd,
             SessionOperationFrame(
                 frame,
                 HandleAcquireStatementContext(
                     session_registry, engine_state, frame)));
    return true;
  }
  if (frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kNegotiateLiteralDescriptorsRequest) &&
      frame.header.payload_schema_id ==
          sbps::kSchemaNegotiateLiteralDescriptorsRequestV1) {
    WriteAll(client_fd,SessionOperationFrame(
        frame,HandleNegotiateLiteralDescriptors(session_registry,frame)));
    return true;
  }
  if (frame.header.message_type == 40 &&
      frame.header.payload_schema_id ==
          sbps::kSchemaFinalizeLiteralBindingRequestV1) {
    WriteAll(client_fd,SessionOperationFrame(
        frame,HandleFinalizeLiteralBinding(session_registry,frame)));
    return true;
  }
  if (frame.header.message_type == 42 &&
      frame.header.payload_schema_id ==
          sbps::kSchemaNegotiateParameterDescriptorsRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleNegotiateParameterDescriptors(session_registry, frame)));
    return true;
  }
  if (frame.header.message_type == 50 &&
      frame.header.payload_schema_id ==
          sbps::kSchemaBeginParameterExecutionCoordinationRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleBeginParameterExecutionCoordination(
                   session_registry, engine_state, frame)));
    return true;
  }
  if (frame.header.message_type == 56 &&
      frame.header.payload_schema_id ==
          sbps::kSchemaBeginVariableFrameRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleBeginVariableFrame(session_registry, engine_state, frame)));
    return true;
  }
  if (frame.header.message_type == 52 &&
      frame.header.payload_schema_id ==
          sbps::kSchemaNegotiateVariableDescriptorsRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleNegotiateVariableDescriptors(session_registry, frame)));
    return true;
  }
  if (frame.header.message_type == 54 &&
      frame.header.payload_schema_id ==
          sbps::kSchemaFinalizeVariableBindingRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleFinalizeVariableBinding(
                   session_registry, engine_state, frame)));
    return true;
  }
  if (frame.header.message_type == 58 &&
      frame.header.payload_schema_id ==
          sbps::kSchemaCloseVariableFrameRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleCloseVariableFrame(session_registry, engine_state, frame)));
    return true;
  }
  if (frame.header.message_type == 60 &&
      frame.header.payload_schema_id ==
          sbps::kSchemaAssignVariableValuesRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleAssignVariableValues(session_registry, frame)));
    return true;
  }
  if (frame.header.message_type == 62 &&
      frame.header.payload_schema_id == sbps::kSchemaIssueSourceMapRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleIssueSourceMapDescriptor(session_registry, frame)));
    return true;
  }
  if (frame.header.message_type == 64 &&
      frame.header.payload_schema_id == sbps::kSchemaIssueErrorVectorRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleIssueErrorVectorDescriptor(session_registry, frame)));
    return true;
  }
  if (frame.header.message_type == 66 &&
      frame.header.payload_schema_id == sbps::kSchemaReserveSavepointRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleReserveSavepoint(session_registry, engine_state, frame)));
    return true;
  }
  if (frame.header.message_type == 68 &&
      frame.header.payload_schema_id == sbps::kSchemaReserveAutonomousFrameRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleReserveAutonomousFrame(session_registry, engine_state, frame)));
    return true;
  }
  if(frame.header.message_type==72&&frame.header.payload_schema_id==sbps::kSchemaCoordinateReservationReleaseRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateReservationRelease(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==76&&frame.header.payload_schema_id==sbps::kSchemaCoordinateTemporaryInstanceCleanupRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateTemporaryInstanceCleanup(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==78&&frame.header.payload_schema_id==sbps::kSchemaCoordinateCursorOpenRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateCursorOpen(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==80&&frame.header.payload_schema_id==sbps::kSchemaCoordinateReadByKeyRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateReadByKey(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==82&&frame.header.payload_schema_id==sbps::kSchemaCoordinateReadRangeRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateReadRange(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==84&&frame.header.payload_schema_id==sbps::kSchemaCoordinateReadStreamRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateReadStream(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==86&&frame.header.payload_schema_id==sbps::kSchemaCoordinateResultSetPassRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateResultSetPass(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==88&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAccessCursorOpenRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAccessCursorOpen(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==90&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAccessCursorFetchRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAccessCursorFetch(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==92&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAccessCursorCloseRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAccessCursorClose(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==94&&frame.header.payload_schema_id==sbps::kSchemaCoordinateInsertRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateInsert(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==96&&frame.header.payload_schema_id==sbps::kSchemaCoordinateUpdateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateUpdate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDmlDeleteRowsBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDmlDeleteRowsBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDmlDeleteRowsBind(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDmlUpdateRowsBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDmlUpdateRowsBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDmlUpdateRowsBind(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDmlPlanImportRowsBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDmlPlanImportRowsBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDmlPlanImportRowsBind(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==98&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDeleteRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDelete(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==100&&frame.header.payload_schema_id==sbps::kSchemaCoordinateMergeRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateMerge(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==102&&frame.header.payload_schema_id==sbps::kSchemaCoordinateTableTruncateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateTableTruncate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==104&&frame.header.payload_schema_id==sbps::kSchemaCoordinateTableAnalyzeRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateTableAnalyze(session_registry,engine_state,frame)));return true;}
  if (frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kBulkImportStreamBind) &&
      frame.header.payload_schema_id == sbps::kSchemaBulkImportStreamBindV1) {
    WriteAll(client_fd,
             SessionOperationFrame(
                 frame,
                 HandleBindBulkImportStream(session_registry, engine_state,
                                            frame)));
    return true;
  }
  if (frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kBulkImportStreamChunk) &&
      frame.header.payload_schema_id == sbps::kSchemaBulkImportStreamChunkV1) {
    WriteAll(client_fd,
             SessionOperationFrame(
                 frame, HandleAppendBulkImportStream(session_registry,
                                                     engine_state, frame)));
    return true;
  }
  if (frame.header.message_type == static_cast<std::uint16_t>(
          sbps::MessageType::kBulkImportStreamSeal) &&
      frame.header.payload_schema_id == sbps::kSchemaBulkImportStreamSealV1) {
    WriteAll(client_fd,
             SessionOperationFrame(
                 frame, HandleSealBulkImportStream(session_registry,
                                                   engine_state, frame)));
    return true;
  }
  if(frame.header.message_type==106&&frame.header.payload_schema_id==sbps::kSchemaCoordinateBulkImportStreamRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateBulkImportStream(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==108&&frame.header.payload_schema_id==sbps::kSchemaCoordinateBulkExportStreamRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateBulkExportStream(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==110&&frame.header.payload_schema_id==sbps::kSchemaCoordinateStatementBatchRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateStatementBatch(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==112&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAtomicCasRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAtomicCas(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==114&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAtomicRmwRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAtomicRmw(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==116&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAdvisoryLockRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAdvisoryLock(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==118&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAdvisoryLockReleaseRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAdvisoryLockRelease(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==120&&frame.header.payload_schema_id==sbps::kSchemaCoordinateFunctionCallRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateFunctionCall(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==122&&frame.header.payload_schema_id==sbps::kSchemaCoordinateOperatorCallRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateOperatorCall(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==124&&frame.header.payload_schema_id==sbps::kSchemaCoordinateCastRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateCast(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==126&&frame.header.payload_schema_id==sbps::kSchemaCoordinateCompareRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateCompare(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==128&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDomainOperationRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDomainOperation(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==130&&frame.header.payload_schema_id==sbps::kSchemaCoordinateUdrInvokeRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateUdrInvoke(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==132&&frame.header.payload_schema_id==sbps::kSchemaCoordinateProcedureInvokeRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateProcedureInvoke(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==134&&frame.header.payload_schema_id==sbps::kSchemaCoordinateFunctionInvokeRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateFunctionInvoke(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==136&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAggregateInvokeRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAggregateInvoke(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==138&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSequenceNextvalRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSequenceNextval(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==140&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSequenceCurrvalRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSequenceCurrval(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==142&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSequenceSetvalRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSequenceSetval(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==144&&frame.header.payload_schema_id==sbps::kSchemaCoordinateQueryNumericRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateQueryNumeric(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==146&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAdvancedDatatypeFamilyRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAdvancedDatatypeFamily(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==148&&frame.header.payload_schema_id==sbps::kSchemaCoordinateProjectRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateProject(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==268&&frame.header.payload_schema_id==sbps::kSchemaCoordinateCatalogIntrospectRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateCatalogIntrospect(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==150&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAggregateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAggregate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==152&&frame.header.payload_schema_id==sbps::kSchemaCoordinateGroupRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateGroup(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==154&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSortRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSort(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==156&&frame.header.payload_schema_id==sbps::kSchemaCoordinateLimitRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateLimit(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==158&&frame.header.payload_schema_id==sbps::kSchemaCoordinateWindowRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateWindow(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==160&&frame.header.payload_schema_id==sbps::kSchemaCoordinateReturnResultSetRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateReturnResultSet(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==162&&frame.header.payload_schema_id==sbps::kSchemaCoordinateKvStructuredReadRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateKvStructuredRead(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==164&&frame.header.payload_schema_id==sbps::kSchemaCoordinateKvStructuredMutateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateKvStructuredMutate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==166&&frame.header.payload_schema_id==sbps::kSchemaCoordinateKvStructuredScanRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateKvStructuredScan(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==168&&frame.header.payload_schema_id==sbps::kSchemaCoordinateKvStructuredStreamReadRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateKvStructuredStreamRead(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==170&&frame.header.payload_schema_id==sbps::kSchemaCoordinateKvStructuredStreamAppendRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateKvStructuredStreamAppend(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==172&&frame.header.payload_schema_id==sbps::kSchemaCoordinateKvStructuredTimeseriesRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateKvStructuredTimeseries(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==174&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSystemConfigSetRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSystemConfigSet(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==176&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateDomainRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateDomain(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==178&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateSchemaRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateSchema(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==180&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateTableRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateTable(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==182&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateIndexRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateIndex(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==184&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropIndexRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropIndex(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==186&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterDomainRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterDomain(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==188&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateViewRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateView(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreatePublicationRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreatePublicationRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreatePublication(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterPublicationRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterPublicationRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterPublication(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropPublicationRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropPublicationRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropPublication(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateSubscriptionRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateSubscriptionRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateSubscription(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterSubscriptionRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterSubscriptionRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterSubscription(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropSubscriptionRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropSubscriptionRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropSubscription(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateOperatorRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateOperatorRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateOperator(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropOperatorRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropOperatorRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropOperator(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateOperatorClassRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateOperatorClassRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateOperatorClass(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropOperatorClassRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropOperatorClassRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropOperatorClass(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateOperatorFamilyRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateOperatorFamilyRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateOperatorFamily(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterOperatorFamilyRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterOperatorFamilyRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterOperatorFamily(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropOperatorFamilyRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropOperatorFamilyRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropOperatorFamily(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateExtensionRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateExtensionRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateExtension(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterExtensionRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterExtensionRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterExtension(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropExtensionRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropExtensionRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropExtension(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateClusterCreatePlacementPolicyRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateClusterCreatePlacementPolicyRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateClusterCreatePlacementPolicy(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateClusterAlterPlacementPolicyRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateClusterAlterPlacementPolicyRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateClusterAlterPlacementPolicy(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateClusterDropPlacementPolicyRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateClusterDropPlacementPolicyRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateClusterDropPlacementPolicy(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedBranchCreateRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateVersionedBranchCreateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateVersionedBranchCreate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedBranchDeleteRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateVersionedBranchDeleteRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateVersionedBranchDelete(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedDiffRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateVersionedDiffRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateVersionedDiff(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedTagRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateVersionedTagRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateVersionedTag(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedRevertRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateVersionedRevertRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateVersionedRevert(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedResetRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateVersionedResetRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateVersionedReset(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateBitemporalAsOfRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateBitemporalAsOfRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateBitemporalAsOf(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVerifiableHistoryProveRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateVerifiableHistoryProveRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateVerifiableHistoryProve(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVerifyProofDescriptorRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateVerifyProofDescriptorRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateVerifyProofDescriptor(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedMergeRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateVersionedMergeRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateVersionedMerge(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedHashReadRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateVersionedHashReadRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateVersionedHashRead(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateVersionedStatusReadRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateVersionedStatusReadRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateVersionedStatusRead(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAccelLlvmPolicySetRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAccelLlvmPolicySetRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAccelLlvmPolicySet(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAccelLlvmCompileRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAccelLlvmCompileRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAccelLlvmCompile(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateAccelLlvmInspectRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAccelLlvmInspectRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAccelLlvmInspect(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropCastRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropCastRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropCast(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateMaterializedViewRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateMaterializedViewRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateMaterializedView(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==190&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterViewRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterView(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==192&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropViewRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropView(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlRefreshMaterializedViewRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlRefreshMaterializedViewRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlRefreshMaterializedView(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropMaterializedViewRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropMaterializedViewRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropMaterializedView(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateTypeRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateTypeRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateType(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterTypeRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterTypeRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterType(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropTypeRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropTypeRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropType(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropTableRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropTableRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropTable(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateTableAsQueryWithDataRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateTableAsQueryWithDataRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateTableAsQueryWithData(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateTableAsQueryWithNoDataRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateTableAsQueryWithNoDataRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateTableAsQueryWithNoData(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==194&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateTriggerRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateTrigger(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==196&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterTriggerRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterTrigger(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==198&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropTriggerRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropTrigger(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==200&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateProcedureRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateProcedure(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==202&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterProcedureRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterProcedure(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==204&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropProcedureRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropProcedure(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==206&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateFunctionRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateFunction(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==208&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterFunctionRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterFunction(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==210&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropFunctionRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropFunction(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==212&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreatePackageRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreatePackage(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==214&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateSynonymRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateSynonym(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==216&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateForeignTableRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateForeignTable(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlCreateFdwRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateFdwRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateFdw(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropFdwRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropFdwRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropFdw(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==324&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropForeignTableRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropForeignTable(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==320&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropSynonymRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropSynonym(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropPackageRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropPackageRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropPackage(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterPackageRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterPackageRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterPackage(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlAlterSequenceRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterSequenceRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterSequence(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCoordinateDdlDropSequenceRequest)&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropSequenceRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropSequence(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==214&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateTemporaryTableRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateTemporaryTable(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==216&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropTemporaryTableRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropTemporaryTable(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==218&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlRenameObjectVectorRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlRenameObjectVector(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==666&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlRenameObjectRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlRenameObject(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==220&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateOrReplaceSrsRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateOrReplaceSrs(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==222&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropSrsRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropSrs(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==224&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateRewriteRuleRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateRewriteRule(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==226&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterRewriteRuleRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterRewriteRule(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==228&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropRewriteRuleRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropRewriteRule(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==230&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlValidateConstraintRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlValidateConstraint(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==232&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityCreatePrivilegeTemplateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityCreatePrivilegeTemplate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==330&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityCreateUserRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityCreateUser(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==340&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityAlterUserRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityAlterUser(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==342&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityCreateRoleRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityCreateRole(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==344&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityDropRoleRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityDropRole(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==346&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityCreatePolicyRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityCreatePolicy(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==348&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityDropPolicyRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityDropPolicy(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==350&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityAlterRoleRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityAlterRole(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==352&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityCreateGroupMappingRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityCreateGroupMapping(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==354&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityDropGroupMappingRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityDropGroupMapping(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==356&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityGrantRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityGrant(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==358&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityRevokeRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityRevoke(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kSecurityAlterPolicyBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaSecurityAlterPolicyBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityAlterPolicy(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==362&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityDropUserRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityDropUser(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==364&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityAuthenticateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityAuthenticate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==366&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityDeauthenticateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityDeauthenticate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==368&&frame.header.payload_schema_id==sbps::kSchemaSessionRoleSwitchRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleSessionRoleSwitch(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==370&&frame.header.payload_schema_id==sbps::kSchemaSessionSettingSetRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleSessionSettingSet(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==382&&frame.header.payload_schema_id==sbps::kSchemaContextSetRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleContextSet(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==384&&frame.header.payload_schema_id==sbps::kSchemaContextUnsetRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleContextUnset(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==386&&frame.header.payload_schema_id==sbps::kSchemaContextGetRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleContextGet(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kStmtPrepareBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaStmtPrepareBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleBindStmtPrepare(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kStmtPrepareRequest)&&frame.header.payload_schema_id==sbps::kSchemaStmtPrepareRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateStmtPrepare(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kStmtExecuteDirectBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaStmtExecuteDirectBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleBindStmtExecuteDirect(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kStmtExecuteDirectRequest)&&frame.header.payload_schema_id==sbps::kSchemaStmtExecuteDirectRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateStmtExecuteDirect(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kStmtExecuteRequest)&&frame.header.payload_schema_id==sbps::kSchemaStmtExecuteRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateStmtExecute(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kStmtFreeBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaStmtFreeBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleBindStmtFree(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kStmtFreeRequest)&&frame.header.payload_schema_id==sbps::kSchemaStmtFreeRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateStmtFree(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kStmtCancelBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaStmtCancelBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleBindStmtCancel(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kStmtCancelRequest)&&frame.header.payload_schema_id==sbps::kSchemaStmtCancelRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateStmtCancel(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kParameterBindPrivateRequest)&&frame.header.payload_schema_id==sbps::kSchemaParameterBindPrivateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleBindParameterBind(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kParameterBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaParameterBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateParameterBind(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kResultPageRequest)&&frame.header.payload_schema_id==sbps::kSchemaResultPageRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateResultPage(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kQueryExplainBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaQueryExplainBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleBindQueryExplain(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kQueryExplainRequest)&&frame.header.payload_schema_id==sbps::kSchemaQueryExplainRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateQueryExplain(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kNameResolveBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaNameResolveBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleBindNameResolve(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kNameResolveRequest)&&frame.header.payload_schema_id==sbps::kSchemaNameResolveRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateNameResolve(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kParseTextBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaParseTextBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleBindParseText(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kParseTextRequest)&&frame.header.payload_schema_id==sbps::kSchemaParseTextRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateParseText(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCatalogEpochCheckBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaCatalogEpochCheckBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleBindCatalogEpochCheck(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kCatalogEpochCheckRequest)&&frame.header.payload_schema_id==sbps::kSchemaCatalogEpochCheckRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateCatalogEpochCheck(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kDatabaseAttachBindRequest)&&frame.header.payload_schema_id==sbps::kSchemaDatabaseAttachBindRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleBindDatabaseAttach(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kSourceArtifactRetainRequest)&&frame.header.payload_schema_id==sbps::kSchemaSourceArtifactRetainRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleRetainSourceArtifact(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kDdlCreateSchemaRecoveryRequest)&&frame.header.payload_schema_id==sbps::kSchemaDdlCreateSchemaRecoveryRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleRecoverDdlCreateSchema(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kDatabaseAttachRequest)&&frame.header.payload_schema_id==sbps::kSchemaDatabaseAttachRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDatabaseAttach(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kOptimizerStatsReadRequest)&&frame.header.payload_schema_id==sbps::kSchemaOptimizerStatsReadRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateOptimizerStatsRead(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==static_cast<std::uint16_t>(sbps::MessageType::kOptimizerStatsDropRequest)&&frame.header.payload_schema_id==sbps::kSchemaOptimizerStatsDropRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateOptimizerStatsDrop(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==372&&frame.header.payload_schema_id==sbps::kSchemaSessionSettingResetRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleSessionSettingReset(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==374&&frame.header.payload_schema_id==sbps::kSchemaSessionSettingGetRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleSessionSettingGet(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==376&&frame.header.payload_schema_id==sbps::kSchemaSessionDefaultQualifierSetRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleSessionDefaultQualifierSet(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==378&&frame.header.payload_schema_id==sbps::kSchemaSessionDiscardRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleSessionDiscard(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==380&&frame.header.payload_schema_id==sbps::kSchemaSessionSnapshotHandleRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleSessionSnapshotHandle(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==234&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityAlterPrivilegeTemplateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityAlterPrivilegeTemplate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==236&&frame.header.payload_schema_id==sbps::kSchemaCoordinateSecurityDropPrivilegeTemplateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateSecurityDropPrivilegeTemplate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==238&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDatabaseCreateTemplateCloneRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDatabaseCreateTemplateClone(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==240&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateAggregateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateAggregate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==242&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterAggregateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterAggregate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==244&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropAggregateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropAggregate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==246&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlPurgeSystemHistoryRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlPurgeSystemHistory(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==248&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlSetIndexOptimizerEligibilityRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlSetIndexOptimizerEligibility(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==250&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlSetTableTypeEnforcementRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlSetTableTypeEnforcement(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==252&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDatabaseSerializeLogicalSnapshotRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDatabaseSerializeLogicalSnapshot(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==254&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDatabaseDeserializeLogicalSnapshotRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDatabaseDeserializeLogicalSnapshot(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==256&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateMacroRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateMacro(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==258&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropMacroRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropMacro(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==264&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateDictionaryRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateDictionary(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==266&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropDictionaryRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropDictionary(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==270&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterDictionaryRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterDictionary(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==272&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateContinuousViewRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateContinuousView(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==274&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterContinuousViewRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterContinuousView(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==276&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropContinuousViewRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropContinuousView(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==278&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDmlAsyncInsertSubmitRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDmlAsyncInsertSubmit(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==280&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDmlAsyncInsertStatusRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDmlAsyncInsertStatus(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==286&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDmlCounterAddRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDmlCounterAdd(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==284&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDmlConditionalMutateRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDmlConditionalMutate(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==288&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDmlTimeseriesSchemaWriteRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDmlTimeseriesSchemaWrite(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==290&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlTimeseriesSeriesCardinalityPolicyRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlTimeseriesSeriesCardinalityPolicy(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==292&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlCreateTimeseriesValueCacheRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlCreateTimeseriesValueCache(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==294&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlAlterTimeseriesValueCacheRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlAlterTimeseriesValueCache(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==296&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDdlDropTimeseriesValueCacheRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDdlDropTimeseriesValueCache(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==282&&frame.header.payload_schema_id==sbps::kSchemaCoordinateDmlAsyncInsertCancelRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateDmlAsyncInsertCancel(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==260&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAdminRegisterExternalRelationResolverRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAdminRegisterExternalRelationResolver(session_registry,engine_state,frame)));return true;}
  if(frame.header.message_type==262&&frame.header.payload_schema_id==sbps::kSchemaCoordinateAdminUnregisterExternalRelationResolverRequestV1){WriteAll(client_fd,SessionOperationFrame(frame,HandleCoordinateAdminUnregisterExternalRelationResolver(session_registry,engine_state,frame)));return true;}
  if (frame.header.message_type == 44 &&
      frame.header.payload_schema_id ==
          sbps::kSchemaFinalizeParameterBindingRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleFinalizeParameterBinding(session_registry, frame)));
    return true;
  }
  if (frame.header.message_type == 40 &&
      frame.header.payload_schema_id ==
          sbps::kSchemaFinalizePreparedSblrParameterRequestV1) {
    WriteAll(client_fd, SessionOperationFrame(
        frame, HandleFinalizePreparedSblrParameter(session_registry, frame)));
    return true;
  }
  if (frame.header.message_type ==
      static_cast<std::uint16_t>(sbps::MessageType::kRenderUuidRequest)) {
    WriteAll(client_fd, RenderUuidPublicFrame(frame, session_registry));
    return true;
  }
  // SB_CREATE_DETACHED_SBPS_WIRE (owner 2026-12-20): plan names (746) and the detached create (748). Not an SBLR opcode, not a
  // statement in the session's transaction; the server writes and closes the new file and never opens it.
  if (frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCreatePlanNamesRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kCreateDatabaseDetachedRequest)) {
    // An exception inside the create is a refusal with its own code, never a lost channel (the loop above swallows exceptions
    // and closes the connection, which the client can only read as OUTCOME_UNKNOWN).
    std::vector<std::uint8_t> reply;
    try {
      reply = CreateDetachedSbpsFrame(frame, session_registry, engine_state);
    } catch (const std::exception&) {
      reply = ErrorFrame({sbps::IpcDiagnostic("DATABASE.CREATE_FAILED", "parser_server_ipc.create_detached",
                                              "The database create failed.", {{"detail", "create_detached_exception"}})},
                         frame.header.request_uuid, frame.header.sequence_number,
                         static_cast<std::uint16_t>(frame.header.message_type + 1));
    }
    WriteAll(client_fd, reply);
    return true;
  }
  if (frame.header.message_type ==
      static_cast<std::uint16_t>(sbps::MessageType::kManagementRequest)) {
    ServerManagementContext context;
    context.config = &config;
    context.artifacts = &artifacts;
    context.engine_state = &engine_state;
    context.session_registry = session_registry;
    context.parser_registry = &parser_registry;
    context.listener_orchestrator = listener_orchestrator;
    context.maintenance_coordinator = maintenance_coordinator;
    context.observability = observability;
    WriteAll(client_fd, ManagementOperationFrame(
                           frame, HandleServerManagementRequest(context, frame)));
    return true;
  }
  if (frame.header.message_type ==
      static_cast<std::uint16_t>(sbps::MessageType::kPrepareSblr)) {
    if (maintenance_coordinator != nullptr && !MaintenanceAllowsSblr(*maintenance_coordinator)) {
      auto refused = RejectPrepareSblrBeforeEngine(
          frame,
          "SERVER.MAINTENANCE.SBLR_ADMISSION_FENCED",
          "sblr_admission_fenced");
      refused.diagnostics.push_back(MaintenanceAdmissionDiagnostic(
          *maintenance_coordinator,
          "prepare_sblr",
          "sblr_admission_fenced"));
      WriteAll(client_fd, SessionOperationFrame(frame, refused));
      return true;
    }
    WriteAll(client_fd, SessionOperationFrame(
                           frame, HandlePrepareSblr(session_registry, engine_state, frame)));
    return true;
  }
  if (frame.header.message_type ==
      static_cast<std::uint16_t>(sbps::MessageType::kExecuteSblr)) {
    if (maintenance_coordinator != nullptr && !MaintenanceAllowsSblr(*maintenance_coordinator)) {
      auto refused = RejectExecuteSblrBeforeEngine(
          frame,
          "SERVER.MAINTENANCE.SBLR_ADMISSION_FENCED",
          "sblr_admission_fenced");
      refused.diagnostics.push_back(MaintenanceAdmissionDiagnostic(
          *maintenance_coordinator,
          "execute_sblr",
          "sblr_admission_fenced"));
      WriteAll(client_fd, SessionOperationFrame(frame, refused));
      return true;
    }
    IparProjectionSourceContext ipar_context{agent_runtime, observability};
    ServerIparProjectionSourceFactory ipar_factory;
    ipar_factory.context = &ipar_context;
    ipar_factory.build = &BuildIparProjectionSourcesForServer;
    const auto operation = HandleExecuteSblr(session_registry,
                                             engine_state,
                                             frame,
                                             &ipar_factory);
    IncrementServerMetric(observability,
                          "sys.metrics.ipc.parser_server.sblr.execute_microseconds",
                          1,
                          {{"operation_family", "sblr"}, {"outcome", operation.accepted ? "accepted" : "rejected"}});
    std::string execute_audit_detail = "SBLR execute processed";
    if (!operation.accepted && !operation.diagnostics.empty() &&
        !operation.diagnostics.front().internal_audit_key.empty()) {
      execute_audit_detail += ":" +
          operation.diagnostics.front().internal_audit_key;
    }
    RecordServerAuditEvent(observability,
                           "server.sblr.execute",
                           operation.accepted ? "completed" : "rejected",
                           execute_audit_detail,
                           operation.diagnostics.empty() ? "" : operation.diagnostics.front().code);
    WriteAll(client_fd, SessionOperationFrame(frame, operation));
    if (operation.accepted) {
      PumpEventNotifications(client_fd, frame, engine_state, session_registry, event_router);
    }
    return true;
  }
  if (frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventSubscribeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventUnsubscribeRequest) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventAck) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventNotification) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventBackpressure) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventSubscriptionInvalidate) ||
      frame.header.message_type == static_cast<std::uint16_t>(sbps::MessageType::kEventChannelClosed)) {
    if (maintenance_coordinator != nullptr && !MaintenanceAllowsEvents(*maintenance_coordinator)) {
      WriteAll(client_fd, ErrorFrame(
                             {MaintenanceAdmissionDiagnostic(*maintenance_coordinator,
                                                             "event_ipc",
                                                             "event_admission_fenced")},
                             frame.header.request_uuid, frame.header.sequence_number));
      return true;
    }
    HandleEventFrame(client_fd, frame, engine_state, session_registry, event_router);
    return true;
  }
  if (frame.header.message_type ==
      static_cast<std::uint16_t>(sbps::MessageType::kFetch)) {
    WriteAll(client_fd, SessionOperationFrame(frame, HandleFetch(session_registry, frame)));
    return true;
  }
  if (frame.header.message_type ==
      static_cast<std::uint16_t>(sbps::MessageType::kCloseCursor)) {
    WriteAll(client_fd, SessionOperationFrame(frame, HandleCloseCursor(session_registry, frame)));
    return true;
  }
  if (frame.header.message_type ==
      static_cast<std::uint16_t>(sbps::MessageType::kClosePreparedSblr)) {
    WriteAll(client_fd,
             SessionOperationFrame(
                 frame, HandleClosePreparedSblr(session_registry, frame)));
    return true;
  }
  WriteAll(client_fd, ErrorFrame(
                         {sbps::IpcDiagnostic("PARSER_SERVER_IPC.MESSAGE_TYPE_UNSUPPORTED",
                                              "parser_server_ipc.message_type_unsupported",
                                              "The SBPS message type is not supported in this server stage.")},
                         frame.header.request_uuid, frame.header.sequence_number));
  return false;
}

}  // namespace

void ResetParserServerStopRequest() {
  g_stop_requested.store(false, std::memory_order_release);
}

void RequestParserServerStop() noexcept {
  g_stop_requested.store(true, std::memory_order_release);
}

bool ParserServerStopRequested() {
  return g_stop_requested.load(std::memory_order_acquire);
}

std::vector<std::uint8_t> ResolveNamePublicFrameForEmbedded(
    const sbps::Frame& frame,
    const HostedEngineState& engine_state,
    ServerSessionRegistry* session_registry) {
  return ResolveNamePublicFrame(frame, engine_state, session_registry);
}

namespace {
// SB_ENGINE_NAME_LIST_API: the context of a registered session whose database is native served; nullopt (and a
// refusal) when the session is not registered. The engine refuses a context without native facts.
bool NameListContext(const ServerSessionRegistry* registry, const scratchbird::core::platform::Uuid& session_uuid,
                     engine_api::EngineApiRequest* request, engine_api::EngineApiDiagnostic* refusal) {
  const ServerSessionRecord* session = nullptr;
  if (registry != nullptr) {
    const auto found = registry->sessions_by_uuid.find(session_uuid);
    if (found != registry->sessions_by_uuid.end()) session = &found->second;
  }
  if (session == nullptr) {
    *refusal = engine_api::MakeEngineApiDiagnostic("CATALOG.NAMES_LIST_SESSION_UNKNOWN",
                                                   "catalog.names_list.session_unknown", {}, true);
    return false;
  }
  request->context.trust_mode = session->embedded_in_process ? engine_api::EngineTrustMode::embedded_in_process
                                                             : engine_api::EngineTrustMode::server_isolated;
  request->context.database_uuid = session->database_uuid;
  request->context.session_uuid.bytes = session->session_uuid;
  request->context.native_served_facts = session->native_served_facts;
  return true;
}
}  // namespace

engine_api::EngineListNamesResult ListNamesForEmbedded(
    const ServerSessionRegistry* session_registry, const scratchbird::core::platform::Uuid& session_uuid,
    const scratchbird::core::platform::Uuid& scope_uuid, const scratchbird::core::platform::Uuid& language_uuid,
    const std::string& continuation, std::uint32_t max_entries) {
  engine_api::EngineListNamesRequest request;
  engine_api::EngineListNamesResult result;
  if (!NameListContext(session_registry, session_uuid, &request, &result.diagnostic)) return result;
  request.scope_uuid = scope_uuid;
  request.language_uuid = language_uuid;
  request.continuation = continuation;
  request.max_entries = max_entries;
  return engine_api::EngineListNames(request);
}

engine_api::EngineUuidToNameResult UuidToNameForEmbedded(
    const ServerSessionRegistry* session_registry, const scratchbird::core::platform::Uuid& session_uuid,
    const scratchbird::core::platform::Uuid& object_uuid, const scratchbird::core::platform::Uuid& language_uuid) {
  engine_api::EngineUuidToNameRequest request;
  engine_api::EngineUuidToNameResult result;
  if (!NameListContext(session_registry, session_uuid, &request, &result.diagnostic)) return result;
  request.object_uuid = object_uuid;
  request.language_uuid = language_uuid;
  return engine_api::EngineUuidToName(request);
}

std::vector<std::uint8_t> RenderUuidPublicFrameForEmbedded(
    const sbps::Frame& frame,
    const ServerSessionRegistry* session_registry) {
  return RenderUuidPublicFrame(frame, session_registry);
}

// SEARCH_KEY: SB_CREATE_DETACHED_FILE_NOT_OPENED_BY_CREATOR (owner 2026-12-19, A = 1, B = 1). See ipc_server.hpp. The context is
// built from the registered session ONLY to identify and authorise the caller (its user and session, trust mode, the server's
// pack roots): no transaction (none is named), no served facts, no route owner, nothing of the hosted engine state. The
// engine's create writes the new file and closes it; this function then returns. Nothing here opens, registers or keeps it.
namespace {
bool DetachedCreateContext(const ServerSessionRegistry* registry, const scratchbird::core::platform::Uuid& session_uuid,
                           const DetachedCreateDatabaseRequest& spec, engine_api::EngineCreateLifecycleRequest* request,
                           engine_api::EngineApiResult* refusal) {
  const ServerSessionRecord* session = nullptr;
  if (registry != nullptr) {
    const auto found = registry->sessions_by_uuid.find(session_uuid);
    if (found != registry->sessions_by_uuid.end()) session = &found->second;
  }
  if (session == nullptr) {
    refusal->ok = false;
    refusal->operation_id = "lifecycle.create_database";
    refusal->diagnostics.push_back(engine_api::MakeEngineApiDiagnostic(
        "DATABASE.CREATE_DETACHED_SESSION_UNKNOWN", "database.create_detached.session_unknown", {}, true));
    return false;
  }
  auto& context = request->context;
  context.trust_mode = session->embedded_in_process ? engine_api::EngineTrustMode::embedded_in_process
                                                    : engine_api::EngineTrustMode::server_isolated;
  context.session_uuid.bytes = session->session_uuid;
  context.principal_uuid.bytes = session->effective_user_uuid;
  context.statement_uuid.bytes = sbps::MakeUuidV7Bytes();
  context.request_id = "create_detached";
  context.security_context_present = true;
  context.cluster_authority_available = false;
  // The server's own configuration (owner Q104 = 2, SB_SERVER_POLICY_SEED_PACK_ROOT), as the session holds it from the
  // served database's snapshot; never the caller's.
  context.server_policy_seed_pack_root = session->policy_seed_pack_root;
  context.server_resource_seed_pack_root = session->resource_seed_pack_root;
  context.database_path = spec.target_path;  // the NEW file (data)
  request->host_database_path = session->database_path;
  request->database_format = engine_api::EngineDatabaseFormat::native;
  request->database_name = spec.database_name;
  request->database_language = engine_api::EngineUuid{spec.database_language};
  request->option_envelopes.push_back("page_size:" + std::to_string(spec.page_size_bytes));
  request->option_envelopes.push_back("total_pages:" + std::to_string(spec.total_pages));
  request->option_envelopes.push_back("bootstrap_principal_name:" + spec.bootstrap_principal_name);
  request->option_envelopes.push_back("bootstrap_credential_fingerprint:" + spec.bootstrap_credential_fingerprint);
  request->option_envelopes.push_back("internal_service_principal_name:" + spec.internal_service_principal_name);
  return true;
}
}  // namespace

engine_api::EnginePlanCreateNamesResult PlanCreateNamesForEmbedded(const ServerSessionRegistry* session_registry,
                                                                   const scratchbird::core::platform::Uuid& session_uuid,
                                                                   const DetachedCreateDatabaseRequest& spec) {
  engine_api::EngineCreateLifecycleRequest request;
  engine_api::EnginePlanCreateNamesResult result;
  if (!DetachedCreateContext(session_registry, session_uuid, spec, &request, &result)) return result;
  return engine_api::EnginePlanCreateNames(request);
}

// SB_CREATE_TARGET_HOST_DECLARED_MEMBER (owner 2026-12-20). See ipc_server.hpp. The member list is read from the served
// database's COMMITTED catalog through its loop (NativeDatabaseLoop::ReadFilespaceCatalog: a read-only stream of the filespace
// manifests and locator rows; no transaction of any session, no lock, nothing written). Chosen over a server-owned snapshot
// refreshed at open and at each admission because it is always current (an ADD FILESPACE committed a moment ago is seen) and adds
// no state to keep in step; the cost is one catalog read per create. Locators resolve LEXICALLY, never through the file system,
// so a member that is missing, deferred or unavailable is still listed.
bool HostDeclaredMemberPaths(const HostedEngineState& host_state, const std::string& host_database_path,
                             std::vector<std::string>* paths) {
  paths->clear();
  const auto loop = ServedNativeLoopFor(host_state, host_database_path);
  if (!loop) return false;
  const auto view = loop->ReadFilespaceCatalog();
  if (view.error != engine_api::NativeNamesSnapshotError::none) return false;
  const auto directory = std::filesystem::path(host_database_path).parent_path();
  for (const auto& locator : view.locators) {
    const std::string bytes(locator.bytes.begin(), locator.bytes.end());
    if (bytes.empty() || bytes.find('\0') != std::string::npos) continue;
    if (locator.kind == 1) {
      paths->push_back((directory / bytes).lexically_normal().string());
    } else if (locator.kind == 2 || locator.kind == 3) {
      paths->push_back(std::filesystem::path(bytes).lexically_normal().string());
    }
  }
  return true;
}

DetachedCreateDatabaseResult CreateDatabaseDetachedForEmbedded(const ServerSessionRegistry* session_registry,
                                                               const scratchbird::core::platform::Uuid& session_uuid,
                                                               const DetachedCreateDatabaseRequest& spec,
                                                               const HostedEngineState* host_state) {
  engine_api::EngineCreateLifecycleRequest request;
  DetachedCreateDatabaseResult result;
  if (!DetachedCreateContext(session_registry, session_uuid, spec, &request, &result.engine)) return result;
  // NEW 2026-12-20: the declared members of the served database (fail closed when they cannot be read).
  if (host_state != nullptr && !HostDeclaredMemberPaths(*host_state, request.host_database_path, &request.host_declared_member_paths)) {
    for (auto& option : request.option_envelopes) std::fill(option.begin(), option.end(), '\0');
    result.engine.ok = false;
    result.engine.operation_id = "lifecycle.create_database";
    result.engine.diagnostics.push_back(engine_api::MakeEngineApiDiagnostic(
        "DATABASE.CREATE_TARGET_GUARD_UNAVAILABLE", "host_filespace_catalog_unreadable", {}, true));
    return result;
  }
  result.engine = engine_api::EngineCreateLifecycle(request);
  for (auto& option : request.option_envelopes) std::fill(option.begin(), option.end(), '\0');
  if (result.engine.ok) {
    std::copy(result.engine.primary_object.uuid.bytes.begin(), result.engine.primary_object.uuid.bytes.end(), result.database_uuid.begin());
    result.path = spec.target_path;
  }
  return result;
}

// SEARCH_KEY: SB_CREATE_TWO_PATHS (owner 2026-12-20, path 1). See ipc_server.hpp. The context the SBsql bootstrap builds
// (drivers/tool/cli/first_principal_bootstrap.cpp): the invocation is the security context; no session, no principal, no host.
namespace {
void StandaloneCreateContext(const DetachedCreateDatabaseRequest& spec, const StandaloneCreateRoots& roots,
                             engine_api::EngineCreateLifecycleRequest* request) {
  auto& context = request->context;
  context.trust_mode = engine_api::EngineTrustMode::embedded_in_process;
  context.statement_uuid.bytes = sbps::MakeUuidV7Bytes();
  context.request_id = "create_standalone";
  context.security_context_present = true;
  context.cluster_authority_available = false;
  context.server_policy_seed_pack_root = roots.policy_seed_pack_root;
  context.server_resource_seed_pack_root = roots.resource_seed_pack_root;
  context.database_path = spec.target_path;
  request->database_format = engine_api::EngineDatabaseFormat::native;
  request->database_name = spec.database_name;
  request->database_language = engine_api::EngineUuid{spec.database_language};
  request->option_envelopes.push_back("page_size:" + std::to_string(spec.page_size_bytes));
  request->option_envelopes.push_back("total_pages:" + std::to_string(spec.total_pages));
  request->option_envelopes.push_back("bootstrap_principal_name:" + spec.bootstrap_principal_name);
  request->option_envelopes.push_back("bootstrap_credential_fingerprint:" + spec.bootstrap_credential_fingerprint);
  request->option_envelopes.push_back("internal_service_principal_name:" + spec.internal_service_principal_name);
}
}  // namespace

engine_api::EnginePlanCreateNamesResult PlanCreateNamesStandalone(const DetachedCreateDatabaseRequest& spec,
                                                                  const StandaloneCreateRoots& roots) {
  engine_api::EngineCreateLifecycleRequest request;
  StandaloneCreateContext(spec, roots, &request);
  auto planned = engine_api::EnginePlanCreateNames(request);
  for (auto& option : request.option_envelopes) std::fill(option.begin(), option.end(), '\0');
  return planned;
}

DetachedCreateDatabaseResult CreateDatabaseStandalone(const DetachedCreateDatabaseRequest& spec, const StandaloneCreateRoots& roots) {
  engine_api::EngineCreateLifecycleRequest request;
  DetachedCreateDatabaseResult result;
  StandaloneCreateContext(spec, roots, &request);
  result.engine = engine_api::EngineCreateLifecycle(request);
  for (auto& option : request.option_envelopes) std::fill(option.begin(), option.end(), '\0');
  if (result.engine.ok) {
    std::copy(result.engine.primary_object.uuid.bytes.begin(), result.engine.primary_object.uuid.bytes.end(), result.database_uuid.begin());
    result.path = spec.target_path;
  }
  return result;
}

// SEARCH_KEY: SB_CREATE_DETACHED_SBPS_WIRE (owner 2026-12-20, item 1). The SBPS handler for messages 746 (plan names) and 748
// (detached create). The frame is session-bound (the dispatch's exact physical-channel check ran before this); the session and
// connection must match exactly, as for UUID rendering. Strict decode; a relative target is refused (it would resolve against
// this server's working directory, not the client's). Then the SAME in-process functions as the embedded route, for the bound
// session: no transaction is named or begun, nothing of the hosted state is used but the read-only declared-member read. Error
// frames carry codes and class tokens only. The credential fingerprint is cleared after use.
std::vector<std::uint8_t> CreateDetachedSbpsFrame(const sbps::Frame& frame, const ServerSessionRegistry* session_registry,
                                                  const HostedEngineState& engine_state) {
  namespace cw = scratchbird::parser::ipc::create_detached;
  const bool plan = frame.header.message_type == cw::kPlanNamesRequest;
  const auto response_type = plan ? cw::kPlanNamesResult : cw::kCreateResult;
  const auto response_schema = plan ? cw::kSchemaPlanNamesResultV1 : cw::kSchemaCreateResultV1;
  const auto refuse = [&](std::string code, std::string detail) {
    return ErrorFrame({sbps::IpcDiagnostic(std::move(code), "parser_server_ipc.create_detached", "The database create was refused.",
                                           {{"detail", std::move(detail)}})},
                      frame.header.request_uuid, frame.header.sequence_number, response_type);
  };
  const auto expected_schema = plan ? cw::kSchemaPlanNamesRequestV1 : cw::kSchemaCreateRequestV1;
  if (frame.header.payload_schema_id != expected_schema) return refuse("PARSER_SERVER_IPC.SCHEMA_MISMATCH", "create_detached_schema");
  if (!PsNameSessionBound(session_registry, frame.header.session_uuid)) return refuse("PARSER_SERVER_IPC.SESSION_REQUIRED", "session_required");
  const scratchbird::core::platform::Uuid session_uuid{frame.header.session_uuid};
  const auto session = session_registry->sessions_by_uuid.find(session_uuid);
  if (session == session_registry->sessions_by_uuid.end() || sbps::IsZeroUuid(frame.header.connection_uuid) ||
      frame.header.connection_uuid != session->second.connection_uuid)
    return refuse("PARSER_SERVER_IPC.ROUTE_ASSOCIATION_MISMATCH", "exact_connection_and_session_binding_required");
  cw::Request wire;
  if (!cw::DecodeRequest(frame.payload, &wire)) return refuse("PARSER_SERVER_IPC.CREATE_DETACHED_INVALID", "malformed_create_request");
  const auto scrub = [&] { std::fill(wire.bootstrap_credential_fingerprint.begin(), wire.bootstrap_credential_fingerprint.end(), '\0'); };
  if (wire.target_path.empty() || !std::filesystem::path(wire.target_path).is_absolute()) {
    scrub();
    return refuse("DATABASE.CREATE_TARGET_NOT_ABSOLUTE", "create_target_must_be_an_absolute_path_on_the_wire");
  }
  DetachedCreateDatabaseRequest spec;
  spec.target_path = wire.target_path;
  spec.database_name = wire.database_name;
  spec.database_language = scratchbird::core::platform::Uuid{wire.database_language};
  spec.page_size_bytes = wire.page_size_bytes;
  spec.total_pages = wire.total_pages;
  spec.bootstrap_principal_name = wire.bootstrap_principal_name;
  spec.bootstrap_credential_fingerprint = wire.bootstrap_credential_fingerprint;
  spec.internal_service_principal_name = wire.internal_service_principal_name;
  scrub();
  const auto engine_refusal = [&](const engine_api::EngineApiResult& r) {
    const auto& d = r.diagnostics.empty() ? engine_api::EngineApiDiagnostic{} : r.diagnostics.front();
    return refuse(d.code.empty() ? std::string("DATABASE.CREATE_FAILED") : d.code, d.detail);
  };
  std::vector<std::uint8_t> out;
  if (plan) {
    const auto planned = PlanCreateNamesForEmbedded(session_registry, session_uuid, spec);
    if (!planned.ok) {
      out = engine_refusal(planned);
    } else {
      std::vector<cw::PlannedName> names;
      for (const auto& e : planned.names) {
        cw::PlannedName n;
        n.object = e.object_uuid.bytes;
        n.scope = e.scope_uuid.bytes;
        n.language = e.language_uuid.bytes;
        n.object_kind = e.object_kind;
        n.name = e.name;
        n.was_quoted = e.was_quoted;
        n.quote_style = e.quote_style;
        n.name_class = e.name_class;
        n.origin = static_cast<std::uint8_t>(e.origin);
        names.push_back(std::move(n));
      }
      out = PsNameResponseFrame(frame, response_type, response_schema, cw::EncodePlannedNames(names));
    }
  } else {
    const auto made = CreateDatabaseDetachedForEmbedded(session_registry, session_uuid, spec, &engine_state);
    if (!made.engine.ok) {
      out = engine_refusal(made.engine);
    } else {
      cw::CreateResult result;
      result.database_uuid = made.database_uuid;
      result.path = made.path;
      out = PsNameResponseFrame(frame, response_type, response_schema, cw::EncodeCreateResult(result));
    }
  }
  std::fill(spec.bootstrap_credential_fingerprint.begin(), spec.bootstrap_credential_fingerprint.end(), '\0');
  return out;
}

std::vector<SessionOperationResult> HandleUnexpectedParserChannelClose(
    ServerSessionRegistry* session_registry,
    const std::array<std::uint8_t, 16>& server_channel_uuid) {
  std::vector<SessionOperationResult> results;
  if (session_registry == nullptr || sbps::IsZeroUuid(server_channel_uuid)) {
    return results;
  }

  struct OwnedSessionBinding {
    std::array<std::uint8_t, 16> session_uuid{};
    std::array<std::uint8_t, 16> connection_uuid{};
  };
  std::vector<OwnedSessionBinding> owned_sessions;
  for (const auto& [_, session] : session_registry->sessions_by_uuid) {
    if (session.server_channel_uuid == server_channel_uuid) {
      owned_sessions.push_back(
          {session.session_uuid, session.connection_uuid});
    }
  }
  std::sort(owned_sessions.begin(),
            owned_sessions.end(),
            [](const OwnedSessionBinding& left,
               const OwnedSessionBinding& right) {
              return left.session_uuid < right.session_uuid;
            });

  for (const auto& owned : owned_sessions) {
    sbps::Frame trusted_disconnect;
    trusted_disconnect.header.message_type =
        static_cast<std::uint16_t>(sbps::MessageType::kDisconnectNotice);
    trusted_disconnect.header.request_uuid = sbps::MakeUuidV7Bytes();
    trusted_disconnect.header.connection_uuid = owned.connection_uuid;
    trusted_disconnect.header.session_uuid = owned.session_uuid;
    trusted_disconnect.payload.insert(trusted_disconnect.payload.end(),
                                      owned.session_uuid.begin(),
                                      owned.session_uuid.end());
    PutString(&trusted_disconnect.payload,
              "physical_parser_channel_lost");
    results.push_back(
        HandleDisconnectNotice(session_registry, trusted_disconnect));
  }

  // A dead physical channel can no longer own a reusable connection binding.
  // Unknown transaction outcomes remain in their quarantined session record;
  // removing transport ownership does not resolve or discard MGA finality.
  for (auto it =
           session_registry->physical_channel_by_connection_uuid.begin();
       it != session_registry->physical_channel_by_connection_uuid.end();) {
    if (it->second == server_channel_uuid) {
      session_registry->negotiated_capabilities_by_connection_uuid.erase(
          it->first);
      session_registry->admitted_parser_identity_by_connection_uuid.erase(
          it->first);
      it = session_registry->physical_channel_by_connection_uuid.erase(it);
    } else {
      ++it;
    }
  }
  return results;
}

bool ParserChannelHelloMayBeAdmittedForTest(
    bool hello_already_admitted,
    bool capability_bitmap_unchanged,
    bool hello_identity_unchanged,
    bool connection_authenticated) {
  return !hello_already_admitted ||
         (!connection_authenticated && capability_bitmap_unchanged &&
          hello_identity_unchanged);
}

// Native threads and ALL of their referenced state belong to the externally
// retained owner, never an endpoint stack frame. In particular an unsuccessful
// join can return to an embedded caller without destroying joinable threads.
struct ServerIpcClientCohort {
  ServerIpcClientCohort(const ServerBootstrapConfig& config,
                       const ServerLifecycleArtifacts& artifacts)
      : config(config), artifacts(artifacts) {}
  ServerBootstrapConfig config;
  ServerLifecycleArtifacts artifacts;
  ParserPackageRegistry parser_registry;
  ParserEventNotificationRouter event_router;
  ServerMaintenanceCoordinator maintenance;
  ServerObservabilityState observability;
  FairClientDispatchGate dispatch_gate;
  std::atomic<bool> failure_selected{false};
  std::exception_ptr failure;
  std::vector<std::thread> threads;

  void RecordFailure() noexcept {
    // One writer, observed only after ALL actual joins. The exchange is not
    // publication of exception_ptr; thread completion supplies that edge.
    if (!failure_selected.exchange(true, std::memory_order_relaxed))
      failure = std::current_exception();
    RequestParserServerStop();
  }
  void Join() {
    for (auto& thread : threads)
      if (thread.joinable()) thread.join();
  }
};

ServerIpcEndpointOwner::ServerIpcEndpointOwner(const HostedEngineState& state)
    : engine_state(state) {}
ServerIpcEndpointOwner::~ServerIpcEndpointOwner() = default;

ServerIpcDrainResult DrainServerIpcEndpoint(ServerIpcEndpointOwner& owner) {
  ServerIpcDrainResult result;
  if (owner.endpoint_active) return result;
  const auto retain_failure = [&] {
    if (!owner.first_failure) owner.first_failure = std::current_exception();
  };
  try {
    owner.agents.BeginDrain();
    if (owner.clients) {
      RequestParserServerStop();
      owner.clients->Join();
      if (owner.clients->failure && !owner.first_failure)
        owner.first_failure = owner.clients->failure;
    }
    result.clients_complete = true;
  } catch (...) {
    retain_failure();
    // No dependent session/service mutation or reclamation while a native
    // client handle is still pending, even if the OS thread may have exited.
    return result;
  }
  try {
    const auto stopped = StopManagedServerListeners(&owner.listeners, "graceful");
    result.listeners_complete = stopped.ok;
    result.diagnostics = stopped.diagnostics;
  } catch (...) { retain_failure(); }
  try {
    auto& registry = owner.sessions;
    for (auto it = registry.sessions_by_uuid.begin(); it != registry.sessions_by_uuid.end();) {
      const auto session = it++->second;
      sbps::Frame disconnect;
      disconnect.header.message_type = static_cast<std::uint16_t>(sbps::MessageType::kDisconnectNotice);
      disconnect.header.request_uuid = sbps::MakeUuidV7Bytes();
      disconnect.header.session_uuid = session.session_uuid;
      disconnect.header.connection_uuid = session.connection_uuid;
      disconnect.payload.insert(disconnect.payload.end(), session.session_uuid.begin(), session.session_uuid.end());
      PutString(&disconnect.payload, "server_shutdown");
      const auto detached = HandleDisconnectNotice(&registry, disconnect);
      result.diagnostics.insert(result.diagnostics.end(), detached.diagnostics.begin(), detached.diagnostics.end());
    }
    // Acquisition can fail before publishing a server session. Its native
    // owner still needs cleanup, but cannot stand in for MGA session recovery.
    for (auto it = registry.public_abi_sessions_by_session_uuid.begin();
         it != registry.public_abi_sessions_by_session_uuid.end();) {
      const auto identity = it++->first;
      if (!registry.sessions_by_uuid.contains(identity))
        (void)CloseServerPublicAbiSessionForSession(&registry, identity.bytes);
    }
    result.sessions_complete = registry.sessions_by_uuid.empty() &&
        registry.public_abi_sessions_by_session_uuid.empty() &&
        registry.statement_contexts_by_statement_uuid.empty();
    for (const auto& [_, cursor] : registry.cursors_by_uuid)
      result.sessions_complete = result.sessions_complete && !ServerCursorCleanupPending(&registry, cursor);
    for (const auto& [_, prepared] : registry.prepared_by_uuid)
      result.sessions_complete = result.sessions_complete && !prepared.prepared_metadata_binding;
  } catch (...) { retain_failure(); }
  // Quarantined sessions or an unfinished component retain their coordinator.
  // BeginDrain has already stopped new scheduled work; a retry can finish the
  // same ownership cohort without restarting or replacing its supervisor.
  if (result.clients_complete && result.listeners_complete && result.sessions_complete) {
    try {
      const auto stopped = owner.agents.Stop();
      result.agents_complete = stopped.ok();
      result.diagnostics.insert(result.diagnostics.end(), stopped.diagnostics.begin(), stopped.diagnostics.end());
    } catch (...) { retain_failure(); }
  }
  result.complete = result.clients_complete && result.agents_complete && result.listeners_complete && result.sessions_complete;
  return result;
}

static ServerIpcEndpointResult RunParserServerIpcEndpointImpl(const ServerBootstrapConfig& config,
                                                   const ServerLifecycleArtifacts& artifacts,
                                                   ServerIpcEndpointOwner& owner,
                                                   const ParserServerIpcLifecycleCallbacks& callbacks) {
  if (owner.entered) throw std::logic_error("IPC owner cannot be reused for endpoint startup");
  owner.entered = true;
  owner.endpoint_active = true;
  struct ActiveGuard {
    ServerIpcEndpointOwner& owner;
    ~ActiveGuard() { owner.endpoint_active = false; }
  } active_guard{owner};
  const auto& engine_state = owner.engine_state;
  ServerIpcEndpointResult result;
  if (!core::uuid::IsEngineIdentityUuid(artifacts.server_uuid)) {
    result.exit_code = 2;
    result.diagnostics.push_back(EndpointDiagnostic(
        "PARSER_SERVER_IPC.ENDPOINT_CREATE_FAILED",
        "The endpoint requires its owning server's retained native UUIDv7."));
    return result;
  }
#ifdef _WIN32
  if (!EnsureWinsockInitialized()) {
    result.exit_code = 2;
    result.diagnostics.push_back(EndpointDiagnostic(
        "PARSER_SERVER_IPC.TRANSPORT_UNAVAILABLE",
        "Winsock initialization failed for the SBPS endpoint.",
        {{"error", LastIpcSocketErrorString()}}));
    return result;
  }
#endif
  std::signal(SIGTERM, HandleStopSignal);
  std::signal(SIGINT, HandleStopSignal);

  std::error_code ec;
  std::filesystem::create_directories(config.sbps_endpoint.parent_path(), ec);
  if (ec) {
    result.exit_code = 2;
    result.diagnostics.push_back(EndpointDiagnostic(
        "PARSER_SERVER_IPC.ENDPOINT_CREATE_FAILED",
        "The SBPS endpoint directory could not be created.",
        {{"endpoint", config.sbps_endpoint.string()}}));
    return result;
  }

#ifdef _WIN32
  const auto endpoint = PlatformEndpointPath(config.sbps_endpoint);
  RemoveEndpointPath(endpoint);
#else
  struct stat existing {};
  if (::lstat(config.sbps_endpoint.c_str(), &existing) == 0) {
    if (S_ISSOCK(existing.st_mode)) {
      ::unlink(config.sbps_endpoint.c_str());
    } else {
      result.exit_code = 2;
      result.diagnostics.push_back(EndpointDiagnostic(
          "PARSER_SERVER_IPC.ENDPOINT_BUSY",
          "The SBPS endpoint path exists and is not a socket.",
          {{"endpoint", config.sbps_endpoint.string()}}));
      return result;
    }
  }
  const auto endpoint = PlatformEndpointPath(config.sbps_endpoint);
#endif

  // OLD: the SBPS endpoint was created, bound and listening BEFORE the coordinator (L5) started. NEW (SU-1 S6, owner 2026-12-12 startup order): the
  // coordinator starts first and returns only after L5 decided the write gates (after PAMA's first reconciliation); the endpoint (bind, listen,
  // service_ready) comes after, so no client can reach the database before the gate. Every endpoint refusal below now stops the agents.
  auto& agent_runtime = owner.agents;
  const auto stop_agents = [&] {
    const auto stopped = agent_runtime.Stop();
    result.diagnostics.insert(result.diagnostics.end(), stopped.diagnostics.begin(),
                              stopped.diagnostics.end());
    return stopped.ok();
  };
  if (!agent_runtime.StartCoordinator(config, engine_state, &result.diagnostics, RequestParserServerStop)) {
    TraceServerStartupPhase(config,"agent_runtime","refused");
    RequestParserServerStop();
    result.exit_code = 2;
    return result;
  }
  TraceServerStartupPhase(config,"agent_runtime","accepted");
  const IpcSocketHandle server_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  OwnedListeningEndpoint server_endpoint(server_fd, endpoint);
  if (server_fd == kInvalidIpcSocket) {
    result.exit_code = 2;
    stop_agents();
    result.diagnostics.push_back(EndpointDiagnostic(
        "PARSER_SERVER_IPC.ENDPOINT_CREATE_FAILED",
        "The SBPS socket could not be created.",
        {{"error", LastIpcSocketErrorString()}}));
    return result;
  }

  sockaddr_un addr {};
  addr.sun_family = AF_UNIX;
  if (endpoint.size() >= sizeof(addr.sun_path)) {
    server_endpoint.Reset();
    result.exit_code = 2;
    stop_agents();
    result.diagnostics.push_back(EndpointDiagnostic(
        "PARSER_SERVER_IPC.ENDPOINT_NAME_INVALID",
        "The SBPS endpoint path is too long for AF_UNIX.",
        {{"endpoint", endpoint}}));
    return result;
  }
  std::strncpy(addr.sun_path, endpoint.c_str(), sizeof(addr.sun_path) - 1);
  if (::bind(server_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    server_endpoint.Reset();
    result.exit_code = 2;
    stop_agents();
    result.diagnostics.push_back(EndpointDiagnostic(
        "PARSER_SERVER_IPC.ENDPOINT_BIND_FAILED",
        "The SBPS endpoint could not be bound.",
        {{"endpoint", endpoint}, {"error", LastIpcSocketErrorString()}}));
    return result;
  }
  server_endpoint.Bound();
#ifndef _WIN32
  ::chmod(endpoint.c_str(), 0600);
#endif
  if (::listen(server_fd, 16) != 0) {
    server_endpoint.Reset();
    result.exit_code = 2;
    stop_agents();
    result.diagnostics.push_back(EndpointDiagnostic(
        "PARSER_SERVER_IPC.ENDPOINT_LISTEN_FAILED",
        "The SBPS endpoint could not listen.",
        {{"endpoint", endpoint}, {"error", LastIpcSocketErrorString()}}));
    return result;
  }
  if (!WriteEndpointDescriptor(config, engine_state, artifacts, &result.diagnostics)) {
    server_endpoint.Reset();
    result.exit_code = 2;
    stop_agents();
    return result;
  }
  TraceServerStartupPhase(config,"ipc_endpoint","listening");
  owner.clients = std::make_unique<ServerIpcClientCohort>(config, artifacts);
  auto& cohort = *owner.clients;
  cohort.parser_registry = LoadParserPackageRegistry(config);
  const auto& parser_registry = cohort.parser_registry;
  auto& listener_orchestrator = owner.listeners;
  // SEARCH_KEY: SERVER_COORDINATOR_OWNS_MANAGED_LISTENER_START
  // The coordinator owns this startup step; the endpoint no longer builds and
  // starts listeners itself. Refusal handling below is unchanged, and the stop
  // paths stay here because the drain already retires listeners after clients
  // and before sessions.
  const auto listener_start =
      agent_runtime.StartManagedListeners(config, artifacts, &listener_orchestrator);
  if (!listener_start.ok) {
    RequestParserServerStop();
    result.exit_code = 2;
    result.diagnostics = listener_start.diagnostics;
    const auto stopped = StopManagedServerListeners(&listener_orchestrator, "graceful");
    result.diagnostics.insert(result.diagnostics.end(), stopped.diagnostics.begin(), stopped.diagnostics.end());
    stop_agents();
    server_endpoint.Reset();
    return result;
  }
  const auto daemon_lifecycle =
      EvaluateServerDaemonLifecycle(config, artifacts, engine_state);
  if (!daemon_lifecycle.diagnostics.empty()) {
    RequestParserServerStop();
    result.exit_code = 2;
    result.diagnostics = daemon_lifecycle.diagnostics;
    stop_agents();
    server_endpoint.Reset();
    const auto stopped = StopManagedServerListeners(&listener_orchestrator, "graceful");
    result.diagnostics.insert(result.diagnostics.end(), stopped.diagnostics.begin(), stopped.diagnostics.end());
    return result;
  }
  cohort.maintenance = BuildMaintenanceCoordinator(config, artifacts);
  cohort.observability =
      InitializeServerObservability(config, artifacts, engine_state, parser_registry, listener_orchestrator);
  auto& observability = cohort.observability;

  try {
  // Readiness publication is part of this owned cohort's lifetime. A callback
  // failure must stop agents and listeners even before the first client exists;
  // the common cleanup path retains this first fault if stopping also fails.
  WriteServingState(config, artifacts, daemon_lifecycle);
  TraceServerStartupPhase(config,"service_ready","published");
  if (!ParserServerStopRequested() && callbacks.on_ready) {
    callbacks.on_ready();
  }
  while (!ParserServerStopRequested()) {
#ifdef _WIN32
    fd_set read_set;
    FD_ZERO(&read_set);
    FD_SET(server_fd, &read_set);
    timeval timeout{};
    timeout.tv_sec = 0;
    timeout.tv_usec = 100000;
    const int poll_rc = ::select(0, &read_set, nullptr, nullptr, &timeout);
    if (poll_rc < 0) {
      if (IpcSocketInterrupted()) continue;
      result.exit_code = 2;
      result.diagnostics.push_back(EndpointDiagnostic(
          "PARSER_SERVER_IPC.ACCEPT_FAILED",
          "The SBPS endpoint polling operation failed.",
          {{"error", LastIpcSocketErrorString()}}));
      break;
    }
    if (poll_rc == 0 || !FD_ISSET(server_fd, &read_set)) {
      continue;
    }
#else
    pollfd listener {};
    listener.fd = server_fd;
    listener.events = POLLIN;
    const int poll_rc = ::poll(&listener, 1, 100);
    if (poll_rc < 0) {
      if (errno == EINTR) continue;
      result.exit_code = 2;
      result.diagnostics.push_back(EndpointDiagnostic(
          "PARSER_SERVER_IPC.ACCEPT_FAILED",
          "The SBPS endpoint polling operation failed.",
          {{"error", LastIpcSocketErrorString()}}));
      break;
    }
    if (poll_rc == 0) {
      continue;
    }
    if ((listener.revents & (POLLERR | POLLNVAL)) != 0) {
      result.exit_code = 2;
      result.diagnostics.push_back(EndpointDiagnostic(
          "PARSER_SERVER_IPC.ACCEPT_FAILED",
          "The SBPS endpoint listener socket entered a failed polling state.",
          {{"poll_revents", std::to_string(listener.revents)}}));
      break;
    }
    if ((listener.revents & POLLIN) == 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      continue;
    }
#endif
    const IpcSocketHandle client_fd = ::accept(server_fd, nullptr, nullptr);
    if (client_fd == kInvalidIpcSocket) {
      if (IpcSocketInterrupted()) continue;
      result.exit_code = 2;
      result.diagnostics.push_back(EndpointDiagnostic(
          "PARSER_SERVER_IPC.ACCEPT_FAILED",
          "The SBPS endpoint accept operation failed.",
          {{"error", LastIpcSocketErrorString()}}));
      break;
    }
    ipc_detail::OwnedSocket accepted(client_fd);
    if (!accepted.MakeNonblocking()) {
      throw std::system_error(
#ifdef _WIN32
          ::WSAGetLastError(), std::system_category(),
#else
          errno, std::generic_category(),
#endif
          "SBPS accepted socket nonblocking setup failed");
    }
    cohort.threads.emplace_back([client = std::move(accepted), &owner,
                                  retained = &cohort]() mutable {
      const auto& config = retained->config;
      const auto& artifacts = retained->artifacts;
      const auto& engine_state = owner.engine_state;
      auto& session_registry = owner.sessions;
      const auto& parser_registry = retained->parser_registry;
      auto& event_router = retained->event_router;
      auto& listener_orchestrator = owner.listeners;
      auto& maintenance_coordinator = retained->maintenance;
      auto& agent_runtime = owner.agents;
      auto& observability = retained->observability;
      auto& client_dispatch_gate = retained->dispatch_gate;
      const auto client_fd = client.get();
      bool release_heap_after_close = false;
      ClientNegotiationState negotiation_state;
      try {
      while (!ParserServerStopRequested()) {
        if (!ClientSocketReady(client_fd)) {
          continue;
        }
        bool keep_open = false;
        {
          std::lock_guard<FairClientDispatchGate> dispatch_guard(
              client_dispatch_gate);
          if (ParserServerStopRequested()) break;
          keep_open = HandleClientFrame(client_fd,
                                        config,
                                        artifacts,
                                        engine_state,
                                        &session_registry,
                                        parser_registry,
                                        &event_router,
                                        &listener_orchestrator,
                                        &maintenance_coordinator,
                                        &agent_runtime,
                                        &observability,
                                        &negotiation_state,
                                        &release_heap_after_close);
          if (maintenance_coordinator.shutdown_requested) {
            RequestParserServerStop();
          }
        }
        if (!keep_open) {
          break;
        }
      }
      } catch (...) {
        retained->RecordFailure();
      }
      try {
      {
        std::lock_guard<FairClientDispatchGate> dispatch_guard(
            client_dispatch_gate);
        const auto channel_cleanup = HandleUnexpectedParserChannelClose(
            &session_registry, negotiation_state.server_channel_uuid);
        if (!channel_cleanup.empty()) {
          release_heap_after_close = true;
          SetServerMetric(
              &observability,
              "sys.metrics.server.session.active",
              static_cast<std::uint64_t>(
                  session_registry.sessions_by_uuid.size()));
          RecordServerAuditEvent(
              &observability,
              "server.parser_channel_lost",
              "cleanup_attempted",
              "server-owned cleanup processed all sessions bound to a closed physical parser channel");
        }
      }
      client.Reset();
      if (release_heap_after_close) {
        std::lock_guard<FairClientDispatchGate> dispatch_guard(
            client_dispatch_gate);
        ReleaseIdleConnectionHeap(config, &observability);
      }
      } catch (...) {
        // The owning socket still closes on this thread. Failed session cleanup
        // cannot become a successful shutdown or erase an unknown MGA outcome.
        retained->RecordFailure();
      }
    });
  }
  } catch (...) {
    // Includes vector allocation and native launch failure with earlier clients.
    cohort.RecordFailure();
  }

  RequestParserServerStop();
  try {
    if (callbacks.on_stopping) callbacks.on_stopping();
  } catch (...) { cohort.RecordFailure(); }
  cohort.Join();
  const auto client_failure = cohort.failure;
  server_endpoint.Reset();
  owner.endpoint_active = false;
  const auto drain = DrainServerIpcEndpoint(owner);
  if (!drain.diagnostics.empty()) {
    result.diagnostics.insert(result.diagnostics.end(),
                              drain.diagnostics.begin(),
                              drain.diagnostics.end());
  }
  // SEARCH_KEY: SERVER_IPC_DURABLE_STOP_FAILURE_PROPAGATION
  const bool cleanup_ok = drain.complete && !client_failure && !owner.first_failure;
  RecordServerAuditEvent(&observability, "server.shutdown",
                        cleanup_ok ? "completed" : "failed",
                        cleanup_ok ? "parser-server IPC endpoint stopped"
                                   : "parser-server IPC endpoint stopped with incomplete cleanup");
  RecordServerLog(&observability,
                 {"server.shutdown", cleanup_ok ? "info" : "error", "sb_server", {},
                  cleanup_ok ? "parser-server IPC endpoint stopped"
                             : "parser-server IPC endpoint stopped with incomplete cleanup",
                  "clean"});
  const auto flush = FlushServerObservability(&observability, "server_shutdown");
  if (!flush.flushed) {
    result.diagnostics.push_back(EndpointDiagnostic(
        flush.diagnostic_code.empty() ? "OPS.EVIDENCE.FLUSH_FAILED" : flush.diagnostic_code,
        "Server observability evidence did not flush cleanly during shutdown."));
  }
  if (cleanup_ok && flush.flushed) {
    const auto stopped = WriteStoppedLifecycleArtifacts(config, artifacts);
    if (!stopped.diagnostics.empty()) {
      result.diagnostics.insert(result.diagnostics.end(),
                                stopped.diagnostics.begin(),
                                stopped.diagnostics.end());
    }
  } else {
    const auto failed = WriteFailedLifecycleArtifacts(config, artifacts);
    result.diagnostics.insert(result.diagnostics.end(),
                              failed.diagnostics.begin(), failed.diagnostics.end());
  }
  const bool diagnostic_failure = std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
      [](const auto& diagnostic) { return diagnostic.severity == ServerDiagnosticSeverity::kError; });
  result.exit_code = cleanup_ok && !diagnostic_failure && result.exit_code == 0 ? 0 : 2;
  if (client_failure) {
    if (!owner.first_failure) owner.first_failure = client_failure;
    std::rethrow_exception(client_failure);
  }
  return result;
}

ServerIpcEndpointResult RunParserServerIpcEndpoint(
    const ServerBootstrapConfig& config, const ServerLifecycleArtifacts& artifacts,
    ServerIpcEndpointOwner& owner, const ParserServerIpcLifecycleCallbacks& callbacks) {
  try {
    return RunParserServerIpcEndpointImpl(config, artifacts, owner, callbacks);
  } catch (...) {
    if (!owner.first_failure) owner.first_failure = std::current_exception();
    RequestParserServerStop();
    throw;
  }
}

}  // namespace scratchbird::server
