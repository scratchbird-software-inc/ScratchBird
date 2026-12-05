// Copyright (c) 2026 ScratchBird Software Inc.
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//
// SPDX-License-Identifier: MPL-2.0
#pragma once
// SEARCH_KEY: SB_NATIVE_AUDIT_ORACLE (durable writers P2, tests.md ORACLE RULE).
// An INDEPENDENT raw-byte reader of the audit chain: it parses pages and entries with its own code, computes SHA-256 with OpenSSL EVP directly (not the
// engine's digest wrapper) and its own RFC 6962 recursion, and recomputes every hash link, page root, ordinal and link. It finds the chain's first page
// by scanning the file for a page whose type is 0x0518 with the SBAUDC01 magic and sequence 0 (so it does not depend on the engine's anchor decode).
// Durable assertions run it in a NEW process: RunOracleInNewProcess executes the calling binary again with `--audit-oracle <file> <page size>`
// (see OracleChildMain) and parses its text dump.
#include <openssl/evp.h>
#include <map>
#include "native_offline_file_reader.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <map>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace scratchbird::tests::audit {
using Bytes = std::vector<unsigned char>;
using Hash = std::array<unsigned char, 32>;

inline std::uint64_t Le64(const unsigned char* p) { std::uint64_t v = 0; for (int i = 7; i >= 0; --i) v = (v << 8) | p[i]; return v; }
inline std::uint32_t Le32(const unsigned char* p) { return static_cast<std::uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24)); }
inline std::uint16_t Le16(const unsigned char* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }

inline Hash Sha(const Bytes& in) {
  Hash out{};
  unsigned int n = 0;
  EVP_Digest(in.data(), in.size(), out.data(), &n, EVP_sha256(), nullptr);
  return out;
}
inline Bytes Cat(std::initializer_list<const Bytes*> parts) {
  Bytes out;
  for (const auto* p : parts) out.insert(out.end(), p->begin(), p->end());
  return out;
}
inline Bytes Of(const Hash& h) { return Bytes(h.begin(), h.end()); }
inline Hash LeafHash(const Hash& h) { return Sha(Cat({&(const Bytes&)Bytes{0x00}, &(const Bytes&)Of(h)})); }
inline Hash NodeHash(const Hash& l, const Hash& r) { return Sha(Cat({&(const Bytes&)Bytes{0x01}, &(const Bytes&)Of(l), &(const Bytes&)Of(r)})); }
inline Hash Mth(const std::vector<Hash>& hs, std::size_t lo, std::size_t hi) {
  const std::size_t n = hi - lo;
  if (n == 1) return LeafHash(hs[lo]);
  std::size_t k = 1;
  while (k * 2 < n) k *= 2;
  return NodeHash(Mth(hs, lo, lo + k), Mth(hs, lo + k, hi));
}
inline Hash PageRoot(const std::vector<Hash>& hs) {
  const Bytes domain{'S', 'B', 'A', 'U', 'D', '1', 0, 'p', 'a', 'g', 'e'};
  return Sha(Cat({&domain, &(const Bytes&)Of(Mth(hs, 0, hs.size()))}));
}
inline Hash EntryHash(const unsigned char* e) {
  const Bytes domain{'S', 'B', 'A', 'U', 'D', '1', 0, 'e', 'n', 't', 'r', 'y'};
  Bytes in = domain;
  in.insert(in.end(), e, e + 40);
  in.push_back(static_cast<unsigned char>(e[40] & ~0x04));  // payload_evicted (flags bit 2) is not hashed
  in.insert(in.end(), e + 41, e + 224);
  in.insert(in.end(), e + 352, e + 416);
  return Sha(in);
}
inline std::string Hex(const unsigned char* p, std::size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (std::size_t i = 0; i < n; ++i) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
  return s;
}

