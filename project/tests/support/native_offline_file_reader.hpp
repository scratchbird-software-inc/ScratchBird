// Copyright (c) 2026 ScratchBird Software Inc.
// SPDX-License-Identifier: MPL-2.0
#pragma once

// SEARCH_KEY: SB_NATIVE_OFFLINE_FILE_READER (S4e test support). Reads a native database FILE's bytes, with the production
// chain readers, for the audit trace by hand: the transaction inventory (state words and headers) and the session ledger's
// complete records, in order. No device, no lock, nothing written: it works on a copy of the bytes, so it can run while the
// file is served (give the page size) or after the owner closed it. Test code: a failed expectation prints and exits 1.
// (The same BytesSink / ReadTip pair exists privately in native_loop_transaction_test.cpp and native_session_ledger_loop_test.cpp;
// those two were not changed to use this header.)

#include "filespace_page_zero.hpp"
#include "session_ledger_page.hpp"
#include "session_ledger_record.hpp"
#include "transaction_inventory_writer.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <unistd.h>

#include <fstream>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace scratchbird::tests::offline {

namespace p = scratchbird::core::platform;
namespace d = scratchbird::storage::disk;
namespace pg = scratchbird::storage::page;

inline void Require(bool ok, const char* what) {
  if (ok) return;
  std::fprintf(stderr, "FAIL (offline reader) %s\n", what);
  std::exit(1);
}

// SB_ROUTEB_COST_READALL (2026-12-22). OLD: an std::istreambuf_iterator copy of the file into an std::string, then a second copy into the vector
// (one virtual call per byte, ~2 million read() calls and two whole-file copies for a 128K-page database; every FileEvidence and every `active` check of
// native_route_b paid it). NEW: size the vector from the file and read it with ONE call; the bytes returned are identical (an unreadable or missing file
// still yields an empty vector; a file that shrinks under the read yields what was read).
inline std::vector<p::byte> ReadAll(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return {};
  in.seekg(0, std::ios::end);
  const std::streamoff size = in.tellg();
  if (size <= 0) return {};
  in.seekg(0, std::ios::beg);
  std::vector<p::byte> bytes(static_cast<std::size_t>(size));
  in.read(reinterpret_cast<char*>(bytes.data()), size);
  bytes.resize(static_cast<std::size_t>(in.gcount()));
  return bytes;
}

// A read-only sink over the bytes the file had when it was read.
class BytesSink final : public d::CarefulWriteSink {
 public:
  explicit BytesSink(const std::vector<p::byte>& image) : image_(image) {}
  d::BoundedIoResult ReadAt(p::u64 offset, std::span<p::byte> bytes) override {
    d::BoundedIoResult r;
    r.operation = d::BoundedIoOperation::read;
    r.offset = offset;
    r.requested_bytes = bytes.size();
    if (offset + bytes.size() > image_.size()) {
      r.error = d::BoundedIoError::native_failure;
      return r;
    }
    std::copy_n(image_.begin() + offset, bytes.size(), bytes.begin());
    r.bytes_transferred = bytes.size();
    return r;
  }
  d::BoundedIoResult WriteAt(p::u64, std::span<const p::byte>) override {
    d::BoundedIoResult r;
    r.error = d::BoundedIoError::native_failure;
    return r;
  }
  d::BoundedIoResult Sync() override { return {}; }
  bool forced_ordered() const noexcept override { return false; }

 private:
  const std::vector<p::byte>& image_;
};

