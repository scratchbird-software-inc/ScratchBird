// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0

// SEARCH_KEY: SB_SERVER_IPC_FOUNDATION_SBPS

#include "sbps.hpp"
#include "core/uuid/uuid.hpp"
#include "wire/message_vector_typed_uuid_registry.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <stdexcept>

namespace scratchbird::server::sbps {

namespace {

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

std::uint16_t GetU16(const std::vector<std::uint8_t>& data, std::size_t offset) {
  return static_cast<std::uint16_t>(data[offset]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[offset + 1]) << 8u);
}

std::uint32_t GetU32(const std::vector<std::uint8_t>& data, std::size_t offset) {
  std::uint32_t value = 0;
  for (int byte = 3; byte >= 0; --byte) {
    value <<= 8u;
    value |= data[offset + static_cast<std::size_t>(byte)];
  }
  return value;
}

std::uint64_t GetU64(const std::vector<std::uint8_t>& data, std::size_t offset) {
  std::uint64_t value = 0;
  for (int byte = 7; byte >= 0; --byte) {
    value <<= 8u;
    value |= data[offset + static_cast<std::size_t>(byte)];
  }
  return value;
}

void PutUuid(std::vector<std::uint8_t>* out, const std::array<std::uint8_t, 16>& uuid) {
  const std::size_t offset = out->size();
  out->resize(offset + uuid.size());
  std::copy(uuid.begin(), uuid.end(), out->begin() + static_cast<std::ptrdiff_t>(offset));
}

std::array<std::uint8_t, 16> GetUuid(const std::vector<std::uint8_t>& data, std::size_t offset) {
  std::array<std::uint8_t, 16> uuid{};
  std::memcpy(uuid.data(), data.data() + offset, uuid.size());
  return uuid;
}

void PutBytes(std::vector<std::uint8_t>* out, const std::array<std::uint8_t, 32>& bytes) {
  out->insert(out->end(), bytes.begin(), bytes.end());
}

std::array<std::uint8_t, 32> GetBytes32(const std::vector<std::uint8_t>& data,
                                        std::size_t offset) {
  std::array<std::uint8_t, 32> bytes{};
  std::memcpy(bytes.data(), data.data() + offset, bytes.size());
  return bytes;
}

void PutString(std::vector<std::uint8_t>* out, const std::string& value) {
  PutU16(out, static_cast<std::uint16_t>(value.size()));
  out->insert(out->end(), value.begin(), value.end());
}

bool ReadString(const std::vector<std::uint8_t>& data, std::size_t* offset, std::string* value) {
  if (*offset + 2 > data.size()) return false;
  const auto length = GetU16(data, *offset);
  *offset += 2;
  if (*offset + length > data.size()) return false;
  value->assign(reinterpret_cast<const char*>(data.data() + *offset), length);
  *offset += length;
  return true;
}

void PutAtU16(std::vector<std::uint8_t>* out, std::size_t offset, std::uint16_t value) {
  (*out)[offset] = static_cast<std::uint8_t>(value & 0xffu);
  (*out)[offset + 1] = static_cast<std::uint8_t>((value >> 8u) & 0xffu);
}

void PutAtU32(std::vector<std::uint8_t>* out, std::size_t offset, std::uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    (*out)[offset + static_cast<std::size_t>(shift / 8)] =
        static_cast<std::uint8_t>((value >> shift) & 0xffu);
  }
}

void PutAtU64(std::vector<std::uint8_t>* out, std::size_t offset, std::uint64_t value) {
  for (int shift = 0; shift < 64; shift += 8) {
    (*out)[offset + static_cast<std::size_t>(shift / 8)] =
        static_cast<std::uint8_t>((value >> shift) & 0xffu);
  }
}

void Pad4(std::vector<std::uint8_t>* out) {
  while ((out->size() % 4u) != 0u) {
    out->push_back(0);
  }
}

void PutPaddedString(std::vector<std::uint8_t>* out,
                     const std::string& value) {
  out->insert(out->end(), value.begin(), value.end());
  Pad4(out);
}

void PutTlv(std::vector<std::uint8_t>* out,
            const std::string& key,
            std::uint16_t type_code,
            const std::string& value) {
  PutU16(out, static_cast<std::uint16_t>(key.size()));
  PutU16(out, type_code);
  PutU32(out, static_cast<std::uint32_t>(value.size()));
  out->insert(out->end(), key.begin(), key.end());
  out->insert(out->end(), value.begin(), value.end());
  Pad4(out);
}

ServerDiagnostic FrameDiagnostic(const std::string& code, const std::string& message) {
  return IpcDiagnostic(code, code, message);
}

