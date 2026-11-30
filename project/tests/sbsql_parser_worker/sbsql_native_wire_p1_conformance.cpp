// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

#include "wire/sbsql_test_wire.hpp"
#include "wire/public_result_packet.hpp"
#include "embedded/embedded_engine_client.hpp"
#include "database_lifecycle.hpp"
#include "parser_server_client.hpp"
#include "datatype_wire_metadata.hpp"
#include "sbps.hpp"
#include "uuid.hpp"

#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

constexpr std::size_t kHeaderSize = 40;
constexpr std::uint8_t kStartup = 0x01;
constexpr std::uint8_t kAuthResponse = 0x02;
constexpr std::uint8_t kQuery = 0x03;
constexpr std::uint8_t kParse = 0x04;
constexpr std::uint8_t kBind = 0x05;
constexpr std::uint8_t kPing = 0x1b;
constexpr std::uint8_t kResetSession = 0x21;
constexpr std::uint8_t kAuthRequest = 0x40;
constexpr std::uint8_t kAuthOk = 0x41;
constexpr std::uint8_t kReady = 0x43;
constexpr std::uint8_t kCommandComplete = 0x46;
constexpr std::uint8_t kError = 0x48;
constexpr std::uint8_t kParseComplete = 0x4a;
constexpr std::uint8_t kBindComplete = 0x4b;
constexpr std::uint8_t kPong = 0x5d;
constexpr std::uint8_t kExtension = 0x81;
constexpr std::uint8_t kFrameFlagCompressed = 1u << 0;
constexpr std::uint8_t kFrameFlagPartial = 1u << 1;
constexpr std::uint8_t kFrameFlagFinal = 1u << 2;
constexpr std::uint16_t kVersionP1Current = 0x0101;
constexpr std::uint64_t kFeatureStreaming = 1ull << 1u;
constexpr std::uint64_t kFeatureSblr = 1ull << 2u;
constexpr std::uint64_t kFeatureArrayBind = 1ull << 16u;
constexpr std::uint32_t kQueryFlagScriptIngest = 0x80;
constexpr std::uint32_t kQueryFlagScriptSizeHint = 0x100;
constexpr std::uint32_t kQueryScriptMetadataMagic = 0x53514253u;
constexpr std::uint16_t kQueryScriptMetadataVersion = 1;
constexpr std::uint32_t kOidInt8 = 20;
constexpr std::uint32_t kOidText = 25;

namespace datatypes = scratchbird::core::datatypes;
namespace database = scratchbird::storage::database;
namespace uuid = scratchbird::core::uuid;
using scratchbird::core::platform::UuidKind;

struct Frame {
  std::uint8_t type{0};
  std::vector<std::uint8_t> payload;
};

[[noreturn]] void Fail(const std::string& message) {
  std::cerr << message << '\n';
  std::exit(EXIT_FAILURE);
}

void Require(bool condition, const std::string& message) {
  if (!condition) Fail(message);
}

void PutU16(std::vector<std::uint8_t>* out, std::uint16_t value) {
  out->push_back(static_cast<std::uint8_t>(value & 0xffu));
  out->push_back(static_cast<std::uint8_t>((value >> 8u) & 0xffu));
}

void PutU32(std::vector<std::uint8_t>* out, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    out->push_back(static_cast<std::uint8_t>((value >> shift) & 0xffu));
  }
}

void PutU64(std::vector<std::uint8_t>* out, std::uint64_t value) {
  for (int shift = 0; shift < 64; shift += 8) {
    out->push_back(static_cast<std::uint8_t>((value >> shift) & 0xffu));
  }
}

void PutSbpsString(std::vector<std::uint8_t>* out,
                   std::string_view value) {
  Require(value.size() < 0xffffu,
          "test SBPS string exceeds the short-string fixture limit");
  PutU16(out, static_cast<std::uint16_t>(value.size()));
  out->insert(out->end(), value.begin(), value.end());
}

void PutSbpsTransactionSelector(std::vector<std::uint8_t>* out,
                                std::uint64_t local_transaction_id,
                                const std::array<std::uint8_t, 16>& transaction_uuid) {
  PutU64(out, local_transaction_id);
  out->insert(out->end(), transaction_uuid.begin(), transaction_uuid.end());
}

std::uint32_t ReadU32(const std::array<std::uint8_t, kHeaderSize>& bytes,
                      std::size_t offset) {
  return static_cast<std::uint32_t>(bytes[offset]) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 8u) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 16u) |
         (static_cast<std::uint32_t>(bytes[offset + 3]) << 24u);
}

void PutLpStr(std::vector<std::uint8_t>* out, std::string_view value) {
  PutU32(out, static_cast<std::uint32_t>(value.size()));
  out->insert(out->end(), value.begin(), value.end());
}