struct FileView {
  std::vector<p::byte> image;
  std::uint32_t page_size = 0;
  d::FilespacePageZeroDecodeResult zero;
  // The transaction inventory.
  pg::TipCounters counters;
  std::vector<p::u64> state_pages, header_pages, ledger_pages;   // page numbers of the three chains (the pages a write may change)
  std::map<p::u64, pg::TipStateWord> words;                  // order -> state word (unused slots omitted)
  std::map<p::u64, pg::TransactionHeaderRecord> headers;     // order -> header
  // The session ledger: every complete record, in ordinal order.
  std::vector<pg::SessionLedgerRecord> ledger;
  // The latest record of a UUID (a session ends by a second record with the same UUID), or the first one.
  const pg::SessionLedgerRecord* FindRecord(const p::Uuid& uuid, bool latest = true) const {
    const pg::SessionLedgerRecord* found = nullptr;
    for (const auto& record : ledger)
      if (record.record_uuid == uuid && (latest || !found)) found = &record;
    return found;
  }
};

// SB_ROUTEB_COST_READALL (2026-12-22): a sink that reads the FILE itself with pread, page by page, for ReadInventory (no whole-file copy).
class PreadSink final : public d::CarefulWriteSink {
 public:
  explicit PreadSink(const std::filesystem::path& path) : fd_(::open(path.c_str(), O_RDONLY | O_CLOEXEC)) {}
  ~PreadSink() override { if (fd_ >= 0) ::close(fd_); }
  PreadSink(const PreadSink&) = delete;
  PreadSink& operator=(const PreadSink&) = delete;
  bool open() const { return fd_ >= 0; }
  d::BoundedIoResult ReadAt(p::u64 offset, std::span<p::byte> bytes) override {
    d::BoundedIoResult r;
    r.operation = d::BoundedIoOperation::read;
    r.offset = offset;
    r.requested_bytes = bytes.size();
    std::size_t done = 0;
    while (done < bytes.size()) {
      const ssize_t n = ::pread(fd_, bytes.data() + done, bytes.size() - done, static_cast<off_t>(offset + done));
      if (n <= 0) { r.error = d::BoundedIoError::native_failure; return r; }
      done += static_cast<std::size_t>(n);
    }
    r.bytes_transferred = done;
    return r;
  }
  d::BoundedIoResult WriteAt(p::u64, std::span<const p::byte>) override {
    d::BoundedIoResult r;
    r.error = d::BoundedIoError::native_failure;
    return r;
  }
  d::BoundedIoResult Sync() override { return {}; }
  bool forced_ordered() const noexcept override { return false; }

 private:
  int fd_;
};

// The decode, over any sink. `view.image` is filled by the caller (ReadFromImage) or left empty (ReadInventory).
inline void DecodeThroughSink(FileView& view, d::CarefulWriteSink& sink, std::uint32_t page_size) {
  view.page_size = page_size;
  // OLD: page zero was one page (page_size bytes).  NEW: the page-zero region (2 pages at 4096, 1 page above).
  const std::size_t region = d::FilespacePageZeroRegionBytes(page_size);
  std::vector<p::byte> page_zero(region);
  const auto zero_read = sink.ReadAt(0, page_zero);
  Require(zero_read.bytes_transferred == region, "the file holds page zero");
  view.zero = d::DecodeFilespacePageZero(page_zero.data(), region);
  Require(view.zero.ok(), "page zero decodes");
  pg::TransactionWriterBinding binding;
  binding.database_uuid = view.zero.record->bootstrap.database_uuid;
  d::FilespaceRootReference ledger_root;
  bool have_state = false, have_ledger = false;
  for (const auto& root : view.zero.record->roots) {
    if (root.kind == 4) {
      binding.state_root = root;
      have_state = true;
    }
    if (root.kind == 25) {
      ledger_root = root;
      have_ledger = true;
    }
  }
  Require(have_state && have_ledger, "page zero names the transaction inventory and the session ledger");
  const auto chains = pg::ReadTransactionChainsThroughSink(sink, binding);
  Require(chains.error == pg::TransactionWriterError::none, "the transaction chains read and check");
  view.counters = chains.counters;
  view.state_pages = chains.state_pages;
  view.header_pages = chains.header_pages;
  for (std::size_t i = 0; i < chains.state_pages.size(); ++i) {
    const auto page = pg::DecodeTransactionStatePage(
        std::span<const p::byte>(chains.state_images).subspan(i * chains.page_size, chains.page_size));
    Require(page.ok(), "a state page decodes");
    for (std::uint32_t slot = 0; slot < page.view->slots; ++slot) {
      const auto word = pg::TipWordAt(*page.view, slot);
      Require(word.has_value(), "every state word decodes");
      if (word->state != pg::TipStateCode::unused) view.words[page.view->first_number + slot] = *word;
    }
  }
  for (std::size_t i = 0; i < chains.header_pages.size(); ++i) {
    const auto page = pg::DecodeTransactionHeaderPage(
        std::span<const p::byte>(chains.header_images).subspan(i * chains.page_size, chains.page_size));
    Require(page.ok(), "a header page decodes");
    for (std::uint32_t slot = 0; slot < page.view->slots; ++slot)
      if (const auto record = pg::TransactionHeaderAt(*page.view, slot)) view.headers[page.view->first_number + slot] = *record;
  }
  p::u64 page = ledger_root.page_number;
  while (page != 0) {
    view.ledger_pages.push_back(page);
    std::vector<p::byte> ledger_page(page_size);
    Require(sink.ReadAt(page * page_size, ledger_page).bytes_transferred == page_size, "a ledger page is inside the file");
    const auto decoded = pg::DecodeSessionLedgerPage(std::span<const p::byte>(ledger_page));
    Require(decoded.ok(), "a ledger page decodes");
    for (std::uint32_t s = 0; s < decoded.view->used; ++s) view.ledger.push_back(*pg::SessionLedgerRecordAt(*decoded.view, s));
    page = decoded.view->next_page;
  }
}

