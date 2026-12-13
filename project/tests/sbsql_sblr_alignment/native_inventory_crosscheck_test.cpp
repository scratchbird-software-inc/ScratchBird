// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
//
// SEARCH_KEY: SB_TRANSACTION_INVENTORY_CROSSCHECK
// The cross-check of CheckTransactionInventoryImages (transaction_inventory_reader.cpp) on state pages BEYOND page zero.
//
// WHY: the check ends with a loop that compares every used state word below Next against its transaction header, page by
// page of the state chain. A mutation of that loop (the page it decodes replaced by page 0) survived the inventory
// writer 0-4, inventory reader and session ledger tests (slow-cost2, commit c0eafb385): those tests build a one-page state
// chain (the production create writes one), or corrupt page 0, or corrupt a later page in a way the chain loop already
// catches (a used slot at or beyond Next), so none could see a fault that only the cross-check catches on page p >= 1.
//
// HOW: a native database is written by the production create. --profile 0 (8K): the production TransactionInventoryWriter (Begin,
// CompleteAndBegin, with its chain growth) runs until the state chain has three pages (Next 3,852; ~11 s: its cost grows with the
// square of Next) and the chains are read back from the file. --profile 2 (32K, one state page holds 8,064 transactions, so the
// writer would need 24,000+): page zero and the first header page are the create's own and the chain is extended with the
// production page codecs, as transaction_inventory_reader_test builds its images (BuildFromCodecs): four state pages, 193 header
// pages, no file, so the lease trials are 8K only.
// The images are then examined, and for EVERY state page p (page 0 as the control, then every later page) one
// cross-checked relation is broken at a time, in the slot positions first, middle and last-below-Next of the page:
//   outcome  the word's state is changed to one its header contradicts (committed <-> rolled_back, in progress -> archived)
//   prepared a completed transaction's word is set to prepared (a header that is completed cannot be prepared)
//   header   the transaction's header record is erased (a used word with a header-less slot that is not dead)
// Every edit goes through the production codecs (SetTransactionStateWord) or erases a whole header record, so every page
// still decodes and carries valid checksums and the chain loop passes: only the cross-check can see the fault. The check
// must refuse with invalid_slot at the cross_check stage, state page index p, transaction_order n; the reader's build must
// refuse the same images; and, for the first and the last later page, the production fixed-root lease refuses the FILE with
// the page written back (and admits it again once restored). The unmutated image passes the check, the build and the lease.
//
// Limit: images come from the production writer and create; the faults are in-memory (and, for the lease, one page of a
// scratch copy). Nothing here is evidence about power loss.
#include "native_database_create.hpp"
#include "admitted_datatype_cohort.hpp"
#include "datatype_catalog_manifest.hpp"
#include "native_fixed_root_memory_lease.hpp"
#include "native_catalog_relation_lease_reader.hpp"
#include "transaction_inventory_writer.hpp"
#include "transaction_inventory_reader.hpp"
#include "transaction_inventory_page.hpp"
#include "careful_write.hpp"
#include "uuid.hpp"
#include "../support/owned_temp_directory.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace db = scratchbird::storage::database;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;
namespace u = scratchbird::core::uuid;
using namespace scratchbird::core::platform;
using pg::TipStateCode;
using WE = pg::TransactionWriterError;
using Stage = pg::TransactionInventoryReadStage;

unsigned checks = 0;
void Check(bool ok, std::string_view why, std::source_location at = std::source_location::current()) {
  ++checks;
  if (!ok) throw std::runtime_error(std::string(why) + " (line " + std::to_string(at.line()) + ")");
}