std::optional<ServerDiagnostic> ProtocolVersionDiagnostic(std::uint16_t major,
                                                          std::uint16_t minor) {
  if (major < kProtocolMajorMinSupported) {
    return FrameDiagnostic("PARSER_SERVER_IPC.PROTOCOL_VERSION_TOO_OLD",
                           "The SBPS protocol version is too old and was refused before admission.");
  }
  if (major > kProtocolMajorMaxSupported ||
      (major == kProtocolMajor && minor > kProtocolMinorMaxSupported)) {
    return FrameDiagnostic("PARSER_SERVER_IPC.PROTOCOL_VERSION_FUTURE",
                           "The SBPS protocol version is newer than this server supports.");
  }
  if (major == kProtocolMajor && minor < kProtocolMinorMinSupported) {
    return FrameDiagnostic("PARSER_SERVER_IPC.PROTOCOL_VERSION_DOWNGRADE_REFUSED",
                           "The SBPS protocol version would require a downgrade path that is not supported.");
  }
  if (major != kProtocolMajor) {
    return FrameDiagnostic("PARSER_SERVER_IPC.PROTOCOL_VERSION_UNSUPPORTED",
                           "The SBPS protocol version is unsupported.");
  }
  return std::nullopt;
}

}  // namespace

std::uint32_t Crc32c(const std::uint8_t* data, std::size_t size) {
  std::uint32_t crc = 0xffffffffu;
  for (std::size_t i = 0; i < size; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) {
      const std::uint32_t mask = static_cast<std::uint32_t>(0u - (crc & 1u));
      crc = (crc >> 1u) ^ (0x82f63b78u & mask);
    }
  }
  return ~crc;
}

std::array<std::uint8_t, 16> MakeUuidV7Bytes() {
  // Message/channel objects use Core's retained process-runtime allocation
  // instance, including same-millisecond ordering, clock-regression refusal,
  // bounded exhaustion and fresh fork state. Stateless random v7 generation
  // does not implement that policy, even when each UUID is individually valid.
  const auto issued = core::uuid::IssueRuntimeIdentityV7();
  if (!issued) {
    // Generation failures remain failures; never publish an all-zero identity.
    throw std::runtime_error("Server UUIDv7 generation failed.");
  }
  return issued->bytes;
}

bool IsZeroUuid(const std::array<std::uint8_t, 16>& uuid) {
  for (const auto byte : uuid) {
    if (byte != 0) return false;
  }
  return true;
}