struct OEntry {
  std::uint64_t ordinal = 0, txn_order = 0;
  std::uint16_t kind = 0;
  std::uint32_t flags = 0;
  std::string hash_hex, prev_hex, txn_hex, entry_uuid_hex;
  // audit P3 (growth evidence): the identity fields of the entry, raw (+72 session, +88 principal, +104 agent type, +120 instance, +136 run, +152 subject a)
  // and the header outcome u16 (+44).
  std::string session_hex, principal_hex, agent_type_hex, instance_hex, run_hex, subject_hex;
  std::uint16_t outcome = 0;
  std::array<std::uint64_t, 16> payload{};
  bool complete = false;  // checksum and hash agree
};
struct OPage {
  std::uint64_t number = 0, sequence = 0, first_ordinal = 0, next = 0;
  std::uint32_t slots = 0, used = 0;
  std::string chain_hex, prev_root_hex, prev_last_hex, root_hex;
  bool torn = false;
  std::vector<OEntry> entries;
};
struct OChain {
  std::string error;  // empty = the oracle accepts the chain (first failure otherwise)
  std::vector<OPage> pages;
  std::uint64_t entries = 0;
  std::string head_hash_hex, chain_hex;
  std::uint64_t first_page = 0;
  bool ok() const { return error.empty(); }
};

inline bool PReadAt(int fd, std::uint64_t off, Bytes& out, std::size_t n) {
  out.assign(n, 0);
  std::size_t done = 0;
  while (done < n) {
    const auto r = ::pread(fd, out.data() + done, n - done, static_cast<off_t>(off + done));
    if (r <= 0) return false;
    done += static_cast<std::size_t>(r);
  }
  return true;
}

// Finds the first page of the chain by scanning every page of the file.
inline std::uint64_t FindFirstPage(int fd, std::uint32_t P, std::uint64_t pages) {
  Bytes head;
  for (std::uint64_t n = 0; n < pages; ++n) {
    if (!PReadAt(fd, n * P, head, 512)) break;
    if (std::memcmp(head.data() + 128, "SBAUDC01", 8) == 0 && Le64(head.data() + 160) == 0) return n;
  }
  return 0;
}