std::vector<std::uint8_t> EncodeFrame(std::uint8_t type,
                                      const std::vector<std::uint8_t>& payload,
                                      std::uint8_t flags = 0) {
  std::vector<std::uint8_t> out;
  out.reserve(kHeaderSize + payload.size());
  out.insert(out.end(), {'S', 'B', 'W', 'P', 1, 1, type, flags});
  PutU32(&out, static_cast<std::uint32_t>(payload.size()));
  PutU32(&out, 1);
  out.insert(out.end(), 16, 0);
  PutU64(&out, 0);
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

std::vector<std::uint8_t> StartupPayload(std::uint16_t min_version,
                                         std::uint16_t max_version,
                                         std::uint32_t connect_flags,
                                         std::uint64_t client_features,
                                         std::uint64_t required_features,
                                         std::uint64_t optional_features,
                                         bool required_extension = false) {
  std::vector<std::uint8_t> out;
  PutU16(&out, min_version);
  PutU16(&out, max_version);
  PutU32(&out, connect_flags);
  PutU64(&out, client_features);
  PutU64(&out, required_features);
  PutU64(&out, optional_features);
  out.insert(out.end(), 16, 0x11);
  out.insert(out.end(), 16, 0);
  out.insert(out.end(), 16, 0);
  PutU32(&out, 0);
  PutU32(&out, required_extension ? 1 : 0);
  if (required_extension) {
    PutLpStr(&out, "com.example.future");
    PutU16(&out, 1);
    PutU16(&out, 0);
    PutU16(&out, 0);
    PutU32(&out, 1);
  }
  return out;
}

bool WriteAll(int fd, const std::vector<std::uint8_t>& bytes) {
  std::size_t written = 0;
  while (written < bytes.size()) {
    const auto rc = ::write(fd, bytes.data() + written, bytes.size() - written);
    if (rc > 0) {
      written += static_cast<std::size_t>(rc);
      continue;
    }
    if (rc < 0 && errno == EINTR) continue;
    return false;
  }
  return true;
}

bool ReadExact(int fd, void* buffer, std::size_t size) {
  auto* out = static_cast<std::uint8_t*>(buffer);
  std::size_t read_total = 0;
  while (read_total < size) {
    pollfd pfd{fd, POLLIN, 0};
    const int ready = ::poll(&pfd, 1, 2000);
    if (ready <= 0 || (pfd.revents & POLLIN) == 0) return false;
    const auto rc = ::read(fd, out + read_total, size - read_total);
    if (rc > 0) {
      read_total += static_cast<std::size_t>(rc);
      continue;
    }
    if (rc < 0 && errno == EINTR) continue;
    return false;
  }
  return true;
}

Frame ReadFrame(int fd) {
  std::array<std::uint8_t, kHeaderSize> header{};
  Require(ReadExact(fd, header.data(), header.size()), "SBWP response header was not readable");
  Require(std::memcmp(header.data(), "SBWP", 4) == 0, "SBWP response magic mismatch");
  const auto length = ReadU32(header, 8);
  Frame frame;
  frame.type = header[6];
  frame.payload.assign(length, 0);
  if (length != 0) {
    Require(ReadExact(fd, frame.payload.data(), frame.payload.size()),
            "SBWP response payload was not readable");
  }
  return frame;
}

Frame ExchangeOne(const std::vector<std::uint8_t>& request) {
  int fds[2]{-1, -1};
  Require(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0, "socketpair failed");
  Require(WriteAll(fds[0], request), "SBWP request write failed");
  (void)::shutdown(fds[0], SHUT_WR);

  scratchbird::parser::sbsql::ParserConfig config;
  config.probe_mode = true;
  scratchbird::parser::sbsql::ParserMetrics metrics;
  scratchbird::parser::sbsql::SblrTemplateCache cache;
  scratchbird::parser::sbsql::SbsqlTestWireSession session(config, &metrics, &cache);

  std::thread worker([&session, server_fd = fds[1]]() {
    (void)session.ServeFd(server_fd);
    (void)::close(server_fd);
  });
  const Frame response = ReadFrame(fds[0]);
  worker.join();
  (void)::close(fds[0]);
  return response;
}

std::vector<Frame> ExchangeConversation(const std::vector<std::vector<std::uint8_t>>& requests) {
  int fds[2]{-1, -1};
  Require(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0, "socketpair failed");

  scratchbird::parser::sbsql::ParserConfig config;
  config.probe_mode = true;
  scratchbird::parser::sbsql::ParserMetrics metrics;
  scratchbird::parser::sbsql::SblrTemplateCache cache;
  scratchbird::parser::sbsql::SbsqlTestWireSession session(config, &metrics, &cache);

  std::thread worker([&session, server_fd = fds[1]]() {
    (void)session.ServeFd(server_fd);
    (void)::close(server_fd);
  });

  std::vector<Frame> responses;
  responses.reserve(requests.size());
  for (const auto& request : requests) {
    Require(WriteAll(fds[0], request), "SBWP request write failed");
    responses.push_back(ReadFrame(fds[0]));
  }
  (void)::shutdown(fds[0], SHUT_WR);
  worker.join();
  (void)::close(fds[0]);
  return responses;
}

std::string MakeTempDatabasePath() {
  static std::atomic<std::uint64_t> identity_time{1784200000000ULL};
  std::string tmpl = "/tmp/sb_p1_wire_array_bind.XXXXXX";
  std::vector<char> writable(tmpl.begin(), tmpl.end());
  writable.push_back('\0');
  char* made = ::mkdtemp(writable.data());
  Require(made != nullptr, "array-bind temp database directory was not created");
  const std::string path = std::string(made) + "/array_bind.sbdb";
  const auto database_uuid = uuid::GenerateEngineIdentityV7(
      UuidKind::database, identity_time.fetch_add(2));
  const auto filespace_uuid = uuid::GenerateEngineIdentityV7(
      UuidKind::filespace, identity_time.fetch_add(2));
  Require(database_uuid.ok() && filespace_uuid.ok(),
          "array-bind fixture identity generation failed");
  database::DatabaseCreateConfig create;
  create.path = path;
  create.database_uuid = database_uuid.value;
  create.filespace_uuid = filespace_uuid.value;
  create.page_size = 16384;
  create.creation_unix_epoch_millis = identity_time.fetch_add(2);
  create.allow_minimal_resource_bootstrap = true;
  create.require_resource_seed_pack = false;
  const auto created = database::CreateDatabaseFile(create);
  Require(created.ok() &&
              created.create_finality ==
                  database::DatabaseCreateFinalityClass::committed,
          "array-bind fixture database was not durably published");
  return path;
}

std::vector<Frame> ExchangeAuthenticatedQueryConversation(
    const std::vector<std::vector<std::uint8_t>>& query_frames,
    std::uint64_t client_features = 0,
    std::uint64_t required_features = 0) {
  int fds[2]{-1, -1};
  Require(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0, "socketpair failed");

  scratchbird::parser::sbsql::ParserConfig config;
  config.probe_mode = true;
  config.embedded_engine_direct = true;
  config.allow_uncredentialed_fixture_database = true;
  config.embedded_auth_bypass_sysarch = true;
  const std::filesystem::path fixture_database = MakeTempDatabasePath();
  config.embedded_database_path = fixture_database.string();
  scratchbird::parser::sbsql::ParserMetrics metrics;
  scratchbird::parser::sbsql::SblrTemplateCache cache;
  scratchbird::parser::sbsql::SbsqlTestWireSession session(config, &metrics, &cache);

  std::thread worker([&session, server_fd = fds[1]]() {
    (void)session.ServeFd(server_fd);
    (void)::close(server_fd);
  });

  std::vector<Frame> responses;
  Require(WriteAll(fds[0],
                   EncodeFrame(kStartup,
                               StartupPayload(kVersionP1Current,
                                              kVersionP1Current,
                                              0,
                                              client_features,
                                              required_features,
                                              0))),
          "SBWP script-ingest startup write failed");
  responses.push_back(ReadFrame(fds[0]));
  Require(responses.back().type == kAuthRequest, "script-ingest startup did not request auth");

  Require(WriteAll(fds[0], EncodeFrame(kAuthResponse, {})),
          "SBWP script-ingest auth response write failed");
  bool saw_auth_ok = false;
  for (;;) {
    Frame frame = ReadFrame(fds[0]);
    if (frame.type == kAuthOk) saw_auth_ok = true;
    if (frame.type == kError) {
      responses.push_back(std::move(frame));
      break;
    }
    if (frame.type == kReady) break;
  }
  Require(saw_auth_ok, "script-ingest embedded auth did not produce AuthOk");

  for (std::size_t i = 0; i < query_frames.size(); ++i) {
    Require(WriteAll(fds[0], query_frames[i]), "SBWP script-ingest query write failed");
    if (i + 1 < query_frames.size()) continue;
  }
  for (;;) {
    Frame frame = ReadFrame(fds[0]);
    responses.push_back(std::move(frame));
    if (responses.back().type == kReady || responses.back().type == kError) break;
  }
  (void)::shutdown(fds[0], SHUT_WR);
  worker.join();
  (void)::close(fds[0]);
  std::error_code cleanup_error;
  std::filesystem::remove_all(fixture_database.parent_path(), cleanup_error);
  return responses;
}

std::vector<Frame> ExchangeAuthenticatedQueryConversation(
    const std::vector<std::uint8_t>& query_frame,
    std::uint64_t client_features = 0,
    std::uint64_t required_features = 0) {
  return ExchangeAuthenticatedQueryConversation(
      std::vector<std::vector<std::uint8_t>>{query_frame},
      client_features,
      required_features);
}

std::vector<Frame> ExchangeAuthenticatedArrayBindConversation(
    const std::vector<std::vector<std::uint8_t>>& requests) {
  int fds[2]{-1, -1};
  Require(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0, "socketpair failed");

  scratchbird::parser::sbsql::ParserConfig config;
  config.probe_mode = true;
  config.embedded_engine_direct = true;
  config.allow_uncredentialed_fixture_database = true;
  config.embedded_auth_bypass_sysarch = true;
  const std::filesystem::path fixture_database = MakeTempDatabasePath();
  config.embedded_database_path = fixture_database.string();
  scratchbird::parser::sbsql::ParserMetrics metrics;
  scratchbird::parser::sbsql::SblrTemplateCache cache;
  scratchbird::parser::sbsql::SbsqlTestWireSession session(config, &metrics, &cache);

  std::thread worker([&session, server_fd = fds[1]]() {
    (void)session.ServeFd(server_fd);
    (void)::close(server_fd);
  });

  std::vector<Frame> responses;
  responses.reserve(4);
  Require(WriteAll(fds[0], requests[0]), "SBWP startup write failed");
  responses.push_back(ReadFrame(fds[0]));
  Require(responses.back().type == kAuthRequest, "array-bind startup did not request auth");

  Require(WriteAll(fds[0], EncodeFrame(kAuthResponse, {})), "SBWP auth response write failed");
  bool saw_auth_ok = false;
  for (;;) {
    Frame frame = ReadFrame(fds[0]);
    if (frame.type == kAuthOk) saw_auth_ok = true;
    if (frame.type == kError) {
      responses.push_back(std::move(frame));
      break;
    }
    if (frame.type == kReady) break;
  }
  Require(saw_auth_ok, "array-bind embedded auth did not produce AuthOk");

  for (std::size_t i = 1; i < requests.size(); ++i) {
    Require(WriteAll(fds[0], requests[i]), "SBWP authenticated request write failed");
    responses.push_back(ReadFrame(fds[0]));
  }
  (void)::shutdown(fds[0], SHUT_WR);
  worker.join();
  (void)::close(fds[0]);
  std::error_code cleanup_error;
  std::filesystem::remove_all(fixture_database.parent_path(), cleanup_error);
  return responses;
}

bool PayloadContains(const Frame& frame, std::string_view needle) {
  const std::string payload(reinterpret_cast<const char*>(frame.payload.data()),
                            frame.payload.size());
  return payload.find(needle) != std::string::npos;
}

std::vector<std::uint8_t> ParsePayload(std::string_view name,
                                       std::string_view sql,
                                       const std::vector<std::uint32_t>& param_types) {
  std::vector<std::uint8_t> out;
  PutLpStr(&out, name);
  PutLpStr(&out, sql);
  PutU16(&out, static_cast<std::uint16_t>(param_types.size()));
  PutU16(&out, 0);
  for (std::uint32_t type : param_types) {
    PutU32(&out, type);
  }
  return out;
}

datatypes::ParameterValueCell TextCell(std::uint32_t ordinal, std::string_view value) {
  datatypes::ParameterValueCell cell;
  cell.slot_ordinal = ordinal;
  cell.value_state = datatypes::WireValueState::value_present;
  cell.payload_encoding = datatypes::WirePayloadEncoding::utf8_text;
  cell.payload.assign(value.begin(), value.end());
  return cell;
}

std::vector<std::uint8_t> ArrayBindPayload() {
  datatypes::ParameterDataPacket packet;
  packet.bind_shape = datatypes::WireParameterBindShape::array_bind_rows;
  for (std::uint32_t ordinal : {1u, 2u}) {
    datatypes::ParameterBindingSlotDescriptor slot;
    slot.ordinal = ordinal;
    packet.slot_descriptors.push_back(slot);
  }
  datatypes::ParameterRowValueFrame first;
  first.row_ordinal = 1;
  first.values.push_back(TextCell(1, "1"));
  first.values.push_back(TextCell(2, "alice"));
  packet.row_value_frames.push_back(std::move(first));

  datatypes::ParameterRowValueFrame second;
  second.row_ordinal = 2;
  second.values.push_back(TextCell(1, "2"));
  second.values.push_back(TextCell(2, "bob"));
  packet.row_value_frames.push_back(std::move(second));

  auto encoded = datatypes::EncodeParameterDataPacket(packet);
  Require(encoded.ok, "array-bind parameter data packet did not encode");
  return std::move(encoded.bytes);
}

std::vector<std::uint8_t> QueryScriptPayload(std::string_view sql,
                                             std::uint32_t statement_count) {
  std::vector<std::uint8_t> out;
  PutU32(&out, kQueryFlagScriptIngest | kQueryFlagScriptSizeHint);
  PutU32(&out, 0);
  PutU32(&out, 0);
  out.insert(out.end(), sql.begin(), sql.end());
  out.push_back(0);
  PutU32(&out, kQueryScriptMetadataMagic);
  PutU16(&out, kQueryScriptMetadataVersion);
  PutU16(&out, kQueryFlagScriptIngest | kQueryFlagScriptSizeHint);
  PutU64(&out, static_cast<std::uint64_t>(sql.size()));
  PutU32(&out, statement_count);
  PutU32(&out, 1024u * 1024u);
  return out;
}

void ExpectError(const std::vector<std::uint8_t>& request,
                 std::string_view diagnostic_code) {
  const auto response = ExchangeOne(request);
  Require(response.type == kError, "SBWP request did not return Error");
  Require(PayloadContains(response, diagnostic_code),
          "SBWP Error did not include expected diagnostic " + std::string(diagnostic_code));
}

void CheckStartupNegotiationFailures() {
  for (const std::size_t length : {0u, 15u, 17u, 36u}) {
    auto startup = StartupPayload(kVersionP1Current, kVersionP1Current,
                                  0, 0, 0, 0);
    startup.resize(80);
    PutU32(&startup, 1);
    PutLpStr(&startup, "application_name");
    startup.push_back(0x04);
    startup.push_back(0);
    PutU32(&startup, static_cast<std::uint32_t>(length));
    startup.insert(startup.end(), length, 0x31);
    PutU32(&startup, 0);
    ExpectError(EncodeFrame(kStartup, startup),
                "NATIVE_WIRE.CONNECT_INVALID_PAYLOAD");
  }
  ExpectError(
      EncodeFrame(kStartup,
                  StartupPayload(0x0103, 0x0103, 0, 0, 0, 0)),  // OLD (until 2027-01-08): 0x0102, a window above the server's 1.1. NEW: the server's current version is 1.2 (0x0102; the Notice frame, bit 25), so the window above it is 1.3
      "SBWP.VERSION.NO_COMMON_VERSION");

  const std::uint64_t unknown_bit = 1ull << 40u;
  ExpectError(
      EncodeFrame(kStartup,
                  StartupPayload(kVersionP1Current,
                                 kVersionP1Current,
                                 0,
                                 unknown_bit,
                                 unknown_bit,
                                 0)),
      "SBWP.FEATURE.UNKNOWN_REQUIRED");

  ExpectError(
      EncodeFrame(kStartup,
                  StartupPayload(kVersionP1Current,
                                 kVersionP1Current,
                                 1u << 31u,
                                 0,
                                 0,
                                 0)),
      "NATIVE_WIRE.CONNECT_INVALID_PAYLOAD");

  ExpectError(
      EncodeFrame(kStartup,
                  StartupPayload(kVersionP1Current,
                                 kVersionP1Current,
                                 0,
                                 0,
                                 0,
                                 0,
                                 true)),
      "SBWP.EXTENSION.UNKNOWN_REQUIRED");
}

void CheckSblrFeatureNegotiates() {
  const auto response =
      ExchangeOne(EncodeFrame(kStartup,
                              StartupPayload(kVersionP1Current,
                                             kVersionP1Current,
                                             0,
                                             kFeatureSblr,
                                             kFeatureSblr,
                                             0)));
  Require(response.type == kAuthRequest,
          "SBWP startup with required SBLR feature did not reach authentication");
}

void CheckMultiplexRefusedBeforeAuthentication() {
  ExpectError(EncodeFrame(kStartup,
                         StartupPayload(kVersionP1Current, kVersionP1Current,
                                        1u << 4, 0, 0, 0)),
              "NATIVE_WIRE.CONNECT_INGRESS_DENIED");
  ExpectError(EncodeFrame(kStartup,
                         StartupPayload(kVersionP1Current, kVersionP1Current,
                                        (1u << 4) | 1u, 0, 0, 0)),
              "NATIVE_WIRE.CONNECT_INVALID_PAYLOAD");
}

void CheckAuthenticatedIdentityAndTransactionRefusal() {
  int fds[2]{-1, -1};
  Require(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0, "socketpair failed");
  scratchbird::parser::sbsql::ParserConfig config;
  config.probe_mode = true;
  config.embedded_engine_direct = true;
  config.allow_uncredentialed_fixture_database = true;
  config.embedded_auth_bypass_sysarch = true;
  const std::filesystem::path database_path = MakeTempDatabasePath();
  config.embedded_database_path = database_path.string();
  scratchbird::parser::sbsql::ParserMetrics metrics;
  scratchbird::parser::sbsql::SblrTemplateCache cache;
  scratchbird::parser::sbsql::SbsqlTestWireSession session(config, &metrics, &cache);
  std::thread worker([&]() {
    (void)session.ServeFd(fds[1]);
    (void)::close(fds[1]);
  });
  Require(WriteAll(fds[0], EncodeFrame(kStartup,
              StartupPayload(kVersionP1Current, kVersionP1Current, 0, 0, 0, 0))),
          "identity startup write failed");
  Require(ReadFrame(fds[0]).type == kAuthRequest, "missing auth request");
  Require(WriteAll(fds[0], EncodeFrame(kAuthResponse, {})), "auth write failed");
  Frame ready;
  do {
    ready = ReadFrame(fds[0]);
    Require(ready.type != kError, "identity attach failed");
  } while (ready.type != kReady);
  Require(ready.payload.size() >= 76, "P1 ready payload missing");
  bool transaction_uuid_present = false;
  for (std::size_t i = 32; i < 48; ++i) {
    transaction_uuid_present |= ready.payload[i] != 0;
  }
  Require(transaction_uuid_present, "live Ready returned zero transaction UUID");
  auto rejected_query = EncodeFrame(kQuery, {});
  // Choose a guaranteed different echo from this exact engine-issued Ready.
  for (std::size_t i = 0; i < 8; ++i) rejected_query[32 + i] = ready.payload[48 + i];
  rejected_query[39] ^= 0x80;
  Require(WriteAll(fds[0], rejected_query), "mismatched transaction write failed");
  const auto error = ReadFrame(fds[0]);
  Require(error.type == kError &&
              std::string(error.payload.begin(), error.payload.end()).find(
                  "SBWP.TRANSACTION_ID_MISMATCH") != std::string::npos,
          "mismatched transaction was not refused");
  const auto after = ReadFrame(fds[0]);
  Require(after.type == kReady && after.payload.size() >= 76 &&
              std::equal(ready.payload.begin(), ready.payload.begin() + 57,
                         after.payload.begin()),
          "rejected transaction changed the current identity or state");
  // If dispatch fell through, its extra response precedes Pong and fails this.
  Require(WriteAll(fds[0], EncodeFrame(kPing, {1, 2, 3, 4})), "ping write failed");
  Require(ReadFrame(fds[0]).type == kPong,
          "transaction refusal fell through and produced an execution response");
  (void)::shutdown(fds[0], SHUT_WR);
  worker.join();
  // Read session state only after joining its owner thread. The rejected Query
  // and Ping must not replace it; compare the wire bytes with engine authority,
  // not merely with a second wire response that could repeat the same mistake.
  const auto& engine_session_uuid = session.session().session_uuid.bytes;
  const auto& engine_transaction_uuid = session.session().transaction_uuid.bytes;
  Require(std::equal(engine_session_uuid.begin(), engine_session_uuid.end(),
                     ready.payload.begin()) &&
              std::equal(engine_transaction_uuid.begin(), engine_transaction_uuid.end(),
                         ready.payload.begin() + 32),
          "Ready identities differ from the exact engine-issued binary UUIDs");
  (void)::close(fds[0]);
  std::error_code ec;
  std::filesystem::remove_all(database_path.parent_path(), ec);
}

void CheckFrameFailClosedPaths() {
  ExpectError(EncodeFrame(kResetSession, {}), "SBWP.FEATURE.NOT_NEGOTIATED");
  ExpectError(EncodeFrame(kExtension, {}), "SBWP.FEATURE.NOT_NEGOTIATED");
  ExpectError(EncodeFrame(kPing, {1, 2, 3}, kFrameFlagCompressed),
              "SBWP.COMPRESSION.UNNEGOTIATED_FRAME");
  ExpectError(EncodeFrame(0x7f, {}), "NATIVE_WIRE.PROTOCOL_FATAL");
}

void CheckPingPongEcho() {
  const std::vector<std::uint8_t> payload{0x10, 0x20, 0x30, 0x40};
  const auto response = ExchangeOne(EncodeFrame(kPing, payload));
  Require(response.type == kPong, "SBWP Ping did not return Pong");
  Require(response.payload == payload, "SBWP Pong did not echo Ping payload");
}

void CheckSbpsUnknownCapabilityBits() {
  namespace sbps = scratchbird::server::sbps;

  const auto decoded = sbps::DecodeHelloRequest(sbps::EncodeHelloRequestForTest());
  Require(decoded.has_value(), "built-in SBPS hello did not decode");
  Require(!sbps::HasUnknownCapabilityBits(decoded->capability_bitmap),
          "built-in SBPS hello unexpectedly has unknown capability bits");
  Require(sbps::IsBuiltInTestHello(*decoded),
          "built-in SBPS hello was not accepted by the test profile gate");

  auto transaction_routing_v2 = *decoded;
  transaction_routing_v2.capability_bitmap[0] |=
      sbps::kCapabilityTransactionRoutingV2;
  Require(!sbps::HasUnknownCapabilityBits(
              transaction_routing_v2.capability_bitmap) &&
              sbps::IsBuiltInTestHello(transaction_routing_v2),
          "SBPS transaction-routing V2 capability was not recognized");

  auto unknown_low = *decoded;
  unknown_low.capability_bitmap[0] |= 0x10u;
  Require(sbps::HasUnknownCapabilityBits(unknown_low.capability_bitmap),
          "SBPS low-byte unknown capability bit was not detected");
  Require(!sbps::IsBuiltInTestHello(unknown_low),
          "SBPS hello with low-byte unknown capability bit was not refused");

  auto unknown_high = *decoded;
  unknown_high.capability_bitmap[7] = 0x80u;
  Require(sbps::HasUnknownCapabilityBits(unknown_high.capability_bitmap),
          "SBPS high-byte unknown capability bit was not detected");
  Require(!sbps::IsBuiltInTestHello(unknown_high),
          "SBPS hello with high-byte unknown capability bit was not refused");
}

void CheckEmbeddedClientNeverCreatesMissingDatabase() {
  std::string tmpl = "/tmp/sb_p1_embedded_no_create.XXXXXX";
  std::vector<char> writable(tmpl.begin(), tmpl.end());
  writable.push_back('\0');
  char* made = ::mkdtemp(writable.data());
  Require(made != nullptr, "embedded no-create fixture directory was not created");
  const std::string path = std::string(made) + "/must_not_be_created.sbdb";

  scratchbird::parser::sbsql::ParserConfig config;
  config.embedded_engine_direct = true;
  config.embedded_database_path = path;
  scratchbird::parser::sbsql::EmbeddedEngineClient client(config);
  scratchbird::parser::sbsql::AuthCredentialEnvelope credentials;
  credentials.provider_family = "local_password";
  credentials.principal = "fixture_user";
  credentials.requested_database = path;
  credentials.credential_evidence_present = true;
  credentials.credential_evidence = "not-a-valid-credential";
  scratchbird::parser::sbsql::SessionContext session;
  scratchbird::parser::sbsql::MessageVectorSet messages;
  Require(!client.AuthenticateAndAttach(credentials, &session, &messages),
          "embedded client unexpectedly opened a missing database");
  Require(!std::filesystem::exists(path),
          "embedded client connection attempt created a database file");
  bool saw_not_found = false;
  for (const auto& diagnostic : messages.diagnostics) {
    if (diagnostic.code == "SERVER.ENGINE_HOST.DATABASE_NOT_FOUND") {
      saw_not_found = true;
    }
  }
  Require(saw_not_found,
          "embedded missing database refusal did not retain the exact diagnostic");
  std::error_code cleanup_error;
  std::filesystem::remove_all(std::filesystem::path(made), cleanup_error);
}

std::vector<std::uint8_t> V2ExecuteResultFixture(
    std::string_view operation_id,
    std::uint8_t transaction_flags,
    std::uint8_t finality,
    std::uint8_t replacement_reason) {
  std::vector<std::uint8_t> payload;
  PutSbpsString(&payload, "accepted");
  const auto request_uuid = scratchbird::server::sbps::MakeUuidV7Bytes();
  const auto selected_uuid = scratchbird::server::sbps::MakeUuidV7Bytes();
  const auto replacement_uuid = scratchbird::server::sbps::MakeUuidV7Bytes();
  payload.insert(payload.end(), request_uuid.begin(), request_uuid.end());
  payload.insert(payload.end(), 16, 0);
  PutU64(&payload, 0);
  PutSbpsString(&payload, operation_id);
  PutSbpsString(&payload, "");
  PutSbpsString(&payload, "");
  payload.push_back(transaction_flags);
  payload.push_back(finality);
  payload.push_back(replacement_reason);
  if ((transaction_flags & (1u << 0)) != 0) {
    PutSbpsTransactionSelector(
        &payload, 41, selected_uuid);
  }
  if ((transaction_flags & (1u << 2)) != 0) {
    PutSbpsTransactionSelector(
        &payload, 41, selected_uuid);
  }
  if ((transaction_flags & (1u << 3)) != 0) {
    PutSbpsTransactionSelector(
        &payload, 42, replacement_uuid);
  }
  PutSbpsString(&payload, "typed_fixture");
  PutSbpsString(&payload, "");
  // Canonical execute results always carry the cursor-stream descriptor
  // trailer.  This transaction-only fixture has no cursor, so encode the
  // exact absent-descriptor marker rather than relying on the retired
  // trailer-less V2 shape.
  payload.push_back(0);
  return payload;
}

bool HasClientDiagnostic(
    const scratchbird::parser::ipc::MessageVectorSet& messages,
    std::string_view code) {
  for (const auto& diagnostic : messages.diagnostics) {
    if (diagnostic.code == code) return true;
  }
  return false;
}

void CheckTransactionRoutingV2OutcomeCodec() {
  namespace ipc = scratchbird::parser::ipc;
  constexpr std::uint8_t kSelected = 1u << 0;
  constexpr std::uint8_t kApplied = 1u << 1;
  constexpr std::uint8_t kFinalized = 1u << 2;
  constexpr std::uint8_t kReplacement = 1u << 3;
  constexpr std::uint8_t kCatalogInvalidation = 1u << 4;

  ipc::ServerExecutionResult decoded;
  ipc::MessageVectorSet messages;
  Require(ipc::DecodeExecuteResultPayloadV2ForTest(
              V2ExecuteResultFixture("transaction.commit",
                                     kSelected | kApplied | kFinalized |
                                         kCatalogInvalidation,
                                     1,
                                     0),
              &decoded,
              &messages),
          "coherent V2 known-applied commit outcome was rejected");
  Require(decoded.finality_state ==
                  ipc::ParserTransactionFinality::kKnownApplied &&
              decoded.catalog_invalidation_applied &&
              decoded.finalized_transaction_present &&
              !decoded.transaction_state_present,
          "coherent V2 outcome did not retain typed authority without a zero-snapshot legacy projection");

  const auto expect_invalid = [&](std::string_view label,
                                  std::vector<std::uint8_t> payload) {
    ipc::ServerExecutionResult rejected;
    ipc::MessageVectorSet rejected_messages;
    Require(!ipc::DecodeExecuteResultPayloadV2ForTest(
                payload, &rejected, &rejected_messages),
            std::string(label) + " contradictory V2 outcome was accepted");
    Require(HasClientDiagnostic(
                rejected_messages,
                "PARSER_SERVER_IPC.EXECUTE_RESULT_INVALID"),
            std::string(label) + " did not produce the invariant diagnostic");
  };
  expect_invalid("applied-bit mismatch",
                 V2ExecuteResultFixture(
                     "transaction.commit", kSelected | kFinalized, 1, 0));
  expect_invalid("known-applied missing finalized selector",
                 V2ExecuteResultFixture(
                     "transaction.commit", kSelected | kApplied, 1, 0));
  expect_invalid("catalog invalidation on rollback",
                 V2ExecuteResultFixture(
                     "transaction.rollback",
                     kSelected | kApplied | kFinalized |
                         kCatalogInvalidation,
                     1,
                     0));
  expect_invalid("replacement without reason",
                 V2ExecuteResultFixture(
                     "transaction.commit",
                     kSelected | kApplied | kFinalized | kReplacement,
                     1,
                     0));
  expect_invalid("unknown finality with finalized selector",
                 V2ExecuteResultFixture(
                     "transaction.rollback", kSelected | kFinalized, 3, 0));

  Require(!ipc::V2RequestMayRetryAfterWriteForTest(4009) &&
              !ipc::V2RequestMayRetryAfterWriteForTest(4011) &&
              !ipc::V2RequestMayRetryAfterWriteForTest(7005),
          "a transaction-routed V2 request remained replayable after write");
  Require(ipc::V2RequestMayRetryAfterWriteForTest(4001),
          "legacy V1 retry policy changed");
}

void CheckArrayBindPacketNegotiated() {
  const auto responses = ExchangeAuthenticatedArrayBindConversation({
      EncodeFrame(kStartup,
                  StartupPayload(kVersionP1Current,
                                 kVersionP1Current,
                                 0,
                                 kFeatureArrayBind,
                                 kFeatureArrayBind,
                                 0)),
      EncodeFrame(kParse,
                  ParsePayload("stmt_array",
                               "INSERT INTO users.public.array_bind_probe (id, name) VALUES (?, ?)",
                               {kOidInt8, kOidText})),
      EncodeFrame(kBind, ArrayBindPayload()),
  });
  Require(responses.size() == 3, "array-bind conversation response count mismatch");
  Require(responses[0].type == kAuthRequest, "array-bind startup did not negotiate P1");
  Require(responses[1].type == kParseComplete, "array-bind prepared parse failed");
  Require(responses[2].type == kBindComplete,
          "array-bind packet did not bind through the prepared rowset route");
}

void CheckScriptIngestQueryMetadata() {
  constexpr std::string_view script =
      "CREATE TABLE users.public.sbwp_script_ingest_probe (id BIGINT, name VARCHAR(32));"
      "INSERT INTO users.public.sbwp_script_ingest_probe (id, name) VALUES (1, 'alpha');"
      "INSERT INTO users.public.sbwp_script_ingest_probe (id, name) VALUES (2, 'bravo');"
      "INSERT INTO users.public.sbwp_script_ingest_probe (id, name) VALUES (3, 'charlie');";
  const auto responses = ExchangeAuthenticatedQueryConversation(
      EncodeFrame(kQuery, QueryScriptPayload(script, 4)));
  std::size_t command_completes = 0;
  bool saw_error = false;
  for (const auto& response : responses) {
    if (response.type == kCommandComplete) ++command_completes;
    if (response.type == kError) saw_error = true;
  }
  Require(saw_error,
          "embedded script-ingest bypassed the private statement-context route");
  Require(command_completes == 0,
          "script-ingest published completion before private-route refusal");
}

void CheckScriptIngestPartialQueryFrames() {
  constexpr std::string_view script =
      "CREATE TABLE users.public.sbwp_script_partial_probe (id BIGINT, name VARCHAR(32));"
      "INSERT INTO users.public.sbwp_script_partial_probe (id, name) VALUES (1, 'delta');"
      "INSERT INTO users.public.sbwp_script_partial_probe (id, name) VALUES (2, 'echo');"
      "INSERT INTO users.public.sbwp_script_partial_probe (id, name) VALUES (3, 'foxtrot');";
  const auto payload = QueryScriptPayload(script, 4);
  const std::size_t split = payload.size() / 2;
  std::vector<std::uint8_t> first(payload.begin(), payload.begin() + split);
  std::vector<std::uint8_t> second(payload.begin() + split, payload.end());
  const auto responses = ExchangeAuthenticatedQueryConversation(
      {EncodeFrame(kQuery, first, kFrameFlagPartial),
       EncodeFrame(kQuery, second, kFrameFlagFinal)},
      kFeatureStreaming,
      kFeatureStreaming);
  std::size_t command_completes = 0;
  bool saw_error = false;
  for (const auto& response : responses) {
    if (response.type == kCommandComplete) ++command_completes;
    if (response.type == kError) saw_error = true;
  }
  Require(saw_error,
          "partial embedded script-ingest bypassed private statement authority");
  Require(command_completes == 0,
          "partial script-ingest published completion before private-route refusal");
}

}  // namespace

