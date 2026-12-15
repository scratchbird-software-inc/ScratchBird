#!/usr/bin/env python3
# Copyright (c) 2026 ScratchBird Software Inc.
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# SPDX-License-Identifier: MPL-2.0
"""SEARCH_KEY: SB_NATIVE_RESTRICTED_SBSRV_RUN (thin-slice S3e, owner Q296 = yes, 2026-11-19).

The REAL SBsrv serves a natively created file whose audit chain is DAMAGED (native_serving_test "fixture <path>
audit_damaged"; OLD: a COMMITTING slot, "fixture <path> committing", which Restart refused. NEW, SU-1 owner 4b: Adopt
lists committing slots and serves, so the one remaining cause of a restricted open is the audit chain, Q22 = 2): the
database opens RESTRICTED. The lifecycle state file must show it, not a plain service_ready=true:
  restricted_database_count=1 and database_serving_state=restricted
while the daemon-level lines keep their meaning (state=service_ready, service_ready=true: connections are
accepted). A clean file shows restricted_database_count=0 and database_serving_state=serving. The data file is
byte-identical after SIGTERM (a restricted open writes nothing) and the process exits 0. Five page sizes.
"""
import argparse
import json
import os
import signal
import subprocess
import sys
import tempfile
import shutil
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from native_serving_strace import SIZES, fail, snapshot  # noqa: E402


def read_state(state_file):
    try:
        with open(state_file, encoding="utf-8") as handle:
            lines = handle.read().splitlines()
    except OSError:
        return None
    return dict(line.split("=", 1) for line in lines if "=" in line)


def serve(args, work, size, kind):
    directory = os.path.join(work, f"{kind}{size}")
    control = os.path.join(work, f"ctl-{kind}{size}")
    runtime = os.path.join(work, f"run-{kind}{size}")
    for made in (directory, control, runtime):
        os.mkdir(made)
    path = os.path.join(directory, "restricted.sdb")
    created = subprocess.run([args.test_bin, "create", path, str(size)], capture_output=True, text=True, timeout=600)
    if created.returncode != 0:
        fail(f"create {size}: {created.stderr[-2000:]}")
    if kind == "restricted":
        fixture = subprocess.run([args.test_bin, "fixture", path, "audit_damaged"], capture_output=True, text=True, timeout=600)
        if fixture.returncode != 0:
            fail(f"fixture audit_damaged {size}: {fixture.stdout[-500:]} {fixture.stderr[-1000:]}")
    before = snapshot(directory)
    out_log = os.path.join(work, f"sbsrv-{kind}{size}.out")
    command = [args.sbsrv, "--foreground", "--database", path, "--control-dir", control, "--runtime-dir", runtime,
               "--sbps-endpoint", os.path.join(control, "sb_server.sbps.sock")]
    # NEW (SU-1 S6): the startup trace (bounded phase labels on stderr) for the order check below.
    command += ["--log-level", "trace"]
    env = {k: v for k, v in os.environ.items() if k != "SCRATCHBIRD_CONFIG"}
    with open(out_log, "w", encoding="utf-8") as sink:
        server = subprocess.Popen(command, stdout=sink, stderr=subprocess.STDOUT, env=env)
    state_file = os.path.join(control, "sb_server.lifecycle.state")
    state = None
    deadline = time.time() + 120
    while time.time() < deadline and server.poll() is None:
        state = read_state(state_file)
        if state and state.get("service_ready") == "true":
            break
        time.sleep(0.2)
    if not state or state.get("service_ready") != "true":
        server.kill()
        server.wait()
        with open(out_log, encoding="utf-8", errors="replace") as handle:
            fail(f"SBsrv {kind} {size}: not serving: {handle.read()[-1500:]} state={state}")
    with open(os.path.join(control, "sb_server.pid"), encoding="utf-8") as handle:
        server_pid = int(handle.read().strip())
    os.kill(server_pid, signal.SIGTERM)
    try:
        code = server.wait(timeout=120)
    except subprocess.TimeoutExpired:
        server.kill()
        server.wait()
        fail(f"SBsrv {kind} {size}: no clean exit within 120 s of SIGTERM")
    if code != 0:
        with open(out_log, encoding="utf-8", errors="replace") as handle:
            fail(f"SBsrv {kind} {size}: exit {code}: {handle.read()[-1500:]}")
    if snapshot(directory) != before:
        fail(f"SBsrv {kind} {size}: the data directory changed")
    # NEW (SU-1 S6, owner 2026-12-12 startup order): the write-gate decision precedes the SBPS endpoint's listen and service_ready.
    phases = []
    with open(out_log, encoding="utf-8", errors="replace") as handle:
        for line in handle:
            if '"server_startup_trace"' not in line:
                continue
            try:
                record = json.loads(line)["server_startup_trace"]
            except (ValueError, KeyError):
                continue
            phases.append((record.get("phase"), record.get("outcome")))
    state["_phases"] = phases
    return state


def phase_index(phases, phase, outcome):
    for i, item in enumerate(phases):
        if item == (phase, outcome):
            return i
    return -1


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--sbsrv", required=True)
    parser.add_argument("--test-bin", required=True)
    args = parser.parse_args()
    work = tempfile.mkdtemp(prefix="sb_restricted_sbsrv_")
    try:
        for size in SIZES:
            restricted = serve(args, work, size, "restricted")
            if restricted.get("restricted_database_count") != "1" or restricted.get("database_serving_state") != "restricted":
                fail(f"SBsrv restricted {size}: the lifecycle file does not show the restriction: {restricted}")
            if restricted.get("service_ready") != "true" or restricted.get("state") != "service_ready":
                fail(f"SBsrv restricted {size}: the daemon-level lines changed meaning: {restricted}")
            clean = serve(args, work, size, "clean")
            if clean.get("restricted_database_count") != "0" or clean.get("database_serving_state") != "serving":
                fail(f"SBsrv clean {size}: the lifecycle file does not show serving: {clean}")
            phases = clean.pop("_phases", [])
            gate = phase_index(phases, "agent_runtime", "native_write_gate_open")
            listening = phase_index(phases, "ipc_endpoint", "listening")
            ready = phase_index(phases, "service_ready", "published")
            if gate < 0 or listening < 0 or ready < 0 or not (gate < listening < ready):
                fail(f"SBsrv clean {size}: the write gate must open before the SBPS endpoint listens and service_ready: gate={gate} "
                     f"listening={listening} ready={ready} phases={phases[:40]}")
            restricted.pop("_phases", None)
            print(f"native_restricted_sbsrv_run {size}: damaged audit chain -> restricted_database_count=1 "
                  f"database_serving_state=restricted (service_ready=true kept); clean -> 0 / serving, write gate opened before the "
                  f"SBPS endpoint listened; "
                  f"file unchanged; SIGTERM exit 0")
        print("native_restricted_sbsrv_run: passed")
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
