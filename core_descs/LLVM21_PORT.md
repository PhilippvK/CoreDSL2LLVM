# LLVM 21 PatternGen parity port

This port starts at `2168b5f45303` (`llvm-21.1.7`) and carries the independent
PatternGen changes through LLVM 22 snapshot `0b52f2ba8df6`.

It includes immediate specialization, memory/branch extraction, dynamic-slice
storage fixes, optional graph matcher extraction, packed GPR capabilities and
fallbacks, scalar DAG canonicalization, optimization-level handling, and indexed
TableGen pattern variants. The associated source and unit regressions are ported
with the implementation. LLVM 21 native atomics and unrelated backend behavior
are retained instead of replacing complete backend files with LLVM 22 versions.

LLVM 21 adaptations:

- Pass `HasDivergency=false` when initializing the synthetic scalar SelectionDAG.
- Use LLVM 21's `make_scope_exit` helper for failed graph extraction cleanup.
- Include `IntrinsicsRISCV.h` explicitly for the extraction branch marker.
- Preserve LLVM 21 feature definitions and omit LLVM 22-only P-extension code.

Validation uses prebuilt LLVM 21.1.5 tools/libraries and the port's LLVM 21.1.7
source headers; no LLVM build is required:

- Syntax-check all 24 changed C++ translation units, with LLVM 21-generated
  intrinsic and RISC-V headers.
- Generate all 19 RISC-V TableGen outputs, including both selectors and combiners.
- Run all 17 ScalarPatternCanonicalization and ScalarDAGPattern unit tests.
- Apply Seal5's backend import, LLVM 21 insertion markers, and the adapted
  CORE-V compatibility patch to pristine LLVM 21.1.7 source.

These checks do not replace linking the complete compiler and running the
PatternGen/CoreDSL and generated CORE-V code-generation suites in CI. The
prebuilt backend used by the scalar unit tests does not contain this port's
packed-register backend implementation.