namespace scratchbird::parser::sbsql {
bool PublicResultBatchSchemaMatchesForTest(std::string_view first, std::string_view next);
}

void CheckSignedPublicResultRows() {
  namespace packet = scratchbird::wire::public_result;
  const auto frame = [](packet::Kind kind, std::string bytes, std::string metadata) {
    std::string row, result;
    Require(packet::Encode(std::vector<packet::Field>{{"v", kind, std::move(bytes)}}, &row), "row encode failed");
    Require(packet::Encode(std::vector<packet::Field>{
        {"row[0]", packet::Kind::row, row},
        {"row_meta[0]", packet::Kind::text, std::move(metadata)}}, &result), "result encode failed");
    return result;
  };
  std::vector<std::uint32_t> types;
  std::vector<std::vector<std::optional<std::string>>> rows;
  const std::array<std::pair<std::string, std::string>, 4> values{{
      {std::string(8, '\0'), "0"}, {std::string(8, '\xff'), "-1"},
      {std::string("\0\0\0\0\0\0\0\x80", 8), "-9223372036854775808"},
      {std::string("\xff\xff\xff\xff\xff\xff\xff\x7f", 8), "9223372036854775807"}}};
  for (const auto& [bytes, expected] : values) {
    Require(scratchbird::parser::sbsql::DecodePublicResultRowsForTest(
        frame(packet::Kind::signed_integer, bytes, "v:int64:not_null"), &types, &rows) &&
        types == std::vector<std::uint32_t>{20} && rows.size() == 1 &&
        rows[0].size() == 1 && rows[0][0] == expected, "signed public result rendering failed");
  }
  Require(scratchbird::parser::sbsql::DecodePublicResultRowsForTest(
      frame(packet::Kind::text, "", "v:int64:null"), &types, &rows) &&
      types == std::vector<std::uint32_t>{20} && !rows[0][0], "all-NULL INT64 schema/value lost");
  const auto refuse = [&](packet::Kind kind, std::string bytes, std::string metadata) {
    const auto old_types = types;
    const auto old_rows = rows;
    Require(!scratchbird::parser::sbsql::DecodePublicResultRowsForTest(
        frame(kind, std::move(bytes), std::move(metadata)), &types, &rows) &&
        types == old_types && rows == old_rows, "conflicting INT64 result accepted or output changed");
  };
  refuse(packet::Kind::signed_integer, std::string(8, '\0'), "v:text:not_null");
  refuse(packet::Kind::signed_integer, std::string(8, '\0'), "v:int64:null");
  refuse(packet::Kind::text, "0", "v:int64:not_null");
  refuse(packet::Kind::text, "0", "v:int64:null");
  refuse(packet::Kind::bytes, "", "v:int64:null");
  Require(scratchbird::parser::sbsql::DecodePublicResultRowsForTest(
      frame(packet::Kind::signed_integer, std::string(8, '\xff'), "v:InT64:not_null"), &types, &rows) &&
      rows[0][0] == "-1", "mixed-case canonical INT64 label disagrees across adapters");
  const auto two_rows = [&](bool reverse) {
    std::vector<packet::Field> records;
    for (unsigned i = 0; i < 2; ++i) {
      const bool integer = (i == 0) != reverse;
      std::vector<packet::Field> part;
      Require(packet::Decode(frame(integer ? packet::Kind::signed_integer : packet::Kind::text,
          integer ? std::string(8, '\0') : "abc",
          integer ? "v:int64:not_null" : "v:text:not_null"), &part), "fixture decode failed");
      part[0].name = "row[" + std::to_string(i) + "]";
      part[1].name = "row_meta[" + std::to_string(i) + "]";
      records.insert(records.end(), part.begin(), part.end());
    }
    std::string payload;
    Require(packet::Encode(records, &payload), "two row fixture encode failed");
    Require(!scratchbird::parser::sbsql::DecodePublicResultRowsForTest(payload, &types, &rows),
            "cross-row signed/text type change accepted");
  };
  two_rows(false); two_rows(true);
  for (const std::int64_t number : {std::int64_t{INT32_MIN}, std::int64_t{-1}, std::int64_t{0}, std::int64_t{INT32_MAX}}) {
    std::string bytes;
    for (unsigned byte = 0; byte < 8; ++byte)
      bytes.push_back(static_cast<char>(static_cast<std::uint64_t>(number) >> (byte * 8)));
    Require(scratchbird::parser::sbsql::DecodePublicResultRowsForTest(
        frame(packet::Kind::signed_integer, bytes, "v:InT32:not_null"), &types, &rows) &&
        types == std::vector<std::uint32_t>{23} && rows[0][0] == std::to_string(number),
        "native INT32 packet width or sign extension differs from oracle");
  }
  for (const std::int64_t number : {std::int64_t{INT32_MIN} - 1, std::int64_t{INT32_MAX} + 1}) {
    std::string bytes;
    for (unsigned byte = 0; byte < 8; ++byte)
      bytes.push_back(static_cast<char>(static_cast<std::uint64_t>(number) >> (byte * 8)));
    refuse(packet::Kind::signed_integer, bytes, "v:int32:not_null");
  }
  refuse(packet::Kind::text, "0", "v:int32:not_null");
  refuse(packet::Kind::signed_integer, std::string(8, '\0'), "v:int32:null");
  const auto first32 = frame(packet::Kind::signed_integer, std::string(8, '\xff'), "v:int32:not_null");
  const auto null32 = frame(packet::Kind::text, "", "v:int32:null");
  const auto first64 = frame(packet::Kind::signed_integer, std::string(8, '\xff'), "v:int64:not_null");
  Require(scratchbird::parser::sbsql::PublicResultBatchSchemaMatchesForTest(first32, null32) &&
      scratchbird::parser::sbsql::PublicResultBatchSchemaMatchesForTest(null32, first32) &&
      !scratchbird::parser::sbsql::PublicResultBatchSchemaMatchesForTest(first32, first64) &&
      !scratchbird::parser::sbsql::PublicResultBatchSchemaMatchesForTest(first64, first32),
      "FETCH column width differs from its first published schema");
  {
    std::vector<packet::Field> records;
    Require(packet::Decode(first32, &records), "missing metadata fixture decode failed");
    std::string null_row;
    Require(packet::Encode(std::vector<packet::Field>{{"v", packet::Kind::text, ""}}, &null_row),
            "empty row fixture encode failed");
    records.push_back({"row[1]", packet::Kind::row, null_row});
    std::string payload;
    Require(packet::Encode(records, &payload) &&
        !scratchbird::parser::sbsql::DecodePublicResultRowsForTest(payload, &types, &rows),
        "empty integer row without NULL metadata was published");
    records.resize(1);
    Require(packet::Encode(records, &payload) &&
        !scratchbird::parser::sbsql::DecodePublicResultRowsForTest(payload, &types, &rows),
        "signed row without width metadata was published");
  }
  for (const char* first_type : {"int32", "int64"}) {
    for (bool null_first : {false, true}) for (bool conflict : {false, true}) {
      std::vector<packet::Field> records;
      for (unsigned row = 0; row < 2; ++row) {
        const bool null = row == 0 && null_first;
        const std::string type = row == 1 && conflict
            ? (std::string_view(first_type) == "int32" ? "int64" : "int32") : first_type;
        std::vector<packet::Field> part;
        Require(packet::Decode(frame(null ? packet::Kind::text : packet::Kind::signed_integer,
            null ? std::string{} : std::string(8, '\xff'), "v:" + type + (null ? ":null" : ":not_null")),
            &part), "width fixture decode failed");
        part[0].name = "row[" + std::to_string(row) + "]";
        part[1].name = "row_meta[" + std::to_string(row) + "]";
        records.insert(records.end(), part.begin(), part.end());
      }
      std::string payload;
      Require(packet::Encode(records, &payload), "width fixture encode failed");
      const auto saved_types = types;
      const auto saved_rows = rows;
      const bool ok = scratchbird::parser::sbsql::DecodePublicResultRowsForTest(payload, &types, &rows);
      Require(ok != conflict && (conflict ? types == saved_types && rows == saved_rows
          : types == std::vector<std::uint32_t>{std::string_view(first_type) == "int32" ? 23u : 20u} &&
              rows.size() == 2 && rows[1][0] == "-1" && (!null_first || !rows[0][0])),
          "cross-row native width changed or NULL-first width was lost");
    }
  }
  std::vector<packet::Field> duplicate_records;
  for (unsigned i = 0; i < 2; ++i) {
    std::string row;
    Require(packet::Encode(std::vector<packet::Field>{
        {"v", i == 0 ? packet::Kind::text : packet::Kind::signed_integer,
              i == 0 ? std::string{} : std::string(8, '\xff')},
        {"v", packet::Kind::text, "text"}}, &row), "duplicate fixture row failed");
    duplicate_records.push_back({"row[" + std::to_string(i) + "]", packet::Kind::row, row});
    duplicate_records.push_back({"row_meta[" + std::to_string(i) + "]", packet::Kind::text,
        i == 0 ? "v:int64:null;v:text:not_null" : "v:int64:not_null;v:text:not_null"});
  }
  std::string duplicate_payload;
  Require(packet::Encode(duplicate_records, &duplicate_payload) &&
      scratchbird::parser::sbsql::DecodePublicResultRowsForTest(duplicate_payload, &types, &rows) &&
      types == std::vector<std::uint32_t>({20, 25}) && rows.size() == 2 &&
      !rows[0][0] && rows[0][1] == "text" && rows[1][0] == "-1" && rows[1][1] == "text",
      "duplicate names or NULL-first INT64 schema lost");
  std::cout << "signed public result renderer conformance passed\n";
}