// The view of an image ALREADY read (view.image is that image): the decode every caller has always had.
inline FileView ReadFromImage(std::vector<p::byte> image, std::uint32_t page_size) {
  FileView view;
  view.image = std::move(image);
  BytesSink sink(view.image);
  DecodeThroughSink(view, sink, page_size);
  return view;
}

// unchanged behaviour for every other caller: read the file, then decode it
inline FileView ReadFile(const std::filesystem::path& path, std::uint32_t page_size) { return ReadFromImage(ReadAll(path), page_size); }

// The SAME decode (same chain readers, same checks) over the file read with pread, only the pages it needs (page zero, the transaction chains, the ledger
// chain), `image` left EMPTY: for a caller that wants the inventory (words, headers, counters, ledger) and not the bytes; it is O(inventory), not O(file).
inline FileView ReadInventory(const std::filesystem::path& path, std::uint32_t page_size) {
  PreadSink sink(path);
  Require(sink.open(), "the file opens");
  FileView view;
  DecodeThroughSink(view, sink, page_size);
  return view;
}


// SEARCH_KEY: SB_NATIVE_POLICY_SNAPSHOT. The policy snapshot a production-created database's transaction 1 cites at +112 (nil for a file
// created without a snapshot row): the UUID every transaction a HAND-WRITTEN test writer begins in that file must cite as well, as the database
// loop's headers do. Open verification refuses a bound file whose header is nil; a test that forges transactions into a created file takes the
// snapshot from here instead of leaving +112 zero (OLD: such writers left every +112 zero).
inline p::Uuid GenesisPolicySnapshotOf(const std::filesystem::path& path, std::uint32_t page_size);

