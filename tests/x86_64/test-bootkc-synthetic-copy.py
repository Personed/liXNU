#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Synthetic userspace copy/staging validation for BootKC planner placements."""
from pathlib import Path
import runpy, subprocess, tempfile, unittest

ROOT = Path(__file__).resolve().parents[2]
H = runpy.run_path(str(ROOT / "tests/x86_64/test-bootkc-planner-preflight.py"))
PLAN, ALIAS, SLIDE, RESERVE = H["PLAN"], H["ALIAS"], H["SLIDE"], H["RESERVE"]

def name_of(p): return bytes.fromhex(p["name_bytes_hex"]).split(b"\0",1)[0]

def materialize(plan, collection, mutate=None):
    mem = bytearray([0xaa]) * RESERVE; errors=[]
    boot=plan["boot_args_fields"]; end=boot["kaddr"]+boot["ksize"]
    for p in plan["placements"]:
        p=dict(p)
        if mutate: mutate(p)
        dst,size,off=p["destination_pa"],p["copy_bytes"],p["source_file_offset"]
        total=size+p["zero_fill_bytes"]
        if dst < boot["kaddr"] or dst+total > end or dst+total > SLIDE+RESERVE:
            errors.append(name_of(p).decode()+b" span outside image".decode()); continue
        rel=dst-SLIDE
        mem[rel:rel+total]=b"\0"*total
        mem[rel:rel+size]=collection[off:off+size]
    return mem,errors

def validate(mem, plan, collection, meta):
    errors=[]; boot=plan["boot_args_fields"]
    for p in plan["placements"]:
        name=name_of(p).decode(); rel=p["destination_pa"]-SLIDE
        size,off,zf=p["copy_bytes"],p["source_file_offset"],p["zero_fill_bytes"]
        if mem[rel:rel+size] != collection[off:off+size]: errors.append(name+" copy mismatch")
        if zf and any(mem[rel+size:rel+size+zf]): errors.append(name+" dirty zero-fill")
    fp=H["actual_positions"](plan,meta)["fixups"]-SLIDE
    fo=meta["fixups_fileoff"]; fs=meta["fixups_bytes"]
    if mem[fp:fp+fs] != collection[fo:fo+fs]: errors.append("fixup blob mismatch")
    return errors

class SyntheticCopyTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.t=tempfile.TemporaryDirectory(); cls.addClassCleanup(cls.t.cleanup)
        cls.binary=Path(cls.t.name)/"t"; H["compile_preflight"](cls.binary)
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

    def test_independent_copy_negatives(self):
        mem,errs=materialize(self.plan,self.bytes); self.assertEqual(errs,[])
        cases=[]
        truncated,_=materialize(self.plan,self.bytes,lambda p: p.update(copy_bytes=0) if name_of(p)==b"__DATA" else None)
        cases.append(("copy mismatch",validate(truncated,self.plan,self.bytes,self.meta),"truncated copy"))
        for label,pos,want in [
            ("outer",self.plan["boot_args_fields"]["KC_hdrs_vaddr"]-SLIDE,"__TEXT copy mismatch"),
            ("kernel",H["actual_positions"](self.plan,self.meta)["kernel"]-SLIDE,"__DATA copy mismatch"),
            ("fixups",H["actual_positions"](self.plan,self.meta)["fixups"]-SLIDE,"fixup blob mismatch")]:
            bad=bytearray(mem); bad[pos]^=1
            cases.append((want,validate(bad,self.plan,self.bytes,self.meta),label))
        dirty=bytearray(mem)
        data=H["placement_by_name"](self.plan,b"__DATA"); rel=data["destination_pa"]-SLIDE+data["copy_bytes"]
        dirty[rel]=1; cases.append(("dirty zero-fill",validate(dirty,self.plan,self.bytes,self.meta),"dirty zero fill"))
        moved=bytearray(mem); src=H["placement_by_name"](self.plan,b"__TEXT")
        correct=src["destination_pa"]-SLIDE
        moved[correct:correct+src["copy_bytes"]]=b"\0"*src["copy_bytes"]
        moved[correct+8:correct+8+src["copy_bytes"]]=self.bytes[:src["copy_bytes"]]
        self.assertEqual(moved[correct+8:correct+24], self.bytes[:16])
        cases.append(("__TEXT copy mismatch",validate(moved,self.plan,self.bytes,self.meta),"moved destination"))
        badplan=eval(repr(self.plan)); badplan["placements"][0]["destination_pa"]+=0x5000000
        _,errs=materialize(badplan,self.bytes); cases.append(("span outside image",errs,"span outside"))
        for wanted,found,label in cases:
            with self.subTest(label=label): self.assertTrue(any(wanted in x for x in found),(label,found))

if __name__ == "__main__": unittest.main()
