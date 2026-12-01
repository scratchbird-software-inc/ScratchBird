#!/usr/bin/env python3
"""Ratchet storage module ownership boundaries without claiming runtime proof."""

from __future__ import annotations

import pathlib
import sys


PROJECT_ROOT = pathlib.Path(__file__).resolve().parents[2]
INTERNAL_API = PROJECT_ROOT / "src" / "engine" / "internal_api"
CMAKE = INTERNAL_API / "CMakeLists.txt"

MODULES = {
    "dml/direct_bulk_index_order.cpp": (
        240, 10_000, "SB_ENGINE_DIRECT_BULK_INDEX_ORDER_AUTHORITY",
    ),
    "dml/direct_bulk_scalar_projection.cpp": (
        190, 7_000, "SB_ENGINE_DIRECT_BULK_SCALAR_PROJECTION_AUTHORITY",
    ),
    "mga_relation_store/mga_constraint_batch_fingerprint.cpp": (
        115, 6_000, "SB_ENGINE_MGA_CONSTRAINT_BATCH_FINGERPRINT_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_relation_store.cpp": (
        3_100,
        130_000,
        "SB_ENGINE_MGA_RELATION_ROW_STORE_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_bulk_import_publication.cpp": (
        1_150,
        50_000,
        "SB_ENGINE_MGA_BULK_IMPORT_PUBLICATION_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_contextual_text_descriptor.cpp": (
        1_100,
        48_000,
        "SB_ENGINE_MGA_CONTEXTUAL_TEXT_DESCRIPTOR_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_event_sequence_allocator.cpp": (
        430,
        17_000,
        "SB_ENGINE_MGA_EVENT_SEQUENCE_ALLOCATOR_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_index_append_facade.cpp": (
        190,
        8_000,
        "SB_ENGINE_MGA_INDEX_APPEND_FACADE_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_large_value_store.cpp": (
        550,
        23_000,
        "SB_ENGINE_MGA_LARGE_VALUE_STORE_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_metadata_migration_fingerprint.cpp": (
        310,
        16_000,
        "SB_ENGINE_MGA_METADATA_MIGRATION_FINGERPRINT_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_relation_metadata_store.cpp": (
        1_700,
        86_000,
        "SB_ENGINE_MGA_RELATION_METADATA_STORE_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_relation_metadata_writer.cpp": (
        1_850,
        85_000,
        "SB_ENGINE_MGA_RELATION_METADATA_WRITER_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_row_codec.cpp": (
        2_000,
        76_000,
        "SB_ENGINE_MGA_ROW_CODEC_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_row_version_reader.cpp": (
        750,
        30_000,
        "SB_ENGINE_MGA_ROW_VERSION_READER_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_row_version_writer.cpp": (
        2_150,
        92_000,
        "SB_ENGINE_MGA_ROW_VERSION_WRITER_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_savepoint_bounded_read.cpp": (
        230,
        11_000,
        "SB_ENGINE_MGA_SAVEPOINT_BOUNDED_READ_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_savepoint_marker_replay.cpp": (
        280,
        12_000,
        "SB_ENGINE_MGA_SAVEPOINT_MARKER_REPLAY_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_savepoint_store.cpp": (
        450,
        20_000,
        "SB_ENGINE_MGA_SAVEPOINT_STORE_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_secondary_index_coordination.cpp": (
        2_100,
        95_000,
        "SB_ENGINE_MGA_SECONDARY_INDEX_COORDINATION_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_update_durable_frame_store.cpp": (
        575,
        24_000,
        "SB_ENGINE_MGA_UPDATE_DURABLE_FRAME_STORE_AUTHORITY",
    ),
    "mga_relation_store/mga_update_durable_store.cpp": (
        4_050,
        178_000,
        "SB_ENGINE_MGA_UPDATE_DURABLE_STORE_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_temporary_relation_store.cpp": (
        800,
        32_000,
        "SB_ENGINE_MGA_TEMPORARY_RELATION_STORE_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_visible_heap_reader.cpp": (
        3_400,
        150_000,
        "SB_ENGINE_MGA_VISIBLE_HEAP_READER_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_physical_cleanup_coordinator.cpp": (
        450,
        20_000,
        "SB_ENGINE_MGA_PHYSICAL_CLEANUP_COORDINATOR_AUTHORITY",
    ),
    "mga_relation_store/mga_relation_statistics.cpp": (
        240,
        10_000,
        "SB_ENGINE_MGA_RELATION_STATISTICS_IMPLEMENTATION_AUTHORITY",
    ),
    "mga_relation_store/mga_heap_executor.cpp": (
        3_200,
        150_000,
        "SB_ENGINE_MGA_HEAP_EXECUTION_AUTHORITY",
    ),
    "dml/insert_physical_integration.cpp": (
        600,
        32_000,
        "SB_ENGINE_INSERT_PHYSICAL_AUTHORITY_COORDINATOR",
    ),
    "dml/direct_physical_bulk_append.cpp": (
        9_000,
        390_000,
        "SB_ENGINE_DIRECT_PHYSICAL_BULK_APPEND_COORDINATOR",
    ),
    "dml/direct_bulk_index_cache_projection.cpp": (
        100,
        4_500,
        "SB_ENGINE_DIRECT_BULK_INDEX_CACHE_PROJECTION_IMPLEMENTATION_AUTHORITY",
    ),
    "dml/direct_bulk_append_cache.cpp": (
        550,
        24_000,
        "SB_ENGINE_DIRECT_BULK_APPEND_CACHE_AUTHORITY",
    ),
    "dml/direct_bulk_generated_projection.cpp": (
        700,
        24_000,
        "SB_ENGINE_DIRECT_BULK_GENERATED_PROJECTION_IMPLEMENTATION_AUTHORITY",
    ),
    "dml/direct_bulk_ordered_ingest.cpp": (
        360,
        15_000,
        "SB_ENGINE_DIRECT_BULK_ORDERED_INGEST_AUTHORITY",
    ),
    # SB_SPLIT_TYPED_ROW_CODEC: OLD ratchet (1_350 lines, 48_000 bytes) was exceeded (1,410 / 61,670) and is NOT raised;
    # the file was split verbatim into three modules and each ratchet is set at or below the file's own size.
    "dml/direct_bulk_typed_row_codec.cpp": (
        520,
        24_000,
        "SB_ENGINE_DIRECT_BULK_TYPED_ROW_CODEC_AUTHORITY",
    ),
    "dml/direct_bulk_typed_page_columns.cpp": (
        290,
        15_000,
        "SB_ENGINE_DIRECT_BULK_TYPED_PAGE_COLUMNS_AUTHORITY",
    ),
    "dml/direct_bulk_typed_payload_pack.cpp": (
        760,
        30_000,
        "SB_ENGINE_DIRECT_BULK_TYPED_PAYLOAD_PACK_AUTHORITY",
    ),
    "dml/direct_bulk_uuid_authority.cpp": (
        320,
        12_000,
        "SB_ENGINE_DIRECT_BULK_UUID_IMPLEMENTATION_AUTHORITY",
    ),
}

FORBIDDEN_BY_MODULE = {
    "dml/direct_bulk_index_order.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
        "ofstream",
    ),
    "dml/direct_bulk_scalar_projection.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
    ),
    "mga_relation_store/mga_index_append_facade.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
    ),
    "mga_relation_store/mga_bulk_import_publication.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
    ),
    "mga_relation_store/mga_contextual_text_descriptor.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
    ),
    "mga_relation_store/mga_event_sequence_allocator.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
    ),
    "mga_relation_store/mga_large_value_store.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
    ),
    "mga_relation_store/mga_metadata_migration_fingerprint.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
        "AppendLine",
        "ofstream",
    ),
    "mga_relation_store/mga_constraint_batch_fingerprint.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
        "AppendLine",
        "ofstream",
    ),
    "mga_relation_store/mga_relation_metadata_store.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
    ),
    "mga_relation_store/mga_relation_metadata_writer.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
    ),
    "mga_relation_store/mga_row_codec.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
    ),
    "mga_relation_store/mga_row_version_reader.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
        "ReserveEventSequenceRange",
    ),
    "mga_relation_store/mga_row_version_writer.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "OverlayMgaTransactionAuthority",
        "LoadLocalTransactionInventoryFromDatabase",
    ),
    "mga_relation_store/mga_savepoint_bounded_read.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
        "LoadLocalTransactionInventoryFromDatabase",
        "AppendMarker",
    ),
    "mga_relation_store/mga_savepoint_marker_replay.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
        "LoadLocalTransactionInventoryFromDatabase",
        "AppendMarker",
    ),
    "mga_relation_store/mga_savepoint_store.cpp": (
        "EncodeCrudText",
        "DecodeCrudTextLocal",
        "JoinLine",
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
        "LoadLocalTransactionInventoryFromDatabase",
    ),
    "mga_relation_store/mga_secondary_index_coordination.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
    ),
    "mga_relation_store/mga_update_durable_frame_store.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
    ),
    "mga_relation_store/mga_update_durable_store.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
    ),
    "mga_relation_store/mga_temporary_relation_store.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
    ),
    "mga_relation_store/mga_visible_heap_reader.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
    ),
    "mga_relation_store/mga_physical_cleanup_coordinator.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
    ),
    "mga_relation_store/mga_relation_statistics.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
    ),
    "mga_relation_store/mga_heap_executor.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
    ),
    "dml/insert_physical_integration.cpp": (
        "ExecuteDirectPhysicalBulkAppend",
        "PersistLocalTransactionInventory",
        "FinalizePhysicalMgaCowTransaction",
    ),
    "dml/direct_physical_bulk_append.cpp": (
        "ExecuteInsertPhysicalIntegration",
        "PersistLocalTransactionInventory",
    ),
    "dml/direct_bulk_index_cache_projection.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
        "AppendMgaRowVersion",
        "ofstream",
    ),
    "dml/direct_bulk_append_cache.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
    ),
    "dml/direct_bulk_generated_projection.cpp": (
        "transaction_inventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
    ),
    "dml/direct_bulk_ordered_ingest.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
    ),
    "dml/direct_bulk_typed_row_codec.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
    ),
    "dml/direct_bulk_typed_page_columns.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
    ),
    "dml/direct_bulk_typed_payload_pack.cpp": (
        "PersistLocalTransactionInventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
    ),
    "dml/direct_bulk_uuid_authority.cpp": (
        "transaction_inventory",
        "WritePhysicalMgaCowUnpublishedMutation",
        "FinalizePhysicalMgaCowTransaction",
    ),
}