Uuid Fixed(unsigned n) {
  Uuid id;
  id.bytes[0] = 1;
  id.bytes[6] = 0x70;
  id.bytes[8] = 0x80;
  id.bytes[14] = static_cast<byte>(n >> 8);
  id.bytes[15] = static_cast<byte>(n);
  return id;
}
Uuid V7(u64 ms, unsigned salt) {
  Uuid id;
  for (int i = 0; i < 6; ++i) id.bytes[i] = static_cast<byte>(ms >> (8 * (5 - i)));
  id.bytes[6] = 0x70;
  id.bytes[7] = static_cast<byte>(salt);
  id.bytes[8] = 0x80;
  id.bytes[9] = 0x5b;
  id.bytes[14] = static_cast<byte>(salt >> 8);
  id.bytes[15] = static_cast<byte>(salt);
  return id;
}
constexpr const char* kFingerprint =
    "local-password-pbkdf2-sha256:v1:iterations=600000:"
    "salt=0123456789abcdef0123456789abcdef:verifier=58a793aad0bd6840ad8d92f6627a23f6142c4ce58210c5f135ea3e2134d43142";

std::vector<byte> ReadAll(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  Check(bool(in), "open the file to read it back");
  in.seekg(0, std::ios::end);
  std::vector<byte> bytes(static_cast<std::size_t>(in.tellg()));
  in.seekg(0, std::ios::beg);
  in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  Check(static_cast<std::size_t>(in.gcount()) == bytes.size(), "the whole file is read");
  return bytes;
}
void WriteAt(const std::string& path, u64 offset, std::span<const byte> bytes) {
  std::fstream out(path, std::ios::binary | std::ios::in | std::ios::out);
  out.seekp(static_cast<std::streamoff>(offset));
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  Check(bool(out.flush()), "write bytes into the file");
}

// A database written by the production create, then grown by the production writer.
struct Fixture {
  scratchbird::tests::OwnedTempDirectory dir;
  std::string path;
  u32 size = 0;
  Uuid database, primary, profile;
  d::FilespaceRootReference state_root, allocation_root;
  u64 kT = 0;
  // The chains as the file holds them, in chain order.
  std::vector<byte> state, headers;
  std::vector<u64> state_pages, header_pages;
  u64 next = 0;
};