bool IsKnownMessageType(std::uint16_t message_type) {
  switch (message_type) {
    case 538:
    case 539:
    case 540:
    case 541:
    case 542:
    case 543:
    case 544:
    case 545:
    case 546:
    case 547:
    case 548:
    case 549:
    case 550:
    case 551:
    case 552:
    case 553:
    case 554:
    case 555:
    case 556:
    case 557:
    case 558:
    case 559:
    case 560:
    case 561:
    case 562:
    case 563:
    case 574:
    case 575:
    case 576:
    case 577:
    case 578:
    case 579:
    case 586:
    case 587:
    case 588:
    case 589:
    case 590:
    case 591:
    case 608:
    case 609:
    case 610:
    case 611:
    case 612:
    case 613:
    case 614:
    case 615:
    case 616:
    case 617:
    case 618:
    case 619:
    case 654:
    case 655:
    case 656:
    case 657:
    case 658:
    case 659:
    case 660:
    case 661:
    case 662:
    case 663:
    case 664:
    case 665:
    case 666:
    case 667:
    case 620:
    case 621:
    case 622:
    case 623:
    case 624:
    case 625:
    case 364:
    case 365:
    case 366:
    case 367:
    case 368:
    case 369:
    case 370:
    case 371:
    case 372:
    case 373:
    case 374:
    case 375:
    case 376:
    case 377:
    case 378:
    case 379:
    case 380:
    case 381:
    case 382:
    case 383:
    case 384:
    case 385:
    case 386:
    case 387:
    case 388:
    case 389:
    case 390:
    case 391:
    case 392:
    case 393:
    case 394:
    case 395:
    case 396:
    case 397:
    case 398:
    case 399:
    case 402:
    case 403:
    case 404:
    case 405:
    case 406:
    case 407:
    case 408:
    case 409:
    case 410:
    case 411:
    case 694:
    case 695:
    case 698:
    case 699:
    case 702:
    case 703:
    case 704:
    case 705:
    case 706:
    case 707:
    case 708:
    case 709:
    case 710:
    case 711:
    case 712:
    case 713:
    case 728:
    case 729:
    case 730:
    case 731:
    case 732:
    case 733:
    case 734:
    case 735:
    case 736:
    case 737:
    case 738:
    case 739:
    case 740:
    case 741:
    case 742:
    case 743:
    case 744:
    case 745:
    // SB_CREATE_DETACHED_SBPS_WIRE (owner 2026-12-20): plan names 746/747, detached create 748/749.
    case 746:
    case 747:
    case 748:
    case 749:
    case 714:
    case 715:
    case 716:
    case 717:
    case 718:
    case 719:
    case 720:
    case 721:
    case 722:
    case 723:
    case 724:
    case 725:
    case 726:
    case 727:
    case 0:
    case 1:
    case 2:
    case 3:
    case 10:
    case 11:
    case 12:
    case 20:
    case 21:
    case 30:
    case 31:
    case 32:
    case 33:
    case 34:
    case 35:
    case 36:
    case 37:
    case 38:
    case 39:
    case 40:
    case 41:
    case 42:
    case 43:
    case 44:
    case 45:
    case 46:
    case 47:
    case 48:
    case 49:
    case 50:
    case 51:
    case 52:
    case 53:
    case 54:
    case 55:
    case 56:
    case 310:
    case 311:
    case 312:
    case 313:
    case 314:
    case 315:
    case 316:
    case 317:
    case 320:
    case 321:
    case 324:
    case 325:
    case 334:
    case 335:
    case 57:
    case 58:
    case 59:
    case 60:
    case 61:
    case 62:
    case 63:
    case 64:
    case 65:
    case 66:
    case 67:
    case 68:
    case 69:
    case 70:
    case 71:
    case 72:
    case 73:
    case 74:
    case 76:
    case 78:
    case 77:
    case 80:
    case 81:
    case 82:
    case 83:
    case 84:
    case 85:
    case 86:
    case 87:
    case 88:
    case 89:
    case 90:
    case 91:
    case 92:
    case 93:
    case 94:
    case 95:
    case 96:
    case 97:
    case 98:
    case 99:
    case 100:
    case 101:
    case 102:
    case 103:
    case 104:
    case 105:
    case 106:
    case 107:
    case 108:
    case 109:
    case 110:
    case 111:
    case 112:
    case 113:
    case 114:
    case 115:
    case 116:
    case 117:
    case 118:
    case 119:
    case 120:
    case 121:
    case 122:
    case 123:
    case 124:
    case 125:
    case 126:
    case 127:
    case 128:
    case 129:
    case 130:
    case 131:
    case 132:
    case 133:
    case 134:
    case 135:
    case 136:
    case 137:
    case 138:
    case 139:
    case 140:
    case 141:
    case 142:
    case 143:
    case 144:
    case 145:
    case 146:
    case 147:
    case 148:
    case 149:
    case 150:
    case 151:
    case 152:
    case 153:
    case 154:
    case 155:
    case 156:
    case 157:
    case 158:
    case 159:
    case 160:
    case 161:
    case 162:
    case 163:
    case 164:
    case 165:
    case 166:
    case 167:
    case 168:
    case 169:
    case 170:
    case 171:
    case 172:
    case 173:
    case 174:
    case 175:
    case 176:
    case 177:
    case 178:
    case 179:
    case 180:
    case 181:
    case 182:
    case 183:
    case 184:
    case 185:
    case 186:
    case 187:
    case 188:
    case 189:
    case 190:
    case 191:
    case 192:
    case 193:
    case 194:
    case 195:
    case 196:
    case 197:
    case 198:
    case 199:
    case 200:
    case 201:
    case 202:
    case 203:
    case 204:
    case 205:
    case 206:
    case 207:
    case 208:
    case 209:
    case 210:
    case 211:
    case 212:
    case 213:
    case 214:
    case 215:
    case 216:
    case 217:
    case 218:
    case 219:
    case 220:
    case 221:
    case 222:
    case 223:
    case 224:
    case 225:
    case 226:
    case 227:
    case 228:
    case 229:
    case 326:
    case 327:
    case 328:
    case 329:
    case 230:
    case 231:
    case 232:
    case 233:
    case 234:
    case 235:
    case 236:
    case 237:
    case 238:
    case 239:
    case 240:
    case 241:
    case 242:
    case 243:
    case 244:
    case 245:
    case 246:
    case 247:
    case 248:
    case 249:
    case 250:
    case 251:
    case 252:
    case 253:
    case 254:
    case 255:
    case 256:
    case 257:
    case 258:
    case 259:
    case 260:
    case 261:
    case 262:
    case 263:
    case 264:
    case 265:
    case 266:
    case 267:
    case 268:
    case 269:
    case 306:
    case 307:
    case 308:
    case 309:
    case 270:
    case 271:
    case 272:
    case 273:
    case 274:
    case 275:
    case 276:
    case 277:
    case 278:
    case 279:
    case 280:
    case 281:
    case 286:
    case 284:
    case 285:
    case 287:
    case 288:
    case 289:
    case 290:
    case 291:
    case 292:
    case 294:
    case 296:
    case 297:
    case 295:
    case 293:
    case 282:
    case 283:
    case 300:
    case 301:
    case 302:
    case 303:
    case 304:
    case 305:
    case 330:
    case 331:
    case 340:
    case 341:
    case 342:
    case 343:
    case 346:
    case 347:
    case 348:
    case 349:
    case 350:
    case 351:
    case 352:
    case 353:
    case 354:
    case 355:
    case 356:
    case 357:
    case 358:
    case 359:
    case 360:
    case 361:
    case 362:
    case 363:
    case 344:
    case 345:
    case 332:
    case 333:
      return true;
    default:
      return false;
  }
}