def main() -> int:
    failures: list[str] = []
    cmake_text = CMAKE.read_text(encoding="utf-8")
    seen_keys: set[str] = set()

    for relative, (maximum_lines, maximum_bytes, search_key) in MODULES.items():
        path = INTERNAL_API / relative
        if not path.is_file():
            failures.append(f"missing authority module: {relative}")
            continue
        raw = path.read_bytes()
        text = raw.decode("utf-8")
        line_count = len(text.splitlines())
        if line_count > maximum_lines:
            failures.append(
                f"{relative}: {line_count} lines exceeds ratchet {maximum_lines}"
            )
        if len(raw) > maximum_bytes:
            failures.append(
                f"{relative}: {len(raw)} bytes exceeds ratchet {maximum_bytes}"
            )
        if text.count(search_key) != 1:
            failures.append(f"{relative}: requires exactly one {search_key}")
        if search_key in seen_keys:
            failures.append(f"duplicate authority search key: {search_key}")
        seen_keys.add(search_key)
        if f"  {relative}\n" not in cmake_text:
            failures.append(f"{relative}: not enrolled exactly in internal API CMake")
        if '#include "' in text and any(
            line.lstrip().startswith("#include") and ".inc" in line
            for line in text.splitlines()
        ):
            failures.append(f"{relative}: implementation fragments are forbidden")
        for token in FORBIDDEN_BY_MODULE.get(relative, ()):
            if token in text:
                failures.append(f"{relative}: forbidden authority token {token!r}")

    relation = (INTERNAL_API / "mga_relation_store/mga_relation_store.cpp").read_text(
        encoding="utf-8"
    )
    if "namespace scratchbird::engine::executor" in relation:
        failures.append("mga_relation_store.cpp: executor authority leaked into store")
    direct = (INTERNAL_API / "dml/direct_physical_bulk_append.cpp").read_text(
        encoding="utf-8"
    )
    if direct.count("DirectPhysicalBulkAppendResult ExecuteDirectPhysicalBulkAppend(") != 1:
        failures.append("direct bulk coordinator must own its one public entrypoint")

    if failures:
        for failure in failures:
            print(f"storage_module_authority_gate: FAIL: {failure}", file=sys.stderr)
        return 1
    print(
        "storage_module_authority_gate: PASS "
        f"modules={len(MODULES)} classification=source_contract_not_runtime_proof"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