// The images for a size where the production writer is too slow to reach a second state page (its cost grows with the square of
// Next: 8K reaches page 3 in ~14 s, 32K would need over 8,000 transactions per page): page zero and the first header page are the
// production create's own; the chain is then extended with the production page codecs (format, link, set word, write and complete
// a header record), the way transaction_inventory_reader_test builds its images. Words and headers follow the same
// pattern as the writer-built run. No file is written, so the lease trials are skipped in this mode.
void BuildFromCodecs(Fixture& f, std::size_t want_state_pages, const std::vector<byte>& created) {
  const u32 slots = pg::TipSlotsPerPage(f.size);
  const u64 next = u64{slots} * (want_state_pages - 1) + 12;
  const auto page0 = pg::DecodeTransactionStatePage(std::span<const byte>(created).subspan(f.state_root.page_number * f.size, f.size));
  Check(page0.ok(), "the created state page decodes");
  const u64 header_page0 = page0.view->header_chain_page;
  const u32 header_slots = pg::TransactionHeaderSlotsPerPage(f.size);
  const std::size_t want_header_pages = next / header_slots + 1;
  constexpr u64 kStateBase = 100000, kHeaderBase = 200000;  // page numbers of the codec-built pages (no file holds them)
  // state chain
  f.state.assign(created.begin() + f.state_root.page_number * f.size, created.begin() + (f.state_root.page_number + 1) * f.size);
  f.state_pages = {f.state_root.page_number};
  for (std::size_t i = 1; i < want_state_pages; ++i) {
    pg::TipPageFormat fmt;
    fmt.header = page0.view->header;
    fmt.header.page_number = kStateBase + i;
    fmt.header.page_uuid = V7(1000 + i, static_cast<unsigned>(i));
    fmt.tip_sequence = i;
    std::vector<byte> image(f.size);
    Check(pg::FormatTransactionStatePage(fmt, image) == pg::TipPageError::none, "format a state page");
    f.state.insert(f.state.end(), image.begin(), image.end());
    f.state_pages.push_back(kStateBase + i);
  }
  for (std::size_t i = 0; i + 1 < want_state_pages; ++i)
    Check(pg::SetTransactionStateNextPage(std::span<byte>(f.state).subspan(i * f.size, f.size), f.state_pages[i + 1]).ok(), "link state pages");
  // header chain
  const auto hpage0 = pg::DecodeTransactionHeaderPage(std::span<const byte>(created).subspan(header_page0 * f.size, f.size));
  Check(hpage0.ok(), "the created header page decodes");
  f.headers.assign(created.begin() + header_page0 * f.size, created.begin() + (header_page0 + 1) * f.size);
  f.header_pages = {header_page0};
  for (std::size_t i = 1; i < want_header_pages; ++i) {
    pg::TransactionHeaderPageFormat fmt;
    fmt.header = hpage0.view->header;
    fmt.header.page_number = kHeaderBase + i;
    fmt.header.page_uuid = V7(5000 + i, static_cast<unsigned>(i));
    fmt.sequence = i;
    std::vector<byte> image(f.size);
    Check(pg::FormatTransactionHeaderPage(fmt, image) == pg::TipPageError::none, "format a header page");
    f.headers.insert(f.headers.end(), image.begin(), image.end());
    f.header_pages.push_back(kHeaderBase + i);
  }
  for (std::size_t i = 0; i + 1 < want_header_pages; ++i)
    Check(pg::SetTransactionHeaderNextPage(std::span<byte>(f.headers).subspan(i * f.size, f.size), f.header_pages[i + 1]).ok(), "link header pages");
  // counters: Next, every horizon at most Next
  {
    auto counters = *page0.view->counters;
    counters.next_transaction = next;
    counters.horizons = {2, 2, 2, next, next, 2};
    Check(pg::SetTransactionStateCounters(std::span<byte>(f.state).subspan(0, f.size), counters).ok(), "set Next");
  }
  // transactions 2 .. next - 1 by the same pattern as the writer-built run
  // NEW (begin stamp, header version 2): each committed header carries its commit sequence (the create's transaction 1 took 1), in
  // transaction order, which is the commit-time order this pattern uses; the counter is set past the last one below.
  u64 commit_sequence = page0.view->counters->next_commit_sequence;
  for (u64 n = 2; n < next; ++n) {
    const bool complete = n % 4 == 0 || n % 4 == 1 || n % 20 == 7;
    const TipStateCode state = !complete ? (n % 4 == 3 ? TipStateCode::read_only_active : TipStateCode::active)
                               : n % 4 == 1 ? TipStateCode::rolled_back : TipStateCode::committed;
    pg::TransactionHeaderRecord h;
    h.transaction_order = n;
    h.database_uuid = f.database;
    h.transaction_uuid = V7(f.kT + n, static_cast<unsigned>(n));
    h.read_only = n % 4 == 3;
    if (complete)
      Check(pg::CompleteTransactionHeader(h, state, (f.kT + 5'000'000 + n) * 1'000'000,
                                          state == TipStateCode::committed ? commit_sequence++ : 0) == pg::TransactionHeaderError::none,
            "complete a header");
    Check(pg::WriteTransactionHeader(std::span<byte>(f.headers).subspan((n / header_slots) * f.size, f.size), h).ok(), "write a header");
    const auto at = pg::LocateTransactionStateSlot(f.size, n);
    Check(at && at->tip_sequence < f.state_pages.size(), "the slot of n is in the chain");
    Check(pg::SetTransactionStateWord(std::span<byte>(f.state).subspan(at->tip_sequence * f.size, f.size), at->slot,
                                      pg::TipStateWord{state, pg::kTipFlagsNativeBegin}).ok(), "set a word");  // NEW: OLD kTipFlagHasDetailRecord
  }
  {
    auto counters = pg::DecodeTransactionStatePage(std::span<const byte>(f.state).subspan(0, f.size)).view->counters.value();
    counters.next_commit_sequence = commit_sequence;
    Check(pg::SetTransactionStateCounters(std::span<byte>(f.state).subspan(0, f.size), counters).ok(), "set the commit-sequence counter");
  }
  f.next = next;
}