void CheckUnsignedPublicResultRows() {
  namespace packet=scratchbird::wire::public_result;
  namespace parser=scratchbird::parser::sbsql;
  const auto frame=[](packet::Kind kind,std::string bytes,std::string metadata) {
    std::string row,result;
    Require(packet::Encode(std::vector<packet::Field>{{"v",kind,std::move(bytes)}},&row),"UINT64 row encode failed");
    Require(packet::Encode(std::vector<packet::Field>{{"row[0]",packet::Kind::row,row},
        {"row_meta[0]",packet::Kind::text,std::move(metadata)}},&result),"UINT64 result encode failed");
    return result;
  };
  std::vector<std::uint32_t> types;
  std::vector<std::vector<std::optional<std::string>>> rows;
  for(const auto value:{std::uint64_t{0},std::uint64_t{1},std::uint64_t{1}<<63,UINT64_MAX}) {
    Require(parser::DecodePublicResultRowsForTest(frame(packet::Kind::unsigned_integer,
        packet::Unsigned(value),"v:uint64:not_null"),&types,&rows)&&
        types==std::vector<std::uint32_t>{1700}&&rows.size()==1&&rows[0].size()==1&&rows[0][0]==std::to_string(value),
        "UINT64 native bits were lost, sign-cast or narrowed at parser presentation");
  }
  const std::array<std::string,6> profiles{
      frame(packet::Kind::unsigned_integer,packet::Unsigned(UINT64_MAX),"v:uint64:not_null"),
      frame(packet::Kind::text,{},"v:UiNt64:null"),
      frame(packet::Kind::signed_integer,std::string(8,'\0'),"v:int64:not_null"),
      frame(packet::Kind::text,{},"v:int64:null"),
      frame(packet::Kind::text,"x","v:text:not_null"),
      frame(packet::Kind::real64,std::string(8,'\0'),"v:real64:not_null")};
  Require(parser::DecodePublicResultRowsForTest(profiles[1],&types,&rows)&&types==std::vector<std::uint32_t>{1700}&&
      rows.size()==1&&!rows[0][0],"all-NULL UINT64 exact metadata lost");
  const auto refuse=[&](std::string payload) {
    const auto prior_types=types;const auto prior_rows=rows;
    Require(!parser::DecodePublicResultRowsForTest(payload,&types,&rows)&&types==prior_types&&rows==prior_rows,
        "malformed UINT64 result published or modified prior caller outputs");
  };
  refuse(frame(packet::Kind::text,"18446744073709551615","v:uint64:not_null"));
  refuse(frame(packet::Kind::bytes,std::string(8,'\xff'),"v:uint64:not_null"));
  refuse(frame(packet::Kind::signed_integer,std::string(8,'\xff'),"v:uint64:not_null"));
  refuse(frame(packet::Kind::unsigned_integer,packet::Unsigned(1),"v:int64:not_null"));
  refuse(frame(packet::Kind::unsigned_integer,packet::Unsigned(1),"v:uint64:null"));
  refuse(frame(packet::Kind::text,"0","v:uint64:null"));
  for(unsigned first=0;first<profiles.size();++first)
    for(unsigned second=0;second<profiles.size();++second) {
      std::vector<packet::Field> fields,tail;
      Require(packet::Decode(profiles[first],&fields)&&packet::Decode(profiles[second],&tail),"UINT64 fixture decode failed");
      tail[0].name="row[1]";tail[1].name="row_meta[1]";fields.insert(fields.end(),tail.begin(),tail.end());
      std::string payload;Require(packet::Encode(fields,&payload),"UINT64 two-row encode failed");
      const bool same=(first<2&&second<2)||(first>=2&&first<4&&second>=2&&second<4)||first==second;
      Require(parser::DecodePublicResultRowsForTest(payload,&types,&rows)==same,"UINT64 cross-row/NULL-first type changed");
    }
  std::vector<packet::Field> missing;
  Require(packet::Decode(profiles[0],&missing),"UINT64 missing-metadata fixture decode failed");
  missing.pop_back();std::string payload;Require(packet::Encode(missing,&payload),"UINT64 missing-metadata encode failed");
  refuse(payload);
  Require(!parser::PublicResultBatchSchemaMatchesForTest(profiles[0],profiles[2])&&
      parser::PublicResultBatchSchemaMatchesForTest(profiles[0],profiles[1]),"UINT64 batch schema was narrowed or lost on NULL");
  std::cout<<"UINT64 public result renderer conformance passed\n";
}

