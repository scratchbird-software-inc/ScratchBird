// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
// Actual native storage fixture; no namespace/profile/security grant asserted.
namespace {
void NativeNamedCreationChecks(const db::NativeCreationCatalogSeed& supplied) {
  namespace c=scratchbird::core::catalog;
  using E=c::CatalogNamedCreationError;
  const auto request=Request();const auto example=MetricSeed(request);
  struct Names {
    c::CatalogMetadataVersion vector_metadata;
    c::CatalogNameVector vector;
    std::array<c::CatalogMetadataVersion,2> metadata;
    std::array<c::CatalogNameEntry,2> entries;
    std::array<c::CatalogCreationNameEntryInput,2> input_entries;
  };
  std::vector<Names> names(supplied[0].size());
  std::vector<c::CatalogNamedCreationInput> inputs;
  for(unsigned at=0;at<names.size();++at) {
    const auto& definition=supplied[0][at].metadata;auto& n=names[at];
    // Q261(b) = 1 (2026-11-18): the seed's vector identity for this object (native_creation_catalog_checks.hpp, Id(720+index)); was definition.name_vector_uuid.
    const scratchbird::core::platform::TypedUuid name_vector{UuidKind::object,Id(720+at)};
    n.vector_metadata=example[1][0].metadata;
    n.vector_metadata.record.header.object_uuid=name_vector;
    n.vector_metadata.record.header.row_uuid={UuidKind::row,Id(18000+3*at)};
    n.vector_metadata.record.header.parent_uuid=definition.record.header.object_uuid;
    /* SB_CATALOG_NO_NAME_REFERENCE (Q248 = 1; Q261(b) = 1, 2026-11-18): no default_name_uuid, no name_vector_uuid */
    n.vector_metadata.security_policy_uuid=definition.security_policy_uuid;
    n.vector=std::get<c::CatalogNameVector>(*example[1][0].name);
    n.vector.name_vector_uuid=name_vector;n.vector.object_uuid=definition.record.header.object_uuid;
    /* SB_NATIVE_NAME_DEFAULTS_ON_ENTRIES (owner Q228 revisited): no vector default */n.vector.security_policy_uuid=definition.security_policy_uuid;
    n.vector.object_kind=definition.record.header.kind;
    for(unsigned alias=0;alias<2;++alias) {
      auto& m=n.metadata[alias];auto& e=n.entries[alias];
      m=example[1][1].metadata;m.record.header.row_uuid={UuidKind::row,Id(18001+3*at+alias)};
      m.record.header.object_uuid=alias?scratchbird::core::platform::TypedUuid{UuidKind::object,Id(19000+at)}:scratchbird::core::platform::TypedUuid{UuidKind::object,Id(19500+at)};  // SB_CATALOG_NO_NAME_REFERENCE (Q248): was definition.default_name_uuid
      m.record.header.parent_uuid=name_vector;
      m.security_policy_uuid=definition.security_policy_uuid;
      e=std::get<c::CatalogNameEntry>(*example[1][1].name);
      e.name_entry_uuid=m.record.header.object_uuid;e.name_vector_uuid=name_vector;
      e.object_uuid=definition.record.header.object_uuid;e.object_kind=definition.record.header.kind;
      e.security_policy_uuid=definition.security_policy_uuid;e.language_uuid=c::CatalogLanguageIdentity(alias?c::kCatalogLanguage_de_DE:c::kCatalogLanguage_en_US);
      e.name_class=alias?c::CatalogNameClass::alias:c::CatalogNameClass::primary;
      e.raw_name_text=(alias?"de_":"en_")+std::to_string(static_cast<unsigned>(definition.object_subtype))+"_"+std::to_string(at);
      e.default_for_object=!alias;e.default_for_language=true;
      // Supplied fixture profile-derived material, not production admission.
      n.input_entries[alias]={&m,&e};
    }
    inputs.push_back({&definition,&n.vector_metadata,&n.vector,n.input_entries});
  }
  const c::CatalogNamedCreationLimits limits{4*inputs.size(),4*1024*1024};
  const auto assemble=[&](const auto& values,c::CatalogNamedCreationLimits bound) {
    return c::AssembleLocalNamedCreationRecords(request.bootstrap.database_uuid,
        request.creator.transaction_uuid,c::kCatalogLanguage_en_US,values,bound);
  };
  const auto made=assemble(inputs,limits);
  Check(made.ok()&&inputs.size()%4==0&&made.records->definitions.size()==inputs.size()&&made.records->names.size()==3*inputs.size(),
      "every selected metric family has complete supplied default and localized alias names");
  const auto exact=c::CatalogNamedCreationLimits{limits.maximum_records,made.records->encoded_bytes};
  Check(assemble(inputs,exact).ok(),"exact complete encoded extent accepts the whole named package");
  const auto bytes_short=assemble(inputs,{limits.maximum_records,exact.maximum_encoded_bytes-1});
  const auto rows_short=assemble(inputs,{limits.maximum_records-1,exact.maximum_encoded_bytes});
  Check(bytes_short.error==E::resource_exhausted&&!bytes_short.records&&
      rows_short.error==E::resource_exhausted&&!rows_short.records,"one-short byte/record ceilings expose no partial package");
  {
    auto scoped=inputs;auto alias=names.back();
    for(unsigned i=0;i<2;++i)alias.input_entries[i]={&alias.metadata[i],&alias.entries[i]};
    alias.metadata[1].security_policy_uuid={UuidKind::object,Id(35000)};
    alias.metadata[1].owning_schema_uuid={UuidKind::schema,Id(35002)};
    alias.entries[1].security_policy_uuid=alias.metadata[1].security_policy_uuid;
    alias.entries[1].parent_schema_uuid=alias.metadata[1].owning_schema_uuid;
    alias.entries[1].scope_uuid={UuidKind::object,Id(35001)};
    scoped.back().entries=alias.input_entries;
    const auto retained=assemble(scoped,limits);
    Check(retained.ok()&&std::get<c::CatalogNameEntry>(*retained.records->names.back().name).scope_uuid.value==Id(35001),
        "supplied aliases retain independent scope/disclosure policy without inferring permission");
  }
  for(unsigned fault=0;fault<12;++fault) {
    constexpr std::array expected{E::invalid_request,E::invalid_request,E::invalid_names,E::invalid_names,
      E::invalid_names,E::invalid_names,E::invalid_names,E::duplicate_identity,E::duplicate_identity,
      E::invalid_metadata,E::invalid_metadata,E::duplicate_identity};
    // The allocation-free guarantee is the small cohort's (catalog_named_creation:
    // up to 256 identities use no heap scratch; larger cohorts use bounded
    // scratch by design). Prove it on a seven-family cohort; the complete
    // selection is covered by the success and ceiling checks above.
    auto bad=std::vector(inputs.begin(),inputs.begin()+std::min<std::size_t>(inputs.size(),28));
    auto altered=names[bad.size()-1];auto definition=*bad.back().definition;
    for(unsigned i=0;i<2;++i)altered.input_entries[i]={&altered.metadata[i],&altered.entries[i]};
    bad.back()={&definition,&altered.vector_metadata,&altered.vector,altered.input_entries};
    if(fault==0)bad.back().definition=nullptr;
    if(fault==1)bad.back().entries={};
    // SB_NATIVE_NAME_DEFAULTS_ON_ENTRIES (owner Q228 revisited): the object
    // default in another language than the creation's. (Was: the vector's
    // default language set to fr-CA; the vector has none now.)
    if(fault==2)altered.entries[0].language_uuid=c::CatalogLanguageIdentity(c::kCatalogLanguage_fr_CA);
    if(fault==3)altered.entries[0].default_for_object=false;
    if(fault==4)altered.entries[1].default_for_object=true;
    if(fault==5)altered.entries[1].object_uuid.value=Id(30000);
    if(fault==6)altered.vector.object_uuid.value=Id(30000);
    if(fault==7)altered.metadata[1].record.header.row_uuid=altered.metadata[0].record.header.row_uuid;
    if(fault==8)altered.metadata[1].record.header.row_uuid.value=definition.record.header.object_uuid.value;
    if(fault==9)definition.creator_local_transaction_id=2;
    if(fault==10)altered.metadata[1].record.payload="unbound resident name";
    if(fault==11)bad.back()=bad.front(); // Repeated borrowed pointers are still duplicate objects.
    Arm();allocations=0;allocation_fault=1;count_allocations=true;
    const auto refused=assemble(bad,limits);count_allocations=false;allocation_fault=0;Disarm();
    Check(!refused.ok()&&!refused.records&&refused.error==expected[fault]&&allocations==0,
        "malformed final object/name/identity rejects before any owning allocation");
  }
  for(unsigned fault=0;fault<7;++fault) {
    auto database=request.bootstrap.database_uuid;auto transaction=request.creator.transaction_uuid;
    auto bound=limits;scratchbird::core::platform::Uuid language=c::kCatalogLanguage_en_US;std::span<const c::CatalogNamedCreationInput> values=inputs;
    if(fault==0)database.bytes[6]=0x41;
    if(fault==1)transaction.kind=UuidKind::row;
    if(fault==2)database=transaction.value;
    if(fault==3)bound.maximum_records=0;
    if(fault==4)bound.maximum_encoded_bytes=0;
    if(fault==5)language={};
    if(fault==6)values={};
    const auto refused=c::AssembleLocalNamedCreationRecords(database,transaction,language,values,bound);
    Check(refused.error==E::invalid_request&&!refused.records,"invalid creation context and missing limits are exact refusals");
  }
  bool completed=false;unsigned sites=0;
  for(unsigned at=1;at<4096;++at) {
    allocations=0;allocation_fault=at;count_allocations=true;
    const auto result=assemble(inputs,limits);count_allocations=false;allocation_fault=0;
    if(allocations<at) {Check(result.ok(),"named package allocation recovery succeeds");completed=true;break;}
    ++sites;Check(!result.ok()&&!result.records&&result.error==E::resource_exhausted,
        "every named package allocation failure is atomic with exact resource cause");
  }
  Check(completed&&sites>100,"complete named package allocation sweep exercises every real copy");
  // Cross the stack/scratch boundary with another complete language alias.
  // Large-cohort identity sorting and every scratch/output allocation are real.
  std::vector<c::CatalogMetadataVersion> extra_metadata(names.size());
  std::vector<c::CatalogNameEntry> extra_entries(names.size());
  std::vector<std::array<c::CatalogCreationNameEntryInput,3>> extra_inputs(names.size());
  auto large_inputs=inputs;
  for(unsigned i=0;i<names.size();++i) {
    auto& m=extra_metadata[i];auto& e=extra_entries[i];
    m=names[i].metadata[1];m.record.header.row_uuid={UuidKind::row,Id(22000+i)};
    m.record.header.object_uuid = {UuidKind::object,Id(23000+i)};
    e=names[i].entries[1];e.name_entry_uuid=m.record.header.object_uuid;e.language_uuid=c::CatalogLanguageIdentity(c::kCatalogLanguage_fr_CA);
    // SB_NATIVE_NAME_ROW_V4 (owner Q147 = 1): the raw text is now an entry's
    // only owned variable field, so each extra name is longer than the
    // std::string small-buffer capacity: its owning copy is a real heap
    // allocation the sweep must fault. (Was: "fr_"+i, small-buffer text; the
    // entry's stored normalized key supplied its one allocation.)
    e.raw_name_text="fr_extra_language_alias_"+std::to_string(i);
    extra_inputs[i]={names[i].input_entries[0],names[i].input_entries[1],{&m,&e}};
    large_inputs[i].entries=extra_inputs[i];
  }
  const c::CatalogNamedCreationLimits large_limits{5*inputs.size(),limits.maximum_encoded_bytes};
  const auto large=assemble(large_inputs,large_limits);
  Check(large.ok()&&large.records->names.size()==4*inputs.size(),"large native identity scratch preserves every language alias");
  {
    std::size_t extra_found=0;
    for(const auto& row:large.records->names)if(row.name)
      if(const auto* e=std::get_if<c::CatalogNameEntry>(&*row.name);e&&e->raw_name_text.starts_with("fr_extra_language_alias_"))++extra_found;
    Check(large.ok()&&extra_found==names.size(),"every extra name is assembled into the large package");
  }
  auto duplicate=large_inputs;duplicate.back()=duplicate.front();
  const auto duplicate_result=assemble(duplicate,large_limits);
  Check(duplicate_result.error==E::duplicate_identity&&!duplicate_result.records,
      "large scratch path rejects repeated borrowed object/name identities");
  completed=false;unsigned large_sites=0;
  for(unsigned at=1;at<4096;++at) {
    allocations=0;allocation_fault=at;count_allocations=true;
    const auto result=assemble(large_inputs,large_limits);count_allocations=false;allocation_fault=0;
    if(allocations<at) {Check(result.ok(),"large named package allocation recovery succeeds");completed=true;break;}
    ++large_sites;Check(!result.ok()&&!result.records&&result.error==E::resource_exhausted,
        "every large scratch/output allocation failure exposes no partial records");
  }
  // SB_NATIVE_NAME_ROW_V4 (owner Q147 = 1): the sweep counts heap allocation
  // sites. Both packages exceed the 256-identity stack array (the small one
  // has 2*4*N+2 identities, the large one 2*5*N+2), so both include the heap
  // identity scratch; the large one adds exactly one owning copy per extra
  // name. (Was: Check(completed&&large_sites>sites,...): at HEAD bd44413dd,
  // N=188, sites=567 and large_sites=755, each name entry's stored
  // normalized key a heap copy; with version 4 rows and short names both
  // were 191, which no longer proved the claim.)
  Check(2*4*inputs.size()+2>256,"the small package already takes the heap identity scratch");
  Check(completed&&large_sites==sites+names.size(),"large package sweep includes identity scratch and all extra names");
  db::NativeCreationCatalogSeed seed;seed[0]=made.records->definitions;seed[1]=made.records->names;
  Fixture fixture;
  for(unsigned profile=0;profile<6;++profile) {  // 4096 tentative: OLD 5 profiles, NEW 6
    // OLD: budget = 256 pages at every size.  NEW (4096 tentative): the same package takes about twice the pages at 4096 (the image budget is a
    // page count), so the 4096 budget is 1024 pages (the same 4 MiB), as the other per-size fixtures scale it.
    const auto r=Request(profile,1024);const auto size=r.bootstrap.page_size_bytes,budget=(size==4096?1024:256)*size;
    auto indexes=IndexedConstructionBindings();auto name_index=*indexes[0];
    name_index.relation_uuid=Id(21000);name_index.dependencies.index_uuid=Id(21001);
    indexes[1]=name_index;
    disk::FileDevice d;const auto path=fixture.Next();
    Check(d.Open(path.string(),disk::FileOpenMode::create_new,disk::DatabaseFileOwnership::native_data_file).ok(),"named package actual owned file");
    const auto created=db::InitializeIndexedNativeCreationWorkspaceOnOpenDevice(d,r,seed,indexes,budget,*fixture.issuer);
    if(!created.ok())std::fprintf(stderr,"named create refused: error=%d capacity_bound=%d size=%u total_pages=%llu\n",int(created.error),int(created.capacity_bound),unsigned(size),(unsigned long long)r.total_pages);
    Check(created.ok()&&created.receipt->catalog_rows[0]==inputs.size()&&created.receipt->catalog_rows[1]==3*inputs.size(),
        "complete definitions and all supplied names actually publish on every page profile");
    Check(d.Close().ok()&&d.Open(path.string(),disk::FileOpenMode::open_existing,disk::DatabaseFileOwnership::native_data_file).ok(),"named package actual fresh reopen");
    const std::vector<disk::NativeFilespaceDevice> devices{{r.bootstrap.filespace_uuid,r.bootstrap.page_size_profile_uuid,&d}};
    const auto definitions=db::ReadNativeCommittedCatalogVersionsFromOpenDevices(r.bootstrap.database_uuid,devices,
        db::NativeCatalogSource::PageZero(created.receipt->filespace_uuid),2,1,{indexes[0]->relation_uuid,indexes[0]->dependencies},budget);
    const auto localized=db::ReadNativeCommittedCatalogVersionsFromOpenDevices(r.bootstrap.database_uuid,devices,
        db::NativeCatalogSource::PageZero(created.receipt->filespace_uuid),2,2,{indexes[1]->relation_uuid,indexes[1]->dependencies},budget);
    Check(definitions.ok()&&definitions.rows.size()==inputs.size()&&localized.ok()&&localized.rows.size()==3*inputs.size(),
        "real indexed catalog read retains the entire named definition set");
    for(const auto& row:localized.rows) {
      const auto original=std::find_if(seed[1].begin(),seed[1].end(),[&](const auto& value) {
        return value.metadata.record.header.object_uuid.value==row.metadata.record.header.object_uuid.value;
      });
      Check(original!=seed[1].end()&&row.name_payload&&
          c::CatalogNamePayloadPreservesIdentity(*original->name,*row.name_payload),"resident names retain actual original identities");
      const auto payload=[](const auto& value) {
        return std::visit([](const auto& name) {
          if constexpr(std::is_same_v<std::decay_t<decltype(name)>,c::CatalogNameVector>)return c::EncodeCatalogNameVector(name);
          else return c::EncodeCatalogNameEntry(name);
        },value);
      };
      const auto expected_payload=payload(*original->name),actual_payload=payload(*row.name_payload);
      Check(expected_payload.ok()&&actual_payload.ok()&&expected_payload.bytes==actual_payload.bytes,
          "exact supplied alias language/display/lookup/profile/policy fields survive storage");
    }
    const auto zero=disk::ReadFilespacePageZeroFromOpenDevice(d);Check(zero.ok(),"actual named page zero");
    // SB_NATIVE_FIXED_ROOT_READ (drift removal R3b3): page zero declares no
    // checkpoint, selector or watermark root.
    Check(std::none_of(zero.record->roots.begin(),zero.record->roots.end(),
        [](const auto& root){return root.kind==9||(root.kind>=18&&root.kind<=21);}),
        "a fixed-root create declares no checkpoint, selector or watermark root");
    Check(d.Close().ok(),"release named package actual owner");
  }
  std::cout<<"named creation allocation sites="<<sites<<" large_sites="<<large_sites<<'\n';
}
} // namespace
