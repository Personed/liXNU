#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only

import contextlib
import hashlib
import io
import json
from pathlib import Path
import plistlib
import runpy
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
AUDIT = runpy.run_path(str(ROOT / "scripts/x86_64/audit-tahoe-ota.py"))
KERNEL_BANNER = (
    b"Darwin Kernel Version 25.6.0: Fri Nov  6 22:08:05 PST 2026; "
    b"root:xnu-12377.161.15.701.48~2/RELEASE_X86_64\0"
)


class OtaInventoryTests(unittest.TestCase):
    def test_nested_kernel_thread_entry_maps_to_one_executable_file_range(self):
        name = b"__TEXT".ljust(16, b"\0").hex()
        fileset = {
            "kernel": {
                "thread_entry": {
                    "status": "valid",
                    "source": "LC_UNIXTHREAD.x86_THREAD_STATE64.RIP",
                    "flavor": 4,
                    "count": 42,
                    "declared_rip": "0x0000000000001010",
                },
                "segments": [{
                    "name_bytes_hex": name,
                    "vmaddr": "0x0000000000001000",
                    "vmsize": "0x0000000000001000",
                    "fileoff": "0x0000000000000200",
                    "filesize": "0x0000000000000080",
                    "maxprot": 5,
                    "initprot": 5,
                    "flags": 0,
                }],
            },
        }
        self.assertEqual(AUDIT["inspect_kernel_entry"](fileset), {
            "thread_state_status": "valid",
            "source": "LC_UNIXTHREAD.x86_THREAD_STATE64.RIP",
            "declared_rip": "0x0000000000001010",
            "mapping_status": "mapped",
            "candidate_segment_count": 1,
            "segment": "__TEXT",
            "file_offset": "0x0000000000000210",
            "segment_offset": "0x0000000000000010",
            "segment_initprot": 5,
        })

        audit_entry = AUDIT["inspect_kernel_entry"]
        ambiguous = audit_entry({**fileset, "kernel": {**fileset["kernel"], "segments": [
            *fileset["kernel"]["segments"], fileset["kernel"]["segments"][0],
        ]}})
        self.assertEqual(ambiguous["mapping_status"], "ambiguous")
        zero_fill = {**fileset, "kernel": {**fileset["kernel"], "thread_entry": {
            **fileset["kernel"]["thread_entry"], "declared_rip": "0x0000000000001100",
        }}}
        self.assertEqual(audit_entry(zero_fill)["mapping_status"], "not_file_backed")
        non_executable = {**fileset, "kernel": {**fileset["kernel"], "segments": [{
            **fileset["kernel"]["segments"][0], "initprot": 1,
        }]}}
        self.assertEqual(audit_entry(non_executable)["mapping_status"], "not_executable")
        unmapped = {**fileset, "kernel": {**fileset["kernel"], "thread_entry": {
            **fileset["kernel"]["thread_entry"], "declared_rip": "0x0000000000003000",
        }}}
        self.assertEqual(audit_entry(unmapped)["mapping_status"], "unmapped")
        missing = audit_entry({"kernel": {**fileset["kernel"], "thread_entry": None}})
        self.assertEqual(missing["thread_state_status"], "absent")
        self.assertEqual(missing["mapping_status"], "thread_state_unavailable")

    def test_outer_fileset_entry_and_nested_kernel_entry_are_independent(self):
        outer_entry = {
            "status": "valid",
            "source": "LC_UNIXTHREAD.x86_THREAD_STATE64.RIP",
            "flavor": 4,
            "count": 42,
            "declared_rip": "0xffffff8000100000",
        }
        outer_segments = [{
            "name_bytes_hex": b"__HIB".ljust(16, b"\0").hex(),
            "vmaddr": "0xffffff8000100000",
            "vmsize": "0x0000000000001000",
            "fileoff": "0x000000000126c000",
            "filesize": "0x0000000000001000",
            "maxprot": 5,
            "initprot": 5,
            "flags": 0,
        }]
        self.assertEqual(AUDIT["inspect_thread_entry"](outer_entry, outer_segments), {
            "thread_state_status": "valid",
            "source": "LC_UNIXTHREAD.x86_THREAD_STATE64.RIP",
            "declared_rip": "0xffffff8000100000",
            "mapping_status": "mapped",
            "candidate_segment_count": 1,
            "segment": "__HIB",
            "file_offset": "0x000000000126c000",
            "segment_offset": "0x0000000000000000",
            "segment_initprot": 5,
        })
        unavailable = AUDIT["inspect_fileset_entry"]({
            "thread_entry": outer_entry,
            "outer": {"segment_result": -8, "segments": []},
        })
        self.assertEqual(unavailable["thread_state_status"], "valid")
        self.assertEqual(unavailable["mapping_status"], "segments_unavailable")
        self.assertEqual(unavailable["segment_inspection_result"], -8)

        nested_entry = {
            **outer_entry,
            "declared_rip": "0xffffff00003e8000",
        }
        nested_segments = [{
            **outer_segments[0],
            "name_bytes_hex": b"__TEXT".ljust(16, b"\0").hex(),
            "vmaddr": "0xffffff80002e8000",
            "vmsize": "0x0000000000a00000",
            "fileoff": "0x00000000000e8000",
            "filesize": "0x00000000009ff128",
        }]
        self.assertEqual(
            AUDIT["inspect_thread_entry"](nested_entry, nested_segments)["mapping_status"],
            "unmapped",
        )

    def test_entry_fingerprint_stays_within_the_file_backed_segment(self):
        image = b"0123456789abcde"
        mapping = {
            "mapping_status": "mapped",
            "segment": "__HIB",
            "file_offset": "0x000000000000000a",
        }
        segments = [{
            "name_bytes_hex": b"__HIB".ljust(16, b"\0").hex(),
            "fileoff": "0x0000000000000008",
            "filesize": "0x0000000000000005",
        }]
        result = AUDIT["inspect_entry_window"](image, mapping, segments, window_bytes=4)
        self.assertEqual(result["window_status"], "short")
        self.assertEqual(result["mapping_status"], "mapped")
        self.assertEqual(result["file_offset"], mapping["file_offset"])
        self.assertEqual(result["segment"], "__HIB")
        self.assertEqual(result["requested_bytes"], 4)
        self.assertEqual(result["bytes"], 3)
        self.assertEqual(result["sha256"], hashlib.sha256(image[10:13]).hexdigest())
        self.assertNotIn("data", result)
        self.assertNotIn("hex", result)

        eof_mapping = {**mapping, "file_offset": "0x000000000000000d"}
        eof_segments = [{**segments[0], "filesize": "0x0000000000000020"}]
        eof_result = AUDIT["inspect_entry_window"](
            image, eof_mapping, eof_segments, window_bytes=4,
        )
        self.assertEqual(eof_result["window_status"], "short")
        self.assertEqual(eof_result["bytes"], 2)
        self.assertEqual(eof_result["sha256"], hashlib.sha256(image[13:15]).hexdigest())

        unavailable = AUDIT["inspect_entry_window"](
            image, {"mapping_status": "unmapped"}, segments, window_bytes=4,
        )
        self.assertEqual(unavailable["window_status"], "mapping_unavailable")
        self.assertEqual(unavailable["mapping_status"], "unmapped")
        self.assertNotIn("sha256", unavailable)
        with self.assertRaisesRegex(AUDIT["AuditError"], "between 1 and 32"):
            AUDIT["inspect_entry_window"](image, mapping, segments, window_bytes=33)

    def test_pinned_entry_window_requirement_checks_mapping_extent_and_digest(self):
        valid = {"fileset_thread_entry_window": {
            "mapping_status": "mapped",
            "window_status": "complete",
            "segment": "__HIB",
            "file_offset": AUDIT["TARGET_ENTRY_WINDOW_FILE_OFFSET"],
            "requested_bytes": AUDIT["ENTRY_WINDOW_BYTES"],
            "bytes": AUDIT["ENTRY_WINDOW_BYTES"],
            "sha256": "a" * 64,
        }}
        AUDIT["require_target_entry_window"](valid)
        for change in (
            {"window_status": "mapping_unavailable"},
            {"file_offset": "0x0000000000000400"},
            {"bytes": 31},
            {"sha256": "not-a-digest"},
        ):
            with self.subTest(change=change):
                window = {**valid["fileset_thread_entry_window"], **change}
                with self.assertRaisesRegex(AUDIT["AuditError"], "pinned BootKC entry window"):
                    AUDIT["require_target_entry_window"]({"fileset_thread_entry_window": window})

    def test_cli_fails_when_required_pinned_entry_window_is_incomplete(self):
        with tempfile.TemporaryDirectory() as temporary:
            archive_path = Path(temporary) / "fixture.zip"
            with zipfile.ZipFile(archive_path, "x") as archive:
                archive.writestr("fixture", b"verified test archive")
            archive_bytes = archive_path.read_bytes()

            def report_incomplete_window(archive, inspector, report, **kwargs):
                report["fileset_thread_entry_window"] = {
                    "mapping_status": "mapped",
                    "window_status": "short",
                    "segment": "__HIB",
                    "file_offset": AUDIT["TARGET_ENTRY_WINDOW_FILE_OFFSET"],
                    "requested_bytes": AUDIT["ENTRY_WINDOW_BYTES"],
                    "bytes": AUDIT["ENTRY_WINDOW_BYTES"] - 1,
                    "sha256": "a" * 64,
                }

            original_inspect = AUDIT["inspect"]

            def inspect_fixture(path, report, **kwargs):
                return original_inspect(
                    path, report, expected_size=len(archive_bytes),
                    expected_sha256=hashlib.sha256(archive_bytes).hexdigest(), **kwargs,
                )

            def run_cli(require_entry_window):
                argv = [
                    "audit-tahoe-ota.py", "--archive", str(archive_path),
                    "--fileset-inspector", str(Path(temporary) / "unused-inspector"),
                    "--audit-kernel-entry",
                ]
                if require_entry_window:
                    argv.append("--require-entry-window")
                output = io.StringIO()
                with mock.patch.dict(AUDIT["main"].__globals__, {
                    "inspect": inspect_fixture,
                    "inspect_boot_collection": report_incomplete_window,
                }), mock.patch.object(sys, "argv", argv), contextlib.redirect_stdout(output):
                    result = AUDIT["main"]()
                return result, output.getvalue()

            strict_result, strict_output = run_cli(require_entry_window=True)
            relaxed_result, relaxed_output = run_cli(require_entry_window=False)

        self.assertEqual(strict_result, 1)
        self.assertIn("pinned BootKC entry window", strict_output)
        self.assertEqual(relaxed_result, 0)
        self.assertIn('"window_status": "short"', relaxed_output)

    def test_installed_delta_requires_the_matching_base_digest(self):
        base = b"prerequisite boot collection"
        one = b"\x01\x00\x00\x00\x00\x00\x00\x00"
        length = b"\x80\x00\x00\x00\x00\x00\x00\x00"
        header = b"BXDIFF50" + one + length + one + one + b"r" * 20 + one + hashlib.sha1(base).digest()
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            plist = root / "System/Library/CoreServices/SystemVersion.plist"
            collection = root / AUDIT["SYSTEM_BOOTKC"]
            plist.parent.mkdir(parents=True)
            collection.parent.mkdir(parents=True)
            path = root / "fixture.zip"
            with zipfile.ZipFile(path, "x") as archive:
                archive.writestr(AUDIT["SYSTEM_BOOTKC_DELTA"], header + b"abc")
            plist.write_bytes(plistlib.dumps({"ProductBuildVersion": "25G83"}))
            with zipfile.ZipFile(path) as archive:
                result = AUDIT["probe_delta_base"](archive, root)
                self.assertEqual(result["base_status"], "build_mismatch")
                for malformed in (
                    b"<plist><key>ProductBuildVersion</key></plist>",
                    b"<plist><dict><key>date</key><date>invalid</date></dict></plist>",
                    plistlib.dumps({}),
                ):
                    plist.write_bytes(malformed)
                    self.assertEqual(AUDIT["probe_delta_base"](archive, root)["base_status"], "build_unavailable")
                plist.write_bytes(plistlib.dumps({"ProductBuildVersion": "25G76"}))
                self.assertEqual(AUDIT["probe_delta_base"](archive, root)["base_status"], "collection_unavailable")
                collection.write_bytes(base + b"x")
                self.assertEqual(AUDIT["probe_delta_base"](archive, root)["base_status"], "hash_mismatch")
                collection.write_bytes(base)
                result = AUDIT["probe_delta_base"](archive, root)
                self.assertEqual(result["base_status"], "hash_match")
                self.assertEqual(result["declared_result_sha1"], (b"r" * 20).hex())
                self.assertEqual(result["declared_result_bytes"], 128)
                self.assertEqual(collection.read_bytes(), base)
            compare = AUDIT["compare_declared_delta_result"]
            direct = {"sha1": (b"r" * 20).hex(), "bytes": 128}
            self.assertEqual(compare(direct, result), "hash_and_size_match")
            self.assertEqual(compare({**direct, "bytes": 127}, result), "mismatch")
            self.assertEqual(compare({**direct, "sha1": "0" * 40}, result), "mismatch")
            self.assertEqual(compare({}, result), "unavailable")

    def test_inspect_only_the_direct_boot_collection(self):
        fixtures = runpy.run_path(str(ROOT / "tests/x86_64/test-fileset-metadata.py"))
        image = bytes(fixtures["make_segmented_fileset"]()) + b"xnu-12377.161.15.701.48~2/RELEASE_X86_64\0"
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            helper = directory / "xnu-fileset-metadata"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                str(ROOT / "tools/dev/x86_64/xnu-fileset-metadata.c"),
                str(ROOT / "xnu-ko/macho_parse_x86_64.c"), "-o", str(helper),
            ], check=True)

            threaded = bytes(fixtures["make_threaded_segmented_fileset"]())
            path = directory / "threaded-fixture.zip"
            with zipfile.ZipFile(path, "x") as archive:
                archive.writestr(AUDIT["BOOT_MEMBER"], threaded)
            report = {}
            with zipfile.ZipFile(path) as archive:
                AUDIT["inspect_boot_collection"](
                    archive, helper, report, len(threaded), audit_kernel_entry=True,
                )
            self.assertEqual(report["fileset_thread_entry_mapping"]["mapping_status"], "mapped")
            self.assertEqual(report["fileset_thread_entry_mapping"]["thread_state_status"], "valid")
            self.assertEqual(report["fileset_thread_entry_mapping"]["segment"], "__HIB")
            self.assertEqual(
                report["fileset_thread_entry_mapping"]["file_offset"],
                "0x0000000000000400",
            )
            entry_window = report["fileset_thread_entry_window"]
            self.assertEqual(entry_window["window_status"], "complete")
            self.assertEqual(entry_window["mapping_status"], "mapped")
            self.assertEqual(entry_window["file_offset"], "0x0000000000000400")
            self.assertEqual(entry_window["segment"], "__HIB")
            self.assertEqual(entry_window["bytes"], 32)
            self.assertEqual(
                entry_window["sha256"], hashlib.sha256(threaded[0x400:0x420]).hexdigest(),
            )
            self.assertNotIn("data", entry_window)
            self.assertEqual(report["kernel_thread_entry_mapping"]["mapping_status"], "unmapped")
            self.assertEqual(report["kernel_thread_entry_mapping"]["thread_state_status"], "valid")
            self.assertEqual(
                report["kernel_thread_entry_mapping"]["declared_rip"],
                "0xffffff00003e8000",
            )

            # A missing outer entry is reported independently and does not
            # prevent inspection of the nested kernel entry.
            without_outer_entry = bytearray(threaded)
            outer_entry_command = 32 + 72 + 184
            outer_thread_command = 32 + 72
            without_outer_entry[outer_thread_command:outer_thread_command + 56] = \
                without_outer_entry[outer_entry_command:outer_entry_command + 56]
            struct.pack_into("<II", without_outer_entry, 16, 2, 72 + 56)
            path = directory / "nested-only-thread-entry.zip"
            with zipfile.ZipFile(path, "x") as archive:
                archive.writestr(AUDIT["BOOT_MEMBER"], without_outer_entry)
            report = {}
            with zipfile.ZipFile(path) as archive:
                AUDIT["inspect_boot_collection"](
                    archive, helper, report, len(without_outer_entry), audit_kernel_entry=True,
                )
            self.assertEqual(
                report["fileset_thread_entry_mapping"]["mapping_status"],
                "thread_state_unavailable",
            )
            self.assertEqual(
                report["fileset_thread_entry_mapping"]["thread_state_status"], "absent",
            )
            self.assertEqual(
                report["fileset_thread_entry_window"]["window_status"], "mapping_unavailable",
            )
            self.assertNotIn("sha256", report["fileset_thread_entry_window"])
            self.assertEqual(report["kernel_thread_entry_mapping"]["mapping_status"], "unmapped")

            path = directory / "fixture.zip"
            with zipfile.ZipFile(path, "x") as archive:
                archive.writestr(
                    "AssetData/payloadv2/patches/System/Library/KernelCollections/BootKernelExtensions.kc", image,
                )
            with zipfile.ZipFile(path) as archive:
                with self.assertRaisesRegex(AUDIT["AuditError"], "exactly one"):
                    AUDIT["inspect_boot_collection"](archive, helper, {}, len(image))
            with zipfile.ZipFile(path, "a") as archive:
                archive.writestr(AUDIT["BOOT_MEMBER"], image)
            report = {}
            with zipfile.ZipFile(path) as archive:
                AUDIT["inspect_boot_collection"](archive, helper, report, len(image))
            self.assertEqual(report["path"], AUDIT["BOOT_MEMBER"])
            self.assertEqual(report["fileset"]["status"], "accepted")
            self.assertEqual(report["sha256"], hashlib.sha256(image).hexdigest())
            self.assertEqual(report["sha1"], hashlib.sha1(image).hexdigest())
            self.assertEqual(report["xnu_release_candidates"], ["12377.161.15.701.48~2"])
            self.assertNotIn("embedded_kernel_identity", report)

            # Exercise the optional path with ranges from the real C inspector.
            identified = fixtures["make_segmented_fileset"]()[:0x100] + KERNEL_BANNER
            struct.pack_into("<Q", identified, 128 + 32 + 48, len(KERNEL_BANNER))
            identified += KERNEL_BANNER.replace(b"12377.161.15.701.48~2", b"1.2.3")
            path = directory / "identified-fixture.zip"
            with zipfile.ZipFile(path, "x") as archive:
                archive.writestr(AUDIT["BOOT_MEMBER"], identified)
            report = {}
            with zipfile.ZipFile(path) as archive:
                AUDIT["inspect_boot_collection"](archive, helper, report, len(identified),
                                                audit_kernel_identity=True)
            self.assertEqual(report["xnu_release_candidates"], ["1.2.3", "12377.161.15.701.48~2"])
            self.assertEqual(report["embedded_kernel_identity"], {
                "darwin_release": "25.6.0", "xnu_release": "12377.161.15.701.48~2",
                "banner_counts_by_segment": {"__TEXT": 1},
            })

            # Extend the fixture with the outer layout used by the staging audit.
            staged = bytearray(0x4000)
            staged[:88] = image[:88]
            staged[0x800:0x800 + len(image) - 128] = image[128:]
            alias = 0xFFFFFF8000000000
            struct.pack_into("<II", staged, 16, 5, 56 + 3 * 72 + 16)
            struct.pack_into("<QQ", staged, 40, alias + 0x200800, 0x800)
            struct.pack_into("<QQQQ", staged, 0x800 + 32 + 24, alias + 0x200800, 0x800, 0x800, 0x800)
            for i, (name, vm, fileoff) in enumerate((
                (b"__TEXT", 0x200000, 0), (b"__HIB", 0x100000, 0x1000),
                (b"__LINKEDIT", 0x300000, 0x2000),
            )):
                struct.pack_into("<II16sQQQQIIII", staged, 88 + i * 72,
                                 0x19, 72, name, alias + vm, 0x1000, fileoff, 0x1000, 7, 1, 0, 0)
            struct.pack_into("<IIII", staged, 88 + 3 * 72, 0x80000034, 16, 0x2100, 0x80)
            staged[0x2100:0x2180] = b"F" * 0x80
            path = directory / "staged-fixture.zip"
            with zipfile.ZipFile(path, "x") as archive:
                archive.writestr(AUDIT["BOOT_MEMBER"], staged)
            report = {}
            with zipfile.ZipFile(path) as archive:
                AUDIT["inspect_boot_collection"](archive, helper, report, len(staged), stage_copy=True)
            rehearsal = report["staging_rehearsal"]
            self.assertEqual(rehearsal["placement_count"], 3)
            self.assertEqual(rehearsal["copy_rehearsal"]["source_sha256"], report["sha256"])
            self.assertEqual(rehearsal["copy_rehearsal"]["verified_positions"], {
                "outer_header": 0x2200000, "kernel_header": 0x2200800, "outer_fixups": 0x2300100,
            })

    def test_member_backing_audit_flag_requires_complete_coverage(self):
        member = b"synthetic BootKC"
        fileset = {
            "status": "accepted",
            "parser_result": 0,
            "fileset_entry_count": 2,
            "kernel": {"segments": [{"name_bytes_hex": ""}]},
            "member_backing_audit": {
                "status": "accepted",
                "result": 0,
                "fileset_entry_count": 2,
                "audited_member_count": 2,
                "backed_member_count": 2,
                "external_file_backed_segment_count": 1,
            },
        }
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "fixture.zip"
            with zipfile.ZipFile(path, "x") as archive:
                archive.writestr(AUDIT["BOOT_MEMBER"], member)
            with zipfile.ZipFile(path) as archive:
                report = {}
                completed = subprocess.CompletedProcess(
                    args=[], returncode=0, stdout=json.dumps(fileset), stderr="",
                )
                with patch("subprocess.run", return_value=completed) as run:
                    AUDIT["inspect_boot_collection"](
                        archive, Path("xnu-fileset-metadata"), report, len(member),
                        audit_fileset_members=True,
                    )
                self.assertEqual(run.call_args.args[0][1], "--audit-fileset-members")
                self.assertEqual(report["fileset"]["member_backing_audit"]["backed_member_count"], 2)

                incomplete = {
                    **fileset,
                    "member_backing_audit": {
                        **fileset["member_backing_audit"],
                        "status": "rejected",
                        "backed_member_count": 1,
                        "failure_result": -8,
                        "failure_stage": "member_backing",
                        "failed_member_ordinal": 2,
                        "failed_member_location_valid": True,
                        "failed_member_fileoff": "0x0000000000001800",
                        "failed_member_vmaddr": "0x0000000000101801",
                    },
                }
                with patch("subprocess.run", return_value=subprocess.CompletedProcess(
                    args=[], returncode=0, stdout=json.dumps(incomplete), stderr="",
                )):
                    failure_report = {}
                    with self.assertRaisesRegex(
                        AUDIT["AuditError"], "did not cover every entry",
                    ) as raised:
                        AUDIT["inspect_boot_collection"](
                            archive, Path("xnu-fileset-metadata"), failure_report, len(member),
                            audit_fileset_members=True,
                        )
                self.assertIn(
                    "stage=member_backing, member=2, fileoff=0x0000000000001800, "
                    "vmaddr=0x0000000000101801, result=-8",
                    str(raised.exception),
                )
                self.assertEqual(
                    failure_report["fileset"]["member_backing_audit"]["failure_stage"],
                    "member_backing",
                )

    def test_pinned_bootkc_nlist_totals_are_required_when_requested(self):
        member = b"synthetic pinned BootKC"
        fileset = {
            "status": "accepted",
            "parser_result": 0,
            "fileset_entry_count": 204,
            "kernel": {"segments": [{"name_bytes_hex": ""}]},
            "member_backing_audit": {
                "status": "accepted",
                "result": 0,
                "fileset_entry_count": 204,
                "audited_member_count": 204,
                "backed_member_count": 204,
                **AUDIT["PINNED_BOOTKC_NLIST_COUNTS"],
            },
        }
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "fixture.zip"
            with zipfile.ZipFile(path, "x") as archive:
                archive.writestr(AUDIT["BOOT_MEMBER"], member)
            with zipfile.ZipFile(path) as archive:
                report = {}
                completed = subprocess.CompletedProcess(
                    args=[], returncode=0, stdout=json.dumps(fileset), stderr="",
                )
                with patch("subprocess.run", return_value=completed):
                    AUDIT["inspect_boot_collection"](
                        archive, Path("xnu-fileset-metadata"), report, len(member),
                        audit_fileset_members=True, require_pinned_nlist_counts=True,
                    )
                self.assertIs(report["pinned_25g342_nlist_counts_verified"], True)

                changed = {
                    **fileset,
                    "member_backing_audit": {
                        **fileset["member_backing_audit"],
                        "nlist_entry_count": "255846",
                    },
                }
                with patch("subprocess.run", return_value=subprocess.CompletedProcess(
                    args=[], returncode=0, stdout=json.dumps(changed), stderr="",
                )):
                    with self.assertRaisesRegex(
                        AUDIT["AuditError"], r"nlist_entry_count='255846' \(expected '255845'\)",
                    ):
                        AUDIT["inspect_boot_collection"](
                            archive, Path("xnu-fileset-metadata"), {}, len(member),
                            audit_fileset_members=True, require_pinned_nlist_counts=True,
                        )

    def test_embedded_kernel_identity_rejects_unattributed_or_invalid_banners(self):
        image = b"\0" * 16 + KERNEL_BANNER
        segment = {"name_bytes_hex": b"__TEXT".ljust(16, b"\0").hex(),
                   "fileoff": "0x10", "filesize": hex(len(KERNEL_BANNER)), "vmsize": "0x1000"}
        cases = (
            (image, {**segment, "fileoff": "0", "filesize": "0x10"}, "no Darwin release banner"),
            (image, {**segment, "filesize": hex(len(KERNEL_BANNER) - 1)}, "no Darwin release banner"),
            (image, {**segment, "filesize": hex(len(KERNEL_BANNER) + 1)}, "exceeds bounds"),
            (image, {**segment, "vmsize": "0x10"}, "exceeds bounds"),
            (image, {**segment, "fileoff": "-0x1"}, "exceeds bounds"),
        )
        for data, metadata, message in cases:
            with self.subTest(metadata=metadata):
                with self.assertRaisesRegex(AUDIT["AuditError"], message):
                    AUDIT["inspect_kernel_identity"](data, {"segments": [metadata]})

        other = KERNEL_BANNER.replace(b"701.48~2", b"701.48~3")
        with self.assertRaisesRegex(AUDIT["AuditError"], "does not match the 25G342 pin"):
            AUDIT["inspect_kernel_identity"](b"\0" * 16 + other, {"segments": [segment]})
        with self.assertRaisesRegex(AUDIT["AuditError"], "conflicting Darwin release banners"):
            AUDIT["inspect_kernel_identity"](image + other, {
                "segments": [{**segment, "filesize": hex(len(KERNEL_BANNER) + len(other))}],
            })

    def test_verified_directory_distinguishes_collection_from_delta(self):
        payload_count = AUDIT["MAX_REPORT_ENTRIES"] + 3
        paths = {
            "AssetData/boot/BootKernelExtensions.kc": b"collection stand-in",
            "AssetData/delta/SystemKernelExtensions.kc.bxdiff": b"delta stand-in",
            "AssetData/payloadv2/patches/System/Library/KernelCollections/BootKernelExtensions.kc": b"BXDIFF50",
            "AssetData/payloadv2/ecc_data/System/Library/KernelCollections/BootKernelExtensions.kc": b"BXECC010",
            "AssetData/payloadv2/data_payload": b"opaque",
            "AssetData/payloadv2/firmlinks_payload": b"YAA1",
            "AssetData/post.bom": b"BootKernelExtensions.kc",
            "AssetData/payloadv2/patches/Library/Receipts/example.bom": b"BXDIFF50",
            "AssetData/payloadv2/ecc_data/Library/Receipts/example.bom": b"BXECC010",
            "AssetData/SystemKernelExtensions.kc.bak": b"unrelated",
            "AssetData/unrelated/BootKernelExtensions.kc/": b"",
            **{f"AssetData/payloadv2/payload.{i:03}": b"opaque" for i in range(payload_count)},
        }
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "fixture.zip"
            with zipfile.ZipFile(path, "x") as archive:
                for name, data in paths.items():
                    archive.writestr(name, data)
                symlink = zipfile.ZipInfo("AssetData/link/BootKernelExtensions.kc")
                symlink.create_system = 3
                symlink.external_attr = (stat.S_IFLNK | 0o777) << 16
                archive.writestr(symlink, "target")
            data = path.read_bytes()
            report = {}
            AUDIT["inspect"](path, report, len(data), hashlib.sha256(data).hexdigest())

        self.assertTrue(report["source_digest_verified"])
        self.assertEqual(report["zip_entries"], len(paths) + 1)
        self.assertEqual(report["matches"]["collection_file"], {
            "count": 1,
            "entries": [{"path": "AssetData/boot/BootKernelExtensions.kc", "bytes": 19}],
        })
        self.assertEqual(report["matches"]["collection_delta"]["count"], 2)
        self.assertEqual(report["matches"]["collection_ecc"]["count"], 1)
        self.assertEqual(report["matches"]["bom"]["count"], 1)
        payload = report["matches"]["payload_archive"]
        self.assertEqual(payload["count"], payload_count + 2)
        self.assertEqual(len(payload["entries"]), AUDIT["MAX_REPORT_ENTRIES"])
        payload_paths = {entry["path"] for entry in payload["entries"]}
        self.assertIn("AssetData/payloadv2/data_payload", payload_paths)
        self.assertIn("AssetData/payloadv2/firmlinks_payload", payload_paths)

    def test_identity_must_match_before_reading_zip_directory(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "fixture.zip"
            path.write_bytes(b"invalid ZIP")
            for size, expected_message in ((12, "byte count"), (11, "SHA-256")):
                with self.subTest(expected_message=expected_message):
                    report = {}
                    with self.assertRaisesRegex(AUDIT["AuditError"], expected_message):
                        AUDIT["inspect"](path, report, size, "0" * 64)
                    self.assertNotIn("matches", report)
                    self.assertNotIn("source_digest_verified", report)


if __name__ == "__main__":
    unittest.main()