void Build(Fixture& f, unsigned profile_index, std::size_t want_state_pages, bool writer_built) {
  const auto& p = d::kCanonicalFilespacePageProfiles[profile_index];
  f.size = p.page_size_bytes;
  f.profile = p.uuid;
  db::NativeDatabaseCreateRequest r;
  r.policy_seed_pack_root = SB_DEFAULT_POLICY_PACK_ROOT;
  r.database_name = "orders";
  r.database_default_language = scratchbird::core::catalog::kCatalogLanguage_en;
  r.page_size_profile_uuid = p.uuid;
  r.page_size_bytes = p.page_size_bytes;
  r.total_pages = p.page_size_bytes==8192?1024:p.page_size_bytes==4096?2048:512;  // 4096 tentative: OLD 512 pages (refused DATABASE.CREATE_TOTAL_PAGES_INSUFFICIENT); NEW 2x the 8K count (same bytes)
  r.creation_utc_millis = 1789357072000ULL;
  r.engine_uuid = Fixed(4);
  r.datatype_cohort = {{UuidKind::object, scratchbird::core::datatypes::kDatatypeCohortV11}, 11, 11};
  r.bootstrap_principal_name = "BootstrapAdmin";
  r.bootstrap_credential_fingerprint = kFingerprint;
  r.service_principal_name = "NodeService";
  r.service_credential_fingerprint = kFingerprint;
  r.maximum_retained_image_bytes = db::NativeHostedSourceBackingBytes(p.page_size_bytes);
  f.path = (f.dir.path() / "created").string();
  {
    d::FileDevice device;
    Check(device.Open(f.path, d::FileOpenMode::create_new, d::DatabaseFileOwnership::native_data_file).ok(), "node device");
    u::StandaloneUuidV7Issuer issuer({Fixed(1), Fixed(10)}, {{}, 0, 1000});
    auto made = db::CreateNativeDatabaseOnOpenDevice(device, r, issuer);
    Check(made.ok(), "the production create writes a complete native database");
    f.database = made.receipt->database_uuid;
    f.primary = made.receipt->filespace_uuid;
    Check(device.Close().ok(), "close the created file");
  }
  {
    d::FileDevice device;
    Check(device.Open(f.path, d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok(),
          "reopen read-only");
    const std::vector<d::NativeFilespaceDevice> files{{f.primary, f.profile, &device}};
    std::vector<byte> backing(64u << 20);
    auto fixed = db::AcquireNativeFixedRootBackedLease(f.database, files, f.primary, {256ull * f.size, backing.size()}, backing);
    Check(fixed.ok() && (*fixed.lease).Root(3) && (*fixed.lease).Root(4), "page zero names the allocation map and the state chain");
    f.allocation_root = *(*fixed.lease).Root(3);
    f.state_root = *(*fixed.lease).Root(4);
    fixed.lease.Reset();
    Check(device.Close().ok(), "close");
  }
  {
    const auto created = ReadAll(f.path);
    const auto tip = pg::DecodeTransactionStatePage(std::span<const byte>(created).subspan(f.state_root.page_number * f.size, f.size));
    Check(tip.ok() && tip.view->next_tip_page == 0, "the create writes one transaction-state page");
    const auto headers = pg::DecodeTransactionHeaderPage(std::span<const byte>(created).subspan(tip.view->header_chain_page * f.size, f.size));
    Check(headers.ok(), "the created header page decodes");
    const auto creator = pg::TransactionHeaderAt(*headers.view, 1);
    Check(creator && creator->commit_time_utc_ns, "the creator is committed");
    f.kT = creator->commit_time_utc_ns / 1'000'000 + 1000;
  }
  if (!writer_built) {
    BuildFromCodecs(f, want_state_pages, ReadAll(f.path));
    return;
  }
  // The production writer: BEGIN every transaction (the chains grow through the production growth), complete most of them,
  // leave some in progress, until Next is past the end of the state page before the last one wanted.
  const u32 slots = pg::TipSlotsPerPage(f.size);
  const u64 target = u64{slots} * (want_state_pages - 1) + 12;  // Next ends a few slots into the last page (the writer is quadratic in Next)
  {
    d::FileDevice device;
    Check(device.Open(f.path, d::FileOpenMode::open_existing, d::DatabaseFileOwnership::native_data_file).ok(), "open for the writer");
    {
      d::FileDeviceCarefulWriteSink sink(device);
      u::StandaloneUuidV7Issuer issuer({f.database, Fixed(10)}, {{}, 0, 1000});
      pg::TransactionWriterBinding binding;
      binding.database_uuid = f.database;
      binding.state_root = f.state_root;
      binding.allocation_root = f.allocation_root;
      binding.issuer = &issuer;
      pg::TransactionInventoryWriter w(binding);
      Check(w.Restart(sink).ok(), "restart");
      const auto header_of = [&](u64 n) {
        pg::TransactionHeaderRecord h;
        h.transaction_uuid = V7(f.kT + n, static_cast<unsigned>(n));
        h.database_uuid = f.database;
        h.read_only = n % 4 == 3;
        return h;
      };
      const auto begun = w.Begin(sink, header_of(2));
      Check(begun.ok() && begun.transaction_order == 2, "BEGIN 2");
      // Transaction n is completed by CompleteAndBegin, which also begins n + 1 in one plan (one inventory check instead of two),
      // or left in progress and n + 1 begun alone. By n % 4: 0 committed, 1 rolled back, 2 in progress, 3 read-only in progress
      // (every 20th, n % 20 == 7, a read-only one is committed): the pages hold committed, rolled back, active and read-only words.
      for (u64 n = 2; n + 1 < target; ++n) {
        const u64 now = (f.kT + 5'000'000 + n) * 1'000'000;
        const bool complete = n % 4 == 0 || n % 4 == 1 || n % 20 == 7;
        if (complete) {
          const auto r = w.CompleteAndBegin(sink, n, n % 4 == 1 ? TipStateCode::rolled_back : TipStateCode::committed, header_of(n + 1), now);
          Check(r.ok() && r.transaction_order == n && r.replacement_order == n + 1, "COMPLETE AND BEGIN");
        } else {
          const auto r = w.Begin(sink, header_of(n + 1));
          Check(r.ok() && r.transaction_order == n + 1, "BEGIN");
        }
      }
    }
    Check(device.Close().ok(), "close the writer's file");
  }
  // The chains, as the file holds them.
  const auto file = ReadAll(f.path);
  u64 header_chain = 0;
  for (u64 page = f.state_root.page_number; page != 0;) {
    const auto image = std::span<const byte>(file).subspan(page * f.size, f.size);
    const auto v = pg::DecodeTransactionStatePage(image);
    Check(v.ok() && v.view->tip_sequence == f.state_pages.size(), "a state page of the chain");
    if (f.state_pages.empty()) {
      header_chain = v.view->header_chain_page;
      f.next = v.view->counters->next_transaction;
    }
    f.state_pages.push_back(page);
    f.state.insert(f.state.end(), image.begin(), image.end());
    page = v.view->next_tip_page;
  }
  for (u64 page = header_chain; page != 0;) {
    const auto image = std::span<const byte>(file).subspan(page * f.size, f.size);
    const auto v = pg::DecodeTransactionHeaderPage(image);
    Check(v.ok() && v.view->sequence == f.header_pages.size(), "a header page of the chain");
    f.header_pages.push_back(page);
    f.headers.insert(f.headers.end(), image.begin(), image.end());
    page = v.view->next_page;
  }
  Check(f.state_pages.size() == want_state_pages && f.next == target,
        "the production writer grew the state chain to the wanted number of pages");
}

// The production lease's read of the file: ok, and its error if not.
bool LeaseAdmits(const Fixture& f, const std::string& path) {
  d::FileDevice device;
  Check(device.Open(path, d::FileOpenMode::open_existing_read_only, d::DatabaseFileOwnership::native_data_file).ok(), "independent open");
  bool ok = false;
  {
    const std::vector<d::NativeFilespaceDevice> files{{f.primary, f.profile, &device}};
    static std::vector<byte> backing(64u << 20);
    auto fixed = db::AcquireNativeFixedRootBackedLease(f.database, files, f.primary, {512ull * f.size, backing.size()}, backing);
    ok = fixed.ok();
    fixed.lease.Reset();
  }
  Check(device.Close().ok(), "close");
  return ok;
}

pg::TransactionInventoryCheck RunCheck(const Fixture& f, std::span<const byte> state, std::span<const byte> headers) {
  return pg::CheckTransactionInventoryImages(f.size, state, headers);
}

// One word of state page `p` (slot s), through the production page decode.
std::optional<pg::TipStateWord> WordAt(const Fixture& f, std::span<const byte> state, std::size_t p, u32 slot) {
  const auto d = pg::DecodeTransactionStatePage(state.subspan(p * f.size, f.size));
  Check(d.ok(), "the state page decodes");
  return pg::TipWordAt(*d.view, slot);
}
// Used slots of page p below Next that have a header record (the cross-check's subjects), in slot order.
std::vector<u32> Subjects(const Fixture& f, std::size_t p) {
  std::vector<u32> out;
  const auto d = pg::DecodeTransactionStatePage(std::span<const byte>(f.state).subspan(p * f.size, f.size));
  Check(d.ok(), "the state page decodes");
  const u32 limit = static_cast<u32>(std::min<u64>(d.view->slots, f.next > d.view->first_number ? f.next - d.view->first_number : 0));
  const u32 header_slots = pg::TransactionHeaderSlotsPerPage(f.size);
  for (u32 slot = 0; slot < limit; ++slot) {
    const auto word = pg::TipWordAt(*d.view, slot);
    if (!word || word->state == TipStateCode::unused) continue;
    const u64 n = d.view->first_number + slot;
    const auto hp = pg::DecodeTransactionHeaderPage(std::span<const byte>(f.headers).subspan((n / header_slots) * f.size, f.size));
    Check(hp.ok(), "the header page decodes");
    if (pg::TransactionHeaderAt(*hp.view, static_cast<u32>(n % header_slots))) out.push_back(slot);
  }
  return out;
}

enum class Fault { outcome, prepared, header };
const char* Name(Fault k) { return k == Fault::outcome ? "outcome" : k == Fault::prepared ? "prepared" : "header"; }

struct Mutated {
  std::vector<byte> state, headers;
  std::optional<std::size_t> state_page_changed, header_page_changed;
};
// Applies one fault to the word/header of order n on state page p. Returns false when the fault does not apply to this slot.
bool Apply(const Fixture& f, Fault kind, std::size_t p, u32 slot, Mutated& m) {
  m.state = f.state;
  m.headers = f.headers;
  const auto word = *WordAt(f, f.state, p, slot);
  const u64 n = p * u64{pg::TipSlotsPerPage(f.size)} + slot;
  const bool completed = word.state == TipStateCode::committed || word.state == TipStateCode::rolled_back;
  if (kind == Fault::outcome) {
    pg::TipStateWord w = word;
    w.state = word.state == TipStateCode::committed     ? TipStateCode::rolled_back
              : word.state == TipStateCode::rolled_back ? TipStateCode::committed
                                                        : TipStateCode::archived;  // a header that is not completed has no origin
    const auto edit = pg::SetTransactionStateWord(std::span<byte>(m.state).subspan(p * f.size, f.size), slot, w);
    Check(edit.ok() && edit.changed, "set the word through the production codec");
    m.state_page_changed = p;
    return true;
  }
  if (kind == Fault::prepared) {
    if (!completed) return false;
    pg::TipStateWord w = word;
    w.state = TipStateCode::prepared;
    const auto edit = pg::SetTransactionStateWord(std::span<byte>(m.state).subspan(p * f.size, f.size), slot, w);
    Check(edit.ok() && edit.changed, "set the word through the production codec");
    m.state_page_changed = p;
    return true;
  }
  // header: erase the record of n (a record is all zero when empty).
  const u32 header_slots = pg::TransactionHeaderSlotsPerPage(f.size);
  const std::size_t hp = n / header_slots;
  const std::size_t at = hp * f.size + pg::kTransactionHeaderPageRecordsOffset + pg::kTransactionHeaderRecordBytes * (n % header_slots);
  std::fill_n(m.headers.begin() + at, pg::kTransactionHeaderRecordBytes, byte{0});
  m.header_page_changed = hp;
  return true;
}

void ExpectRefused(const Fixture& f, const Mutated& m, std::size_t p, u64 n, std::string_view label) {
  const auto c = RunCheck(f, m.state, m.headers);
  Check(c.error == pg::TipPageError::invalid_slot, std::string(label) + ": the check refuses with invalid_slot, got " + pg::TipPageErrorName(c.error));
  Check(c.stage == Stage::cross_check, std::string(label) + ": at the cross_check stage");
  Check(c.page_index == p, std::string(label) + ": at state page index " + std::to_string(p) + ", got " + std::to_string(c.page_index));
  Check(c.transaction_order == n, std::string(label) + ": for transaction order " + std::to_string(n));
  const auto built = pg::BuildLocalTransactionInventoryFromImages(f.size, m.state, m.headers);
  Check(!built.ok(), std::string(label) + ": the reader's build refuses the images");
}

void Run(unsigned profile_index, std::size_t want_state_pages, bool writer_built) {
  Fixture f;
  Build(f, profile_index, want_state_pages, writer_built);
  const u32 slots = pg::TipSlotsPerPage(f.size);
  std::cout << "built page_size=" << f.size << " state_pages=" << f.state_pages.size() << " header_pages=" << f.header_pages.size()
            << " next=" << f.next << '\n';

  // The unmutated image passes the check, the build and the production lease; every page holds every word kind the faults need.
  {
    const auto c = RunCheck(f, f.state, f.headers);
    Check(c.ok() && c.counters.next_transaction == f.next, "the unmutated chains pass the check");
    Check(pg::BuildLocalTransactionInventoryFromImages(f.size, f.state, f.headers).ok(), "and the build");
    if (writer_built) Check(LeaseAdmits(f, f.path), "and the production lease reads the file");
  }
  unsigned trials = 0, lease_trials = 0;
  for (std::size_t p = 0; p < f.state_pages.size(); ++p) {
    const auto subjects = Subjects(f, p);
    Check(subjects.size() >= 8, "every state page holds subjects for the cross-check");
    // first, middle and last used slot below Next with a header
    const std::vector<u32> positions{subjects.front(), subjects[subjects.size() / 2], subjects.back()};
    if (p + 1 == f.state_pages.size()) Check(f.next - 1 == p * u64{slots} + subjects.back(), "the last subject is Next - 1");
    for (const Fault kind : {Fault::outcome, Fault::prepared, Fault::header}) {
      for (const u32 slot : positions) {
        // prepared needs a completed word: take the nearest completed subject at or after the position
        u32 s = slot;
        if (kind == Fault::prepared) {
          const auto it = std::find_if(std::lower_bound(subjects.begin(), subjects.end(), slot), subjects.end(), [&](u32 x) {
            const auto w = *WordAt(f, f.state, p, x);
            return w.state == TipStateCode::committed || w.state == TipStateCode::rolled_back;
          });
          s = it == subjects.end() ? subjects.back() : *it;
          const auto w = *WordAt(f, f.state, p, s);
          if (w.state != TipStateCode::committed && w.state != TipStateCode::rolled_back) {
            const auto before = std::find_if(subjects.rbegin(), subjects.rend(), [&](u32 x) {
              const auto w2 = *WordAt(f, f.state, p, x);
              return w2.state == TipStateCode::committed || w2.state == TipStateCode::rolled_back;
            });
            Check(before != subjects.rend(), "a completed subject exists on the page");
            s = *before;
          }
        }
        Mutated m;
        Check(Apply(f, kind, p, s, m), "the fault applies");
        const u64 n = p * u64{slots} + s;
        const std::string label = std::string("state page ") + std::to_string(p) + " " + Name(kind) + " slot " + std::to_string(s);
        // The edit leaves every page decodable and the chain loop satisfied: only the cross-check can see it.
        for (std::size_t i = 0; i < f.state_pages.size(); ++i)
          Check(pg::DecodeTransactionStatePage(std::span<const byte>(m.state).subspan(i * f.size, f.size)).ok(), label + ": a state page still decodes");
        for (std::size_t i = 0; i < f.header_pages.size(); ++i)
          Check(pg::DecodeTransactionHeaderPage(std::span<const byte>(m.headers).subspan(i * f.size, f.size)).ok(), label + ": a header page still decodes");
        ExpectRefused(f, m, p, n, label);
        ++trials;
        // The production lease, on the first and the last page after page 0, with the edited page written back and restored.
        if (writer_built && kind != Fault::prepared && slot == positions[1] && (p == 1 || p + 1 == f.state_pages.size())) {
          const std::string copy = (f.dir.path() / "lease-copy").string();
          std::filesystem::copy_file(f.path, copy, std::filesystem::copy_options::overwrite_existing);
          const std::size_t page_changed = m.state_page_changed ? *m.state_page_changed : *m.header_page_changed;
          const auto& pages = m.state_page_changed ? f.state_pages : f.header_pages;
          const auto& image = m.state_page_changed ? m.state : m.headers;
          const auto good = m.state_page_changed ? f.state : f.headers;
          WriteAt(copy, pages[page_changed] * f.size, std::span<const byte>(image).subspan(page_changed * f.size, f.size));
          Check(!LeaseAdmits(f, copy), label + ": the production lease refuses the file");
          WriteAt(copy, pages[page_changed] * f.size, std::span<const byte>(good).subspan(page_changed * f.size, f.size));
          Check(LeaseAdmits(f, copy), label + ": and admits it again once the page is put back");
          std::filesystem::remove(copy);
          ++lease_trials;
        }
      }
    }
  }
  Check(trials == f.state_pages.size() * 9 && (lease_trials >= 4 || !writer_built), "every page, fault kind and position was tried");
  // Nothing above changed the originals.
  Check(RunCheck(f, f.state, f.headers).ok(), "the unmutated chains still pass");
  std::cout << "crosscheck page_size=" << f.size << " state_pages=" << f.state_pages.size() << " trials=" << trials
            << " lease_trials=" << lease_trials << '\n';
}
}  // namespace

int main(int argc, char** argv) {
  unsigned profile = 0;
  try {
    if (argc == 3 && std::string(argv[1]) == "--profile") profile = static_cast<unsigned>(std::stoul(argv[2]));
    Check(profile < d::kCanonicalFilespacePageProfiles.size(), "a canonical page profile");
    // 8K: four state pages (three beyond page 0: first, middle, last); larger pages: three (every later page is first or last)
    // 8K: the production writer builds three state pages (14 s). Larger pages: the writer's cost is quadratic in Next and one state page
    // holds 4 times the transactions, so four state pages come from the production codecs (see BuildFromCodecs).
    if (profile == 0) Run(profile, 3, true);
    else Run(profile, 4, false);
    std::cout << "PASS native inventory cross-check page_size=" << d::kCanonicalFilespacePageProfiles[profile].page_size_bytes
              << " checks=" << checks << '\n';
    return 0;
  } catch (const std::exception& e) {
    std::cerr << "FAIL native inventory cross-check profile=" << profile << ": " << e.what() << " checks=" << checks << '\n';
    return 1;
  }
}