// SEARCH_KEY: SB_NATIVE_POLICY_SNAPSHOT (owner 2026-11-29). The policy snapshot row, found and decoded WITHOUT the engine's
// catalog readers or writers: every page of the file image is scanned for a catalog value block (magic "SBCV", u16 version,
// u16 header size, u32 total, u32 field count, u32 schema id, u16 version, u16 zero) whose schema id is 65592, and its fields
// (u16 id, u8 type, u8 zero, u32 length, bytes) are read by hand. A hit is one stored policy snapshot payload; the offset
// is where its bytes start, so a test can edit them in a copy. `FileView::image` must hold the file (ReadFile, not ReadInventory).
struct SnapshotRowBytes {
  p::u64 page = 0;
  std::size_t offset = 0;        // byte offset in the image of the block's first byte
  std::size_t generation_at = 0; // byte offset in the image of the generation field's 8 value bytes
  std::size_t row_count_at = 0;  // ... of the policy row count's 8 value bytes
  std::size_t rows_digest_at = 0;// ... of the 32-byte row-set digest
  p::Uuid snapshot, database, pack, origin_transaction, predecessor;
  bool has_predecessor = false;
  p::u64 generation = 0, row_count = 0, origin_local = 0;
  std::array<p::byte, 32> pack_sha{}, rows_sha{};
};
inline p::u64 LoadLe(const p::byte* at, unsigned bytes) {
  p::u64 v = 0;
  for (unsigned i = 0; i < bytes; ++i) v |= static_cast<p::u64>(at[i]) << (8 * i);
  return v;
}
inline std::vector<SnapshotRowBytes> FindPolicySnapshotRows(const FileView& view) {
  Require(!view.image.empty() && view.page_size != 0, "the offline view holds the file image");
  std::vector<SnapshotRowBytes> out;
  const auto& img = view.image;
  for (std::size_t page_start = 0; page_start + view.page_size <= img.size(); page_start += view.page_size) {
    for (std::size_t at = page_start; at + 24 <= page_start + view.page_size; ++at) {
      if (img[at] != 'S' || img[at + 1] != 'B' || img[at + 2] != 'C' || img[at + 3] != 'V') continue;
      if (LoadLe(&img[at + 16], 4) != 65592) continue;
      const auto total = static_cast<std::size_t>(LoadLe(&img[at + 8], 4));
      const auto count = static_cast<std::size_t>(LoadLe(&img[at + 12], 4));
      if (total < 24 || at + total > page_start + view.page_size) continue;
      SnapshotRowBytes row;
      row.page = page_start / view.page_size;
      row.offset = at;
      std::size_t cursor = at + 24;
      bool ok = true;
      for (std::size_t f = 0; f < count && ok; ++f) {
        if (cursor + 8 > at + total) { ok = false; break; }
        const auto id = static_cast<unsigned>(LoadLe(&img[cursor], 2));
        const auto len = static_cast<std::size_t>(LoadLe(&img[cursor + 4], 4));
        const auto value = cursor + 8;
        if (value + len > at + total) { ok = false; break; }
        const auto uuid = [&] { p::Uuid u; if (len == 16) std::copy_n(&img[value], 16, u.bytes.begin()); return u; };
        switch (id) {
          case 1: row.snapshot = uuid(); break;
          case 2: row.database = uuid(); break;
          case 3: row.generation = LoadLe(&img[value], 8); row.generation_at = value; break;
          case 4: row.pack = uuid(); break;
          case 5: if (len == 32) std::copy_n(&img[value], 32, row.pack_sha.begin()); break;
          case 6: row.row_count = LoadLe(&img[value], 8); row.row_count_at = value; break;
          case 7: if (len == 32) { std::copy_n(&img[value], 32, row.rows_sha.begin()); row.rows_digest_at = value; } break;
          case 8: row.origin_transaction = uuid(); break;
          case 9: row.origin_local = LoadLe(&img[value], 8); break;
          case 10: row.predecessor = uuid(); row.has_predecessor = true; break;
          default: ok = false; break;
        }
        cursor = value + len;
      }
      if (ok && cursor == at + total) out.push_back(row);
    }
  }
  return out;
}

inline p::Uuid GenesisPolicySnapshotOf(const std::filesystem::path& path, std::uint32_t page_size) {
  const auto view = ReadInventory(path, page_size);
  const auto first = view.headers.find(1);
  Require(first != view.headers.end(), "the file has the construction transaction's header");
  return first->second.policy_snapshot_uuid;
}

}  // namespace scratchbird::tests::offline