// Parses and verifies the chain from raw bytes. `first_page` 0 = scan.
inline OChain ReadChain(const std::filesystem::path& path, std::uint32_t P, std::uint64_t first_page = 0) {
  OChain out;
  const int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0) { out.error = "cannot open file"; return out; }
  struct Closer { int fd; ~Closer() { ::close(fd); } } closer{fd};
  const std::uint64_t file_pages = std::filesystem::file_size(path) / P;
  if (first_page == 0) first_page = FindFirstPage(fd, P, file_pages);
  if (first_page == 0) { out.error = "no audit chain first page found"; return out; }
  out.first_page = first_page;
  const std::uint32_t slots = (P - 512) / 512;
  Bytes image;
  std::uint64_t page = first_page, seq = 0, ordinal = 0;
  Hash prev{}, prev_root{};
  std::vector<std::uint64_t> seen;
  std::string chain_hex;
  while (page != 0) {
    for (auto s : seen) if (s == page) { out.error = "cycle at page " + std::to_string(page); return out; }
    seen.push_back(page);
    if (page >= file_pages || !PReadAt(fd, page * P, image, P)) { out.error = "unreadable page " + std::to_string(page); return out; }
    const unsigned char* p = image.data();
    if (std::memcmp(p + 128, "SBAUDC01", 8) != 0) { out.error = "page " + std::to_string(page) + " has no SBAUDC01 magic"; return out; }
    OPage pg;
    pg.number = page;
    pg.slots = Le32(p + 140);
    pg.sequence = Le64(p + 160);
    pg.first_ordinal = Le64(p + 168);
    pg.next = Le64(p + 256);
    pg.chain_hex = Hex(p + 144, 16);
    pg.prev_root_hex = Hex(p + 176, 32);
    pg.prev_last_hex = Hex(p + 208, 32);
    if (Le16(p + 136) != 1 || Le16(p + 138) != 512 || pg.slots != slots || Le16(p + 240) != 1 || Le16(p + 242) != 1) { out.error = "family header fault at page " + std::to_string(page); return out; }
    if (chain_hex.empty()) chain_hex = pg.chain_hex;
    if (pg.chain_hex != chain_hex) { out.error = "chain uuid differs at page " + std::to_string(page); return out; }
    if (pg.sequence != seq) { out.error = "page sequence break at page " + std::to_string(page); return out; }
    if (pg.first_ordinal != seq * slots) { out.error = "first ordinal break at page " + std::to_string(page); return out; }
    if (seq > 0) {
      if (pg.prev_root_hex != Hex(prev_root.data(), 32)) { out.error = "prev_page_root mismatch at page " + std::to_string(page); return out; }
      if (pg.prev_last_hex != Hex(prev.data(), 32)) { out.error = "prev_page_last_entry_hash mismatch at page " + std::to_string(page); return out; }
    }
    std::vector<Hash> leaves;
    bool ended = false;
    for (std::uint32_t s = 0; s < slots; ++s) {
      const unsigned char* e = p + 512 + 512 * s;
      bool zero = true;
      for (int i = 0; i < 512 && zero; ++i) zero = e[i] == 0;
      if (zero) { ended = true; continue; }
      if (ended) { out.error = "slot after an empty slot at page " + std::to_string(page) + " slot " + std::to_string(s); return out; }
      Bytes eb(e, e + 512);
      const Hash cs = Sha(Bytes(e, e + 504));
      if (std::memcmp(cs.data(), e + 504, 8) != 0) {
        pg.torn = true;  // a torn slot: ignorable only as the very last thing on the last page (a later non-empty slot or a successor refuses below)
        ended = true;
        continue;
      }
      const Hash h = EntryHash(e);
      OEntry en;
      en.ordinal = Le64(e + 8);
      en.kind = Le16(e + 6);
      en.flags = Le32(e + 40);
      en.txn_order = Le64(e + 64);
      en.txn_hex = Hex(e + 48, 16);
      en.entry_uuid_hex = Hex(e + 16, 16);
      en.session_hex = Hex(e + 72, 16);
      en.principal_hex = Hex(e + 88, 16);
      en.agent_type_hex = Hex(e + 104, 16);
      en.instance_hex = Hex(e + 120, 16);
      en.run_hex = Hex(e + 136, 16);
      en.subject_hex = Hex(e + 152, 16);
      en.outcome = Le16(e + 44);
      for (int i = 0; i < 16; ++i) en.payload[i] = Le64(e + 224 + 8 * i);
      en.hash_hex = Hex(h.data(), 32);
      en.prev_hex = Hex(e + 384, 32);
      const Hash pd = Sha(Bytes(e + 224, e + 352));
      const bool evicted = (e[40] & 0x04) != 0;
      bool payload_zero = true;
      for (int i = 224; i < 352 && payload_zero; ++i) payload_zero = e[i] == 0;
      if (evicted ? !payload_zero : std::memcmp(pd.data(), e + 352, 32) != 0) { out.error = "payload digest mismatch at ordinal " + std::to_string(en.ordinal); return out; }
      if (std::memcmp(h.data(), e + 416, 32) != 0) { out.error = "entry hash mismatch at ordinal " + std::to_string(en.ordinal); return out; }
      if (en.ordinal != ordinal) { out.error = "ordinal break: found " + std::to_string(en.ordinal) + " expected " + std::to_string(ordinal); return out; }
      if (std::memcmp(e + 384, prev.data(), 32) != 0) { out.error = "hash link break at ordinal " + std::to_string(en.ordinal); return out; }
      en.complete = true;
      prev = h;
      leaves.push_back(h);
      ++ordinal;
      pg.entries.push_back(std::move(en));
    }
    pg.used = static_cast<std::uint32_t>(pg.entries.size());
    if (pg.next != 0 && pg.used != slots) { out.error = "a page with a successor is not full at page " + std::to_string(page); return out; }
    if (!leaves.empty()) { prev_root = PageRoot(leaves); pg.root_hex = Hex(prev_root.data(), 32); }
    const auto next = pg.next;
    out.pages.push_back(std::move(pg));
    page = next;
    ++seq;
  }
  out.entries = ordinal;
  out.head_hash_hex = Hex(prev.data(), 32);
  out.chain_hex = chain_hex;
  return out;
}

