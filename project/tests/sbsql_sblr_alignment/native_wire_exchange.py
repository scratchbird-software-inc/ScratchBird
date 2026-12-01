#!/usr/bin/env python3
# Copyright (c) 2026 ScratchBird Software Inc.
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# SPDX-License-Identifier: MPL-2.0
"""SEARCH_KEY: SB_NATIVE_WIRE_EXCHANGE (S4h part 1 regression test, 2026-12-08).

The REAL multi-process exchange of the thin slice, as a ctest: SBsql (the client, SBWP) -> SBgate (the listener) ->
SBParser (the SBsql parser worker) -> SBsrv (the server, started with NO --config) -> the engine, on a database made
by the production native create fixture (native_login_material create) at one page size. Plain TCP (--sslmode=disable);
TLS and the SBWP-over-TLS path are NOT exercised here (the listener's tls_required policy is a separate route).

Steps and assertions:
  1. SBsrv serves (lifecycle service_ready=true), then SBgate (TCP port chosen by bind(0)), each with a readiness
     wait, never a sleep. Control directories are short (the listener refuses MANAGEMENT_SOCKET_PATH_TOO_LONG).
  2. SBsql: `SELECT 1 AS one` prints the table with `one | 1`; `-q -A -t` prints `1`; `SELECT 2 AS two`;
     `SELECT 1 AS one, 2 AS two`. ROUTE B (2026-12-11; OLD: bare `SELECT 1` was SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED, route B "WILL flip
     this assertion"): bare `SELECT 1` (also `select 1`, `SELECT 1;`, `SELECT 2`, `VALUES (1)`, the int64 maximum) prints the table whose
     column carries the PARSER's default name `column1` (2026-12-12; OLD: `key_a`, a fixture-list name the parser's own binding gave the one
     column of a literal VALUES relation and that leaked into the user-visible result; NEW: the same rule as the unaliased scalar-projection
     route, column1, column2, ... by position; the engine sends no name) and the value; `-q -A -t` prints `1`. Refused shapes keep their machine tokens:
     `SELECT 1 + 0 AS s` and bare `SELECT 1 + 0`, `SELECT -1` (OLD, until 2026-12-15: NEW, the parser folds the minus and it RUNS; `SELECT - -1` is the refused operator) and CREATE TABLE are
     SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED (OLD, 2026-12-13: `VALUES (1), (2)` was in this list; WIDER LITERALS: a literal VALUES TABLE now runs: ONE vector of R rows by
     C columns, the parser prints columns column1..columnC and the rows in the order written, no server cursor; the bound is 16 rows by 16 columns, no streaming exists,
     above it ENGINE.NATIVE.RESULT_ROW_BOUND_EXCEEDED; BOOLEAN literals in a VALUES table run too (the vector carries one byte per boolean, the parser prints true / false; a bare `SELECT TRUE` also runs since 2026-12-24 (OLD: it was a scalar projection and stopped in the parser), as do decimal literals and int64-overflow literals); more than 32 literals in one statement stops in the PARSER (the statement cohort's 32 numeric slots)), `SELECT 'a' AS t` is ENGINE.NATIVE.RESULT_VECTOR_TYPE_NOT_BUILT, `SELECT 1 FROM t` is
     ENGINE.NATIVE.WIRE_NAME_RESOLVE_S5 (the parser's own refusal), `SELECT 1.5` (OLD, until 2026-12-24: QOW-DIAG-RELATIONAL-LIVE-VALUES-PAYLOAD-V1) now RUNS. Inside ONE open line-protocol session every statement, accepted or refused, leaves the data file byte-identical
     (route B check). A WRONG password gives the generic
     SECURITY.AUTHENTICATION.LOGIN_FAILED and the database file is byte-identical before and after it.
     The line client (AUTH / EXECUTE over the same TCP port) gets RESULT query.evaluate_projection with row one = 1.
  3. SIGTERM, listener first then server: SBsrv exits 0; no SBgate / SBParser / SBsrv process of this run is left;
     the DATABASE directory holds ONLY the database file; the control directories hold exactly the expected files
     (a new stray file fails); the changed database pages are a subset of the transaction-state, transaction-header
     and session-ledger chains (native_login `pages`); the TIP and ledger (native_state_dump) show every session of
     the run ENDED: its transaction slot rolled_back, four ledger records per login (connection, session begin, attachment, session end), nothing orphaned.
  4. A restart of SBsrv serves again and leaves the file byte-identical (strace variant: 0 write-class syscalls on
     the data descriptor, 0 `.sb.` syscalls, for the whole restart run).
  strace variant (--strace): SBsrv runs under `strace -f` (strace_attribution.py, the pid-aware helper): 0 syscalls
     name a `.sb.` path; every write-class syscall on the data file is a 512-byte pwrite64, an fsync, or the one whole-page write of a chain acquiring a NEW page (a chain page listed by `pages`, written once); none before
     service_ready (the startup), none after SIGTERM except at most one shutdown fsync; the 512-byte pwrite64 count is AT MOST
     logins x per_login where per_login is DERIVED here, not a constant: the S4e child (native_login serve ... trace,
     run unstraced on a COPY of the freshly created file) reports the writes of two approvals and of ending two
     sessions; per_login = approvals/2 + ends/2 (6 + 3 = 9 at the measured configuration); a negative control (a
     create traced the same way) must show pwrite64 on the data file, or the detector is not trusted.
Keep the work directories for inspection with SB_WIRE_EXCHANGE_KEEP=1. Every child's log is printed on failure.
"""
import argparse
import hashlib
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from strace_attribution import data_descriptors, merge_split_lines  # noqa: E402

# The shared process-readiness helpers of the live route smoke (find_free_port, wait_for_tcp): not copied.
LIVE_ROUTE_DIR = os.path.join(os.path.dirname(HERE), "sbsql_parser_worker")
sys.path.insert(0, LIVE_ROUTE_DIR)
from sbsql_sb_isql_live_route_smoke import find_free_port, wait_for_tcp  # noqa: E402

USER = "fixture_owner"                       # the create fixture's bootstrap principal (native_login_material_test.cpp)
PASSWORD = "S4a-Fixture-Bootstrap-Pw-7f3a91c2d8"     # its test password (a public test constant, as in that fixture)
WRONG = "S4c-Wrong-Pw-4d9e1a77c0b2"
WRITE_CALLS = r"(pwrite64|pwrite|write|writev|pwritev2?|ftruncate|fallocate|fsync|fdatasync|sync_file_range)"
# NEW (slow-cost2): every literal `name(` the WRITE_CALLS pattern can match (pwritev2? = pwritev( and pwritev2( ); a line with none of them cannot match it.
WRITE_CALL_LITERALS = ("pwrite64(", "pwrite(", "write(", "writev(", "pwritev(", "pwritev2(", "ftruncate(", "fallocate(", "fsync(", "fdatasync(", "sync_file_range(")

PROCS = []          # (name, Popen) every child started, for the finally block
FAILURE_LOGS = []   # (title, path) printed on failure


class Fail(Exception):
    pass


def check(condition, message):
    if not condition:
        raise Fail(message)


def sha256(path):
    with open(path, "rb") as handle:
        return hashlib.sha256(handle.read()).hexdigest()


def read_text(path, tail=3000):
    try:
        with open(path, encoding="utf-8", errors="replace") as handle:
            return handle.read()[-tail:]
    except OSError:
        return ""


def process_alive_for(work):
    """Pids whose command line names this run's work directory (children of the stack)."""
    found = []
    for entry in os.listdir("/proc"):
        if not entry.isdigit() or int(entry) == os.getpid():
            continue
        try:
            with open(f"/proc/{entry}/cmdline", "rb") as handle:
                text = handle.read().decode("utf-8", errors="replace")
        except OSError:
            continue
        if work in text:
            found.append((int(entry), text.replace("\0", " ")[:160]))
    return found


def wait_ready(path, token, process, what, timeout=180):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise Fail(f"{what} exited {process.returncode} before it was ready")
        try:
            with open(path, encoding="utf-8", errors="replace") as handle:
                if token in handle.read():
                    return
        except OSError:
            pass
        time.sleep(0.05)
    raise Fail(f"{what}: not ready within {timeout} s ({path} never held {token})")


def server_command(args, work, database, strace_log=None, ctl="sc", run="sr"):
    command = [args.sbsrv, "--foreground", "--no-listeners", "--database", database,
               "--control-dir", os.path.join(work, ctl), "--runtime-dir", os.path.join(work, run),
               "--sbps-endpoint", os.path.join(work, ctl, "sb_server.sbps.sock")]
    if strace_log:
        command = ["strace", "-f", "-qq", "-s", "1024", "-o", strace_log] + command
    return command


def start(name, command, work, env=None):
    out = os.path.join(work, f"{name}.out")
    FAILURE_LOGS.append((name, out))
    sink = open(out, "w", encoding="utf-8")
    process = subprocess.Popen(command, stdout=sink, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                               start_new_session=True, env=env)
    sink.close()
    PROCS.append((name, process))
    return process


def start_server(args, work, database, tag, strace_log=None, ctl="sc", run="sr"):
    env = {k: v for k, v in os.environ.items() if k != "SCRATCHBIRD_CONFIG"}   # NO --config, NO config file from the environment
    process = start(tag, server_command(args, work, database, strace_log, ctl, run), work, env)
    wait_ready(os.path.join(work, ctl, "sb_server.lifecycle.state"), "service_ready=true", process, tag)
    check(os.path.exists(os.path.join(work, ctl, "sb_server.sbps.sock")), f"{tag}: serving but no SBPS socket")
    return process


def server_pid(work, ctl="sc"):
    with open(os.path.join(work, ctl, "sb_server.pid"), encoding="utf-8") as handle:
        return int(handle.read().strip())


