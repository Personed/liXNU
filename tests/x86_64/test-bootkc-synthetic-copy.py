#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic userspace copy/staging validation for BootKC planner placements."""
from copy import deepcopy
from io import BytesIO
import os
from pathlib import Path
import runpy, subprocess, tempfile, unittest

ROOT = Path(__file__).resolve().parents[2]
H = runpy.run_path(str(ROOT / "tests/x86_64/test-bootkc-planner-preflight.py"))
STAGING = runpy.run_path(str(ROOT / "tools/dev/x86_64/plan-bootkc-stage.py"))
PLAN, SLIDE, RESERVE = H["PLAN"], H["SLIDE"], H["RESERVE"]

def name_of(p): return bytes.fromhex(p["name_bytes_hex"]).split(b"\0",1)[0].decode()

def span_errors(plan):
    errors=[]; boot=plan["boot_args_fields"]; end=boot["kaddr"]+boot["ksize"]
    for p in plan["placements"]:
        total=p["copy_bytes"]+p["zero_fill_bytes"]; dst=p["destination_pa"]
        if dst < boot["kaddr"] or dst+total > end or dst+total > SLIDE+RESERVE:
            errors.append(name_of(p)+" span outside image")
    return errors

def materialize(plan, collection):
    errors=span_errors(plan)
    mem=bytearray([0xaa])*plan["boot_args_fields"]["ksize"]
    if not errors:
        STAGING["apply_placements"](BytesIO(collection),mem,plan)
    return mem,errors

def validate(mem, plan, collection, meta):
    errors=[]; base=plan["boot_args_fields"]["kaddr"]
    for p in plan["placements"]:
        name=name_of(p); rel=p["destination_pa"]-base
        size,off,zf=p["copy_bytes"],p["source_file_offset"],p["zero_fill_bytes"]
        if mem[rel:rel+size] != collection[off:off+size]: errors.append(name+" copy mismatch")
        if zf and any(mem[rel+size:rel+size+zf]): errors.append(name+" dirty zero-fill")
    fp=H["actual_positions"](plan,meta)["fixups"]-base
    fo=meta["fixups_fileoff"]; fs=meta["fixups_bytes"]
    if mem[fp:fp+fs] != collection[fo:fo+fs]: errors.append("fixup blob mismatch")
    return errors

class SyntheticCopyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.t=tempfile.TemporaryDirectory(); cls.addClassCleanup(cls.t.cleanup)
        cls.binary=Path(cls.t.name)/"t"; H["compile_preflight"](cls.binary)
        sources = ["macho_parse_x86_64.c", "x86_64_boot_args.c", "x86_64_boot_layout.c",
                   "x86_64_boot_kc.c", "x86_64_page_table_audit.c"]
        cls.verifier = Path(cls.t.name) / "verify-staged"
        subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-Wstrict-prototypes", "-I", str(ROOT / "xnu-ko"),
                        str(ROOT / "tools/dev/x86_64/verify-bootkc-staged.c"),
                        *(str(ROOT / "xnu-ko" / name) for name in sources),
                        "-o", str(cls.verifier)], check=True)
        cls.collection=Path(cls.t.name)/"collection"
        subprocess.run([str(cls.binary),"--dump-collection",str(cls.collection)],check=True)
        cls.bytes=cls.collection.read_bytes()
        out=subprocess.run([str(cls.binary),"--metadata"],text=True,capture_output=True,check=True).stdout
        cls.meta={k:int(v,16) for k,v in (x.split("=",1) for x in out.splitlines())}
        cls.plan=PLAN(H["inventory"](cls.meta),SLIDE,SLIDE,RESERVE)

    def test_positive_copy_zero_fill_and_preflight(self):
        mem,errs=materialize(self.plan,self.bytes); self.assertEqual(errs,[])
        self.assertEqual(validate(mem,self.plan,self.bytes,self.meta),[])
        boot=self.plan["boot_args_fields"]
        ok=subprocess.run([str(self.binary),*H["preflight_values"](boot,self.plan,self.meta)],capture_output=True,text=True)
        self.assertEqual(ok.returncode,0,ok.stdout+ok.stderr)

    def test_c_identity_tool_checks_staged_bytes(self):
        work = Path(self.t.name)
        mem, errors = materialize(self.plan, self.bytes)
        self.assertEqual(errors, [])
        staged = work / "staged.bin"
        staged.write_bytes(mem)
        boot = self.plan["boot_args_fields"]
        fields = [str(boot[k]) for k in ("KC_hdrs_vaddr", "kslide", "kaddr", "ksize")]
        cmd = [str(self.verifier), str(self.collection), str(staged), *fields]
        ok = subprocess.run(cmd, text=True, capture_output=True)
        self.assertEqual(ok.returncode, 0, ok.stdout + ok.stderr)
        self.assertIn("BOOTKC_STAGED_SEGMENTS_MATCH_PRE_REBASE", ok.stdout)
        hib = H["placement_by_name"](self.plan, b"__HIB")
        pos = hib["destination_pa"] - boot["kaddr"] + hib["copy_bytes"] - 1
        with staged.open("r+b") as out:
            out.seek(pos)
            out.write(bytes([mem[pos] ^ 1]))
        bad = subprocess.run(cmd, text=True, capture_output=True)
        self.assertNotEqual(bad.returncode, 0)
        self.assertIn("staged identity failed", bad.stderr)
        same = subprocess.run([str(self.verifier), str(self.collection), str(self.collection),
                               *fields], text=True, capture_output=True)
        self.assertNotEqual(same.returncode, 0)
        self.assertIn("separate files", same.stderr)

    def test_local_relocation_sample_destination_fixtures(self):
        result = subprocess.run([str(self.verifier), "--self-test-local-reloc-map"],
                                text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("BOOTKC_LOCAL_RELOCATION_MAP_FIXTURES destination_pairs=pass ",
                      result.stdout)
        self.assertIn("positive=pass negative=pass overflow=pass no_op=detected",
                      result.stdout)

    def test_c_identity_tool_checks_zero_gaps_across_the_full_image(self):
        boot = self.plan["boot_args_fields"]
        page_bytes = 4096
        image = bytearray(boot["ksize"] + 2 * page_bytes)
        STAGING["apply_placements"](
            BytesIO(self.bytes), memoryview(image)[page_bytes:-page_bytes], self.plan
        )
        staged = Path(self.t.name) / "staged-with-gaps.bin"
        staged.write_bytes(image)
        cmd = [
            str(self.verifier), "--verify-zero-gaps", str(self.collection), str(staged),
            str(boot["KC_hdrs_vaddr"]), str(boot["kslide"]), str(boot["kaddr"] - page_bytes),
            str(len(image)),
        ]
        good = subprocess.run(cmd, text=True, capture_output=True)
        self.assertEqual(good.returncode, 0, good.stdout + good.stderr)
        self.assertIn("BOOTKC_STAGED_GAPS_ZERO", good.stdout)

        hib = H["placement_by_name"](self.plan, b"__HIB")
        hib_end = (page_bytes + hib["destination_pa"] - boot["kaddr"]
                   + hib["copy_bytes"] + hib["zero_fill_bytes"])
        for label, offset in (("leading", page_bytes - 1), ("interior", hib_end),
                              ("trailing", len(image) - 1)):
            with self.subTest(gap=label), staged.open("r+b") as out:
                out.seek(offset)
                out.write(b"\x01")
                out.flush()
                bad = subprocess.run(cmd, text=True, capture_output=True)
                self.assertEqual(bad.returncode, 1, bad.stdout + bad.stderr)
                self.assertIn("staged identity failed", bad.stderr)
                self.assertEqual(bad.stdout, "")
                out.seek(offset)
                out.write(b"\0")

    def test_fifo_inputs_without_writers_are_rejected_without_blocking(self):
        work = Path(self.t.name)
        source_fifo = work / "source.fifo"
        image_fifo = work / "image.fifo"
        os.mkfifo(source_fifo)
        os.mkfifo(image_fifo)
        boot = self.plan["boot_args_fields"]
        fields = [str(boot[k]) for k in ("KC_hdrs_vaddr", "kslide", "kaddr", "ksize")]
        cases = [
            (str(source_fifo), str(self.collection), "source FIFO"),
            (str(self.collection), str(image_fifo), "staged-image FIFO"),
        ]
        for source, image, label in cases:
            with self.subTest(argument=label):
                result = subprocess.run([str(self.verifier), source, image, *fields],
                                        capture_output=True, text=True, timeout=5)
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn("could not map", result.stderr)

    def test_short_source_is_rejected_during_copy(self):
        image=bytearray([0xaa])*self.plan["boot_args_fields"]["ksize"]
        with self.assertRaisesRegex(ValueError,"source truncated"):
            STAGING["apply_placements"](BytesIO(self.bytes[:-1]),image,self.plan)

    def test_independent_copy_negatives(self):
        mem,errs=materialize(self.plan,self.bytes); self.assertEqual(errs,[])
        base=self.plan["boot_args_fields"]["kaddr"]; positions=H["actual_positions"](self.plan,self.meta)
        cases=[]
        for label,pos,want in [
            ("outer",self.plan["boot_args_fields"]["KC_hdrs_vaddr"]-base,"__TEXT copy mismatch"),
            ("kernel",positions["kernel"]-base,"__DATA copy mismatch"),
            ("fixups",positions["fixups"]-base,"fixup blob mismatch")]:
            bad=bytearray(mem); bad[pos]^=1
            cases.append((want,validate(bad,self.plan,self.bytes,self.meta),label))
        dirty=bytearray(mem)
        data=H["placement_by_name"](self.plan,b"__DATA"); rel=data["destination_pa"]-base+data["copy_bytes"]
        dirty[rel]=1; cases.append(("dirty zero-fill",validate(dirty,self.plan,self.bytes,self.meta),"dirty zero fill"))
        moved=bytearray(mem); src=H["placement_by_name"](self.plan,b"__TEXT")
        correct=src["destination_pa"]-base
        moved[correct:correct+src["copy_bytes"]]=b"\0"*src["copy_bytes"]
        moved[correct+8:correct+8+src["copy_bytes"]]=self.bytes[:src["copy_bytes"]]
        self.assertEqual(moved[correct+8:correct+24], self.bytes[:16])
        cases.append(("__TEXT copy mismatch",validate(moved,self.plan,self.bytes,self.meta),"moved destination"))
        badplan=deepcopy(self.plan); badplan["placements"][0]["destination_pa"]+=0x5000000
        _,errs=materialize(badplan,self.bytes); cases.append(("span outside image",errs,"span outside"))
        for wanted,found,label in cases:
            with self.subTest(label=label): self.assertTrue(any(wanted in x for x in found),(label,found))

    def test_planner_overlap_negatives_remain_layered(self):
        for unslid, off, expected in [
            (self.meta["text_unslid"], 0x4000, "overlapping slid physical"),
            (0xd00000, 0x800, "overlapping file")]:
            with self.subTest(expected=expected):
                bad=H["inventory"](self.meta)
                bad["ota_boot_collection"]["fileset"]["outer"]["segments"].append(
                    H["segment"]("__DATA",unslid,0x1000,off,0x1000))
                with self.assertRaisesRegex(ValueError,expected): PLAN(bad,SLIDE,SLIDE,RESERVE)

if __name__ == "__main__": unittest.main()