// ---- the new-process form
inline std::string Serialize(const OChain& c) {
  std::ostringstream o;
  o << "ORACLE_ERROR " << (c.error.empty() ? "-" : c.error) << "\n";
  o << "ORACLE_CHAIN " << c.chain_hex << " first_page=" << c.first_page << " entries=" << c.entries << " pages=" << c.pages.size() << " head=" << c.head_hash_hex << "\n";
  for (const auto& p : c.pages)
    o << "ORACLE_PAGE " << p.number << " seq=" << p.sequence << " used=" << p.used << " next=" << p.next << " torn=" << (p.torn ? 1 : 0) << " root=" << (p.root_hex.empty() ? "-" : p.root_hex) << "\n";
  for (const auto& p : c.pages)
    for (const auto& e : p.entries) {
      o << "ORACLE_ENTRY " << e.ordinal << " kind=" << e.kind << " flags=" << e.flags << " hash=" << e.hash_hex << " txn=" << e.txn_hex << " order=" << e.txn_order
        << " payload0=" << e.payload[0] << " payload1=" << e.payload[1] << " payload2=" << e.payload[2] << " session=" << e.session_hex << " principal=" << e.principal_hex
        << " agent_type=" << e.agent_type_hex << " instance=" << e.instance_hex << " run=" << e.run_hex << " subject=" << e.subject_hex << " outcome=" << e.outcome << " payload=";
      for (int i = 0; i < 16; ++i) o << (i ? "," : "") << e.payload[i];
      o << "\n";
    }
  return o.str();
}
// audit P3: the TIP state of every transaction order the entries cite, read by THIS (new) process from the file with the offline inventory reader (its chain decoders are
// the engine's: the shared-code limit, stated in the report), and named by the oracle's OWN table of the durable state codes (not the engine's name function).
inline std::string SerializeTxns(const OChain& c, const std::filesystem::path& path, std::uint32_t page_size);
// Child entry: `<bin> --audit-oracle <file> <page size>`: prints the dump and returns 0; returns -1 when the arguments do not ask for it.
inline int OracleChildMain(int argc, char** argv) {
  for (int i = 1; i + 2 < argc; ++i)
    if (std::string(argv[i]) == "--audit-oracle") {
      const auto page_size = static_cast<std::uint32_t>(std::strtoul(argv[i + 2], nullptr, 10));
      const auto chain = ReadChain(argv[i + 1], page_size);
      std::fputs(Serialize(chain).c_str(), stdout);
      std::fputs(SerializeTxns(chain, argv[i + 1], page_size).c_str(), stdout);
      return 0;
    }
  return -1;
}
inline const char* OracleStateName(unsigned code) {
  static const char* names[] = {"unused", "starting", "active", "read_only_active", "prepared", "committing", "committed", "rolling_back", "rolled_back", "dead", "limbo", "recovering", "archived"};
  return code < 13 ? names[code] : "unknown_code";
}
inline std::string SerializeTxns(const OChain& c, const std::filesystem::path& path, std::uint32_t page_size) {
  std::ostringstream o;
  std::map<std::uint64_t, bool> orders;
  for (const auto& p : c.pages)
    for (const auto& e : p.entries)
      if (e.txn_order) orders[e.txn_order] = true;
  if (orders.empty()) return {};
  const auto view = scratchbird::tests::offline::ReadInventory(path, page_size);
  for (const auto& [order, unused] : orders) {
    (void)unused;
    const auto word = view.words.find(order);
    const auto header = view.headers.find(order);
    o << "ORACLE_TXN order=" << order << " state=" << (word == view.words.end() ? "absent" : OracleStateName(static_cast<unsigned>(word->second.state)))
      << " uuid=" << (header == view.headers.end() ? "-" : Hex(header->second.transaction_uuid.bytes.data(), 16)) << "\n";
  }
  return o.str();
}
struct OracleRun {
  bool ran = false;
  std::string output;
  std::string error;       // ORACLE_ERROR value ("" = accepted)
  std::uint64_t entries = 0, pages = 0, first_page = 0;
  std::string head_hex, chain_hex;
  struct Page { std::uint64_t number = 0, sequence = 0, used = 0, next = 0; bool torn = false; std::string root; };
  std::vector<Page> page_list;
  struct Entry {
    std::uint64_t ordinal = 0;
    unsigned kind = 0;
    std::string hash, txn;
    std::uint64_t order = 0, p0 = 0, p1 = 0, p2 = 0;
    std::string session, principal, agent_type, instance, run, subject;  // audit P3
    unsigned outcome = 0;
    std::array<std::uint64_t, 16> payload{};
    std::string tip_state;  // the independent TIP state name the oracle read for `order` ("" = no header found)
  };
  std::vector<Entry> entry_list;
  // The oracle's own TIP reading for every transaction order the entries cite: order -> (state name, header transaction uuid).
  struct Txn { std::string state, uuid; };
  std::map<std::uint64_t, Txn> txns;
};
inline std::string Field(const std::string& line, const std::string& key) {
  const auto at = line.find(key + "=");
  if (at == std::string::npos) return {};
  const auto end = line.find(' ', at);
  return line.substr(at + key.size() + 1, end == std::string::npos ? std::string::npos : end - at - key.size() - 1);
}
// Runs the oracle in a NEW process (the same binary re-executed) and parses its dump.
inline OracleRun RunOracleInNewProcess(const std::string& self, const std::filesystem::path& db, std::uint32_t page_size) {
  OracleRun run;
  int fds[2];
  if (::pipe(fds) != 0) return run;
  const pid_t pid = ::fork();
  if (pid < 0) return run;
  if (pid == 0) {
    ::dup2(fds[1], 1);
    ::close(fds[0]);
    ::close(fds[1]);
    const std::string size = std::to_string(page_size), file = db.string();
    ::execl(self.c_str(), self.c_str(), "--audit-oracle", file.c_str(), size.c_str(), static_cast<char*>(nullptr));
    ::_exit(127);
  }
  ::close(fds[1]);
  char buf[8192];
  ssize_t n;
  while ((n = ::read(fds[0], buf, sizeof buf)) > 0) run.output.append(buf, static_cast<std::size_t>(n));
  ::close(fds[0]);
  int status = 0;
  ::waitpid(pid, &status, 0);
  run.ran = WIFEXITED(status) && WEXITSTATUS(status) == 0;
  std::istringstream in(run.output);
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind("ORACLE_ERROR ", 0) == 0) run.error = line.substr(13) == "-" ? "" : line.substr(13);
    else if (line.rfind("ORACLE_CHAIN ", 0) == 0) {
      run.chain_hex = line.substr(13, 32);
      run.first_page = std::strtoull(Field(line, "first_page").c_str(), nullptr, 10);
      run.entries = std::strtoull(Field(line, "entries").c_str(), nullptr, 10);
      run.pages = std::strtoull(Field(line, "pages").c_str(), nullptr, 10);
      run.head_hex = Field(line, "head");
    } else if (line.rfind("ORACLE_PAGE ", 0) == 0) {
      OracleRun::Page p;
      p.number = std::strtoull(line.c_str() + 12, nullptr, 10);
      p.sequence = std::strtoull(Field(line, "seq").c_str(), nullptr, 10);
      p.used = std::strtoull(Field(line, "used").c_str(), nullptr, 10);
      p.next = std::strtoull(Field(line, "next").c_str(), nullptr, 10);
      p.torn = Field(line, "torn") == "1";
      p.root = Field(line, "root");
      run.page_list.push_back(p);
    } else if (line.rfind("ORACLE_ENTRY ", 0) == 0) {
      OracleRun::Entry e;
      e.ordinal = std::strtoull(line.c_str() + 13, nullptr, 10);
      e.kind = static_cast<unsigned>(std::strtoul(Field(line, "kind").c_str(), nullptr, 10));
      e.hash = Field(line, "hash");
      e.txn = Field(line, "txn");
      e.order = std::strtoull(Field(line, "order").c_str(), nullptr, 10);
      e.p0 = std::strtoull(Field(line, "payload0").c_str(), nullptr, 10);
      e.p1 = std::strtoull(Field(line, "payload1").c_str(), nullptr, 10);
      e.p2 = std::strtoull(Field(line, "payload2").c_str(), nullptr, 10);
      e.session = Field(line, "session");
      e.principal = Field(line, "principal");
      e.agent_type = Field(line, "agent_type");
      e.instance = Field(line, "instance");
      e.run = Field(line, "run");
      e.subject = Field(line, "subject");
      e.outcome = static_cast<unsigned>(std::strtoul(Field(line, "outcome").c_str(), nullptr, 10));
      {
        const auto list = Field(line, "payload");
        std::size_t at = 0;
        for (int i = 0; i < 16 && at < list.size(); ++i) {
          e.payload[static_cast<std::size_t>(i)] = std::strtoull(list.c_str() + at, nullptr, 10);
          const auto comma = list.find(',', at);
          if (comma == std::string::npos) break;
          at = comma + 1;
        }
      }
      run.entry_list.push_back(e);
    } else if (line.rfind("ORACLE_TXN ", 0) == 0) {
      OracleRun::Txn t;
      t.state = Field(line, "state");
      t.uuid = Field(line, "uuid");
      run.txns[std::strtoull(Field(line, "order").c_str(), nullptr, 10)] = t;
    }
  }
  return run;
}
}  // namespace scratchbird::tests::audit
