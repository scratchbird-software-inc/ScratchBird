// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

// SB_NATIVE_TEXT_CARRIER (2027-01-06; text slice 3, part B). The ENGINE's own refusals of the context-free text class that the parser (untrusted, but in practice the first to refuse) never lets through:
// ENGINE.NATIVE.TEXT_LITERAL_SLOT_LIMIT_EXCEEDED (prebind: more text demands than the third slot class) and ENGINE.NATIVE.TEXT_BYTES_EXCEEDED (finalize: one body over the per-literal budget, and bodies whose total
// is over the per-statement budget). Mirrors ia01_nullable_numeric_literal_admission_fixture.hpp: a REAL statement receipt, REAL negotiation, hand-built finalize frames, REAL finalization. Included INSIDE
// native_route_b_test.cpp (after the receipt fixture; uses its `api`, `bridge`, `Check`). The expected numbers are written here as constants, never read from the budget header (a header change is then caught).

inline void CheckTextLiteralEngineAdmission(sb_engine_session_t session, const api::EngineRequestContext& context, bool text_default_present) {
  namespace rt = scratchbird::engine::sblr;
  using Bytes = std::vector<std::uint8_t>;
  const auto RawUuid = [](const api::EngineUuid& value) { return value.bytes; };
  const auto U16 = [](Bytes* out, std::uint16_t v) { for (unsigned i = 0; i < 2; ++i) out->push_back(static_cast<std::uint8_t>(v >> (8 * i))); };
  const auto U32 = [](Bytes* out, std::uint32_t v) { for (unsigned i = 0; i < 4; ++i) out->push_back(static_cast<std::uint8_t>(v >> (8 * i))); };
  const auto U64 = [](Bytes* out, std::uint64_t v) { for (unsigned i = 0; i < 8; ++i) out->push_back(static_cast<std::uint8_t>(v >> (8 * i))); };
  bool failed = false;
  const auto Require = [&](bool condition, const std::string& what) { Check(condition, "(text engine fixture) " + what); if (!condition) failed = true; };
  const auto release_result = [](sb_engine_result_t& result) { if (result) (void)sb_engine_result_release(result); result = nullptr; };
  const auto diagnostic_of = [](sb_engine_result_t result) {
    std::string out;
    sb_engine_diagnostic_set_view_t diagnostics{};
    if (result && sb_engine_result_diagnostics(result, &diagnostics) == SB_ENGINE_STATUS_OK && diagnostics.diagnostic_count == 1) {
      out = std::string(diagnostics.diagnostics[0].symbolic_code.data, diagnostics.diagnostics[0].symbolic_code.size_bytes) + "|" +
            std::string(diagnostics.diagnostics[0].message_key.data, diagnostics.diagnostics[0].message_key.size_bytes);
    }
    return out;
  };
  struct Outcome { sb_engine_status_t negotiate = SB_ENGINE_STATUS_OK; std::string negotiate_diagnostic; std::vector<std::pair<std::string, std::string>> negotiate_fields; sb_engine_status_t finalize = SB_ENGINE_STATUS_OK; std::string finalize_diagnostic; bool reached_finalize = false; };
  // one statement of `bodies.size()` NON-NULL text demands (class 3, context 1, not nullable) with the given bodies; frames hand-built as the parser would build them
  const auto run = [&](const std::vector<std::string>& bodies, bool stop_after_prebind) {
    Outcome out;
    bridge::StatementContextAcquireRequest acquire;
    acquire.engine_context = &context;
    acquire.exact_transaction_uuid = context.transaction_uuid;
    bridge::StatementContextReceiptHandle receipt;
    bridge::StatementContextReceiptView view;
    sb_engine_result_t result = nullptr;
    Require(bridge::AcquireStatementContextReceipt(session, &acquire, &receipt, &view, &result) == SB_ENGINE_STATUS_OK, "real statement acquisition failed");
    release_result(result);
    rt::SblrLiteralPrebindRequestV1 request;
    request.preliminary_receipt_uuid = RawUuid(view.receipt_uuid);
    request.catalog_snapshot_uuid = RawUuid(view.literal_catalog_snapshot_uuid);
    request.catalog_generation = view.literal_catalog_generation;
    request.security_epoch = view.security_epoch;
    request.resource_epoch = view.resource_epoch;
    request.mga_snapshot_uuid = RawUuid(view.statement_snapshot_uuid);
    for (std::size_t index = 0; index < bodies.size(); ++index) {
      rt::SblrLiteralDemandV1 demand;
      demand.occurrence_id = index + 1; demand.lexical_class = 3; demand.context_class = 1; demand.nullable = false;
      const auto hash = rt::ComputeSblrTextLiteralLexicalSha256V1(reinterpret_cast<const std::uint8_t*>(bodies[index].data()), bodies[index].size());
      Require(hash.has_value(), "the text lexical hash is unavailable");
      if (!hash) break;
      demand.lexical_sha256 = *hash;
      request.demands.push_back(demand);
    }
    if (failed) return out;
    request.demand_sha256 = rt::ComputeSblrLiteralDemandSequenceSha256V1(request.demands);
    Bytes sblq;
    out.negotiate = bridge::NegotiateStatementLiteralDescriptorsV1(receipt, rt::EncodeSblrLiteralPrebindRequestV1(request), &sblq, &result);
    out.negotiate_diagnostic = diagnostic_of(result);
    {  // text slice 4 part 2: the engine's registered DATA FIELDS of the refusal, through the private bridge snapshot (the C diagnostic view does not carry them)
      scratchbird::server_engine_bridge::EngineDiagnosticSnapshot snapshot;
      if (result != nullptr && out.negotiate != SB_ENGINE_STATUS_OK && scratchbird::server_engine_bridge::CopyEngineDiagnosticSnapshot(result, 0, &snapshot))
        for (const auto& field : snapshot.fields) out.negotiate_fields.emplace_back(field.key, field.value);
    }
    release_result(result);
    if (out.negotiate != SB_ENGINE_STATUS_OK || stop_after_prebind) { (void)bridge::ReleaseStatementContextReceipt(receipt); return out; }
    out.reached_finalize = true;
    std::size_t offset = 160;
    std::vector<rt::SblrLiteralDescriptorProfileCodecResultV1> profiles;
    for (std::size_t index = 0; index < request.demands.size(); ++index) {
      Require(sblq.size() >= offset + 12, "negotiated mapping truncated");
      if (failed) break;
      const auto bytes = static_cast<std::uint32_t>(sblq[offset + 8]) | (static_cast<std::uint32_t>(sblq[offset + 9]) << 8) | (static_cast<std::uint32_t>(sblq[offset + 10]) << 16) | (static_cast<std::uint32_t>(sblq[offset + 11]) << 24);
      Require(sblq.size() >= offset + 12 + bytes, "negotiated mapping extent invalid");
      if (failed) break;
      profiles.push_back(rt::DecodeSblrLiteralDescriptorProfileV1(sblq.data() + offset + 12, bytes));
      Require(profiles.back().ok && profiles.back().profile.codec_id == "datatype.text.utf8.v1" && !profiles.back().profile.nullable, "the receipt-owned text profile is invalid");
      offset += 12 + bytes;
    }
    if (failed || profiles.size() != request.demands.size()) { failed = true; (void)bridge::ReleaseStatementContextReceipt(receipt); return out; }
    std::vector<rt::SblrExpressionLiteralNodeV1> nodes;
    std::vector<rt::SblrLiteralBoundAstNodeV1> asts;
    for (std::size_t index = 0; index < request.demands.size(); ++index) {
      const auto& profile = profiles[index].profile;
      rt::SblrExpressionLiteralNodeV1 node;
      node.node_id = static_cast<std::uint32_t>(7 + index); node.parent_operand_ordinal = static_cast<std::uint32_t>(index + 1);
      node.descriptor_uuid = profile.profile_uuid; node.descriptor_generation = profile.descriptor_generation;
      node.value_state = 0;
      node.literal_body.assign(bodies[index].begin(), bodies[index].end());
      nodes.push_back(node);
      rt::SblrLiteralBoundAstNodeV1 ast;
      ast.node_id = node.node_id; ast.parent_operand_ordinal = node.parent_operand_ordinal;
      ast.descriptor_uuid = node.descriptor_uuid; ast.descriptor_generation = node.descriptor_generation;
      ast.type_uuid = profile.type_uuid; ast.profile_uuid = profile.profile_uuid;
      ast.occurrence_id = request.demands[index].occurrence_id; ast.lexical_sha256 = request.demands[index].lexical_sha256; ast.nullable = false;
      asts.push_back(ast);
    }
    rt::SblrExpressionNodeTableV1 table; table.nodes = nodes;
    const auto sbxn = rt::EncodeSblrExpressionNodeTableV1(table);
    Require(!sbxn.empty(), "the node table encoding failed (a body above the node format's maximum cannot be framed)");
    rt::SblrLiteralBoundAstV1 bound;
    bound.preliminary_receipt_uuid = request.preliminary_receipt_uuid; bound.demand_sha256 = request.demand_sha256; bound.nodes = asts;
    const auto sbba = rt::EncodeSblrLiteralBoundAstV1(bound);
    Require(!sbba.empty(), "the bound AST encoding failed");
    if (failed) { (void)bridge::ReleaseStatementContextReceipt(receipt); return out; }
    Bytes sblf{'S', 'B', 'L', 'F'};
    U16(&sblf, 1); U16(&sblf, 208);
    U32(&sblf, static_cast<std::uint32_t>(208 + sbba.size() + sbxn.size())); U32(&sblf, 0);
    sblf.insert(sblf.end(), request.preliminary_receipt_uuid.begin(), request.preliminary_receipt_uuid.end());
    sblf.insert(sblf.end(), request.demand_sha256.begin(), request.demand_sha256.end());
    sblf.insert(sblf.end(), sblq.begin() + 128, sblq.begin() + 160);
    const auto ast_hash = rt::ComputeSblrLiteralBoundAstSha256V1(sbba);
    sblf.insert(sblf.end(), ast_hash.begin(), ast_hash.end());
    const auto table_hash = scratchbird::core::hash::ComputeSha256Digest(sbxn);
    Require(table_hash.ok(), "the table hash is unavailable");
    sblf.insert(sblf.end(), table_hash.digest.begin(), table_hash.digest.end());
    U64(&sblf, request.catalog_generation); U64(&sblf, request.security_epoch); U64(&sblf, request.resource_epoch);
    sblf.insert(sblf.end(), request.mga_snapshot_uuid.begin(), request.mga_snapshot_uuid.end());
    U32(&sblf, static_cast<std::uint32_t>(sbba.size())); U32(&sblf, static_cast<std::uint32_t>(sbxn.size()));
    sblf.insert(sblf.end(), sbba.begin(), sbba.end()); sblf.insert(sblf.end(), sbxn.begin(), sbxn.end());
    Bytes admission{0xff};
    out.finalize = bridge::FinalizeStatementLiteralBindingV1(receipt, sblf, &admission, &result);
    out.finalize_diagnostic = diagnostic_of(result);
    release_result(result);
    Require(bridge::ReleaseStatementContextReceipt(receipt) == SB_ENGINE_STATUS_OK, "receipt cleanup failed");
    return out;
  };
  if (!text_default_present) {
    // a database with NO text default: the prebind-time reader check refuses ONE text demand with the engine's own code (the parser sees only the generic negotiation refusal)
    const auto one = run({"a"}, true);
    Require(one.negotiate == SB_ENGINE_STATUS_UNSUPPORTED && one.negotiate_diagnostic == "ENGINE.NATIVE.TEXT_PROFILE_REQUIRED|sblr.literal_prebind.text_profile_unavailable",
            "one text demand on a database with no text default is refused ENGINE.NATIVE.TEXT_PROFILE_REQUIRED at prebind: " + std::string(sb_engine_status_name(one.negotiate)) + " " + one.negotiate_diagnostic);
    // text slice 4 part 2: the engine's data fields (reader_code, reader_key) are visible through the bridge snapshot and the server's closed registry forwards exactly those two
    std::string reader_key;
    for (const auto& [key, value] : one.negotiate_fields) if (key == "reader_key") reader_key = value;
    Require(reader_key == "catalog.resource.text_profile_required", "the engine's data field reader_key names the reader's cause: `" + reader_key + "`");
    std::vector<scratchbird::server::ServerDiagnosticField> candidates;
    for (const auto& [key, value] : one.negotiate_fields) candidates.push_back({key, value});
    const auto forwarded = scratchbird::server::ForwardedNegotiationRefusalForTest("ENGINE.NATIVE.TEXT_PROFILE_REQUIRED", candidates);
    Require(forwarded.has_value() && forwarded->first == "ENGINE.NATIVE.TEXT_PROFILE_REQUIRED" && forwarded->second.size() == 2 &&
                forwarded->second[0].key == "reader_code" && forwarded->second[1].key == "reader_key" && forwarded->second[1].value == "catalog.resource.text_profile_required",
            "the server forwards ENGINE.NATIVE.TEXT_PROFILE_REQUIRED with exactly reader_code and reader_key");
    {  // the REAL IPC encoder keeps the code and EVERY registered field of the forwarded diagnostic (no public-field redaction): the SBPS message vector of the same diagnostic
      namespace sbps = scratchbird::server::sbps;
      const auto diagnostic = sbps::IpcDiagnostic(forwarded->first, "parser_server_ipc.literal_prebind_refused", "Literal descriptor negotiation was refused.", forwarded->second);
      std::array<std::uint8_t, 16> request{};
      const auto encoded = sbps::EncodeMessageVectorSet({diagnostic}, request, false);
      const auto codes = sbps::DecodeMessageVectorDiagnosticCodes(encoded);
      const std::uint16_t field_count = encoded.size() > 64 + 103 ? static_cast<std::uint16_t>(encoded[64 + 102] | (encoded[64 + 103] << 8)) : 0xffff;
      Require(codes.size() == 1 && codes[0] == "ENGINE.NATIVE.TEXT_PROFILE_REQUIRED" && encoded.size() > 12 && encoded[8] == 0 && field_count == 2,
              "the SBPS message vector (the real server-to-parser IPC encoding) carries the forwarded code and both registered fields without redaction");
    }
    {  // the closed registry (text slice 4 part 2): only the four text codes forward; any other code keeps the generic refusal; a field value that is not a machine token / digit run is dropped, never forwarded
      using Fields = std::vector<scratchbird::server::ServerDiagnosticField>;
      for (const char* code : {"SBLR.OPERAND_INVALID", "DATATYPE.DESCRIPTOR.INVALID", "ENGINE.STATEMENT_CONTEXT.IDENTITY_UNAVAILABLE", "ENGINE.NATIVE.TEXT_BYTES_EXCEEDED", "ENGINE.NATIVE.RESULT_ROW_BOUND_EXCEEDED", "SECURITY.ACCESS_DENIED", ""})
        Require(!scratchbird::server::ForwardedNegotiationRefusalForTest(code, Fields{{"reader_key", "x"}, {"literal_class", "text"}}).has_value(), std::string("a non-allow-listed code `") + code + "` is not forwarded");
      const auto required = scratchbird::server::ForwardedNegotiationRefusalForTest("ENGINE.NATIVE.TEXT_PROFILE_REQUIRED", Fields{{"reader_code", "a b"}, {"reader_key", "free prose here"}, {"engine_status", "UNSUPPORTED"}, {"detail", "x"}});
      Require(required.has_value() && required->second.empty(), "a reader field that is prose (a space) or unregistered is dropped, never forwarded");
      const auto not_native = scratchbird::server::ForwardedNegotiationRefusalForTest("ENGINE.NATIVE.TEXT_CONTEXT_NOT_NATIVE", Fields{{"reader_key", "catalog.x"}, {"literal_count", "1"}});
      Require(not_native.has_value() && not_native->first == "ENGINE.NATIVE.TEXT_CONTEXT_NOT_NATIVE" && not_native->second.empty(), "TEXT_CONTEXT_NOT_NATIVE forwards with NO data field");
      const auto unresolved = scratchbird::server::ForwardedNegotiationRefusalForTest("ENGINE.NATIVE.TEXT_PROFILE_UNRESOLVED", Fields{{"reader_code", "CATALOG.RESOURCE.X"}, {"reader_key", "catalog.resource.y"}});
      Require(unresolved.has_value() && unresolved->second.size() == 2, "TEXT_PROFILE_UNRESOLVED forwards its two registered fields");
      const auto slots = scratchbird::server::ForwardedNegotiationRefusalForTest("ENGINE.NATIVE.TEXT_LITERAL_SLOT_LIMIT_EXCEEDED", Fields{{"literal_class", "numeric"}, {"literal_count", "33x"}, {"slot_limit", "99999999999"}});
      Require(slots.has_value() && slots->second.empty(), "slot-limit fields with a wrong class, a non-digit or an over-long digit run are dropped");
    }
    return;
  }
  // constants written here (the budget header is NOT read): per literal 65,244 bytes, per statement 8 x 65,244 = 521,952 bytes, 32 text slots
  constexpr std::size_t kLiteral = 65244, kSlots = 32;
  // ---- the slot class: 32 demands negotiate, 33 are refused by the ENGINE (prebind), whatever the parser did ----
  const auto slots32 = run(std::vector<std::string>(kSlots, "a"), true);
  Require(slots32.negotiate == SB_ENGINE_STATUS_OK, "32 text demands (the slot limit) negotiate: " + std::string(sb_engine_status_name(slots32.negotiate)) + " " + slots32.negotiate_diagnostic);
  const auto slots33 = run(std::vector<std::string>(kSlots + 1, "a"), true);
  Require(slots33.negotiate == SB_ENGINE_STATUS_UNSUPPORTED && slots33.negotiate_diagnostic == "ENGINE.NATIVE.TEXT_LITERAL_SLOT_LIMIT_EXCEEDED|sblr.literal_prebind.text_slot_limit_exceeded",
          "33 text demands are refused ENGINE.NATIVE.TEXT_LITERAL_SLOT_LIMIT_EXCEEDED at prebind: " + std::string(sb_engine_status_name(slots33.negotiate)) + " " + slots33.negotiate_diagnostic);
  {  // text slice 4 part 2: the engine's data fields of the slot refusal (the C view never showed them) and the server's closed registry: exactly these three, nothing else
    std::map<std::string, std::string> fields(slots33.negotiate_fields.begin(), slots33.negotiate_fields.end());
    Require(fields["literal_class"] == "text" && fields["literal_count"] == "33" && fields["slot_limit"] == "32" && fields.size() == 3,
            "the slot refusal carries literal_class=text, literal_count=33, slot_limit=32 and nothing else");
    std::vector<scratchbird::server::ServerDiagnosticField> candidates;
    for (const auto& [key, value] : slots33.negotiate_fields) candidates.push_back({key, value});
    candidates.push_back({"bytes", "9"});            // not registered for this code: dropped
    candidates.push_back({"detail", "free text"});   // not registered: dropped
    const auto forwarded = scratchbird::server::ForwardedNegotiationRefusalForTest("ENGINE.NATIVE.TEXT_LITERAL_SLOT_LIMIT_EXCEEDED", candidates);
    Require(forwarded.has_value() && forwarded->second.size() == 3 && forwarded->second[0].key == "literal_class" && forwarded->second[1].key == "literal_count" && forwarded->second[1].value == "33" &&
                forwarded->second[2].key == "slot_limit" && forwarded->second[2].value == "32",
            "the server forwards the slot refusal with exactly its three registered fields (an unregistered field is dropped)");
  }
  // ---- the per-literal budget: a body of exactly 65,244 bytes finalizes; one byte more is refused by the ENGINE at finalize ----
  const auto at_edge = run({std::string(kLiteral, 'x')}, false);
  Require(at_edge.reached_finalize && at_edge.finalize == SB_ENGINE_STATUS_OK, "a 65,244-byte body finalizes: " + std::string(sb_engine_status_name(at_edge.finalize)) + " " + at_edge.finalize_diagnostic);
  const auto over_literal = run({std::string(kLiteral + 1, 'x')}, false);
  Require(over_literal.reached_finalize && over_literal.finalize == SB_ENGINE_STATUS_INVALID_ARGUMENT &&
              over_literal.finalize_diagnostic == "ENGINE.NATIVE.TEXT_BYTES_EXCEEDED|sblr.literal_finalize.text_bytes_exceeded",
          "a 65,245-byte body is refused ENGINE.NATIVE.TEXT_BYTES_EXCEEDED at finalize (per literal): " + std::string(sb_engine_status_name(over_literal.finalize)) + " " + over_literal.finalize_diagnostic);
  // ---- the per-statement budget: eight 65,244-byte bodies (521,952) finalize; eight and one more byte are refused ----
  const auto eight = run(std::vector<std::string>(8, std::string(kLiteral, 'y')), false);
  Require(eight.reached_finalize && eight.finalize == SB_ENGINE_STATUS_OK, "eight 65,244-byte bodies (the statement budget) finalize: " + std::string(sb_engine_status_name(eight.finalize)) + " " + eight.finalize_diagnostic);
  auto nine_bodies = std::vector<std::string>(8, std::string(kLiteral, 'y'));
  nine_bodies.push_back("z");
  const auto nine = run(nine_bodies, false);
  Require(nine.reached_finalize && nine.finalize == SB_ENGINE_STATUS_INVALID_ARGUMENT &&
              nine.finalize_diagnostic == "ENGINE.NATIVE.TEXT_BYTES_EXCEEDED|sblr.literal_finalize.text_bytes_exceeded",
          "eight 65,244-byte bodies and one more byte are refused ENGINE.NATIVE.TEXT_BYTES_EXCEEDED at finalize (per statement): " + std::string(sb_engine_status_name(nine.finalize)) + " " + nine.finalize_diagnostic);
}
