# SPDX-License-Identifier: Apache-2.0
"""Validate dynamic slices through generated IR and SelectionDAG patterns."""
import sys
import shutil
import tempfile
from pathlib import Path


def test_slice_semantics_with_pattern_gen(tmp_path):
    """Run with SEAL5_PATTERN_GEN_BIN pointing to a built LLVM bin directory."""
    import os
    import random
    import re
    import subprocess
    from pathlib import Path

    bindir = sys.argv[1] if len(sys.argv) > 1 else str(Path(shutil.which("pattern-gen")).parent)
    fixtures = Path(__file__).parent / "dynamic-slices"
    rng = random.Random(42)
    for fixture, instr, lanes, bits, stride, insert in (
        ("insert_half", "SEAL5_CV_INSERT_H", 2, 16, 16, True),
        ("insert_unaligned", "SEAL5_CV_INSERT_H", 25, 8, 1, True),
        ("extract_byte", "SEAL5_CV_EXTRACTU_B", 4, 8, 8, False),
        ("extract_unaligned", "SEAL5_CV_EXTRACTU_B", 25, 8, 1, False),
    ):
        output = tmp_path / f"{fixture}.ll"
        subprocess.run(
            [
                str(Path(bindir) / "pattern-gen"),
                str(fixtures / f"{fixture}.core_desc"),
                "--riscv-xlen=32",
                "--skip-patterns",
                "--skip-formats",
                "--mattr=+m,+gpr32v,+xcorevsimd",
                "-o",
                str(output),
            ],
            check=True,
            capture_output=True,
        )
        text = output.read_text()
        pieces, checks = [text], {}
        for lane in range(lanes):
            for i in range(32):
                a, b = rng.getrandbits(32), rng.getrandbits(32)
                mask = (1 << bits) - 1
                expected = (
                    ((a & ~(mask << (lane * stride))) | ((b & mask) << (lane * stride)))
                    if insert
                    else ((b >> (lane * stride)) & mask)
                )
                name = f"check_{lane}_{i}"
                checks[name] = expected
                pieces.append(
                    f"""define i32 @{name}() {{
 %rd = alloca i32, align 4
 %rs = alloca i32, align 4
 store i32 {a}, ptr %rd
 store i32 {b}, ptr %rs
 call void @impl{instr}(ptr %rd, ptr %rs, i32 {lane})
 %r = load i32, ptr %rd
 ret i32 %r
}}"""
                )
        output.write_text("\n".join(pieces))
        result = subprocess.run(
            [str(Path(bindir) / "opt"), "-S", "-passes=default<O2>", str(output)],
            check=True,
            capture_output=True,
            text=True,
        ).stdout
        for name, expected in checks.items():
            body = re.search(r"define [^@]*@" + name + r"\(\).*?^}", result, re.M | re.S)[0]
            value = re.search(r"ret i32 (-?\d+)", body)
            assert value and int(value[1]) & 0xFFFFFFFF == expected, body


def test_dynamic_extract_pattern_has_no_synthetic_byte_loads(tmp_path):
    """Fresh pattern generation must keep a dynamic slice a register operation."""
    import os
    import subprocess
    from pathlib import Path

    bindir = sys.argv[1] if len(sys.argv) > 1 else str(Path(shutil.which("pattern-gen")).parent)
    source = Path(__file__).parent / "dynamic-slices/extract_unaligned.core_desc"
    output = tmp_path / "extract.td"
    subprocess.run(
        [
            str(Path(bindir) / "pattern-gen"),
            str(source),
            "-o",
            str(output),
            "--riscv-xlen=32",
            "--mattr=+m,+gpr32v",
            "--skip-formats",
            "--skip-verify",
            "--no-extend",
        ],
        check=True,
        capture_output=True,
    )
    pattern = output.read_text()
    assert "GPR:$rs1" in pattern and "srl" in pattern and "255" in pattern
    assert "load" not in pattern and "ptradd" not in pattern
    ir = output.with_suffix(".ll").read_text()
    assert "load i32, ptr %rs1, align 4" in ir


with tempfile.TemporaryDirectory() as temp:
    test_slice_semantics_with_pattern_gen(Path(temp))
    test_dynamic_extract_pattern_has_no_synthetic_byte_loads(Path(temp))
print("PASS: dynamic slice semantics and register-load alignment")