void CheckReal64PublicResultRows() {
  namespace packet = scratchbird::wire::public_result;
  namespace parser = scratchbird::parser::sbsql;
  const auto frame = [](packet::Kind kind, std::string bytes, std::string metadata) {
    std::string row, result;
    Require(packet::Encode(std::vector<packet::Field>{{"v", kind, std::move(bytes)}}, &row), "REAL64 row encode failed");
    Require(packet::Encode(std::vector<packet::Field>{
        {"row[0]", packet::Kind::row, row},
        {"row_meta[0]", packet::Kind::text, std::move(metadata)}}, &result), "REAL64 result encode failed");
    return result;
  };
  std::vector<std::uint32_t> types;
  std::vector<std::vector<std::optional<std::string>>> rows;
  for (const auto number : {0.0, -0.0, 2.0, -1.25, std::numeric_limits<double>::max(),
                            std::numeric_limits<double>::min(), std::numeric_limits<double>::denorm_min()}) {
    const auto payload = frame(packet::Kind::real64, packet::Unsigned(std::bit_cast<std::uint64_t>(number)), "v:ReAl64:not_null");
    Require(parser::DecodePublicResultRowsForTest(payload, &types, &rows) &&
        types == std::vector<std::uint32_t>{701} && rows.size() == 1 && rows[0][0], "REAL64 result lost type/value");
    double restored = 0;
    const auto& text = *rows[0][0];
    const auto parsed = std::from_chars(text.data(), text.data()+text.size(), restored);
    Require(parsed.ec == std::errc{} && parsed.ptr == text.data()+text.size() &&
        std::bit_cast<std::uint64_t>(number) == std::bit_cast<std::uint64_t>(restored), "REAL64 parser rendering lost bits");
  }
  Require(parser::DecodePublicResultRowsForTest(frame(packet::Kind::text, {}, "v:real64:null"), &types, &rows) &&
      types == std::vector<std::uint32_t>{701} && !rows[0][0], "NULL REAL64 schema lost");
  const auto refuse = [&](std::string payload) {
    const auto old_types = types; const auto old_rows = rows;
    Require(!parser::DecodePublicResultRowsForTest(payload, &types, &rows) &&
        types == old_types && rows == old_rows, "invalid REAL64 result accepted or output changed");
  };
  for (const auto metadata : {"v:text:not_null", "v:int64:not_null", "v:real64:null", ""})
    refuse(frame(packet::Kind::real64, std::string(8, '\0'), metadata));
  refuse(frame(packet::Kind::text, "2", "v:real64:not_null"));
  refuse(frame(packet::Kind::text, "2", "v:real64:null"));
  refuse(frame(packet::Kind::signed_integer, std::string(8, '\0'), "v:real64:not_null"));
  const std::array<std::string, 5> profiles{
      frame(packet::Kind::real64, std::string(8, '\0'), "v:real64:not_null"),
      frame(packet::Kind::text, {}, "v:real64:null"),
      frame(packet::Kind::signed_integer, std::string(8, '\0'), "v:int64:not_null"),
      frame(packet::Kind::text, {}, "v:int64:null"),
      frame(packet::Kind::text, "x", "v:text:not_null")};
  for (unsigned first = 0; first < profiles.size(); ++first)
    for (unsigned second = 0; second < profiles.size(); ++second) {
      std::vector<packet::Field> fields, tail;
      Require(packet::Decode(profiles[first], &fields) && packet::Decode(profiles[second], &tail), "REAL64 fixture decode failed");
      tail[0].name = "row[1]"; tail[1].name = "row_meta[1]";
      fields.insert(fields.end(), tail.begin(), tail.end());
      std::string payload;
      Require(packet::Encode(fields, &payload), "REAL64 fixture encode failed");
      const bool same_type = (first < 2 && second < 2) || (first >= 2 && first < 4 && second >= 2 && second < 4) || (first == 4 && second == 4);
      Require(parser::DecodePublicResultRowsForTest(payload, &types, &rows) == same_type, "cross-row scalar schema conflict missed");
    }
  std::cout << "REAL64 public result renderer conformance passed\n";
}