def stop_server(process, work, tag, ctl="sc"):
    os.kill(server_pid(work, ctl), signal.SIGTERM)
    try:
        code = process.wait(timeout=120)
    except subprocess.TimeoutExpired:
        raise Fail(f"{tag}: no exit within 120 s of SIGTERM")
    check(code == 0, f"{tag}: exit {code} after SIGTERM")


def start_listener(args, work, database, env=None):
    last = None
    for attempt in range(3):                      # bind(0) then release is a race under -j parallel runs: retry on a new port
        port = find_free_port()
        process = start("listener", [
            args.listener, "--foreground", "--protocol-family=sbsql", "--listener-profile=default",
            "--bundle-contract-id=bundle.default@1", f"--database-selector=dev_bootstrap_path:{database}",
            f"--server-endpoint=unix:{os.path.join(work, 'sc', 'sb_server.sbps.sock')}",
            f"--parser-executable={args.parser}", f"--control-dir={os.path.join(work, 'lc')}",
            f"--runtime-dir={os.path.join(work, 'lr')}", "--bind-address=127.0.0.1", f"--port={port}",
            "--warm-pool-min=1", "--warm-pool-max=2"], work, env)
        try:
            wait_for_tcp(port, timeout=60)
            if process.poll() is None:
                return process, port
        except Exception as exc:  # noqa: BLE001
            last = exc
        if process.poll() is None:
            process.kill()
        process.wait()
    raise Fail(f"the listener never accepted on a port: {last}")


def sbsql(args, work, port, label, sql, user=USER, password=PASSWORD, extra=(), env=None, script=False):
    """`script=True` runs the text as an input FILE (`-i`: one statement at a time, so a client-side SET applies to the statements after it); otherwise `-c sql`."""
    if script:
        script_path = os.path.join(work, f"script-{label}.sql")
        with open(script_path, "w", encoding="utf-8") as handle:
            handle.write(sql + "\n")
    command = [args.sbsql, os.path.join(work, "db", "t.sdb"), "--host=127.0.0.1", f"--port={port}",
               "--sslmode=disable", "-U", user, "-P", password, *extra, *(("-i", script_path) if script else ("-c", sql))]
    try:
        done = subprocess.run(command, capture_output=True, text=True, timeout=120, stdin=subprocess.DEVNULL,
                              env=None if env is None else {**os.environ, **env})
    except subprocess.TimeoutExpired as exc:
        raise Fail(f"SBsql {label!r}: no answer within 120 s: {exc.stdout!r} {exc.stderr!r}")
    log = os.path.join(work, f"client-{label}.out")
    with open(log, "w", encoding="utf-8") as handle:
        handle.write(f"$ SBsql ... {' '.join(extra)} -c {sql!r}\nrc={done.returncode}\n--stdout--\n{done.stdout}\n--stderr--\n{done.stderr}\n")
    FAILURE_LOGS.append((f"client-{label}", log))
    return done


def line_client(port, lines, expect, after=None):
    """The line protocol of the parser (greeting, then AUTH / EXECUTE / QUIT). Each reply is read until its terminal
    line, with a deadline: no sleeps. `after(index, reply)` (optional) runs once each reply of lines[index] has been read."""
    conn = socket.create_connection(("127.0.0.1", port), timeout=30)
    conn.settimeout(30)
    buffer = b""

    def read_until(markers):
        nonlocal buffer
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            text = buffer.decode("utf-8", errors="replace")
            if any(re.search(marker, text, re.M) for marker in markers):
                taken, buffer = buffer, b""
                return taken.decode("utf-8", errors="replace")
            chunk = conn.recv(65536)
            if not chunk:
                break
            buffer += chunk
        raise Fail(f"line client: no terminal line {markers} in {buffer.decode('utf-8', errors='replace')[-800:]!r}")

    transcript = [read_until([r"parser ready"])]
    for index, (line, terminal) in enumerate(zip(lines, expect)):
        conn.sendall((line + "\n").encode())
        transcript.append(read_until(terminal))
        if after is not None:
            after(index, transcript[-1])
    conn.close()
    return transcript


def page_set(args, path, size):
    done = subprocess.run([args.login_bin, "pages", path, str(size)], capture_output=True, text=True, timeout=300)
    match = re.search(r"PAGES state=([\d,]*) header=([\d,]*) ledger=([\d,]*)", done.stdout)
    check(match, f"pages mode: {done.stdout!r} {done.stderr[-500:]!r}")
    allowed = set()
    for group in (1, 2, 3):
        allowed |= {int(x) for x in match.group(group).split(",") if x}
    return allowed


def state_dump(args, path, size):
    done = subprocess.run([args.state_dump, path, str(size)], capture_output=True, text=True, timeout=300)
    check(done.returncode == 0, f"native_state_dump: {done.stderr[-500:]}")
    tips = {int(m.group(1)): m.group(2) for m in re.finditer(r"^TIP order=(\d+) state=(\S+)", done.stdout, re.M)}
    ledger = re.findall(r"^LEDGER ordinal=(\d+) kind=(\S+)", done.stdout, re.M)
    return tips, ledger


def measure_per_login(args, work, created, size):
    """Derive the writes per login from the S4e child (native_login serve .. trace) on a COPY of the fresh file."""
    scratch = os.path.join(work, "measure")
    os.mkdir(scratch)
    copy = os.path.join(scratch, "m.sdb")
    shutil.copyfile(os.path.join(work, "db", "t.sdb"), copy)
    def field(name):
        return re.search(name + r"=([0-9a-f]+)", created).group(1)
    done = subprocess.run([args.login_bin, "serve", copy, "trace", field("database"), field("bootstrap"), field("service")],
                          capture_output=True, text=True, timeout=900)
    check(done.returncode == 0 and "LOGIN_OK" in done.stdout, f"the S4e measuring child failed: {done.stdout[-800:]} {done.stderr[-800:]}")
    got = {m.group(1): (int(m.group(2)), int(m.group(3))) for m in re.finditer(r"MEASURE op=(\S+) writes=(\d+) syncs=(\d+)", done.stdout)}
    approve, ended = got["approve"][0], got["end_sessions"][0]
    check(approve % 2 == 0 and ended % 2 == 0 and approve > 0 and ended > 0, f"unexpected S4e counts {got}")
    shutil.rmtree(scratch)
    return approve // 2 + ended // 2, (approve // 2, ended // 2)


EXPECT_SERVER_FILES = {
    "sb_server.audit.sbobs", "sb_server.lifecycle.journal", "sb_server.lifecycle.state", "sb_server.metrics.sbobs",
    "sb_server.owner", "sb_server.pid", "sb_server.sbobs", "sb_server.sbps.endpoint", "support-bundles"}
# After a clean shutdown the SBPS socket is gone; support-bundles is a directory the server creates holding its one index file.
LISTENER_CONTROL = {".management.sock", ".owner", ".owner.lock"}
LISTENER_RUNTIME = {".lifecycle.state", ".lifecycle.state.lock"}


def check_directories(work):
    check(os.listdir(os.path.join(work, "db")) == ["t.sdb"], f"the database directory holds more than the database file: {sorted(os.listdir(os.path.join(work, 'db')))}")
    got = set(os.listdir(os.path.join(work, "sc")))
    check(got == EXPECT_SERVER_FILES, f"server control directory: unexpected {sorted(got - EXPECT_SERVER_FILES)}, missing {sorted(EXPECT_SERVER_FILES - got)}")
    check(os.listdir(os.path.join(work, "sc", "support-bundles")) == ["support_bundle_index.sbobs"], f"support-bundles holds {os.listdir(os.path.join(work, 'sc', 'support-bundles'))}")
    for name, suffixes in (("lc", LISTENER_CONTROL), ("lr", LISTENER_RUNTIME)):
        names = os.listdir(os.path.join(work, name))
        ids = {n.split(".", 1)[0] for n in names}
        check(len(ids) == 1, f"{name}: expected one listener id, found {sorted(names)}")
        stems = {"." + n.split(".", 1)[1] for n in names}
        check(stems == suffixes, f"{name}: files {sorted(names)} are not exactly the expected {sorted(suffixes)}")
    check(os.listdir(os.path.join(work, "sr")) == [], f"server runtime directory is not empty: {os.listdir(os.path.join(work, 'sr'))}")


