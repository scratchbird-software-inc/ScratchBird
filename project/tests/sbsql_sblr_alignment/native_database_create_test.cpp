// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
// SB_NATIVE_DATABASE_CREATE_PRODUCER (M1 step 2c): the production native create
// producer, at the storage level. It writes a real file at every native page
// profile, which is reopened independently and read back relation by relation
// through the production committed-catalog reader. Hosted open, credential
// authentication and the startup transaction are exercised by the native
// enrollment test; this test does not claim them.
#include "catalog_builtin_type_domain.hpp"
#include "datatype_catalog_manifest.hpp"
#include "datatype_descriptor.hpp"
#include "native_database_create.hpp"
#include "catalog_native_catalog_index.hpp"
#include "catalog_native_agent_record.hpp"
#include "agent_bootstrap_configuration.hpp"
#include "catalog_name_record_codec.hpp"
#include "catalog_identifier_lookup_key.hpp"
#include "catalog_identifier_profile.hpp"
#include "catalog_name_path.hpp"
#include "catalog_name_tree_keys.hpp"
#include "hash_digest.hpp"
#include "catalog_schema_definition.hpp"
#include "native_catalog_relation_lease_reader.hpp"
#include "physical_mga_cow_store.hpp"
#include "filespace_page_zero.hpp"
#include "native_index_btree_page.hpp"
#include "admitted_datatype_cohort.hpp"
#include "uuid.hpp"
#include "../support/owned_temp_directory.hpp"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <set>
#include <source_location>
#include <string>

namespace c=scratchbird::core::catalog;namespace p=scratchbird::core::platform;
namespace db=scratchbird::storage::database;namespace d=scratchbird::storage::disk;namespace u=scratchbird::core::uuid;
namespace pg=scratchbird::storage::page;
namespace {
int checks=0;
void Check(bool ok,const char* what,std::source_location at=std::source_location::current()) {
  ++checks;
  if(!ok){std::fprintf(stderr,"FAIL %s (line %u)\n",what,at.line());std::exit(1);}
}
// Independently derived (tests/support/engine_statement_fixture.hpp): PBKDF2 verifiers.
constexpr const char* kFingerprint="local-password-pbkdf2-sha256:v1:iterations=600000:"
    "salt=0123456789abcdef0123456789abcdef:verifier=58a793aad0bd6840ad8d92f6627a23f6142c4ce58210c5f135ea3e2134d43142";
p::Uuid Fixed(unsigned n){p::Uuid id;id.bytes[0]=1;id.bytes[6]=0x70;id.bytes[8]=0x80;id.bytes[14]=n>>8;id.bytes[15]=n;return id;}
db::NativeDatabaseCreateRequest Request(const d::CanonicalFilespacePageProfile& profile) {
  db::NativeDatabaseCreateRequest r;
  r.policy_seed_pack_root=SB_DEFAULT_POLICY_PACK_ROOT;r.database_name="orders";r.database_default_language=scratchbird::core::catalog::kCatalogLanguage_en;/* S2: the language constant, not the tag "en" */
  r.page_size_profile_uuid=profile.uuid;r.page_size_bytes=profile.page_size_bytes;
  // As the enrollment fixture provisions them: 8 KiB needs more pages.
  r.total_pages=profile.page_size_bytes==8192?1024:profile.page_size_bytes==4096?2048:512;  // 4096 tentative: OLD 512 pages (refused DATABASE.CREATE_TOTAL_PAGES_INSUFFICIENT); NEW 2x the 8K count (same bytes)
  r.creation_utc_millis=1789357072000ULL;r.engine_uuid=Fixed(4);
  r.datatype_cohort={{p::UuidKind::object,scratchbird::core::datatypes::kDatatypeCohortV11},11,11};
  r.bootstrap_principal_name="BootstrapAdmin";r.bootstrap_credential_fingerprint=kFingerprint;
  r.service_principal_name="NodeService";r.service_credential_fingerprint=kFingerprint;
  r.maximum_retained_image_bytes=db::NativeHostedSourceBackingBytes(profile.page_size_bytes);
  return r;
}
}  // namespace