bool HasUnknownCapabilityBits(const std::array<std::uint8_t, 32>& capability_bitmap) {
  if ((capability_bitmap[0] &
       static_cast<std::uint8_t>(~kKnownCapabilityByte0)) != 0) {
    return true;
  }
  for (std::size_t i = 1; i < capability_bitmap.size(); ++i) {
    if (capability_bitmap[i] != 0) return true;
  }
  return false;
}

std::vector<std::uint8_t> EncodeFrame(const FrameHeader& input_header,
                                      const std::vector<std::uint8_t>& payload) {
  auto header = input_header;
  header.payload_len = static_cast<std::uint32_t>(payload.size());
  header.payload_crc32c = payload.empty() ? 0 : Crc32c(payload.data(), payload.size());

  std::vector<std::uint8_t> out;
  out.reserve(kHeaderBytes + payload.size());
  PutU32(&out, kFrameMagic);
  PutU16(&out, kHeaderBytes);
  PutU16(&out, header.protocol_major);
  PutU16(&out, header.protocol_minor);
  PutU16(&out, header.message_type);
  PutU32(&out, header.flags);
  PutU32(&out, header.payload_schema_id);
  PutU32(&out, header.payload_len);
  PutU32(&out, 0);
  PutU32(&out, header.payload_crc32c);
  PutU64(&out, header.stream_id);
  PutU64(&out, header.sequence_number);
  PutUuid(&out, header.request_uuid);
  PutUuid(&out, header.connection_uuid);
  PutUuid(&out, header.session_uuid);
  const auto header_crc = Crc32c(out.data(), out.size());
  PutAtU32(&out, 24, header_crc);
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

std::vector<std::vector<std::uint8_t>> EncodeFrameSequence(
    const FrameHeader& input_header,
    const std::vector<std::uint8_t>& payload,
    std::uint64_t max_payload_bytes) {
  if (max_payload_bytes == 0 || payload.size() <= max_payload_bytes) {
    return {EncodeFrame(input_header, payload)};
  }

  const auto chunk_payload_bytes = static_cast<std::size_t>(
      std::min<std::uint64_t>(max_payload_bytes, 0xffffffffu));
  std::vector<std::vector<std::uint8_t>> frames;
  frames.reserve((payload.size() + chunk_payload_bytes - 1) / chunk_payload_bytes);

  const auto stream_id = input_header.stream_id == 0 ? 1 : input_header.stream_id;
  auto sequence_number = input_header.sequence_number == 0 ? 1 : input_header.sequence_number;
  std::size_t offset = 0;
  while (offset < payload.size()) {
    const auto remaining = payload.size() - offset;
    const auto chunk_size = std::min(chunk_payload_bytes, remaining);
    std::vector<std::uint8_t> chunk(payload.begin() + static_cast<std::ptrdiff_t>(offset),
                                    payload.begin() + static_cast<std::ptrdiff_t>(offset + chunk_size));
    FrameHeader chunk_header = input_header;
    chunk_header.stream_id = stream_id;
    chunk_header.sequence_number = sequence_number++;
    chunk_header.flags = input_header.flags | kFlagPayloadChunk;
    if (offset + chunk_size >= payload.size()) {
      chunk_header.flags |= kFlagFinal;
    } else {
      chunk_header.flags &= ~kFlagFinal;
    }
    frames.push_back(EncodeFrame(chunk_header, chunk));
    offset += chunk_size;
  }
  return frames;
}

ChunkAssemblyResult AssembleDecodedChunkSequence(const std::vector<Frame>& chunks,
                                                 std::uint64_t max_total_payload_bytes) {
  ChunkAssemblyResult result;
  if (chunks.empty()) {
    result.diagnostics.push_back(IpcDiagnostic(
        "PARSER_SERVER_IPC.CHUNK_SEQUENCE_INVALID",
        "parser_server_ipc.chunk_sequence_invalid",
        "The SBPS chunk sequence is empty."));
    return result;
  }

  const Frame& first = chunks.front();
  if ((first.header.flags & kFlagPayloadChunk) == 0 ||
      first.header.stream_id == 0 ||
      first.header.sequence_number == 0) {
    result.diagnostics.push_back(IpcDiagnostic(
        "PARSER_SERVER_IPC.CHUNK_SEQUENCE_INVALID",
        "parser_server_ipc.chunk_sequence_invalid",
        "The SBPS chunk sequence header is invalid."));
    return result;
  }

  std::vector<std::uint8_t> payload;
  std::uint64_t expected_sequence = first.header.sequence_number;
  bool saw_final = false;
  for (const auto& chunk : chunks) {
    if (saw_final) {
      result.diagnostics.push_back(IpcDiagnostic(
          "PARSER_SERVER_IPC.CHUNK_SEQUENCE_INVALID",
          "parser_server_ipc.chunk_sequence_invalid",
          "The SBPS chunk sequence contains data after the final chunk."));
      return result;
    }
    const bool compatible =
        (chunk.header.flags & kFlagPayloadChunk) != 0 &&
        chunk.header.message_type == first.header.message_type &&
        chunk.header.payload_schema_id == first.header.payload_schema_id &&
        chunk.header.stream_id == first.header.stream_id &&
        chunk.header.sequence_number == expected_sequence &&
        chunk.header.request_uuid == first.header.request_uuid &&
        chunk.header.connection_uuid == first.header.connection_uuid &&
        chunk.header.session_uuid == first.header.session_uuid;
    if (!compatible) {
      result.diagnostics.push_back(IpcDiagnostic(
          "PARSER_SERVER_IPC.CHUNK_SEQUENCE_INVALID",
          "parser_server_ipc.chunk_sequence_invalid",
          "The SBPS chunk sequence is not contiguous."));
      return result;
    }
    if (payload.size() + chunk.payload.size() > max_total_payload_bytes) {
      result.diagnostics.push_back(IpcDiagnostic(
          "PARSER_SERVER_IPC.PAYLOAD_TOO_LARGE",
          "parser_server_ipc.payload_too_large",
          "The assembled SBPS payload exceeds the configured protocol limit."));
      return result;
    }
    payload.insert(payload.end(), chunk.payload.begin(), chunk.payload.end());
    saw_final = (chunk.header.flags & kFlagFinal) != 0;
    ++expected_sequence;
  }
  if (!saw_final) {
    result.diagnostics.push_back(IpcDiagnostic(
        "PARSER_SERVER_IPC.CHUNK_SEQUENCE_INVALID",
        "parser_server_ipc.chunk_sequence_invalid",
        "The SBPS chunk sequence is not final."));
    return result;
  }

  Frame assembled = first;
  assembled.payload = std::move(payload);
  assembled.header.payload_len = static_cast<std::uint32_t>(assembled.payload.size());
  assembled.header.flags = (chunks.back().header.flags & ~kFlagPayloadChunk) | kFlagFinal;
  result.frame = std::move(assembled);
  return result;
}

std::optional<std::uint32_t> PayloadLengthFromHeader(const std::vector<std::uint8_t>& header_bytes) {
  if (header_bytes.size() < kHeaderBytes) return std::nullopt;
  return GetU32(header_bytes, 20);
}

DecodeResult DecodeFrameBytes(const std::vector<std::uint8_t>& bytes,
                              std::uint32_t max_payload_bytes) {
  DecodeResult result;
  if (bytes.size() < kHeaderBytes) {
    result.diagnostics.push_back(FrameDiagnostic("PARSER_SERVER_IPC.FRAME_LENGTH_INVALID",
                                                 "The SBPS frame header is incomplete."));
    return result;
  }
  if (GetU32(bytes, 0) != kFrameMagic) {
    result.diagnostics.push_back(FrameDiagnostic("PARSER_SERVER_IPC.FRAME_MAGIC_INVALID",
                                                 "The SBPS frame magic is invalid."));
    return result;
  }
  if (GetU16(bytes, 4) != kHeaderBytes) {
    result.diagnostics.push_back(FrameDiagnostic("PARSER_SERVER_IPC.FRAME_HEADER_INVALID",
                                                 "The SBPS frame header size is invalid."));
    return result;
  }
  const auto protocol_major = GetU16(bytes, 6);
  const auto protocol_minor = GetU16(bytes, 8);
  if (const auto protocol_diagnostic = ProtocolVersionDiagnostic(protocol_major, protocol_minor)) {
    result.diagnostics.push_back(*protocol_diagnostic);
    return result;
  }
  const auto message_type = GetU16(bytes, 10);
  if (!IsKnownMessageType(message_type)) {
    result.diagnostics.push_back(FrameDiagnostic("PARSER_SERVER_IPC.MESSAGE_TYPE_UNKNOWN",
                                                 "The SBPS message type is not registered."));
    return result;
  }
  const auto flags = GetU32(bytes, 12);
  if ((flags & ~kAllowedFrameFlags) != 0) {
    result.diagnostics.push_back(FrameDiagnostic("PARSER_SERVER_IPC.FRAME_FLAGS_INVALID",
                                                 "The SBPS frame flags contain reserved bits."));
    return result;
  }
  const auto payload_len = GetU32(bytes, 20);
  if (payload_len > max_payload_bytes || bytes.size() != kHeaderBytes + payload_len) {
    result.diagnostics.push_back(FrameDiagnostic("PARSER_SERVER_IPC.FRAME_LENGTH_INVALID",
                                                 "The SBPS frame length is invalid."));
    return result;
  }
  auto header_for_crc = std::vector<std::uint8_t>(bytes.begin(), bytes.begin() + kHeaderBytes);
  PutAtU32(&header_for_crc, 24, 0);
  if (Crc32c(header_for_crc.data(), header_for_crc.size()) != GetU32(bytes, 24)) {
    result.diagnostics.push_back(FrameDiagnostic("PARSER_SERVER_IPC.FRAME_HEADER_CRC_INVALID",
                                                 "The SBPS frame header CRC is invalid."));
    return result;
  }
  if (payload_len > 0) {
    const auto payload_crc =
        Crc32c(bytes.data() + kHeaderBytes, static_cast<std::size_t>(payload_len));
    if (payload_crc != GetU32(bytes, 28)) {
      result.diagnostics.push_back(FrameDiagnostic("PARSER_SERVER_IPC.FRAME_PAYLOAD_CRC_INVALID",
                                                   "The SBPS frame payload CRC is invalid."));
      return result;
    }
  } else if (GetU32(bytes, 28) != 0) {
    result.diagnostics.push_back(FrameDiagnostic("PARSER_SERVER_IPC.FRAME_PAYLOAD_CRC_INVALID",
                                                 "An empty SBPS payload must have zero payload CRC."));
    return result;
  }

  Frame frame;
  frame.header.protocol_major = protocol_major;
  frame.header.protocol_minor = protocol_minor;
  frame.header.message_type = message_type;
  frame.header.flags = flags;
  frame.header.payload_schema_id = GetU32(bytes, 16);
  frame.header.payload_len = payload_len;
  frame.header.header_crc32c = GetU32(bytes, 24);
  frame.header.payload_crc32c = GetU32(bytes, 28);
  frame.header.stream_id = GetU64(bytes, 32);
  frame.header.sequence_number = GetU64(bytes, 40);
  frame.header.request_uuid = GetUuid(bytes, 48);
  frame.header.connection_uuid = GetUuid(bytes, 64);
  frame.header.session_uuid = GetUuid(bytes, 80);
  frame.payload.assign(bytes.begin() + kHeaderBytes, bytes.end());
  result.frame = std::move(frame);
  return result;
}

std::vector<std::uint8_t> EncodeMessageVectorSet(
    const std::vector<ServerDiagnostic>& diagnostics,
    const std::array<std::uint8_t, 16>& request_uuid) {
  // OLD and unchanged: every caller that is not told the peer negotiated typed UUID fields gets text TLVs only (byte-for-byte the v1 encoding).
  return EncodeMessageVectorSet(diagnostics, request_uuid, false);
}

// SEARCH_KEY: SB_SBMV_TYPED_UUID_FIELDS. `typed_uuid_peer` is true ONLY when the peer is a NATIVE session (the receipt announced as wire extension 76):
// then, and only then, a diagnostic's typed_uuid_fields are written as SBMV v1 registered value type 5 (system_uuid, 16 raw bytes) TLVs after its text
// fields. A field is written only if (code, name) is in the registry, its 16 bytes are a non-nil UUIDv7, and its name was not already written; anything
// else is dropped (never converted to text). With `typed_uuid_peer` false the bytes are exactly those of the two-argument overload.
std::vector<std::uint8_t> EncodeMessageVectorSet(
    const std::vector<ServerDiagnostic>& diagnostics,
    const std::array<std::uint8_t, 16>& request_uuid,
    bool typed_uuid_peer) {
  std::vector<std::uint8_t> records;
  bool set_redacted = false;
  for (const auto& diagnostic : diagnostics) {
    std::vector<std::uint8_t> record(112, 0);
    PutAtU16(&record, 8, 1);
    record[10] = diagnostic.severity == ServerDiagnosticSeverity::kWarning
                     ? 1
                     : (diagnostic.severity == ServerDiagnosticSeverity::kInfo
                            ? 2
                            : 0);
    record[11] = diagnostic.severity == ServerDiagnosticSeverity::kWarning ? 1 :
                 diagnostic.severity == ServerDiagnosticSeverity::kInfo ? 0 : 2;
    const auto vector_uuid = MakeUuidV7Bytes();
    std::memcpy(record.data() + 16, vector_uuid.data(), vector_uuid.size());
    std::memcpy(record.data() + 32, diagnostic.occurrence_uuid.data(),
                diagnostic.occurrence_uuid.size());
    std::memcpy(record.data() + 48, request_uuid.data(), request_uuid.size());
    PutAtU32(&record, 88, 0x52565253u);
    const std::string language = "en";
    const std::string admin_detail_key;
    std::vector<ServerDiagnosticField> public_fields;
    for (const auto& field : diagnostic.fields) {
      if (IsPublicDiagnosticFieldAllowed(field.key, field.value)) {
        public_fields.push_back(field);
      }
    }
    std::vector<std::pair<std::string, std::array<std::uint8_t, 16>>> typed_fields;
    if (typed_uuid_peer) {
      for (const auto& [key, value] : diagnostic.typed_uuid_fields) {
        if (!wire::message_vector::IsRegisteredTypedUuidField(diagnostic.code, key) ||
            !wire::message_vector::IsSystemUuidValue(value.data(), value.size())) {
          continue;
        }
        if (std::any_of(typed_fields.begin(), typed_fields.end(), [&](const auto& kept) { return kept.first == key; })) continue;
        typed_fields.emplace_back(key, value);
      }
    }
    const bool record_redacted =
        public_fields.size() != diagnostic.fields.size();
    set_redacted = set_redacted || record_redacted;
    PutAtU16(&record, 92, static_cast<std::uint16_t>(language.size()));
    PutAtU16(&record, 94, static_cast<std::uint16_t>(diagnostic.code.size()));
    PutAtU16(&record, 96, static_cast<std::uint16_t>(diagnostic.message_key.size()));
    PutAtU16(&record, 98, static_cast<std::uint16_t>(admin_detail_key.size()));
    PutAtU16(&record, 100, static_cast<std::uint16_t>(diagnostic.safe_message.size()));
    PutAtU16(&record, 102, static_cast<std::uint16_t>(public_fields.size() + typed_fields.size()));
    record[108] = diagnostic.retryable ? 1 : 0;
    record[109] = record_redacted ? 1 : 0;
    PutPaddedString(&record, language);
    PutPaddedString(&record, diagnostic.code);
    PutPaddedString(&record, diagnostic.message_key);
    PutPaddedString(&record, admin_detail_key);
    PutPaddedString(&record, diagnostic.safe_message);
    for (const auto& field : public_fields) {
      PutTlv(&record, field.key, 1, field.value);
    }
    for (const auto& [key, value] : typed_fields) {
      PutTlv(&record, key, wire::message_vector::kTypedUuidFieldTypeCode,
             std::string(reinterpret_cast<const char*>(value.data()), value.size()));
    }
    Pad4(&record);
    PutAtU32(&record, 0, static_cast<std::uint32_t>(record.size()));
    PutAtU32(&record, 4, 0);
    const auto record_crc = Crc32c(record.data(), record.size());
    PutAtU32(&record, 4, record_crc);
    records.insert(records.end(), record.begin(), record.end());
  }

  std::vector<std::uint8_t> out(64, 0);
  PutAtU32(&out, 0, kMessageVectorMagic);
  PutAtU16(&out, 4, 64);
  PutAtU16(&out, 6, 1);
  PutAtU32(&out, 8, set_redacted ? 1u : 0u);
  PutAtU32(&out, 12, static_cast<std::uint32_t>(diagnostics.size()));
  PutAtU32(&out, 16, static_cast<std::uint32_t>(64 + records.size()));
  const auto records_crc = records.empty() ? 0 : Crc32c(records.data(), records.size());
  PutAtU32(&out, 20, records_crc);
  PutAtU64(&out, 24, 1);
  const auto set_uuid = MakeUuidV7Bytes();
  std::memcpy(out.data() + 32, set_uuid.data(), set_uuid.size());
  PutAtU32(&out, 48, 65536);
  PutAtU32(&out, 52, 0);
  const auto header_crc = Crc32c(out.data(), out.size());
  PutAtU32(&out, 52, header_crc);
  out.insert(out.end(), records.begin(), records.end());
  return out;
}

std::vector<std::string> DecodeMessageVectorDiagnosticCodes(const std::vector<std::uint8_t>& payload) {
  std::vector<std::string> codes;
  if (payload.size() < 64 || GetU32(payload, 0) != kMessageVectorMagic ||
      GetU16(payload, 4) != 64 || GetU16(payload, 6) != 1) {
    return codes;
  }
  const auto vector_count = GetU32(payload, 12);
  std::size_t offset = 64;
  for (std::uint32_t index = 0; index < vector_count && offset + 112 <= payload.size(); ++index) {
    const auto record_bytes = GetU32(payload, offset);
    if (record_bytes < 112 || offset + record_bytes > payload.size()) break;
    const auto language_len = GetU16(payload, offset + 92);
    const auto code_len = GetU16(payload, offset + 94);
    const auto padded = [](std::size_t length) {
      return length + ((4u - (length % 4u)) % 4u);
    };
    std::size_t code_offset = offset + 112 + padded(language_len);
    if (code_offset + code_len <= offset + record_bytes) {
      codes.emplace_back(reinterpret_cast<const char*>(payload.data() + code_offset), code_len);
    }
    offset += record_bytes;
  }
  return codes;
}

std::vector<std::uint8_t> EncodeHelloRequestForTest() {
  HelloRequest hello;
  hello.parser_instance_uuid = MakeUuidV7Bytes();
  hello.parser_package_uuid = MakeUuidV7Bytes();
  hello.parser_family_uuid = MakeUuidV7Bytes();
  hello.dialect_profile_uuid = MakeUuidV7Bytes();
  hello.parser_api_major = 3;
  hello.parser_api_minor = 0;
  hello.protocol = "SBPS";
  hello.profile_id = "sif.test";
  hello.bundle_contract_id = "sif.test.bundle";
  hello.launch_uuid = MakeUuidV7Bytes();
  hello.listener_uuid = MakeUuidV7Bytes();
  hello.launch_generation = 1;
  hello.capability_bitmap[0] = 1;

  std::vector<std::uint8_t> out;
  PutUuid(&out, hello.parser_instance_uuid);
  PutUuid(&out, hello.parser_package_uuid);
  PutUuid(&out, hello.parser_family_uuid);
  PutUuid(&out, hello.dialect_profile_uuid);
  PutU32(&out, hello.parser_api_major);
  PutU32(&out, hello.parser_api_minor);
  PutString(&out, hello.protocol);
  PutString(&out, hello.profile_id);
  PutString(&out, hello.bundle_contract_id);
  PutBytes(&out, hello.resource_bundle_hash);
  PutUuid(&out, hello.launch_uuid);
  PutUuid(&out, hello.listener_uuid);
  PutU64(&out, hello.launch_generation);
  PutBytes(&out, hello.capability_bitmap);
  return out;
}

std::optional<HelloRequest> DecodeHelloRequest(const std::vector<std::uint8_t>& payload) {
  if (payload.size() < 16 * 4 + 4 + 4 + 32 + 16 + 16 + 8 + 32) return std::nullopt;
  std::size_t offset = 0;
  HelloRequest hello;
  hello.parser_instance_uuid = GetUuid(payload, offset);
  offset += 16;
  hello.parser_package_uuid = GetUuid(payload, offset);
  offset += 16;
  hello.parser_family_uuid = GetUuid(payload, offset);
  offset += 16;
  hello.dialect_profile_uuid = GetUuid(payload, offset);
  offset += 16;
  hello.parser_api_major = GetU32(payload, offset);
  offset += 4;
  hello.parser_api_minor = GetU32(payload, offset);
  offset += 4;
  if (!ReadString(payload, &offset, &hello.protocol)) return std::nullopt;
  if (!ReadString(payload, &offset, &hello.profile_id)) return std::nullopt;
  if (!ReadString(payload, &offset, &hello.bundle_contract_id)) return std::nullopt;
  if (offset + 32 + 16 + 16 + 8 + 32 > payload.size()) return std::nullopt;
  hello.resource_bundle_hash = GetBytes32(payload, offset);
  offset += 32;
  hello.launch_uuid = GetUuid(payload, offset);
  offset += 16;
  hello.listener_uuid = GetUuid(payload, offset);
  offset += 16;
  hello.launch_generation = GetU64(payload, offset);
  offset += 8;
  hello.capability_bitmap = GetBytes32(payload, offset);
  offset += 32;
  if (offset != payload.size()) return std::nullopt;
  for (const auto* identity : {&hello.parser_instance_uuid, &hello.parser_package_uuid,
                               &hello.parser_family_uuid, &hello.dialect_profile_uuid,
                               &hello.launch_uuid, &hello.listener_uuid}) {
    if (!core::uuid::IsEngineIdentityUuid(core::platform::Uuid{*identity})) {
      return std::nullopt;
    }
  }
  return hello;
}

std::vector<std::uint8_t> EncodeHelloAccept(const HelloAccept& accept) {
  std::vector<std::uint8_t> out;
  PutUuid(&out, accept.server_uuid);
  PutUuid(&out, accept.channel_uuid);
  PutU16(&out, accept.protocol_minor);
  PutU32(&out, accept.max_frame_bytes);
  PutU32(&out, accept.max_streams);
  PutBytes(&out, accept.accepted_capability_bitmap);
  PutU64(&out, accept.server_policy_generation);
  PutUuid(&out, accept.registry_snapshot_uuid);
  PutU32(&out, accept.heartbeat_interval_ms);
  return out;
}

bool IsBuiltInTestHello(const HelloRequest& hello) {
  return !IsZeroUuid(hello.parser_instance_uuid) && hello.parser_api_major == 3 &&
         hello.protocol == "SBPS" && hello.profile_id == "sif.test" &&
         hello.bundle_contract_id == "sif.test.bundle" &&
         !HasUnknownCapabilityBits(hello.capability_bitmap);
}

ServerDiagnostic IpcDiagnostic(std::string code,
                               std::string key,
                               std::string safe_message,
                               std::vector<ServerDiagnosticField> fields) {
  return ServerDiagnostic{std::move(code),
                          std::move(key),
                          ServerDiagnosticSeverity::kError,
                          std::move(safe_message),
                          std::move(fields)};
}

}  // namespace scratchbird::server::sbps