int main(int argc, char** argv) {
  CheckSignedPublicResultRows();
  CheckUnsignedPublicResultRows();
  CheckReal64PublicResultRows();
  if (argc == 2 && std::string_view(argv[1]) == "--result-renderer-only") return EXIT_SUCCESS;
  ::signal(SIGPIPE, SIG_IGN);
  // Hosted engines bind one database per process for its lifetime. Each
  // independent scenario must start with its own process, not reset that
  // production ownership guard or inherit a previous fixture's database.
  const std::pair<const char*, void (*)()> scenarios[] = {
      {"CheckStartupNegotiationFailures", CheckStartupNegotiationFailures},
      {"CheckSblrFeatureNegotiates", CheckSblrFeatureNegotiates},
      {"CheckMultiplexRefusedBeforeAuthentication", CheckMultiplexRefusedBeforeAuthentication},
      {"CheckAuthenticatedIdentityAndTransactionRefusal", CheckAuthenticatedIdentityAndTransactionRefusal},
      {"CheckFrameFailClosedPaths", CheckFrameFailClosedPaths},
      {"CheckPingPongEcho", CheckPingPongEcho},
      {"CheckSbpsUnknownCapabilityBits", CheckSbpsUnknownCapabilityBits},
      {"CheckEmbeddedClientNeverCreatesMissingDatabase", CheckEmbeddedClientNeverCreatesMissingDatabase},
      {"CheckTransactionRoutingV2OutcomeCodec", CheckTransactionRoutingV2OutcomeCodec},
      {"CheckArrayBindPacketNegotiated", CheckArrayBindPacketNegotiated},
      {"CheckScriptIngestQueryMetadata", CheckScriptIngestQueryMetadata},
      {"CheckScriptIngestPartialQueryFrames", CheckScriptIngestPartialQueryFrames},
  };
  bool passed = true;
  for (const auto& [name, run] : scenarios) {
    const pid_t child = ::fork();
    if (child == 0) {
      run();
      std::cout.flush();
      std::cerr.flush();
      ::_exit(EXIT_SUCCESS);
    }
    if (child < 0) {
      std::cerr << name << ": fork failed\n";
      passed = false;
      continue;
    }
    int status = 0;
    pid_t waited;
    do {
      waited = ::waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited != child || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
      std::cerr << name << ": failed\n";
      passed = false;
    }
  }
  if (!passed) return EXIT_FAILURE;
  std::cout << "sbsql_native_wire_p1_conformance ok\n";
  return EXIT_SUCCESS;
}