int main() {
  scratchbird::tests::OwnedTempDirectory artifacts;
  unsigned file=0;
  const auto issuer=[]{return u::StandaloneUuidV7Issuer({Fixed(1),Fixed(10)},{{},0,1000});};

  // Refusals happen before the first write.
  {
    const auto& profile=d::kCanonicalFilespacePageProfiles.front();
    using E=db::NativeDatabaseCreateError;
    for(unsigned n=0;n<8;++n) {  // S2: + 6 (no language) and 7 (a UUID that is no language constant)
      auto r=Request(profile);E expected=E::invalid_request;
      std::string bad_fingerprint=std::string(kFingerprint)+"x";
      switch(n){
        // Part B S6 (owner 2026-11-22/23): "" is a valid database name, so case 0 (was: database_name={}, invalid_request)
        // is now a name over the engine capacity (4097 bytes), refused as database_assembly; the empty name creates (below).
        case 0:{static const std::string over(c::kCatalogNameCapacityBytes+1,'a');r.database_name=over;expected=E::database_assembly;break;}
        case 1:r.service_principal_name={};expected=E::invalid_principal;break;
        case 2:r.service_credential_fingerprint=bad_fingerprint;expected=E::invalid_principal;break;
        case 3:r.bootstrap_credential_fingerprint={};expected=E::invalid_principal;break;
        case 4:r.total_pages=64;expected=E::capacity_exceeded;break;
        case 5:r.policy_seed_pack_root="/nonexistent-policy-pack";expected=E::policy_assembly;break;
        case 6:r.database_default_language={};break;  // S2: the language constant is required
        case 7:r.database_default_language=Fixed(0x99);break;  // S2: never a default, never a non-language UUID
      }
      const auto path=(artifacts.path()/("refused-"+std::to_string(n))).string();d::FileDevice device;
      Check(device.Open(path,d::FileOpenMode::create_new,d::DatabaseFileOwnership::native_data_file).ok(),"owned empty device");
      auto issue=issuer();
      const auto made=db::CreateNativeDatabaseOnOpenDevice(device,r,issue);
      if(made.error!=expected)std::fprintf(stderr,"case %u error=%d\n",n,static_cast<int>(made.error));
      const auto size=device.Size();
      Check(made.error==expected&&!made.receipt&&size.ok()&&!size.size_bytes,"refused before any write, with the exact cause");
      Check(device.Close().ok(),"refused device closes");
    }
  }

  // S6: the EMPTY database name creates on every canonical page size, and the name row carries it (zero bytes).
  for(const auto& profile:d::kCanonicalFilespacePageProfiles) {
    const auto path=(artifacts.path()/("native-empty-name-"+std::to_string(file++))).string();d::FileDevice device;
    Check(device.Open(path,d::FileOpenMode::create_new,d::DatabaseFileOwnership::native_data_file).ok(),"owned empty primary device (empty name)");
    auto issue=issuer();auto request=Request(profile);request.database_name=std::string_view{};
    const auto made=db::CreateNativeDatabaseOnOpenDevice(device,request,issue);
    if(!made.ok())std::fprintf(stderr,"empty name profile %u error=%d name=%d\n",profile.page_size_bytes,static_cast<int>(made.error),static_cast<int>(made.name_error));
    Check(made.ok()&&made.receipt,"S6: the production producer creates a database named \"\" (was invalid_request)");
    Check(device.Close().ok(),"empty-name device closes");
    std::error_code ignored;std::filesystem::remove(path,ignored);
  }
  for(const auto& profile:d::kCanonicalFilespacePageProfiles) {
    const auto path=(artifacts.path()/("native-"+std::to_string(file++))).string();d::FileDevice device;
    Check(device.Open(path,d::FileOpenMode::create_new,d::DatabaseFileOwnership::native_data_file).ok(),"owned empty primary device");
    auto issue=issuer();
    const auto request=Request(profile);
    const auto made=db::CreateNativeDatabaseOnOpenDevice(device,request,issue);
    if(!made.ok())std::fprintf(stderr,"profile %u error=%d policy=%d name=%d database=%d schema=%d workspace=%d\n",
        profile.page_size_bytes,static_cast<int>(made.error),static_cast<int>(made.policy_error),static_cast<int>(made.name_error),
        static_cast<int>(made.database_error),static_cast<int>(made.schema_error),static_cast<int>(made.workspace_error));
    Check(made.ok(),"the production producer writes a complete native database");
    const auto& r=*made.receipt;
    Check(u::IsEngineIdentityUuid(r.database_uuid)&&u::IsEngineIdentityUuid(r.filespace_uuid)&&
          r.workspace.database_uuid==r.database_uuid&&r.workspace.filespace_uuid==r.filespace_uuid,
          "fresh UUIDv7 database and filespace identities bind the written file");
    Check(r.workspace.relation_uuids[1]==c::kNativeNameCatalogRelationUuid,
          "the name/uuid catalog table carries the identity it has in every database");
    // step4 (SB_NATIVE_COMMENT_RELATION, owner Q77 = 2): a 7th relation, the
    // comments relation, with its constant identity.
    Check(r.workspace.relations.size()==7&&r.workspace.relation_uuids[6]==c::kNativeCommentCatalogRelationUuid&&
          r.workspace.relations[6].role==7,"step4: the comments relation is role 7 and carries its constant identity");
    // S1 (owner 2026-11-13): the reopen of the native file uses native ownership too.
    Check(device.Close().ok()&&device.Open(path,d::FileOpenMode::open_existing,d::DatabaseFileOwnership::native_data_file).ok(),"independent reopen");
    const std::vector<d::NativeFilespaceDevice> devices{{r.filespace_uuid,profile.uuid,&device}};
    const auto budget=request.maximum_retained_image_bytes;
    // step4: seven relations (was six).
    std::array<std::vector<db::NativeCatalogVersionRow>,7> relations;
    for(unsigned i=0;i<7;++i) {
      const db::NativeCatalogRelationBinding binding{r.workspace.relation_uuids[i],r.workspace.index_dependencies[i]};
      auto read=db::ReadNativeCommittedCatalogVersionsFromOpenDevices(r.database_uuid,devices,db::NativeCatalogSource::PageZero(r.workspace.filespace_uuid),2,
          static_cast<p::u16>(i+1),binding,budget);
      Check(read.ok(),"every catalog relation reads back through the production reader");
      relations[i]=std::move(read.rows);
    }
    Check(relations[2].empty()&&!r.workspace.index_dependencies[2]&&
          r.workspace.index_dependencies[0]&&r.workspace.index_dependencies[1]&&r.workspace.index_dependencies[3]&&
          r.workspace.index_dependencies[4]&&r.workspace.index_dependencies[5],"every populated relation is indexed");
    // step4 (owner 2026-11-13): no comments at create, the database object's
    // included; the comments relation is empty and indexed all the same, and
    // its (target, language) tree is an empty root on page zero (kind 24).
    Check(relations[6].empty()&&r.workspace.catalog_rows[6]==0&&r.workspace.index_dependencies[6].has_value(),
          "step4: the comments relation is empty at create, and indexed");
    for(unsigned i=0;i<7;++i)for(const auto& row:relations[i])
      Check(row.metadata.record.header.kind!=c::CatalogRecordKind::localized_comment&&
            row.metadata.object_subtype!=c::CatalogObjectSubtype::localized_comment,
            "step4: no localized_comment row anywhere at create");
    Check(r.workspace.comment_tree_root.has_value()&&r.workspace.comment_tree_root->kind==24&&
          r.workspace.comment_tree_root->page_type==0x200,"step4: the comment tree root is on page zero (kind 24)");
    {
      std::vector<p::byte> page(profile.page_size_bytes);
      const auto io=device.ReadAt(r.workspace.comment_tree_root->page_number*profile.page_size_bytes,page.data(),page.size());
      const auto tree=io.ok()?pg::DecodeNativeBtreePage(page):pg::NativeBtreePageResult{};
      Check(tree.ok()&&tree.page->tree_level==0&&tree.page->cells.empty()&&
            tree.page->dependencies.key_profile_uuid==c::kNativeCommentTreeKeyProfileUuid,
            "step4: the comment tree is one empty root under its fixed key profile");
    }

    // The hosted startup provenance rule: no row is newer than its catalog. The
    // initial catalog roots carry generation/schema/security 1 and resource 0,
    // so every definition declares no resource dependency; only a name entry
    // carries a resource epoch, the one its lookup keys were generated under
    // (SB_DRIFT_DEFINITION_RESOURCE_EPOCH).
    for(unsigned i=0;i<7;++i)for(const auto& row:relations[i]) {  // step4: 7 relations
      const auto& m=row.metadata;
      Check(m.catalog_generation==1&&m.schema_epoch==1&&m.security_epoch==1,
            "every row is at the initial catalog generation and epochs");
      if(m.object_subtype==scratchbird::core::catalog::CatalogObjectSubtype::name_entry)Check(m.resource_epoch!=0,"a name entry carries its key's resource epoch");
      else Check(m.resource_epoch==0,"no initial row claims a resource dependency the catalog lacks");
    }

    // SEARCH_KEY: SB_NATIVE_NAME_ROW_V4 (owner Q147 = 1, Q157 = 1; plan 35
    // S1/S2). Every bootstrap name entry's derived display, normalized and
    // exact lanes, quoting and walked full path (the escaped own-lane keys,
    // root side first, and their count) equal what version 3 stored: the
    // tuples of a version 3 create at HEAD bd44413dd (raw, display,
    // normalized, exact, was_quoted, quote_style, requires_exact_match, full
    // path, count; hex), sorted, hashed with SHA-256, pinned. 579 of the
    // 1,100 names are UUID texts issued at create time (agent configuration
    // objects), different every run: each is checked here against the rule
    // written out (display and exact lanes the raw text, normalized lane the
    // raw text upper-cased, its path ending with that lane) and enters the
    // digest as "uuid-named", its flags, its path above itself and its count.
    // The same canonical lines of the version 3 fixture hash to the pinned
    // value at every page size (fixture recorded from the v3 build's stored
    // fields; not in the repository).
    {
      std::optional<c::CatalogIdentifierResolutionProfile> identifier;
      c::CatalogNameIndex names;
      std::vector<c::CatalogNameEntryView> entries;
      for(unsigned i=0;i<7;++i)for(const auto& row:relations[i]) {
        if(row.name_payload){
          names.Add(c::BorrowCatalogNamePayload(*row.name_payload));
          if(const auto* e=std::get_if<c::CatalogNameEntry>(&*row.name_payload))entries.push_back(c::BorrowCatalogNameEntry(*e));
        }else if(c::IsCatalogIdentifierProfilePayload(row.metadata.record.payload)){
          auto decoded=c::DecodeCatalogIdentifierProfile(row.metadata.record.payload);
          Check(decoded.ok()&&!identifier,"one identifier profile in the create");
          identifier=std::move(*decoded.record);
        }
      }
      Check(identifier.has_value(),"the create's identifier profile");
      const auto hex=[](const auto& bytes){std::string o;char t[3];
        for(const auto b:bytes){std::snprintf(t,3,"%02x",static_cast<unsigned>(static_cast<unsigned char>(b)));o+=t;}return o;};
      // SB_NATIVE_POLICY_SNAPSHOT (owner 2026-11-29): the create now writes the genesis policy snapshot row, one more named object (a UUID-named
      // entry under sys.configuration, like the agent configuration rows). `lines_without_snapshot` leaves that one name's line out so the version 3
      // pin below still proves nothing ELSE changed.
      p::Uuid snapshot_object;
      unsigned snapshot_rows=0;
      for(unsigned i=0;i<7;++i)for(const auto& row:relations[i])
        if(row.metadata.object_subtype==c::CatalogObjectSubtype::policy_snapshot){snapshot_object=row.metadata.record.header.object_uuid.value;++snapshot_rows;}
      Check(snapshot_rows==1&&!snapshot_object.is_nil(),"the create wrote exactly one policy snapshot row");
      std::vector<std::string> lines,lines_without_snapshot;
      std::string snapshot_line;
      // SB_ENGINE_NAME_BYTES_EXACT (owner 2026-12-17): the engine's lanes are now the stored bytes (checked per name below). The
      // pins below were taken over version 3's FOLDED lanes; to keep them proving "nothing else in the bootstrap names
      // changed", the lines are built from the retired fold written out here (unquoted / non-exact: a-z upper-cased; exact:
      // as stored), not from the engine. OLD: the lines used keys.normalized / own.own straight from the engine derivation.
      const auto v3_fold=[](std::string_view text){std::string o(text);for(auto& ch:o)if(ch>='a'&&ch<='z')ch=static_cast<char>(ch-'a'+'A');return o;};
      const auto v3_own=[&](const c::CatalogNameEntryView& x){return x.requires_exact_match?std::string(x.raw_name_text):v3_fold(x.raw_name_text);};
      const auto as_bytes=[](const std::string& t){return std::vector<p::byte>(reinterpret_cast<const p::byte*>(t.data()),reinterpret_cast<const p::byte*>(t.data())+t.size());};
      for(const auto& e:entries){
        const auto keys=c::DeriveCatalogNameEntryKeys(*identifier,e);
        Check(keys.ok(),"every bootstrap name derives its lanes under the create's profile");
        Check(keys.normalized.String()==e.raw_name_text&&keys.exact.String()==e.raw_name_text&&keys.own.String()==e.raw_name_text&&
              keys.display.String()==e.raw_name_text,"every bootstrap name's engine lanes are its stored bytes (no fold)");
        std::vector<p::byte> full_path;std::size_t count=0;
        std::vector<std::vector<p::byte>> reversed;
        const auto walked=c::WalkCatalogNamePath(e,names,[&](const c::CatalogNameEntryView& component){
          const auto own=c::DeriveCatalogNameEntryKeys(*identifier,component);
          Check(own.ok()&&own.own.String()==component.raw_name_text,"every path component derives its lane: the stored bytes");
          std::vector<p::byte> escaped;c::AppendCatalogNameTreeEscaped(escaped,as_bytes(v3_own(component)));reversed.push_back(std::move(escaped));++count;});
        Check(walked==c::CatalogNamePathError::none,"every bootstrap name's path walks");
        for(auto at=reversed.rbegin();at!=reversed.rend();++at)full_path.insert(full_path.end(),at->begin(),at->end());
        char flags[64];std::snprintf(flags,sizeof flags,"|%d|%d|%d|",e.was_quoted?1:0,static_cast<int>(e.quote_style),e.requires_exact_match?1:0);
        const auto& raw=e.raw_name_text;
        const bool uuid_named=raw.size()==36&&raw[8]=='-'&&raw[13]=='-'&&raw[18]=='-'&&raw[23]=='-'&&
            std::all_of(raw.begin(),raw.end(),[](char ch){return ch=='-'||(ch>='0'&&ch<='9')||(ch>='a'&&ch<='f');});
        if(uuid_named){
          // SB_ENGINE_NAME_BYTES_EXACT (owner 2026-12-17): the engine lanes are the stored bytes; the path tail is the v3 oracle's
          // (upper-cased) form, as the pinned lines are. OLD: keys.normalized.String()==upper (the engine's fold).
          std::string upper(raw);for(auto& ch:upper)if(ch>='a'&&ch<='z')ch=static_cast<char>(ch-'a'+'A');
          std::vector<p::byte> tail(upper.begin(),upper.end());tail.push_back(0);tail.push_back(0);
          Check(keys.display.String()==raw&&keys.exact.String()==raw&&keys.normalized.String()==raw&&full_path.size()>=tail.size()&&
                std::equal(tail.begin(),tail.end(),full_path.end()-static_cast<std::ptrdiff_t>(tail.size())),
                "a UUID-named entry's lanes and path follow the rule written out");
          full_path.resize(full_path.size()-tail.size());
          lines.push_back(std::string("uuid-named")+flags+hex(full_path)+"|"+std::to_string(count));
        }else
          lines.push_back(hex(e.raw_name_text)+"|"+hex(keys.display.Bytes())+"|"+hex(as_bytes(v3_fold(e.raw_name_text)))+"|"+
              hex(keys.exact.Bytes())+flags+hex(full_path)+"|"+std::to_string(count));  // OLD: hex(keys.normalized.Bytes())
        if(e.object_uuid.value!=snapshot_object)lines_without_snapshot.push_back(lines.back());
        else snapshot_line=lines.back();
      }
      std::sort(lines.begin(),lines.end());
      std::sort(lines_without_snapshot.begin(),lines_without_snapshot.end());
      const auto digest_of=[&](const std::vector<std::string>& set){
        std::string joined;for(const auto& l:set){joined+=l;joined+='\n';}
        return scratchbird::core::hash::ComputeSha256DigestNative(reinterpret_cast<const p::byte*>(joined.data()),joined.size());};
      const auto digest=digest_of(lines_without_snapshot);
      // OLD pin (1,100 names): d15cf444895b13ea24e2c99332cf162dc4e5e3a43e4bc01d100911d610af15a0. NEW (filespace P4a, SB_AGENT_WORKER_TYPE_BINDING): the create
      // writes ONE more named row (the L4 growth worker's agent_principal_binding), so 1,101 names; the check below also proves the NEW set is EXACTLY the OLD
      // set plus one line (removing one line gives the OLD pin), so nothing else in the bootstrap names changed.
      const std::string old_pinned="d15cf444895b13ea24e2c99332cf162dc4e5e3a43e4bc01d100911d610af15a0";
      const std::string pinned="777fbe3672cfdc6e3ca665595dca81bd8769cb8af9fbb5b5b9f8b9da22cbeb8a";
      {
        std::size_t old_matches=0;std::string added;
        for(std::size_t drop=0;drop<lines_without_snapshot.size();++drop){
          auto fewer=lines_without_snapshot;fewer.erase(fewer.begin()+static_cast<std::ptrdiff_t>(drop));
          const auto d=digest_of(fewer);
          if(d.ok()&&hex(d.digest)==old_pinned){++old_matches;added=lines_without_snapshot[drop];}
        }
        Check(old_matches>=1&&added.starts_with("uuid-named"),
              "P4a: the bootstrap names are the OLD pinned set plus exactly one UUID-named entry (the growth worker's binding row)");
      }
      if(digest.ok()&&hex(digest.digest)!=pinned)
        std::fprintf(stderr,"p35 v4 derived digest page=%u got=%s lines=%zu\n",profile.page_size_bytes,hex(digest.digest).c_str(),lines_without_snapshot.size());
      // OLD: Check(digest.ok()&&lines.size()==1100&&hex(digest.digest)==pinned, ...) over every name. NEW (SB_NATIVE_POLICY_SNAPSHOT): the same pin over
      // every name EXCEPT the snapshot row's (1,100 of 1,101), and the snapshot's own name is the one extra UUID-named entry, whose line is the
      // same "uuid-named" tuple the other sys.configuration UUID-named entries have.
      Check(digest.ok()&&lines_without_snapshot.size()==1101&&lines.size()==1102&&hex(digest.digest)==pinned,  // OLD: 1100 / 1101 (see above)
            "Q147/Q157: every bootstrap name's derived lanes and walked path equal version 3's stored ones (the policy snapshot's own name aside)");
      Check(snapshot_line.starts_with("uuid-named")&&std::count(lines.begin(),lines.end(),snapshot_line)>=2,
            "the snapshot's name line is a UUID-named tuple that another UUID-named name already has (same schema path)");
    }

    // Every definition carries exactly one name, except the construction intent.
    std::map<p::Uuid,const db::NativeCatalogVersionRow*> definitions;
    std::map<p::Uuid,std::string> names;
    for(unsigned i=0;i<7;++i)for(const auto& row:relations[i]) {  // step4: 7 relations
      if(!row.name_payload){definitions.emplace(row.metadata.record.header.object_uuid.value,&row);continue;}
      if(const auto* entry=std::get_if<c::CatalogNameEntry>(&*row.name_payload))
        Check(names.emplace(entry->object_uuid.value,entry->raw_name_text).second,"one default name per object");
    }
    std::size_t unnamed=0,by_uuid=0,addressed=0,pack_named=0,chain_anchors=0;
    // 3b (SB_CATALOG_NO_TEXT_STEP3B): objects whose record lost a pack-given
    // name take it as their reference name. Independent values from the pack:
    // native_naming_profiles.json, server_memory_cache_policy.json and the
    // manifest's policy_pack_id.
    const auto pack_name=[](const db::NativeCatalogVersionRow& row)->std::optional<std::string>{
      using S=scratchbird::core::catalog::CatalogObjectSubtype;
      if(row.metadata.object_subtype==S::identifier_resolution_profile)return std::string("explicit_internal_aliases");
      if(row.metadata.object_subtype==S::memory_configuration)return std::string("default_local_server_memory_cache_v1");
      if(row.metadata.object_subtype==S::bootstrap_policy_pack)return std::string("default-local-password");
      return std::nullopt;};
    // 3c (SB_CATALOG_NATIVE_AGENT_RECORDS): an agent policy takes the
    // builder's policy_name and a registration its profile_name as their
    // reference names (they were named by UUID text). Independent values: the
    // declarations' own text. A config record object is named by UUID text.
    std::multiset<std::string> expected_policy_names,expected_registration_names,policy_names,registration_names;
    for(const auto& declaration:scratchbird::core::agents::DefaultAgentBootstrapDeclarations()){
      const bool policy=declaration.kind==c::AgentBootstrapDefinitionKind::policy;
      const std::string key=policy?"policy_name=":"profile_name=";
      const auto at=declaration.properties.find(key);
      Check(at!=std::string::npos,"declaration carries its name text");
      const auto value=declaration.properties.substr(at+key.size(),declaration.properties.find('\n',at)-at-key.size());
      (policy?expected_policy_names:expected_registration_names).insert(value);
    }
    std::size_t agent_configs=0;
    for(const auto& [id,row]:definitions) {
      const auto kind=row->metadata.record.header.kind;
      const auto found=names.find(id);
      using S=scratchbird::core::catalog::CatalogObjectSubtype;
      if(row->metadata.object_subtype==S::agent_policy||row->metadata.object_subtype==S::agent_registration){
        Check(found!=names.end()&&c::IsNativeAgentPayload(row->metadata.record.payload),"3c: a typed agent record, named");
        (row->metadata.object_subtype==S::agent_policy?policy_names:registration_names).insert(found->second);
        ++pack_named;continue;
      }
      if(row->metadata.object_subtype==S::agent_policy_config){
        const auto head=c::DecodeNativeAgentConfigHead(row->metadata.record.payload);
        const auto policy=definitions.find(head.ok()?head.record->definition_uuid:p::Uuid{});
        Check(head.ok()&&policy!=definitions.end()&&policy->second->metadata.object_subtype==S::agent_policy&&
              policy->first!=id&&c::DecodeNativeAgentPolicy(policy->second->metadata.record.payload).record->policy_family==head.record->family,
              "3c: a config record configures a policy object of its family");
        // Owner Q75 = 1: a config record is named "<its policy's name> config".
        const auto policy_name=policy!=definitions.end()?names.find(policy->first):names.end();
        Check(found!=names.end()&&policy_name!=names.end()&&found->second==policy_name->second+" config",
              "3c: a config record is named after its policy");
        ++agent_configs;continue;
      }
      // NEW (durable writers P2, 2027-01-27): the audit chain's ONE anchor row (role 6, subtype audit_chain_anchor) is immutable evidence and UNNAMED, like the
      // construction intent (the names census does not move). OLD: every definition but the construction intent was named.
      if(row->metadata.object_subtype==scratchbird::core::catalog::CatalogObjectSubtype::audit_chain_anchor){++chain_anchors;Check(found==names.end(),"the audit chain anchor is unnamed");continue;}
      if(row->metadata.object_subtype==scratchbird::core::catalog::CatalogObjectSubtype::node_construction_intent){++unnamed;Check(found==names.end(),"the construction intent is unnamed");continue;}
      Check(found!=names.end(),"every other definition is named");
      const bool by_name=kind==c::CatalogRecordKind::user_account||kind==c::CatalogRecordKind::role_account||
          kind==c::CatalogRecordKind::group_account||kind==c::CatalogRecordKind::schema||
          kind==c::CatalogRecordKind::database||kind==c::CatalogRecordKind::filespace||
          kind==c::CatalogRecordKind::datatype_descriptor||kind==c::CatalogRecordKind::domain;
      if(by_name){++addressed;Check(found->second!=u::UuidToString(id),"an object addressed by name keeps its name");}
      else if(const auto expected=pack_name(*row)){++pack_named;Check(found->second==*expected,"3b: an object the pack names takes that name");}
      else{++by_uuid;Check(found->second==u::UuidToString(id),"any other object is named by its UUID text");}
    }
    Check(policy_names==expected_policy_names&&registration_names==expected_registration_names&&agent_configs==34,
          "3c: 34 policies by policy_name, 32 registrations by profile_name, 34 config records");
    Check(chain_anchors==1&&unnamed==1&&addressed>0&&by_uuid>0&&pack_named==3+66,"one construction intent, named, pack-named (3b; 3c: +66 agent rows) and UUID-named objects");

    // The database, its primary filespace and the schema tree.
    std::multiset<std::string> schemas;std::size_t databases=0,filespaces=0,cluster_typed=0;
    for(const auto& [id,row]:definitions) {
      const auto kind=row->metadata.record.header.kind;
      if(kind==c::CatalogRecordKind::database){++databases;Check(names[id]=="orders","the database is named by CREATE's data");}
      if(kind==c::CatalogRecordKind::filespace){++filespaces;Check(names[id]=="filespace_0","the primary filespace is filespace_0");}
      if(kind==c::CatalogRecordKind::schema){
        schemas.insert(names[id]);
        const auto schema=c::DecodeCatalogSchemaDefinition(row->metadata.record.payload);
        Check(schema.ok()&&row->metadata.authority_scope==c::CatalogAuthorityScope::local,"every schema is a local object");
        cluster_typed+=schema.definition->schema_type==c::CatalogSchemaType::cluster;
      }
    }
    // Owner 2026-11-04: sys.catalog.mga (not sys.mga), and the cluster schema
    // with its canonical children in every database.
    const std::multiset<std::string> tree{"sys","catalog","mga","metrics","agents","security","configuration","management",
        "fn","udr","parser","storage","audit","compatibility","information","catalog_readable","diagnostics",
        "cluster","sys","security","metrics","application","user","users","public","remote","emulated","app"};
    Check(databases==1&&filespaces==1&&schemas==tree,"one database, one primary filespace and the 28-schema system tree");
    Check(cluster_typed==6,"the cluster schema and its five children are cluster-type local schemas");

    // The catalog index rows behind every binding (step4: 7 relations).
    for(unsigned i=0;i<7;++i) {
      const auto& deps=r.workspace.index_dependencies[i];if(!deps)continue;
      const auto map=definitions.find(deps->dependency_map_uuid);
      Check(map!=definitions.end(),"each index binding's dependency map is a catalog row");
      const auto decoded=c::DecodeCatalogNativeCatalogIndexDependencyMap(map->second->metadata.record.payload);
      Check(decoded.ok()&&decoded.record->relation_role==i+1&&decoded.record->relation_uuid==r.workspace.relation_uuids[i]&&
            decoded.record->index_uuid==deps->index_uuid,"the map names its relation and index");
      Check(definitions.contains(deps->key_profile_uuid)&&definitions.contains(deps->visibility_profile_uuid),
            "both profiles are catalog rows");
    }
    // SB_NATIVE_BUILTIN_DATATYPE_DOMAIN_ROWS: one row per built-in datatype and
    // one per system domain, in the database's relation under sys.catalog, with
    // constant identities and legacy create's names.
    {
      namespace dt=scratchbird::core::datatypes;
      const auto manifest=dt::LoadCurrentCoreDatatypeCatalogManifest();
      const auto& builtins=dt::BuiltinDatatypeDescriptors();
      Check(manifest.ok()&&builtins.size()==85&&manifest.manifest.descriptor_rows.size()==85,"85 built-in datatypes");
      p::Uuid sys_catalog{};
      for(const auto& [id,row]:definitions)
        if(row->metadata.record.header.kind==c::CatalogRecordKind::schema&&names[id]=="catalog")sys_catalog=id;
      std::size_t datatypes=0,domains=0;
      for(const auto& row:relations[0]){if(row.name_payload)continue;const auto kind=row.metadata.record.header.kind;
        datatypes+=kind==c::CatalogRecordKind::datatype_descriptor;domains+=kind==c::CatalogRecordKind::domain;}
      Check(datatypes==85&&domains==85,"85 datatype rows and 85 domain rows, in the database's relation");
      for(std::size_t i=0;i<builtins.size();++i){
        const auto& b=builtins[i];const auto& m=manifest.manifest.descriptor_rows[i];
        const auto t=definitions.find(m.descriptor_uuid.value);
        Check(t!=definitions.end()&&t->second->metadata.record.header.kind==c::CatalogRecordKind::datatype_descriptor&&
              t->second->metadata.owning_schema_uuid.value==sys_catalog,"each datatype row has its constant identity, under sys.catalog");
        const auto d=c::DecodeCatalogBuiltinDatatypeDescriptor(t->second->metadata.record.payload);
        const p::u64 flags=(b.nullable_allowed?1:0)|(b.descriptor_authoritative?2:0)|(b.reference_name_is_alias_only?4:0)|
            (b.requires_mandatory_library?8:0);
        Check(d.ok()&&d.record->database_uuid==r.database_uuid&&d.record->generation==m.descriptor_epoch&&
              d.record->type_code==p::u64(b.type_id)&&d.record->family_code==p::u64(b.family)&&
              d.record->width_class_code==p::u64(b.width_class)&&d.record->bit_width==b.bit_width&&
              d.record->default_precision==b.default_precision&&d.record->default_scale==b.default_scale&&d.record->flags==flags,
              "the datatype row's fields are the built-in descriptor's");
        Check(names[m.descriptor_uuid.value]==b.stable_name,"a datatype is named by its stable name");
        const auto domain_id=c::SystemDomainUuid(static_cast<p::u32>(b.type_id));
        const auto s=definitions.find(domain_id);
        Check(s!=definitions.end()&&s->second->metadata.record.header.kind==c::CatalogRecordKind::domain&&
              s->second->metadata.owning_schema_uuid.value==sys_catalog,"each system domain has its constant identity, under sys.catalog");
        const auto o=c::DecodeCatalogSystemDomain(s->second->metadata.record.payload);
        Check(o.ok()&&o.record->database_uuid==r.database_uuid&&o.record->kind==c::SystemDomainKind::system_domain&&
              o.record->base_descriptor_uuid==m.descriptor_uuid.value&&o.record->base_descriptor_generation==m.descriptor_epoch,
              "each system domain's base is its datatype");
        Check(names[domain_id]==std::string("SYS_DOMAIN_")+dt::CanonicalTypeName(b.type_id),"a system domain keeps legacy create's name");
      }
    }
    // The principals: bootstrap, L5 and one per agent type, all in the security relation.
    Check(names[r.bootstrap_principal_uuid]=="BootstrapAdmin"&&names[r.service_principal_uuid]=="NodeService",
          "the bootstrap and L5 principals carry the names CREATE supplied");
    const auto zero=d::ReadFilespacePageZeroFromOpenDevice(device);
    Check(zero.ok()&&zero.record->bootstrap.lifecycle_state==1,"construction is not activation: the file stays initializing: page zero stays as the create wrote it, an online filespace (owner 2026-11-07); serving is the server's act at open");
    std::printf("profile %u: %zu definitions, %zu names, security %zu, configuration %zu\n",profile.page_size_bytes,
        definitions.size(),names.size(),relations[3].size(),relations[4].size());
    Check(device.Close().ok(),"owned file closed");
  }
  std::printf("PASS native database create producer checks=%d (storage level; hosted open separate)\n",checks);
  return 0;
}