def analyse_strace(log, path, logins, per_login, label, restart, size=0, allowed=frozenset(), map_pages=frozenset(), boundaries=0):
    with open(log, encoding="utf-8", errors="replace") as handle:
        lines = merge_split_lines(handle.readlines())
    sb_lines = [line for line in lines if ".sb." in line]
    check(not sb_lines, f"{label}: {len(sb_lines)} syscalls name a .sb. path, first: {sb_lines[0].strip() if sb_lines else ''}")
    spans = data_descriptors(lines, path)
    check(spans, f"{label}: no open of the data file was traced (the detector sees nothing)")
    region = "startup"
    counts = {"startup": [0, 0], "serving": [0, 0], "shutdown": [0, 0]}
    map_writes = []      # 512-byte writes to the page-allocation map page(s)
    full_pages = []      # (page number) of every whole-page write: a chain acquiring a NEW page is written whole, not in 512-byte sectors
    for index, line in enumerate(lines):
        if region == "startup" and "service_ready=true" in line:
            region = "serving"
        elif region == "serving" and "--- SIGTERM " in line:  # OLD: re.search(r"--- SIGTERM ", line) (a literal: the same test)
            region = "shutdown"
        # NEW (slow-cost2): every branch below acts only on a line the data descriptor covers, so a line it does not cover is skipped before
        # its three regex searches (OLD: all three ran on every one of the ~270,000 lines of a 76-login run, ~20 s of the 8K strace test).
        if not spans.covers(index):
            continue
        # NEW (slow-cost2): each search is run only when its literal can be present (a necessary condition of the pattern; the greedy
        # `.*` of the first one is quadratic on a long -s 1024 line such as a pread64). OLD: all three on every covered line.
        m = re.search(r"\bpwrite64\((\d+),.*,\s*(\d+),\s*(\d+)\)\s*=\s*(-?\d+)", line) if "pwrite64(" in line else None
        if m and spans.covers(index):
            count, offset, result = m.group(2), int(m.group(3)), m.group(4)
            if count == str(size) and result == count and offset % size == 0 and size != 512:
                full_pages.append(offset // size)
                check(region == "serving", f"{label} {region}: a whole-page data write outside the serving region: {line.strip()[:200]}")
                continue
            check(count == "512" and result == "512", f"{label} {region}: a {count}-byte data write at {offset} (returned {result}): {line.strip()[:200]}")
            if size and offset // size in map_pages:
                map_writes.append(offset // size)
            else:
                counts[region][0] += 1
            continue
        m = re.search(r"\b(?:fsync|fdatasync)\((\d+)\)\s*=\s*0", line) if ("fsync(" in line or "fdatasync(" in line) else None
        if m and spans.covers(index):
            counts[region][1] += 1
            continue
        m = re.search(r"\b" + WRITE_CALLS + r"\((\d+)", line) if any(name in line for name in WRITE_CALL_LITERALS) else None
        if m and spans.covers(index):
            raise Fail(f"{label} {region}: a write-class syscall that is not a 512-byte pwrite64 (or a whole new chain page) or an fsync on the data file: {line.strip()[:200]}")
    check(region != "startup", f"{label}: the service_ready marker was never traced")
    check(counts["startup"] == [0, 0], f"{label}: {counts['startup']} writes/syncs on the data file during the open")
    check(not full_pages or set(full_pages) <= set(allowed), f"{label}: whole-page writes to pages {sorted(full_pages)} that are not chain pages {sorted(allowed)}")
    check(len(full_pages) == len(set(full_pages)), f"{label}: a page was written whole more than once: {sorted(full_pages)}")
    counts["full_pages"] = sorted(full_pages)
    counts["map_writes"] = len(map_writes)
    if restart:
        check(all(counts[k] == [0, 0] for k in ("startup", "serving", "shutdown")) and not full_pages, f"{label}: a restart wrote or synced the data file: {counts}")
    else:
        # The S4e per-login count covers the state, header and ledger chains' sectors. A chain acquiring a NEW page adds, per new page, exactly the
        # whole-page write (counted apart), ONE 512-byte link write into the chain's previous page, and at most TWO 512-byte writes to the allocation map.
        # S5: each COMMIT / ROLLBACK boundary is ONE CompleteAndBegin: at most 4 sector writes (T1: 4 for an odd n, 3 for an even n) and ONE sync
        # under the default policy; the boundary adds NO ledger record.
        bound = logins * per_login + len(full_pages) + 4 * boundaries
        check(counts["serving"][0] <= bound, f"{label}: {counts['serving'][0]} chain-sector pwrite64 on the data file, at most {logins} logins x {per_login} + {len(full_pages)} link writes + 4 x {boundaries} boundaries = {bound} are implied by the approvals and the {len(full_pages)} new chain pages")
        check(len(map_writes) <= 2 * len(full_pages), f"{label}: {len(map_writes)} allocation-map writes for {len(full_pages)} new chain pages (at most 2 each)")
        every_write = counts["serving"][0] + len(full_pages) + len(map_writes)
        check(counts["serving"][1] <= every_write, f"{label}: more syncs ({counts['serving'][1]}) than data-file writes ({every_write})")
        check(counts["serving"][0] > 0, f"{label}: no pwrite64 at all for {logins} logins: the detector is blind")
        check(counts["shutdown"][0] == 0 and counts["shutdown"][1] <= 1, f"{label}: shutdown wrote {counts['shutdown']}")
    return counts, len(lines)


def header_dump(args, path, size):
    done = subprocess.run([args.state_dump, path, str(size)], capture_output=True, text=True, timeout=300)
    check(done.returncode == 0, f"native_state_dump: {done.stderr[-500:]}")
    out = {}
    for m in re.finditer(r"^HEADER order=(\d+) (.*)$", done.stdout, re.M):
        out[int(m.group(1))] = dict(item.split("=", 1) for item in m.group(2).split())
    return out


def run(args, work):
    size = args.size
    for name in ("db", "sc", "sr", "lc", "lr"):
        os.mkdir(os.path.join(work, name))
    database = os.path.join(work, "db", "t.sdb")
    created = subprocess.run([args.material_bin, "create", database, str(size)], capture_output=True, text=True, timeout=900)
    check(created.returncode == 0 and created.stdout.startswith("CREATED "), f"create: {created.stdout[-400:]} {created.stderr[-1500:]}")
    per_login, (per_approve, per_end) = measure_per_login(args, work, created.stdout, size)
    with open(database, "rb") as handle:
        image_before = handle.read()
    tips0, ledger0 = state_dump(args, database, size)
    chains_before = page_set(args, database, size)
    check(len(tips0) == 1 and not ledger0, f"a fresh file should hold one TIP slot and no ledger record: {tips0} {ledger0}")

    log1 = os.path.join(work, "srv1.strace") if args.strace else None
    server = start_server(args, work, database, "server1", log1)
    # SB_SBMV_TYPED_UUID_FIELDS (2026-12-17): the parser's own non-authoritative trace names the typed UUID fields it received (the public renderers drop a binary
    # identity by design, owner Q194): the listener forwards SCRATCHBIRD_SBPS_CLIENT_PHASE_TRACE_FILE to the parser it spawns (parser_pool.cpp, its explicit opt-in sink list).
    typed_trace = os.path.join(work, "typed-uuid-trace.log")
    listener, port = start_listener(args, work, database, dict(os.environ, SCRATCHBIRD_SBPS_CLIENT_PHASE_TRACE_FILE=typed_trace))
    logins = 0

    # --- the wrong password first: generic failure, the file is untouched ---
    before = sha256(database)
    bad = sbsql(args, work, port, "wrong", "SELECT 1 AS one", password=WRONG)
    check(bad.returncode != 0 and "SECURITY.AUTHENTICATION.LOGIN_FAILED" in bad.stdout + bad.stderr,
          f"a wrong password must be refused with the generic LOGIN_FAILED, got rc={bad.returncode}: {bad.stdout!r} {bad.stderr!r}")
    for leak in (WRONG, PASSWORD):
        check(leak not in bad.stdout + bad.stderr, f"the failure output echoes a password")
    check(sha256(database) == before, "a wrong password changed the database file")

    # --- the accepted shapes ---
    good = sbsql(args, work, port, "one", "SELECT 1 AS one"); logins += 1
    check(good.returncode == 0 and re.search(r"^\|\s*one\s*\|\s*$", good.stdout, re.M) and re.search(r"^\|\s*1\s*\|\s*$", good.stdout, re.M)
          and "(1 row)" in good.stdout, f"SELECT 1 AS one: rc={good.returncode} {good.stdout!r} {good.stderr!r}")
    quiet = sbsql(args, work, port, "quiet", "SELECT 1 AS one", extra=("-q", "-A", "-t")); logins += 1
    check(quiet.returncode == 0 and quiet.stdout.strip() == "1", f"-q -A -t: {quiet.stdout!r} {quiet.stderr!r}")
    two = sbsql(args, work, port, "two", "SELECT 2 AS two"); logins += 1
    check(two.returncode == 0 and re.search(r"^\|\s*two\s*\|\s*$", two.stdout, re.M) and re.search(r"^\|\s*2\s*\|\s*$", two.stdout, re.M),
          f"SELECT 2 AS two: {two.stdout!r} {two.stderr!r}")
    both = sbsql(args, work, port, "both", "SELECT 1 AS one, 2 AS two"); logins += 1
    check(both.returncode == 0 and re.search(r"^\|\s*one\s*\|\s*two\s*\|\s*$", both.stdout, re.M)
          and re.search(r"^\|\s*1\s*\|\s*2\s*\|\s*$", both.stdout, re.M), f"SELECT 1 AS one, 2 AS two: {both.stdout!r} {both.stderr!r}")

    # --- ROUTE B: bare `SELECT 1` (the object-free literal VALUES relation, query.execute) runs natively. The column name is the PARSER's
    # default for the one column of a literal VALUES relation (2026-12-12; OLD: `key_a`, a fixture-list name from its own binding context; NEW:
    # `column1`, the same rule as the unaliased scalar-projection route); the engine sends no name. ---
    for label, sql, value in (("bare1", "SELECT 1", "1"), ("bare-lower", "select 1", "1"), ("bare-semi", "SELECT 1;", "1"),
                              ("bare2", "SELECT 2", "2"), ("values1", "VALUES (1)", "1"),
                              ("bare-max", "SELECT 9223372036854775807", "9223372036854775807")):
        bare = sbsql(args, work, port, label, sql); logins += 1
        check(bare.returncode == 0 and re.search(r"^\|\s*column1\s*\|\s*$", bare.stdout, re.M) and re.search(r"^\|\s*" + value + r"\s*\|\s*$", bare.stdout, re.M)
              and "(1 row)" in bare.stdout, f"{sql!r}: rc={bare.returncode} {bare.stdout!r} {bare.stderr!r}")
    quiet_bare = sbsql(args, work, port, "quiet-bare", "SELECT 1", extra=("-q", "-A", "-t")); logins += 1
    check(quiet_bare.returncode == 0 and quiet_bare.stdout.strip() == "1", f"bare SELECT 1 with -q -A -t: {quiet_bare.stdout!r} {quiet_bare.stderr!r}")
    # two statements in one call: each runs on its own (one login, two executions)
    pair = sbsql(args, work, port, "bare-pair", "SELECT 1; SELECT 2"); logins += 1
    check(pair.returncode == 0 and re.search(r"^\|\s*1\s*\|\s*$", pair.stdout, re.M) and re.search(r"^\|\s*2\s*\|\s*$", pair.stdout, re.M)
          and "(2 rows)" in pair.stdout, f"SELECT 1; SELECT 2: rc={pair.returncode} {pair.stdout!r} {pair.stderr!r}")

    # --- WIDER LITERALS (2026-12-13): literal VALUES TABLES. OLD: `VALUES (1), (2)` was SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED (below). NEW: the engine answers with ONE
    # vector of R rows by C columns; the parser builds the table (columns column1..columnC, rows in the order written; no server cursor over a native vector). ---
    def column_values(output, index):
        return [cells[index] for cells in (re.findall(r"\|\s*([^|\s]+)\s*", line) for line in output.splitlines() if re.match(r"^\|\s*-?\d", line))]
    def table_rows_plain(output):
        lines = [l for l in output.splitlines() if l.startswith("|")]
        return [[c.strip() for c in l.strip().strip("|").split("|")] for l in lines[1:]]
    tbl = sbsql(args, work, port, "tbl-2x1", "VALUES (1), (2)"); logins += 1
    check(tbl.returncode == 0 and re.search(r"^\|\s*column1\s*\|\s*$", tbl.stdout, re.M) and column_values(tbl.stdout, 0) == ["1", "2"]
          and "(2 rows)" in tbl.stdout, f"VALUES (1), (2): rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    tbl = sbsql(args, work, port, "tbl-order", "VALUES (3), (1), (2)"); logins += 1
    check(tbl.returncode == 0 and column_values(tbl.stdout, 0) == ["3", "1", "2"] and "(3 rows)" in tbl.stdout,
          f"VALUES (3), (1), (2) must print the rows in the order written, not sorted: rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    tbl = sbsql(args, work, port, "tbl-2x2", "VALUES (1, 2), (3, 4)"); logins += 1
    check(tbl.returncode == 0 and re.search(r"^\|\s*column1\s*\|\s*column2\s*\|\s*$", tbl.stdout, re.M)
          and column_values(tbl.stdout, 0) == ["1", "3"] and column_values(tbl.stdout, 1) == ["2", "4"] and "(2 rows)" in tbl.stdout,
          f"VALUES (1, 2), (3, 4): rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    tbl = sbsql(args, work, port, "tbl-quiet", "VALUES (3, 4), (1, 2)", extra=("-q", "-A", "-t")); logins += 1
    check(tbl.returncode == 0 and [line.strip() for line in tbl.stdout.strip().splitlines()] == ["3|4", "1|2"],
          f"VALUES (3, 4), (1, 2) with -q -A -t: {tbl.stdout!r} {tbl.stderr!r}")
    sixteen = "VALUES " + ", ".join(f"({i})" for i in range(1, 17))
    tbl = sbsql(args, work, port, "tbl-16", sixteen); logins += 1
    check(tbl.returncode == 0 and column_values(tbl.stdout, 0) == [str(i) for i in range(1, 17)] and "(16 rows)" in tbl.stdout,
          f"the 16-row bound itself runs: rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    # NEGATIVE LITERALS (2026-12-15): the PARSER folds a minus applied directly to a numeric literal into a signed literal; the engine sees an int64 value.
    for label, sql, value in (("neg1", "SELECT -1", "-1"), ("neg-space", "SELECT - 1", "-1"), ("neg-min", "SELECT -9223372036854775808", "-9223372036854775808"),
                              ("neg-values", "VALUES (-1)", "-1")):
        neg = sbsql(args, work, port, label, sql); logins += 1
        check(neg.returncode == 0 and re.search(r"^\|\s*column1\s*\|\s*$", neg.stdout, re.M) and re.search(r"^\|\s*" + value + r"\s*\|\s*$", neg.stdout, re.M)
              and "(1 row)" in neg.stdout, f"{sql!r}: rc={neg.returncode} {neg.stdout!r} {neg.stderr!r}")
    neg = sbsql(args, work, port, "neg-table", "VALUES (-1, -2), (3, -4)"); logins += 1
    check(neg.returncode == 0 and table_rows_plain(neg.stdout) == [["-1", "-2"], ["3", "-4"]] and "(2 rows)" in neg.stdout,
          f"VALUES (-1, -2), (3, -4): rc={neg.returncode} {neg.stdout!r} {neg.stderr!r}")
    # VALUES DERIVED-TABLE COLUMN LIST (2026-12-15; owner: implement now if simple). OLD: `SELECT * FROM (VALUES (1)) AS t(x)` was refused by the parser
    # (QOW-DIAG-QRY-001-AST-MALFORMED). NEW: it runs and the PARSER names the columns from the alias list; the engine is sent no name.
    alias = sbsql(args, work, port, "alias-one", "SELECT * FROM (VALUES (1)) AS t(x)"); logins += 1
    check(alias.returncode == 0 and re.search(r"^\|\s*x\s*\|\s*$", alias.stdout, re.M) and table_rows_plain(alias.stdout) == [["1"]] and "(1 row)" in alias.stdout
          and "column1" not in alias.stdout, f"SELECT * FROM (VALUES (1)) AS t(x): rc={alias.returncode} {alias.stdout!r} {alias.stderr!r}")
    alias = sbsql(args, work, port, "alias-two", "SELECT * FROM (VALUES (1, 2), (3, 4)) AS t(a, b)"); logins += 1
    check(alias.returncode == 0 and re.search(r"^\|\s*a\s*\|\s*b\s*\|\s*$", alias.stdout, re.M) and table_rows_plain(alias.stdout) == [["1", "2"], ["3", "4"]]
          and "(2 rows)" in alias.stdout, f"VALUES (1, 2), (3, 4) with t(a, b): rc={alias.returncode} {alias.stdout!r} {alias.stderr!r}")
    # BOOLEAN literals in a VALUES table (2026-12-13; OLD: `VALUES (TRUE)` failed in the PARSER's binding context). The engine's vector carries ONE byte per boolean
    # (the cohort's boolean identity); the PARSER renders the client text true / false.
    def table_rows(output):
        lines = [l for l in output.splitlines() if l.startswith("|")]
        return [[c.strip() for c in l.strip().strip("|").split("|")] for l in lines[1:]]
    tbl = sbsql(args, work, port, "tbl-bool", "VALUES (TRUE), (FALSE)"); logins += 1
    check(tbl.returncode == 0 and re.search(r"^\|\s*column1\s*\|\s*$", tbl.stdout, re.M) and table_rows(tbl.stdout) == [["true"], ["false"]] and "(2 rows)" in tbl.stdout,
          f"VALUES (TRUE), (FALSE): rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    tbl = sbsql(args, work, port, "tbl-mixed-cols", "VALUES (1, TRUE), (2, FALSE)"); logins += 1
    check(tbl.returncode == 0 and table_rows(tbl.stdout) == [["1", "true"], ["2", "false"]] and "(2 rows)" in tbl.stdout,
          f"VALUES (1, TRUE), (2, FALSE): rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")

    # BARE BOOLEAN PROJECTION (2026-12-24; owner 2026-11-26 item 5). OLD: `SELECT TRUE` stopped in the parser (DATATYPE.DESCRIPTOR.INVALID, bound literal occurrence inventory
    # changed). NEW: it is the same typed VALUES relation the numeric bare projection is: one boolean column named column1 printing true / false.
    for label, sql, expect in (("bare-true", "SELECT TRUE", [["true"]]), ("bare-false", "select false;", [["false"]]), ("bare-bool-list", "SELECT TRUE, FALSE", [["true", "false"]]),
                               ("bare-bool-int", "SELECT TRUE, 1", [["true", "1"]]), ("bare-int-bool", "SELECT 1, TRUE", [["1", "true"]])):
        tbl = sbsql(args, work, port, label, sql); logins += 1
        check(tbl.returncode == 0 and re.search(r"^\|\s*column1\s*\|", tbl.stdout, re.M) and table_rows(tbl.stdout) == expect and "(1 row)" in tbl.stdout,
              f"{sql!r}: rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    # EXACT-DECIMAL LITERALS (2026-12-24; owner item 3). OLD: `SELECT 1.5` was QOW-DIAG-RELATIONAL-LIVE-VALUES-PAYLOAD-V1. NEW: the vector carries the cohort's 24-byte decimal
    # codec body and the PARSER renders it (the codec's canonical fixed-point spelling: 0.10 shows 0.1, a numbered owner question). INT64 OVERFLOW (item 2) is the same profile.
    for label, sql, expect in (("dec1", "SELECT 1.5", [["1.5"]]), ("dec2", "SELECT 0.1", [["0.1"]]), ("dec-neg", "SELECT -1.5", [["-1.5"]]),
                               ("dec-values", "VALUES (1.5, 2)", [["1.5", "2"]]), ("dec-list", "SELECT 1.5, 2.5", [["1.5", "2.5"]]), ("dec-bool", "VALUES (TRUE, 0.25)", [["true", "0.25"]]),
                               ("ovf-pos", "SELECT 9223372036854775808", [["9223372036854775808"]]), ("ovf-neg", "SELECT -9223372036854775809", [["-9223372036854775809"]]),
                               ("ovf-values", "VALUES (9223372036854775808)", [["9223372036854775808"]]), ("int64-max", "SELECT 9223372036854775807", [["9223372036854775807"]]),
                               ("int64-min", "SELECT -9223372036854775808", [["-9223372036854775808"]])):
        tbl = sbsql(args, work, port, label, sql); logins += 1
        check(tbl.returncode == 0 and re.search(r"^\|\s*column1\s*\|", tbl.stdout, re.M) and table_rows(tbl.stdout) == expect and "(1 row)" in tbl.stdout,
              f"{sql!r}: rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    # a decimal COLUMN across rows whose literals share the column's exact precision and scale runs (equality, not coercion); the first and the original-scale rows keep the order written
    tbl = sbsql(args, work, port, "dec-rows", "VALUES (1.5), (2.5)"); logins += 1
    check(tbl.returncode == 0 and table_rows(tbl.stdout) == [["1.5"], ["2.5"]] and "(2 rows)" in tbl.stdout, f"VALUES (1.5), (2.5): rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    # OLD (2026-12-24): `SELECT 0.10` showed 0.1 (the codec's canonical spelling, pinned "pending the owner question"). NEW (owner 2026-11-28 Q1, 2026-12-25): the WRITTEN scale is kept: the
    # engine's vector declares the column's precision and scale and the parser pads the fraction to it: 0.10 shows 0.10.
    tbl = sbsql(args, work, port, "dec-scale", "SELECT 0.10"); logins += 1
    check(tbl.returncode == 0 and table_rows(tbl.stdout) == [["0.10"]], f"SELECT 0.10 keeps its written scale: rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    # UNIFIED decimal column (Q2), ALIASED literal projection (Q3) and a pure-integer list (Q5), each through the real client (one login each)
    tbl = sbsql(args, work, port, "dec-unify", "VALUES (1.5), (2.25)"); logins += 1
    check(tbl.returncode == 0 and table_rows(tbl.stdout) == [["1.50"], ["2.25"]] and "(2 rows)" in tbl.stdout, f"VALUES (1.5), (2.25) unifies to decimal(3,2): rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    tbl = sbsql(args, work, port, "dec-promote", "VALUES (1), (1.5)"); logins += 1
    check(tbl.returncode == 0 and table_rows(tbl.stdout) == [["1.0"], ["1.5"]], f"VALUES (1), (1.5) promotes the integer to decimal(20,1): rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    tbl = sbsql(args, work, port, "alias-lit", "SELECT TRUE AS t, 1.5 AS d, 2 AS i"); logins += 1
    check(tbl.returncode == 0 and re.search(r"^\|\s*t\s*\|\s*d\s*\|\s*i\s*\|\s*$", tbl.stdout, re.M) and table_rows(tbl.stdout) == [["true", "1.5", "2"]],
          f"SELECT TRUE AS t, 1.5 AS d, 2 AS i prints the aliases as column names: rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    tbl = sbsql(args, work, port, "int-list", "SELECT 1, -2, 3"); logins += 1
    check(tbl.returncode == 0 and re.search(r"^\|\s*column1\s*\|\s*column2\s*\|\s*column3\s*\|\s*$", tbl.stdout, re.M) and table_rows(tbl.stdout) == [["1", "-2", "3"]],
          f"SELECT 1, -2, 3 (the VALUES route, column1..3): rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    # SQL NULL cells (2026-12-26; owner 2026-11-28 N5): a boolean column that mixes NULL with typed cells resolves to BOOLEAN and is nullable; the client prints the NULL as `(null)` (the client's existing NULL rendering)
    tbl = sbsql(args, work, port, "null-peer", "VALUES (TRUE), (NULL), (FALSE)"); logins += 1
    check(tbl.returncode == 0 and table_rows(tbl.stdout) == [["true"], ["(null)"], ["false"]] and "(3 rows)" in tbl.stdout,
          f"VALUES (TRUE), (NULL), (FALSE) shows true, NULL, false: rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    # NULLABLE NUMERIC COLUMNS (2026-12-31; owner 2026-11-29 part 1) and ALIAS WORDS THAT LEX AS LITERALS (R2): an integer column and a decimal column that each hold a NULL run natively (the client prints the
    # NULL as `(null)`; the decimal column unifies to decimal(2,1)); the alias words NULL / DEFAULT after AS are column names. OLD: both statements were refused. TWO logins only (the strace_8k variant is the long pole).
    tbl = sbsql(args, work, port, "null-numeric", "VALUES (1, NULL), (NULL, 3.5)"); logins += 1
    check(tbl.returncode == 0 and table_rows(tbl.stdout) == [["1", "(null)"], ["(null)", "3.5"]] and "(2 rows)" in tbl.stdout,
          f"VALUES (1, NULL), (NULL, 3.5) shows an integer and a decimal column with NULLs: rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    tbl = sbsql(args, work, port, "alias-words", "SELECT 1 AS null, TRUE AS default"); logins += 1
    check(tbl.returncode == 0 and re.search(r"^\|\s*null\s*\|\s*default\s*\|\s*$", tbl.stdout, re.M) and table_rows(tbl.stdout) == [["1", "true"]],
          f"SELECT 1 AS null, TRUE AS default prints the alias words as column names: rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")

    # CONTEXT-FREE TEXT (2027-01-05; owner 2026-12-04): a string literal runs natively. The engine resolves the database's text default pair and the vector carries its UUIDs; the client prints the cell as written and the NULL as
    # `(null)`. These TWO logins REPLACE the two refused-text logins ("text", "bare-text") of the refused list below: the login count is unchanged (the strace_8k variant is the long pole).
    tbl = sbsql(args, work, port, "text-alias", "SELECT 'a' AS t"); logins += 1
    check(tbl.returncode == 0 and re.search(r"^\|\s*t\s*\|\s*$", tbl.stdout, re.M) and table_rows(tbl.stdout) == [["a"]],
          f"SELECT 'a' AS t prints the text cell under the alias: rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")
    tbl = sbsql(args, work, port, "text-values", "VALUES ('a'), (NULL), ('h\u00e9llo')"); logins += 1
    check(tbl.returncode == 0 and table_rows(tbl.stdout) == [["a"], ["(null)"], ["h\u00e9llo"]] and "(3 rows)" in tbl.stdout,
          f"VALUES ('a'), (NULL), ('h\u00e9llo') shows a text column: the NULL as (null) and the multi-byte cell exact: rc={tbl.returncode} {tbl.stdout!r} {tbl.stderr!r}")

    # THE NOTICE CHANNEL (2027-01-08; text slice 4 part 3; owner 2026-12-08): SBsql advertises SBWP feature bit 25, so a statement the parser accepts by giving an untyped NULL the text type runs, prints the NULL as
    # `(null)` and carries ONE informational Notice per defaulted column; SBsql prints each on STDERR as `NOTICE:  <message>` AFTER the rows (SET WARNINGS, default ON) and prints none under SET WARNINGS OFF.
    # ONE login for everything (the strace_8k variant is the long pole), with the driver's wire debug on so the frame ORDER is checked: rows, then Notice, then CommandComplete.
    null_cast_sql = ";\n".join(["SELECT NULL", "SELECT NULL, 1", "VALUES (NULL), (NULL)", "VALUES ('a', 1.5, TRUE, NULL)", "VALUES (1), (NULL)", "SELECT * FROM (VALUES (NULL)) AS t",
                                "SELECT NULL + 1",  # a nested NULL keeps its refusal on a negotiating connection: an error, no notice
                                "SET WARNINGS OFF", "SELECT NULL", "VALUES ('x'), (NULL)"]) + ";"  # one statement per line: the input-file reader runs each on its own
    cast = sbsql(args, work, port, "null-cast", null_cast_sql, env={"SCRATCHBIRD_DRIVER_WIRE_DEBUG": "1"}, script=True); logins += 1
    notice_lines = [line for line in cast.stderr.splitlines() if line.startswith("NOTICE:")]
    unit_notice = "NOTICE:  An untyped NULL in column {} was given the text type."
    # the script's one nested NULL (`SELECT NULL + 1`) is refused (OLD behaviour kept): the run goes on to the end and exits 1; the refusal names its machine token and carries no notice
    check(cast.returncode == 1 and cast.stderr.count("Error:") == 1 and "DATATYPE.CONTEXT_REQUIRED" in cast.stderr,
          f"the null-cast script runs to the end with exactly one refusal (the nested NULL: DATATYPE.CONTEXT_REQUIRED): rc={cast.returncode} {cast.stdout!r} {cast.stderr[-1500:]!r}")
    check(notice_lines == [unit_notice.format(1), unit_notice.format(1), unit_notice.format(1), unit_notice.format(4), unit_notice.format(1)],
          f"exactly one NOTICE line per defaulted column, in statement order (columns 1, 1, 1, 4, 1; the NULL beside a typed peer gives none; none after SET WARNINGS OFF): {notice_lines!r}")
    check(all(line.count("NOTICE:") == 1 and line == line.rstrip() for line in notice_lines) and "NOTICE" not in cast.stdout,
          f"each notice is exactly `NOTICE:  <message>` and goes to STDERR only: {cast.stdout!r}")
    check(cast.stdout.count("(null)") == 9, f"every NULL cell prints as (null) (1 + 1 + 2 + 1 + 1 + 1 rows of the notice-bearing and peer statements, then 2 after SET WARNINGS OFF): {cast.stdout!r}")
    check(re.search(r"^\|\s*column1\s*\|\s*column2\s*\|\s*$", cast.stdout, re.M) and any(row == ["(null)", "1"] for row in table_rows(cast.stdout)) and any(row == ["a", "1.5", "true", "(null)"] for row in table_rows(cast.stdout)),
          f"SELECT NULL, 1 prints (null) and 1; VALUES ('a', 1.5, TRUE, NULL) prints the row with (null): {cast.stdout!r}")
    wire = [int(m.group(1)) for m in re.finditer(r"stage=execute_query_recv type=\S+\((\d+)\)", cast.stderr)]
    notice_at = [k for k, t in enumerate(wire) if t == 0x49]
    check(len(notice_at) == len(notice_lines) + 1 and notice_lines, f"the driver received exactly one Notice (0x49) frame per printed notice line, plus the one for `SELECT NULL` after SET WARNINGS OFF (received, not printed): {wire!r}")
    check(all(k > 0 and wire[k - 1] == 0x45 and k + 1 < len(wire) and wire[k + 1] == 0x46 for k in notice_at),
          f"the FRAME ORDER: every Notice follows a DataRow (0x45) and precedes CommandComplete (0x46): {wire!r}")
    # the same statement WITHOUT advertising the bit (the option off through the driver): the OLD refusal, no Notice frame
    nonotice = sbsql(args, work, port, "null-no-notices", "SELECT NULL", extra=("--conn-opt=enable_notices=false",), env={"SCRATCHBIRD_DRIVER_WIRE_DEBUG": "1"}); logins += 1
    check(nonotice.returncode != 0 and "DATATYPE.CONTEXT_REQUIRED" in nonotice.stdout + nonotice.stderr and "NOTICE" not in nonotice.stdout + nonotice.stderr
          and not re.search(r"type=\S+\(73\)", nonotice.stderr),
          f"SBsql without the notices option gets the OLD refusal of a bare NULL and no Notice frame: rc={nonotice.returncode} {nonotice.stdout!r} {nonotice.stderr[-800:]!r}")

    # --- the refused shapes: machine tokens, a failed exit ---
    for label, sql, token in (
                              # NULL with no typed peer keeps its OLD refusals (DATATYPE.CONTEXT_REQUIRED, SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED), unchanged: pinned in process in native_route_b_test.cpp (null_text n2);
                              # NOT repeated here: native_wire_exchange_strace_8k passed in 189.27 s against its TIMEOUT 190 with two more logins (2026-12-26), so this file adds ONE login only.("plus", "SELECT 1 + 0 AS s", "SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED"),
                              # OLD (until 2027-01-05): ("text", "SELECT 'a' AS t", "ENGINE.NATIVE.RESULT_VECTOR_TYPE_NOT_BUILT"). NEW (SB_NATIVE_TEXT_CARRIER, owner 2026-12-04): it RUNS (accepted login "text-alias" above).
                              # ROUTE B (2026-12-11). OLD: ("bare", "SELECT 1", "SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED") -- bare SELECT 1 now RUNS (above).
                              ("bare-plus", "SELECT 1 + 0", "SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED"),
                              # TEXT SLICE 3 (2027-01-06): the parser-injected CAST(NULL AS text) was OFF in production (no informational channel reached the client), so a bare NULL was refused over the real exchange:
                              # OLD: ("bare-null", "SELECT NULL", "DATATYPE.CONTEXT_REQUIRED") here. TEXT SLICE 4 PART 3 (2027-01-08; owner 2026-12-08): the SBWP Notice frame (feature bit 25) exists and SBsql advertises it, so the
                              # SAME statement through SBsql now RUNS (the "null-cast" login above); the OLD refusal is still what a client that does NOT advertise the bit gets: the "null-no-notices" login below
                              # (SBsql with --conn-opt=enable_notices=false) and the line-protocol session (statement 7 `SELECT NULL`). The logins are one for one: bare-null -> null-cast, plus null-no-notices.
                              # NEGATIVE LITERALS (2026-12-15; owner: the PARSER folds a minus applied to a numeric literal). OLD: ("bare-neg", "SELECT -1", "SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED").
                              # NEW: `SELECT -1` RUNS (below); a minus over a non-literal is still the operator (refused with the same token), and the digits one below the int64 minimum
                              # still stop in the parser (decimal promotion is queued).
                              ("bare-neg-op", "SELECT - -1", "SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED"),
                              # VALUES derived-table alias list (2026-12-15): the count mismatch and a projection subset/reorder are refused by the PARSER (counts ride as data fields)
                              ("alias-count", "SELECT * FROM (VALUES (1)) AS t(x, y)", "does not match the VALUES column count"),  # the client prints the parser message + code; the reason and count fields are pinned in native_route_b_test.cpp
                              ("alias-subset", "SELECT x FROM (VALUES (1, 2)) AS t(x, y)", "subsets or reorders the VALUES derived-table columns"),
                              # OLD (until 2026-12-24): ("bare-neg-overflow", "SELECT -9223372036854775809", "DATATYPE.DESCRIPTOR.INVALID"). NEW: it RUNS (decimal promotion, below); a literal
                              # beyond the exact-decimal profile's 38 digits has its own token (pinned below).
                              # WIDER LITERALS (2026-12-13). OLD: ("values2", "VALUES (1), (2)", "SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED"). NEW: it runs (above); the bound is pinned instead.
                              ("values17", "VALUES " + ", ".join(f"({i})" for i in range(1, 18)), "ENGINE.NATIVE.RESULT_ROW_BOUND_EXCEEDED"),
                              ("values-17col", "VALUES (" + ", ".join(str(i) for i in range(1, 18)) + ")", "ENGINE.NATIVE.RESULT_ROW_BOUND_EXCEEDED"),
                              # OLD (2026-12-13): ("values33", ..., "DATATYPE.DESCRIPTOR.INVALID"). NEW (2026-12-15, owner yes): the DISTINCT parser token for more literals than the
                              # statement cohort carries slots for (32); its fields slot_limit / literal_count are checked in native_route_b_test.cpp (route_b2).
                              ("values33", "VALUES " + ", ".join(f"({i})" for i in range(1, 34)), "SBSQL.RESOURCE.LITERAL_SLOT_LIMIT_EXCEEDED"),
                              # OLD (until 2027-01-05): ("bare-text", "SELECT 'a'", "ENGINE.NATIVE.RESULT_VECTOR_TYPE_NOT_BUILT"). NEW: it RUNS (accepted login "text-values" above shows a text column with NULL and a multi-byte cell).
                              # OLD (until 2026-12-24): ("bare-dec", "SELECT 1.5", "QOW-DIAG-RELATIONAL-LIVE-VALUES-PAYLOAD-V1"). NEW: decimal literals RUN (below); a decimal COLUMN across rows
                              # of different literal descriptors is still refused by the lowering.
                              # OLD (2026-12-24): ("dec-column", "VALUES (1.5), (2.25)", "SBLR.PLAN_TREE.INVALID_HANDLE"): a decimal column of different scales. NEW (2026-12-25, owner Q2): it RUNS
                              # (unified to decimal(3,2), above); a decimal mixed with a boolean in one column is still refused by the lowering.
                              ("dec-column", "VALUES (1.5), (TRUE)", "SBLR.PLAN_TREE.INVALID_HANDLE"),
                              # OLD (2026-12-24): ("bool-expr", "SELECT NOT TRUE", "DATATYPE.DESCRIPTOR.INVALID"). NEW (owner Q4): a boolean expression over literals reaches the engine's operator refusal.
                              ("bool-expr", "SELECT NOT TRUE", "SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED"),
                              ("dec-precision", "SELECT 123456789012345678901234567890123456789", "SBSQL.RESOURCE.DECIMAL_LITERAL_PRECISION_EXCEEDED"),
                              ("dec-precision-exp", "SELECT 1e39", "SBSQL.RESOURCE.DECIMAL_LITERAL_PRECISION_EXCEEDED"),
                              ("bare-from", "SELECT 1 FROM t", "ENGINE.NATIVE.WIRE_NAME_RESOLVE_S5"),
                              ("ddl", "CREATE TABLE x (a int)", "SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED")):
        refused = sbsql(args, work, port, label, sql); logins += 1
        check(refused.returncode != 0 and token in refused.stdout + refused.stderr,
              f"{sql!r}: expected {token}, rc={refused.returncode}: {refused.stdout!r} {refused.stderr!r}")

    # --- S5: COMMIT / ROLLBACK from statements (plan 36 CompleteAndBegin): the session keeps working in the REPLACEMENT transaction ---
    boundaries = {}   # login index (0-based, counting only logins that hold a slot) -> the finalities its statements ended, in order
    def boundary_login(label, sql, finalities, pattern=None, expect_rc=0, token=None):
        nonlocal logins
        done = sbsql(args, work, port, label, sql)
        index = logins
        logins += 1
        if token is not None:
            check(done.returncode != 0 and token in done.stdout + done.stderr, f"{sql!r}: expected {token}, rc={done.returncode}: {done.stdout!r} {done.stderr!r}")
        else:
            check(done.returncode == 0, f"{sql!r}: rc={done.returncode}: {done.stdout!r} {done.stderr!r}")
            if pattern:
                check(re.search(pattern[0], done.stdout, re.M) and re.search(pattern[1], done.stdout, re.M), f"{sql!r}: {done.stdout!r}")
        boundaries[index] = list(finalities)
        return done
    boundary_login("commit-one", "COMMIT; SELECT 1 AS one", ["committed"], (r"^\|\s*one\s*\|\s*$", r"^\|\s*1\s*\|\s*$"))
    boundary_login("rollback-two", "ROLLBACK; SELECT 2 AS two", ["rolled_back"], (r"^\|\s*two\s*\|\s*$", r"^\|\s*2\s*\|\s*$"))
    boundary_login("commit-work", "COMMIT WORK; ROLLBACK WORK; SELECT 1 AS one", ["committed", "rolled_back"], (r"^\|\s*one\s*\|\s*$", r"^\|\s*1\s*\|\s*$"))
    boundary_login("repeat", "COMMIT; COMMIT; ROLLBACK; COMMIT; SELECT 2 AS two", ["committed", "committed", "rolled_back", "committed"],
                   (r"^\|\s*two\s*\|\s*$", r"^\|\s*2\s*\|\s*$"))
    # RETAINING (Q169) is NOT built on the native path: ONE specific code, nothing written (the statement ends no transaction).
    boundary_login("retain", "COMMIT RETAIN", [], token="ENGINE.NATIVE.OPERATION_NOT_BUILT")
    boundary_login("retaining", "COMMIT RETAINING", [], token="ENGINE.NATIVE.OPERATION_NOT_BUILT")
    # Strict tokens (controller Q1): nothing after COMMIT / ROLLBACK is silently ignored; ROLLBACK RETAIN[ING] has no lowering yet.
    boundary_login("rb-retain", "ROLLBACK RETAIN", [], token="SBSQL.PARSER.ROLLBACK_RETAINING_NOT_BUILT")
    boundary_login("rb-retaining", "ROLLBACK RETAINING", [], token="SBSQL.PARSER.ROLLBACK_RETAINING_NOT_BUILT")
    boundary_login("rb-chain", "ROLLBACK AND CHAIN", [], token="SBSQL.PARSER.TRANSACTION_CONTROL_TOKEN_UNKNOWN")
    boundary_login("commit-garbage", "COMMIT garbage", [], token="SBSQL.PARSER.TRANSACTION_CONTROL_TOKEN_UNKNOWN")

    # --- the line client over the same port (AUTH / EXECUTE / QUIT) ---
    # OLD (until 2026-12-25): "EXECUTE SELECT 1 AS one" answered RESULT query.evaluate_projection (the 0x040E scalar projection). NEW (owner 2026-11-28 Q3): `SELECT 1 AS one` is the VALUES relation
    # (query.execute, asserted in the open line session below); this check keeps the scalar-projection route covered with the alias written WITHOUT AS, which still lowers to 0x040E.
    transcript = line_client(port, [f"AUTH {USER} {PASSWORD}", "EXECUTE SELECT 1 one", "QUIT"],
                             [[r"^OK AUTHENTICATED"], [r"^RESULT \S+ \d+ \S+", r"^ERROR"], [r"^OK BYE"]]); logins += 1
    result = [line for line in transcript[2].splitlines() if line.startswith("RESULT ")]
    check(result and result[0].startswith("RESULT query.evaluate_projection 1 canonical_binary_payload_hex="), f"line client result: {transcript[2][-600:]!r}")
    payload = bytes.fromhex(result[0].split("canonical_binary_payload_hex=", 1)[1].strip())
    check(payload.startswith(b"SBRES002") and b"scalar_projection_rows" in payload and b"one:int64:not_null" in payload,
          f"line client result payload is not the one-column scalar projection: {payload[:200]!r}")
    check(payload.endswith(b"one:int64:not_null"), "line client payload: the column meta is not last")
    check(re.search(rb"row\[0\]\x04\x24\x00{7}SBRES002", payload) is not None, "line client payload: row[0] is not an SBRES002 row")

    # --- ROUTE B, one OPEN line-protocol session: after the login the data file is not touched by ANY statement, accepted or refused ---
    held = {}
    def untouched(index, reply):
        if index == 0:
            held["image"] = sha256(database)            # after AUTH: the approval and the first transaction are written
        elif index in (1, 2, 3, 4, 5, 6, 7):
            check(sha256(database) == held["image"], f"route B: statement {index} changed the data file (reply {reply[-200:]!r})")
    routeb_lines = [f"AUTH {USER} {PASSWORD}", "EXECUTE SELECT 1", "EXECUTE SELECT 2", "EXECUTE SELECT 1 + 0",
                    "EXECUTE SELECT -1", "EXECUTE VALUES (1), (2)", "EXECUTE SELECT 1.5", "EXECUTE SELECT NULL", "QUIT"]  # WIDER LITERALS: statement 5 (VALUES (1), (2)) now RUNS
    routeb = line_client(port, routeb_lines,
                         [[r"^OK AUTHENTICATED"]] + [[r"^RESULT \S+ \d+ \S+", r"^MESSAGE ERROR"]] * 7 + [[r"^OK BYE"]], after=untouched); logins += 1
    results = [[l for l in t.splitlines() if l.startswith(("RESULT ", "MESSAGE ERROR"))] for t in routeb[2:9]]
    check(all(r for r in results), f"route B line session: a statement gave neither RESULT nor MESSAGE ERROR: {routeb!r}")
    check(results[0][0].startswith("RESULT query.execute 1 canonical_binary_payload_hex="), f"route B line SELECT 1: {results[0][0][:200]!r}")
    payload_b = bytes.fromhex(results[0][0].split("canonical_binary_payload_hex=", 1)[1].strip())
    check(payload_b.startswith(b"SBRES002") and b"scalar_projection_rows" in payload_b and payload_b.endswith(b"column1:int64:not_null"),
          f"route B line SELECT 1 payload is not the one-column row built by the parser: {payload_b[:120]!r}")
    check(re.search(rb"row\[0\][\x00-\xff]{1,16}SBRES002", payload_b, re.S) is not None, f"route B line payload: row[0] is not an SBRES002 row: {payload_b[-120:]!r}")
    check(results[1][0].startswith("RESULT query.execute 1 "), f"route B line SELECT 2: {results[1][0][:200]!r}")
    # OLD: statement 5 `VALUES (1), (2)` was SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED. NEW (2026-12-13): it answers RESULT query.execute with a two-row payload.
    check(results[4][0].startswith("RESULT query.execute "), f"route B line statement 5 (VALUES (1), (2)): {results[4]!r}")
    payload_t = bytes.fromhex(results[4][0].split("canonical_binary_payload_hex=", 1)[1].strip())
    check(payload_t.startswith(b"SBRES002") and b"scalar_projection_rows" in payload_t and payload_t.endswith(b"column1:int64:not_null")
          and len(re.findall(rb"row\[\d\]", payload_t)) == 2, f"route B line VALUES (1), (2) payload is not the two-row table built by the parser: {payload_t[:160]!r}")
    # OLD (before 2026-12-15): statement 4 `SELECT -1` was SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED. NEW: the parser folds the minus; it answers RESULT query.execute.
    check(results[3][0].startswith("RESULT query.execute 1 "), f"route B line statement 4 (SELECT -1): {results[3]!r}")
    for index, token in ((2, "SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED"),):
        check(any(token in line for line in results[index]), f"route B line statement {index + 1}: expected {token}, got {results[index]!r}")
    # TEXT SLICE 4 PART 3 (2027-01-08): statement 7 `SELECT NULL` on the LINE protocol, which never negotiates the Notice feature: the OLD refusal (DATATYPE.CONTEXT_REQUIRED), no result, and no `MESSAGE INFO` line
    # (the line renderer prints informational vectors never: it was left unchanged).
    check(any("DATATYPE.CONTEXT_REQUIRED" in line for line in results[6]) and not any(line.startswith("RESULT ") for line in results[6]) and "MESSAGE INFO" not in routeb[8],
          f"route B line statement 7 (SELECT NULL, not negotiated): the OLD refusal, no result, no INFO: {results[6]!r} {routeb[8][-300:]!r}")
    # OLD (until 2026-12-24): statement 6 `SELECT 1.5` was QOW-DIAG-RELATIONAL-LIVE-VALUES-PAYLOAD-V1 (the executor's decimal column validation). NEW: it answers RESULT query.execute
    # with the parser-built one-column row `column1:decimal:not_null` holding the codec-rendered 1.5.
    check(results[5][0].startswith("RESULT query.execute 1 "), f"route B line statement 6 (SELECT 1.5): {results[5]!r}")
    payload_d = bytes.fromhex(results[5][0].split("canonical_binary_payload_hex=", 1)[1].strip())
    check(payload_d.startswith(b"SBRES002") and payload_d.endswith(b"column1:decimal:not_null") and b"1.5" in payload_d,
          f"route B line SELECT 1.5 payload is not the one-column decimal row built by the parser: {payload_d[:160]!r}")
    # SB_NATIVE_REFUSAL_FIELDS_FORWARDED (2026-12-15; owner yes). OLD: the server dropped the engine diagnostic's fields: the parser got only `detail=status=...;
    # engine_diagnostic_detail_absent`. NEW: the engine's own opcode_code reaches the PARSER through the real SBsrv -> SBParser message vector (existing SBMV v1 text
    # field, no wire change) and the line client renders it as a data field (statement 3: SELECT 1 + 0 is the operator-call row, opcode 1025).
    check(any("opcode_code=1025" in line for line in results[2]), f"route B line statement 3: the engine's opcode_code=1025 must reach the parser as a message-vector field: {results[2]!r}")
    check(not any("opcode_code=" in line for line in results[5]), f"route B line statement 6 (a decimal literal, now accepted): no refusal field: {results[5]!r}")
    # SB_SBMV_TYPED_UUID_FIELDS (2026-12-17; owner 2026-11-26 "yes, native-only"). OLD: the engine's identity UUIDs (availability_table_uuid, database_uuid) never reached the parser
    # (SBMV v1 text TLVs refuse uuid-named fields). NEW: a native session's refusal carries them as SBMV v1 type 5 (system_uuid) TLVs through the real SBsrv -> SBParser exchange. The
    # public rendering shows no identity (the line client's output holds none of the bytes); the parser's trace names the exact 16 bytes it received: the database UUID is the one
    # `create` reported (read independently of the served engine) and the table identity is the engine's build constant (ASCII tag SBENAV in the tail).
    database_hex = re.search(r"database=([0-9a-f]{32})", created.stdout)
    check(database_hex is not None, f"the create output names the database UUID: {created.stdout[-300:]!r}")
    table_hex = "019e5a000000700080" + "00" + "5342454e4156"
    check(os.path.exists(typed_trace), "the parser wrote no trace: the environment did not reach it (the typed-field assertion would be vacuous)")
    with open(typed_trace, encoding="utf-8") as handle:
        typed_lines = [line.rstrip("\n").split("\t") for line in handle if line.startswith("layer=engine_diagnostic_typed_uuid")]
    received = {}
    for parts in typed_lines:
        item = dict(part.split("=", 1) for part in parts[1:])
        received.setdefault(item["code"], []).append((item["field"], item["uuid_hex"]))
    refusals = received.get("SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED", [])
    check(refusals and len(refusals) % 2 == 0, f"the parser received typed UUID fields for NATIVE_NOT_IMPLEMENTED: {received!r}")
    for index in range(0, len(refusals), 2):
        check(refusals[index] == ("availability_table_uuid", table_hex) and refusals[index + 1] == ("database_uuid", database_hex.group(1)),
              f"the parser received EXACTLY the table build constant and the database UUID create reported: got {refusals[index:index + 2]!r}, wanted table {table_hex} database {database_hex.group(1)}")
    check(set(received) == {"SBLR.EXECUTOR.NATIVE_NOT_IMPLEMENTED"}, f"no other refusal carried a typed identity: {received!r}")
    for index, reply in enumerate(results):
        text = "".join(reply)
        check(table_hex not in text.lower() and database_hex.group(1) not in text.lower() and "availability_table_uuid" not in text and "database_uuid" not in text,
              f"route B line statement {index + 1}: the client-visible output shows an identity: {text[:300]!r}")

    # --- shutdown, listener first, then the server ---
    listener_process = listener
    os.kill(listener_process.pid, signal.SIGTERM)
    try:
        listener_process.wait(timeout=60)
    except subprocess.TimeoutExpired:
        raise Fail("the listener did not exit within 60 s of SIGTERM")
    stop_server(server, work, "server1")
    leftovers = process_alive_for(work)
    check(not leftovers, f"processes of this run are still alive after the shutdown: {leftovers}")

    check_directories(work)
    with open(database, "rb") as handle:
        image_after = handle.read()
    check(len(image_after) == len(image_before), f"the file length changed ({len(image_before)} -> {len(image_after)})")
    changed = {n for n in range(len(image_after) // size) if image_before[n * size:(n + 1) * size] != image_after[n * size:(n + 1) * size]}
    allowed = page_set(args, database, size)
    # A chain that acquires a NEW page (a ledger or header chain growing under the sessions of this run) updates the page-allocation map page
    # (page type word 3, the same type as pages 1 and 2): observed at page 12 once a chain grew past its first page. So a changed page that is
    # not in a chain is accepted ONLY if it is a type-3 page AND a chain grew; anything else (a catalog, data or index page) fails.
    grew = allowed > chains_before
    page_type = lambda image, n: int.from_bytes(image[n * size + 16:n * size + 20], "little")
    outside = changed - allowed
    outside_ok = {n for n in outside if page_type(image_after, n) == 3}
    check(changed and changed - allowed <= {n for n in outside if page_type(image_after, n) == 3 and grew},
          f"changed pages {sorted(changed)} are not a subset of the TIP / header / ledger pages {sorted(allowed)} "
          f"(plus allocation-map pages when a chain grew; chains grew: {grew}; outside types: "
          f"{ {n: page_type(image_after, n) for n in outside} })")
    tips, ledger = state_dump(args, database, size)
    map_pages = outside_ok
    # Expected TIP: slot 1 is the create; each login then holds one slot per boundary it ran plus the replacement that its end rolled back.
    expected = ["committed"]
    boundary_total = 0
    for login in range(logins):
        ended = boundaries.get(login, [])
        boundary_total += len(ended)
        expected.extend(ended + ["rolled_back"])
    check([tips[order] for order in sorted(tips)] == expected and sorted(tips) == list(range(1, len(expected) + 1)),
          f"TIP slots: the boundaries must leave exactly {expected}; found {tips}")
    # HEADER evidence (plan 36 CompleteAndBegin): every boundary's ended slot is final, its replacement is the NEXT order, and the
    # replacement keeps the principal (+64), attachment (+80) and session (+96) of the ended transaction and its isolation and read-only.
    headers = header_dump(args, database, size)
    check(sorted(headers) == sorted(tips), f"header slots {sorted(headers)} differ from the TIP slots {sorted(tips)}")
    order = 2
    for login in range(logins):
        ended = boundaries.get(login, [])
        for finality in ended + ["rolled_back"]:
            header = headers[order]
            check(header["final"] == finality and header["completed_at"] == "1", f"slot {order}: header {header} is not final {finality}")
            check(header["commit_time"] == ("1" if finality == "committed" else "0"), f"slot {order}: commit time wrong: {header}")
            check(set(header["session"]) != {"0"} and set(header["attachment"]) != {"0"} and set(header["principal"]) != {"0"},
                  f"slot {order}: header identities not bound: {header}")
            if order > 2 and (order - 1) in headers and headers[order - 1]["session"] == header["session"]:
                previous = headers[order - 1]
                check(previous["principal"] == header["principal"] and previous["attachment"] == header["attachment"] and
                      previous["isolation"] == header["isolation"] and previous["read_only"] == header["read_only"],
                      f"slot {order}: the replacement does not keep the identity or settings of slot {order - 1}: {previous} vs {header}")
            order += 1
    sessions_of = [headers[o]["session"] for o in sorted(headers) if o != 1]
    check(len(set(sessions_of)) == logins, f"{logins} sessions expected across the headers, found {len(set(sessions_of))}")
    kinds = [kind for _, kind in ledger]
    check(kinds == ["connection", "session", "attachment", "session"] * logins,
          f"each login must leave exactly connection, session (begin), attachment, session (end) in the ledger, {logins} logins; found {len(ledger)} records: {kinds}")

    counts1 = None
    lines1 = 0
    if args.strace:
        counts1, lines1 = analyse_strace(log1, database, logins, per_login, "run", False, size, allowed, map_pages, boundary_total)

    # --- restart: serves again; nothing written ---
    image_restart_before = sha256(database)
    log2 = os.path.join(work, "srv2.strace") if args.strace else None
    # A fresh control directory: restarting in the SAME one after a clean shutdown is refused by the server
    # (SERVER.RUNTIME.OWNER_TOKEN_AMBIGUOUS: the previous run's owner / pid / lifecycle files remain); reported, not worked around by deleting them.
    os.mkdir(os.path.join(work, "sc2")); os.mkdir(os.path.join(work, "sr2"))
    server2 = start_server(args, work, database, "server2", log2, "sc2", "sr2")
    stop_server(server2, work, "server2", "sc2")
    check(sha256(database) == image_restart_before, "a restart of SBsrv changed the database file")
    check(state_dump(args, database, size) == (tips, ledger), "a restart changed the TIP / ledger state")
    counts2 = None
    if args.strace:
        counts2, _ = analyse_strace(log2, database, 0, per_login, "restart", True, size, allowed, map_pages)
    leftovers = process_alive_for(work)
    check(not leftovers, f"processes of this run are still alive after the restart: {leftovers}")
    check(os.listdir(os.path.join(work, "db")) == ["t.sdb"], "the database directory holds more than the database file after the restart")

    summary = (f"native_wire_exchange {size}: {logins} logins + 1 refused; one=1 through SBsql, SBsql -q -A -t and the line client; "
               f"refused shapes keep their tokens; wrong password: generic failure, file unchanged; SBsrv exit 0; db dir = the file only; "
               f"changed pages {sorted(changed)} within the chains; {logins} sessions ended, {boundary_total} COMMIT/ROLLBACK boundaries (TIP slots {len(tips)}, {len(ledger)} ledger records, 4 per login); restart serves")
    if args.strace:
        summary += (f"; strace: 0 .sb. syscalls; 512-byte pwrite64 {counts1['serving'][0]} + whole new chain pages {counts1['full_pages']} + {counts1['map_writes']} map writes <= {logins}x{per_login} (S4e: {per_approve} per approval + {per_end} per end), "
                    f"fsync {counts1['serving'][1]}, shutdown {counts1['shutdown']}; restart {counts2}; {lines1} syscalls traced")
    print(summary)


def negative_control(args, work):
    control_dir = os.path.join(work, "control")
    os.mkdir(control_dir)
    path = os.path.join(control_dir, "control.sdb")
    log = os.path.join(work, "control.strace")
    subprocess.run(["strace", "-f", "-qq", "-s", "64", "-o", log, args.material_bin, "create", path, "8192"],
                   capture_output=True, text=True, timeout=900)
    with open(log, encoding="utf-8", errors="replace") as handle:
        lines = merge_split_lines(handle.readlines())
    spans = data_descriptors(lines, path)
    writes = [line for index, line in enumerate(lines) if re.search(r"\bpwrite64\(", line) and spans.covers(index)]
    check(writes, "negative control: the detector saw no pwrite64 on the data file during a create; it cannot be trusted")
    print(f"negative control: {len(writes)} pwrite64 on the data file during create")


def main():
    parser = argparse.ArgumentParser()
    for name in ("sbsrv", "listener", "parser", "sbsql", "material-bin", "login-bin", "state-dump"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--size", type=int, required=True)
    parser.add_argument("--strace", action="store_true")
    args = parser.parse_args()
    if args.strace and shutil.which("strace") is None:
        print("FAIL strace is required")
        return 1
    work = tempfile.mkdtemp(prefix="sbwx", dir="/tmp")     # short: the listener refuses long control paths
    status = 1
    try:
        run(args, work)
        if args.strace:
            negative_control(args, work)
        status = 0
    except Fail as exc:
        print(f"FAIL native_wire_exchange {args.size}: {exc}")
    except Exception as exc:  # noqa: BLE001
        print(f"FAIL native_wire_exchange {args.size}: unexpected {type(exc).__name__}: {exc}")
    finally:
        for name, process in PROCS:
            if process.poll() is None:
                try:
                    os.killpg(process.pid, signal.SIGKILL)
                except OSError:
                    pass
                process.wait()
        # the stack's own children (parser workers) may have left their group: kill anything naming this run
        for pid, _ in process_alive_for(work):
            try:
                os.kill(pid, signal.SIGKILL)
            except OSError:
                pass
        if status != 0:
            for title, path in FAILURE_LOGS:
                text = read_text(path)
                if text:
                    print(f"--- {title} ({path}) ---\n{text}")
        if os.environ.get("SB_WIRE_EXCHANGE_KEEP") == "1":
            print(f"kept work directory {work}")
        else:
            shutil.rmtree(work, ignore_errors=True)
    return status


if __name__ == "__main__":
    sys.exit(main())
