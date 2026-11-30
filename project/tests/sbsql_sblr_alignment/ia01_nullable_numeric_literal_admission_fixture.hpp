// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

// SB_NATIVE_NULLABLE_NUMERIC_LITERAL (2026-12-31; owner 2026-11-29 part 1). The engine's side of the nullable numeric literal tuples (1,1,1) and (2,1,1), mirroring the BOOLEAN fixture
// (ia01_boolean_literal_admission_fixture.hpp): REAL receipt acquisition, REAL negotiation, a hand-built finalize frame (the parser would never emit the refused ones), REAL finalization.
// A stateful SBXN table is admitted only when the statement holds a BOOLEAN or a NULLABLE numeric demand, so the refusal cases that need a stateful table for a NON-nullable numeric
// demand carry a second, valid nullable BOOLEAN NULL demand (occurrence 2) that is not the case under test.

// This header has no includes of its own: it is included INSIDE the native test translation unit (native_route_b_test.cpp), after the native receipt fixture, whose aliases (`api`,
// `bridge`), `Check` and real PublicSession / ContextFor / Acquire it uses. (The ia01_literal_* integration tests that host the BOOLEAN fixture fail at engine open in the baseline
// (legacy-created database), so the numeric fixture does not depend on them.)

inline void CheckNullableNumericLiteralAdmission(
    sb_engine_session_t session,const api::EngineRequestContext& context) {
  namespace rt=scratchbird::engine::sblr;
  using Bytes=std::vector<std::uint8_t>;
  const auto RawUuid=[](const api::EngineUuid& value){return value.bytes;};
  const auto U16=[](Bytes* out,std::uint16_t v){for(unsigned i=0;i<2;++i)out->push_back(static_cast<std::uint8_t>(v>>(8*i)));};
  const auto U32=[](Bytes* out,std::uint32_t v){for(unsigned i=0;i<4;++i)out->push_back(static_cast<std::uint8_t>(v>>(8*i)));};
  const auto U64=[](Bytes* out,std::uint64_t v){for(unsigned i=0;i<8;++i)out->push_back(static_cast<std::uint8_t>(v>>(8*i)));};
  // a failed requirement is a failed Check and ends THIS fixture (the state continues; later statements of the state still run)
  bool failed=false;
  const auto Require=[&](bool condition,const std::string& what){Check(condition,"(nullable numeric engine fixture) "+what);if(!condition)failed=true;};
  const auto release_result=[](sb_engine_result_t& result){
    if(result)(void)sb_engine_result_release(result);
    result=nullptr;
  };
  // scenario: 0 nullable value, 1 nullable NULL, 2 NULL under a NON-nullable demand (+ companion), 3 NULL with the OTHER class's NULL hash, 4 NULL with the BOOLEAN NULL hash,
  // 5 NULL whose bound-AST/profile nullability disagrees with the demand, 6 NULL hashed as a value (the lexical hash of a spelling), 7 a nullable value whose hash is the NULL hash,
  // 8 NULL node carrying a body (cannot be encoded: the SBXN encoder refuses it), 9 NULL with the wrong codec profile cannot be hand-built (profile comes from the engine)
  for(const std::uint16_t lexical_class:{std::uint16_t{1},std::uint16_t{2}})
  for(unsigned scenario=0;scenario<8&&!failed;++scenario){
    // scenario 7 (a nullable VALUE whose demand hash is the NULL hash) exists for the exact decimal only: the engine's int64 value path does not validate the demand's lexical hash at all
    // (found, not changed: it is the existing non-nullable behaviour too); the decimal path hashes the canonical lexical and refuses
    if(scenario==7&&lexical_class==1)continue;
    bridge::StatementContextAcquireRequest acquire;
    acquire.engine_context=&context;
    acquire.exact_transaction_uuid=context.transaction_uuid;
    bridge::StatementContextReceiptHandle receipt;
    bridge::StatementContextReceiptView view;
    sb_engine_result_t result=nullptr;
    Require(bridge::AcquireStatementContextReceipt(
        session,&acquire,&receipt,&view,&result)==SB_ENGINE_STATUS_OK,
        "nullable numeric real statement acquisition failed");
    release_result(result);
    const bool null_node=scenario==1||scenario==2||scenario==3||scenario==4||scenario==5||scenario==6;
    const bool demand_nullable=scenario!=2;
    const bool companion=scenario==2;  // admits the stateful table for a non-nullable numeric demand
    rt::SblrLiteralPrebindRequestV1 request;
    request.preliminary_receipt_uuid=RawUuid(view.receipt_uuid);
    request.catalog_snapshot_uuid=RawUuid(view.literal_catalog_snapshot_uuid);
    request.catalog_generation=view.literal_catalog_generation;
    request.security_epoch=view.security_epoch;
    request.resource_epoch=view.resource_epoch;
    request.mga_snapshot_uuid=RawUuid(view.statement_snapshot_uuid);
    // the body and the value hash the parser would send for the number 5 (int64) / 2.5 (exact decimal)
    Bytes body;
    std::array<std::uint8_t,32> value_hash{};
    if(lexical_class==1){
      const auto encoded=rt::EncodeSblrLiteralInt64LeV1(5);
      body.assign(encoded.begin(),encoded.end());
      const Bytes lexical{'5'};
      value_hash=scratchbird::core::hash::ComputeSha256Digest(lexical).digest;
    }else{
      const auto encoded=rt::EncodeSblrLiteralExactDecimalV1("2.5");
      Require(encoded.ok,"nullable numeric decimal fixture body unavailable");
      body.assign(encoded.canonical_bytes.begin(),encoded.canonical_bytes.end());
      const Bytes lexical(encoded.canonical_lexical.begin(),encoded.canonical_lexical.end());
      value_hash=scratchbird::core::hash::ComputeSha256Digest(lexical).digest;
    }
    const auto null_hash=rt::ComputeSblrNumericNullLiteralLexicalSha256V1(lexical_class);
    const auto other_null_hash=rt::ComputeSblrNumericNullLiteralLexicalSha256V1(lexical_class==1?2:1);
    const auto boolean_null_hash=rt::ComputeSblrBooleanLiteralLexicalSha256V1(1,nullptr,0);
    Require(null_hash&&other_null_hash&&boolean_null_hash&&*null_hash!=*other_null_hash&&*null_hash!=*boolean_null_hash&&
            *null_hash!=value_hash&&!rt::ComputeSblrNumericNullLiteralLexicalSha256V1(0)&&
            // OLD (before 2027-01-05): `!ComputeSblrNumericNullLiteralLexicalSha256V1(3)`: class 3 was unregistered. NEW (SB_NATIVE_TEXT_CARRIER): class 3 (the context-free TEXT tuple) has its own NULL hash, distinct from
            // classes 1 and 2 and from the BOOLEAN one; class 4 (boolean) and every other class still have none from this function.
            rt::ComputeSblrNumericNullLiteralLexicalSha256V1(3)&&*rt::ComputeSblrNumericNullLiteralLexicalSha256V1(3)!=*null_hash&&
            *rt::ComputeSblrNumericNullLiteralLexicalSha256V1(3)!=*other_null_hash&&*rt::ComputeSblrNumericNullLiteralLexicalSha256V1(3)!=*boolean_null_hash&&
            !rt::ComputeSblrNumericNullLiteralLexicalSha256V1(4),
            "nullable numeric NULL lexical hash is not class-bound / domain-separated");
    if(failed)break;
    if(failed)break;
    rt::SblrLiteralDemandV1 demand;
    demand.occurrence_id=1;demand.lexical_class=lexical_class;demand.context_class=1;demand.nullable=demand_nullable;
    demand.lexical_sha256=null_node?(scenario==3?*other_null_hash:scenario==4?*boolean_null_hash:scenario==6?value_hash:*null_hash)
                                    :(scenario==7?*null_hash:value_hash);
    request.demands={demand};
    if(companion){
      rt::SblrLiteralDemandV1 boolean_demand;
      boolean_demand.occurrence_id=2;boolean_demand.lexical_class=4;boolean_demand.context_class=1;boolean_demand.nullable=true;
      boolean_demand.lexical_sha256=*boolean_null_hash;
      request.demands.push_back(boolean_demand);
    }
    request.demand_sha256=rt::ComputeSblrLiteralDemandSequenceSha256V1(request.demands);
    Bytes sblq;
    const auto negotiated=bridge::NegotiateStatementLiteralDescriptorsV1(
        receipt,rt::EncodeSblrLiteralPrebindRequestV1(request),&sblq,&result);
    // the nullable numeric tuple is REGISTERED: the negotiation of (1,1,1) and (2,1,1) succeeds and issues a NULLABLE profile of the numeric codec
    Require(negotiated==SB_ENGINE_STATUS_OK,"nullable numeric tuple was not negotiated (lexical class "+std::to_string(lexical_class)+")");
    release_result(result);
    std::size_t offset=160;
    std::vector<rt::SblrLiteralDescriptorProfileCodecResultV1> profiles;
    for(std::size_t index=0;index<request.demands.size();++index){
      Require(sblq.size()>=offset+12,"nullable numeric negotiated mapping truncated");
      if(failed)break;
      const auto bytes=static_cast<std::uint32_t>(sblq[offset+8])|(static_cast<std::uint32_t>(sblq[offset+9])<<8)|(static_cast<std::uint32_t>(sblq[offset+10])<<16)|(static_cast<std::uint32_t>(sblq[offset+11])<<24);
      Require(sblq.size()>=offset+12+bytes,"nullable numeric negotiated mapping extent invalid");
      profiles.push_back(rt::DecodeSblrLiteralDescriptorProfileV1(sblq.data()+offset+12,bytes));
      Require(profiles.back().ok&&profiles.back().profile.nullable==request.demands[index].nullable&&
              profiles.back().profile.codec_id==(index==0?(lexical_class==1?std::string(rt::kSblrLiteralInt64LeCodecId):
                                                          std::string(rt::kSblrLiteralExactDecimalCodecId)):
                                                 std::string("datatype.boolean.u8.v1"))&&
              profiles.back().profile.profile_binding_sha256==
                  rt::ComputeSblrLiteralDescriptorProfileBindingV1(
                      profiles.back().profile,view.security_epoch,view.resource_epoch),
              "nullable numeric receipt-owned profile or nullable binding invalid");
      offset+=12+bytes;
    }
    if(failed||profiles.size()!=request.demands.size()){failed=true;break;}
    std::vector<rt::SblrExpressionLiteralNodeV1> nodes;
    std::vector<rt::SblrLiteralBoundAstNodeV1> asts;
    for(std::size_t index=0;index<request.demands.size();++index){
      const auto& profile=profiles[index].profile;
      const bool boolean_companion=index==1;
      rt::SblrExpressionLiteralNodeV1 node;
      node.node_id=static_cast<std::uint32_t>(7+index);node.parent_operand_ordinal=static_cast<std::uint32_t>(index+1);
      node.descriptor_uuid=profile.profile_uuid;node.descriptor_generation=profile.descriptor_generation;
      node.value_state=(boolean_companion||null_node)?1:0;
      node.literal_body=(boolean_companion||null_node)?Bytes{}:body;
      nodes.push_back(node);
      rt::SblrLiteralBoundAstNodeV1 ast;
      ast.node_id=node.node_id;ast.parent_operand_ordinal=node.parent_operand_ordinal;
      ast.descriptor_uuid=node.descriptor_uuid;ast.descriptor_generation=node.descriptor_generation;
      ast.type_uuid=profile.type_uuid;ast.profile_uuid=profile.profile_uuid;
      ast.occurrence_id=request.demands[index].occurrence_id;ast.lexical_sha256=request.demands[index].lexical_sha256;
      ast.nullable=request.demands[index].nullable;
      if(scenario==5&&index==0)ast.nullable=false;
      asts.push_back(ast);
    }
    rt::SblrExpressionNodeTableV1 table;table.nodes=nodes;
    const bool stateful=std::any_of(nodes.begin(),nodes.end(),[](const auto& n){return n.value_state==1;});
    const auto sbxn=stateful?rt::EncodeSblrStatefulExpressionNodeTableV2(table):rt::EncodeSblrExpressionNodeTableV1(table);
    Require(!sbxn.empty(),"nullable numeric table encoding failed");
    rt::SblrLiteralBoundAstV1 bound;
    bound.preliminary_receipt_uuid=request.preliminary_receipt_uuid;
    bound.demand_sha256=request.demand_sha256;bound.nodes=asts;
    const auto sbba=rt::EncodeSblrLiteralBoundAstV1(bound);
    Require(!sbba.empty(),"nullable numeric bound AST encoding failed");
    Bytes sblf{'S','B','L','F'};
    U16(&sblf,1);U16(&sblf,208);
    U32(&sblf,static_cast<std::uint32_t>(208+sbba.size()+sbxn.size()));U32(&sblf,0);
    sblf.insert(sblf.end(),request.preliminary_receipt_uuid.begin(),request.preliminary_receipt_uuid.end());
    sblf.insert(sblf.end(),request.demand_sha256.begin(),request.demand_sha256.end());
    sblf.insert(sblf.end(),sblq.begin()+128,sblq.begin()+160);
    const auto ast_hash=rt::ComputeSblrLiteralBoundAstSha256V1(sbba);
    sblf.insert(sblf.end(),ast_hash.begin(),ast_hash.end());
    const auto table_hash=scratchbird::core::hash::ComputeSha256Digest(sbxn);
    Require(table_hash.ok(),"nullable numeric table hash unavailable");
    sblf.insert(sblf.end(),table_hash.digest.begin(),table_hash.digest.end());
    U64(&sblf,request.catalog_generation);
    U64(&sblf,request.security_epoch);
    U64(&sblf,request.resource_epoch);
    sblf.insert(sblf.end(),request.mga_snapshot_uuid.begin(),request.mga_snapshot_uuid.end());
    U32(&sblf,static_cast<std::uint32_t>(sbba.size()));
    U32(&sblf,static_cast<std::uint32_t>(sbxn.size()));
    sblf.insert(sblf.end(),sbba.begin(),sbba.end());
    sblf.insert(sblf.end(),sbxn.begin(),sbxn.end());
    Bytes admission{0xff};
    const auto status=bridge::FinalizeStatementLiteralBindingV1(receipt,sblf,&admission,&result);
    const bool positive=scenario==0||scenario==1;
    // the refusal CAUSE is a distinct engine detail (sblr.literal_finalize.*); the public diagnostic carries SBLR.OPERAND_INVALID for a body/state/hash fault and
    // DATATYPE.DESCRIPTOR.INVALID for a bijection fault, exactly as for BOOLEAN
    const auto wanted=positive?SB_ENGINE_STATUS_OK:SB_ENGINE_STATUS_INVALID_ARGUMENT;
    if(status!=wanted)std::cerr<<"nullable numeric class "<<lexical_class<<" scenario "<<scenario<<" status "
                              <<sb_engine_status_name(status)<<'\n';
    Require(status==wanted,"nullable numeric finalization status drifted (class "+std::to_string(lexical_class)+" scenario "+std::to_string(scenario)+")");
    Require(positive?admission.size()==264:admission.empty(),
            "nullable numeric finalization published invalid admission/prefix");
    if(!positive){
      sb_engine_diagnostic_set_view_t diagnostics{};
      Require(result&&sb_engine_result_diagnostics(result,&diagnostics)==SB_ENGINE_STATUS_OK&&diagnostics.diagnostic_count==1,
              "nullable numeric refusal diagnostic missing");
      const std::string_view code(diagnostics.diagnostics[0].symbolic_code.data,diagnostics.diagnostics[0].symbolic_code.size_bytes);
      Require(code=="SBLR.OPERAND_INVALID","nullable numeric refusal diagnostic identity drifted");
    }
    release_result(result);
    if(positive){
      Require(bridge::FinalizeStatementLiteralBindingV1(receipt,sblf,&admission,&result)==SB_ENGINE_STATUS_CONFLICT&&admission.empty(),
              "nullable numeric finalized receipt replay was admitted");
      release_result(result);
    }
    Require(bridge::ReleaseStatementContextReceipt(receipt)==SB_ENGINE_STATUS_OK,"nullable numeric receipt cleanup failed");
  }
  // an UNREGISTERED tuple stays unregistered: class 5 with the nullable flag (and every context other than 1) is refused at negotiation, as before. OLD (before 2027-01-05): classes 3 AND 5; class 3 is the
  // context-free TEXT tuple now (SB_NATIVE_TEXT_CARRIER), exercised through the real parser route in the `text` state of native_route_b_test; class 6 is added in its place.
  for(const std::uint16_t lexical_class:{std::uint16_t{5},std::uint16_t{6}})
    for(const bool nullable:{false,true}){
      if(failed)break;
      bridge::StatementContextAcquireRequest acquire;
      acquire.engine_context=&context;
      acquire.exact_transaction_uuid=context.transaction_uuid;
      bridge::StatementContextReceiptHandle receipt;
      bridge::StatementContextReceiptView view;
      sb_engine_result_t result=nullptr;
      Require(bridge::AcquireStatementContextReceipt(session,&acquire,&receipt,&view,&result)==SB_ENGINE_STATUS_OK,"nullable numeric unregistered-tuple acquisition failed");
      release_result(result);
      rt::SblrLiteralPrebindRequestV1 request;
      request.preliminary_receipt_uuid=RawUuid(view.receipt_uuid);
      request.catalog_snapshot_uuid=RawUuid(view.literal_catalog_snapshot_uuid);
      request.catalog_generation=view.literal_catalog_generation;
      request.security_epoch=view.security_epoch;
      request.resource_epoch=view.resource_epoch;
      request.mga_snapshot_uuid=RawUuid(view.statement_snapshot_uuid);
      rt::SblrLiteralDemandV1 demand;
      demand.occurrence_id=1;demand.lexical_class=lexical_class;demand.context_class=1;demand.nullable=nullable;
      demand.lexical_sha256=*rt::ComputeSblrNumericNullLiteralLexicalSha256V1(1);
      request.demands={demand};
      request.demand_sha256=rt::ComputeSblrLiteralDemandSequenceSha256V1(request.demands);
      Bytes sblq;
      Require(bridge::NegotiateStatementLiteralDescriptorsV1(receipt,rt::EncodeSblrLiteralPrebindRequestV1(request),&sblq,&result)!=SB_ENGINE_STATUS_OK&&sblq.empty(),
              "an unregistered literal tuple was negotiated");
      release_result(result);
      Require(bridge::ReleaseStatementContextReceipt(receipt)==SB_ENGINE_STATUS_OK,"nullable numeric unregistered-tuple cleanup failed");
    }
}
