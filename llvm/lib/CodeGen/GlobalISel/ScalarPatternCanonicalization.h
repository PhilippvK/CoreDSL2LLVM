//===-- ScalarPatternCanonicalization.h --------------------------*- C++
//-*-===//
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//===----------------------------------------------------------------------===//
// Small scalar trees and bounded equivalent forms used when serializing
// post-legalization SelectionDAG patterns. Only 32-bit integer expressions
// are represented; unsupported nodes remain opaque.
//===----------------------------------------------------------------------===//
#ifndef LLVM_CODEGEN_GLOBALISEL_SCALARPATTERNCANONICALIZATION_H
#define LLVM_CODEGEN_GLOBALISEL_SCALARPATTERNCANONICALIZATION_H

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace llvm {
namespace patterngen {
struct ScalarPattern {
  std::string Op;
  std::vector<ScalarPattern> Args;
  bool IsConstant = false;
  uint32_t Value = 0;
  bool IsInput = false;

  static ScalarPattern constant(uint32_t V) { return {"", {}, true, V}; }
  static ScalarPattern leaf(std::string S) {
    return {std::move(S), {}, false, 0};
  }
  static ScalarPattern input(std::string S) {
    return {std::move(S), {}, false, 0, true};
  }
  static ScalarPattern operation(std::string Op, std::vector<ScalarPattern> A) {
    return {std::move(Op), std::move(A), false, 0};
  }
  bool isOp(const char *Name, size_t Arity) const {
    return !IsConstant && Op == Name && Args.size() == Arity;
  }
  std::string str() const {
    if (IsConstant)
      return "(i32 " + std::to_string(int32_t(Value)) + ")";
    if (Args.empty())
      return Op;
    std::string S = "(" + Op + " ";
    for (size_t I = 0; I < Args.size(); ++I) {
      if (I)
        S += ", ";
      // The SETCC result type does not constrain its compared operands.
      // GPR contains multiple value types, so scalar DAG operands need i32.
      S += Op == "setcc" && I < 2 ? "(i32 " + Args[I].str() + ")"
                                 : Args[I].str();
    }
    S += ")";
    return Op == "setcc" ? "(i32 " + S + ")" : S;
  }
};

inline const ScalarPattern *scalarSignBase(const ScalarPattern &N,
                                           unsigned &Shift) {
  const ScalarPattern *V = &N;
  Shift = 0;
  while (V->isOp("sra", 2) && V->Args[1].IsConstant && V->Args[1].Value < 32) {
    Shift = std::min(31u, Shift + V->Args[1].Value);
    V = &V->Args[0];
  }
  return V;
}

// Only claim zero bits that follow from integer operations in the tree.
// SETCC is a zero-or-one scalar predicate on the RISC-V target used here.
inline uint32_t scalarKnownZeroBits(const ScalarPattern &N) {
  if (N.IsConstant)
    return ~N.Value;
  if (N.isOp("setcc", 3))
    return ~uint32_t(1);
  // max(X, 1u) is X + (X == 0), so no carry can escape X's range.
  if (N.isOp("add", 2) && N.Args[1].isOp("setcc", 3)) {
    const auto &C = N.Args[1].Args;
    if (C[0].str() == N.Args[0].str() && C[1].IsConstant && C[1].Value == 0 &&
        C[2].Op == "SETEQ")
      return scalarKnownZeroBits(N.Args[0]) & ~uint32_t(1);
  }
  if (N.isOp("and", 2)) {
    for (unsigned I : {0u, 1u}) {
      const auto &Mask = N.Args[I];
      const auto &X = N.Args[1 - I];
      if (Mask.isOp("sub", 2) && Mask.Args[0].IsConstant &&
          Mask.Args[0].Value == 0 && Mask.Args[1].isOp("setcc", 3)) {
        const auto &C = Mask.Args[1].Args;
        if (C[0].IsConstant && C[0].Value == 0 && C[1].str() == X.str() &&
            C[2].Op == "SETLT") {
          unsigned Shift;
          scalarSignBase(X, Shift);
          return ~((uint32_t(1) << (31 - Shift)) - 1);
        }
      }
    }
    return scalarKnownZeroBits(N.Args[0]) | scalarKnownZeroBits(N.Args[1]);
  }
  if (N.isOp("or", 2) || N.isOp("xor", 2))
    return scalarKnownZeroBits(N.Args[0]) & scalarKnownZeroBits(N.Args[1]);
  if (N.Args.size() == 2 && N.Args[1].IsConstant && N.Args[1].Value < 32) {
    unsigned S = N.Args[1].Value;
    uint32_t Z = scalarKnownZeroBits(N.Args[0]);
    if (N.Op == "shl")
      return (Z << S) | ((uint32_t(1) << S) - 1);
    if (N.Op == "srl")
      return (Z >> S) | ~(UINT32_MAX >> S);
    if (N.Op == "sra")
      return (Z >> S) | ((Z & (uint32_t(1) << 31)) ? ~(UINT32_MAX >> S) : 0);
  }
  return 0;
}

// Narrow byte computations may survive legalization as promoted i8/i16
// operations. Preserve a bounded alternate spelling without changing semantics.
inline ScalarPattern promotedNarrowScalarPattern(ScalarPattern N) {
  for (auto &A : N.Args)
    A = promotedNarrowScalarPattern(std::move(A));
  // abs(X) with wrapping INT_MIN semantics. SelectionDAG may retain SMAX
  // when the extension makes signed min/max legal.
  if (N.isOp("xor", 2)) {
    for (unsigned I : {0u, 1u}) {
      const auto &Sign = N.Args[I];
      const auto &Add = N.Args[1 - I];
      if (!Sign.isOp("sra", 2) || !Sign.Args[1].IsConstant ||
          Sign.Args[1].Value != 31 || !Add.isOp("add", 2))
        continue;
      for (unsigned J : {0u, 1u})
        if (Add.Args[J].str() == Sign.Args[0].str() &&
            Add.Args[1 - J].str() == Sign.str())
          return ScalarPattern::operation("smax", {
              Sign.Args[0], ScalarPattern::operation("sub", {
                  ScalarPattern::constant(0), Sign.Args[0]})});
    }
  }
  if (N.isOp("and", 2)) {
    for (unsigned I : {0u, 1u}) {
      const auto &Mask = N.Args[I];
      const auto &Shift = N.Args[1 - I];
      if (!Mask.IsConstant || !Mask.Value || (Mask.Value & (Mask.Value + 1)) ||
          !Shift.isOp("srl", 2) || !Shift.Args[1].IsConstant ||
          Shift.Args[1].Value >= 32)
        continue;
      unsigned Width = 0;
      for (uint32_t V = Mask.Value; V; V >>= 1)
        ++Width;
      unsigned S = Shift.Args[1].Value;
      if (S && (Width + S == 8 || Width + S == 16))
        return ScalarPattern::operation(
            "srl", {ScalarPattern::operation(
                        "and", {Shift.Args[0], ScalarPattern::constant(
                                                   (Mask.Value << S) |
                                                   ((uint32_t(1) << S) - 1))}),
                    Shift.Args[1]});
    }
  }
  if (N.isOp("mul", 2)) {
    for (unsigned I : {0u, 1u}) {
      const auto &U = N.Args[I];
      const auto &S = N.Args[1 - I];
      // [0,255] * [-128,127] fits signed i16. Do not apply to two
      // unsigned bytes (255*255 does not fit) or unconstrained inputs.
      if ((~scalarKnownZeroBits(U) & ~uint32_t(255)) || !S.isOp("sra", 2) ||
          !S.Args[1].IsConstant || S.Args[1].Value != 24 ||
          !S.Args[0].isOp("shl", 2) || !S.Args[0].Args[1].IsConstant ||
          S.Args[0].Args[1].Value != 24)
        continue;
      return ScalarPattern::operation(
          "sra",
          {ScalarPattern::operation("shl", {N, ScalarPattern::constant(16)}),
           ScalarPattern::constant(16)});
    }
  }
  return N;
}

inline ScalarPattern normalizeScalarAndMasks(ScalarPattern N) {
  for (auto &A : N.Args)
    A = normalizeScalarAndMasks(std::move(A));
  if (!N.isOp("and", 2))
    return N;
  uint32_t Mask = UINT32_MAX;
  std::vector<ScalarPattern> Values;
  std::function<void(const ScalarPattern &)> Gather =
      [&](const ScalarPattern &V) {
        if (V.IsConstant)
          Mask &= V.Value;
        else if (V.isOp("and", 2)) {
          Gather(V.Args[0]);
          Gather(V.Args[1]);
        } else
          Values.push_back(V);
      };
  Gather(N);
  if (Values.empty() || Mask == 0)
    return ScalarPattern::constant(Mask);
  ScalarPattern V = Values[0];
  for (size_t I = 1; I < Values.size(); ++I)
    V = ScalarPattern::operation("and", {std::move(V), Values[I]});
  return Mask == UINT32_MAX
             ? V
             : ScalarPattern::operation(
                   "and", {std::move(V), ScalarPattern::constant(Mask)});
}

inline ScalarPattern distributeScalarAnd(ScalarPattern N) {
  for (auto &A : N.Args)
    A = distributeScalarAnd(std::move(A));
  if (N.isOp("and", 2))
    for (unsigned I : {0u, 1u}) {
      if (N.Args[I].isOp("or", 2)) {
        auto V = N.Args[1 - I];
        auto O = N.Args[I];
        return ScalarPattern::operation(
            "or", {distributeScalarAnd(
                       ScalarPattern::operation("and", {V, O.Args[0]})),
                   distributeScalarAnd(
                       ScalarPattern::operation("and", {V, O.Args[1]}))});
      }
    }
  return N;
}

// TableGen only reassociates three maximal children. Packed words often have
// four fields. Generate at most four cyclic, left-associated field orders,
// grouping overlapping pieces of one field instead of enumerating permutations.
inline std::vector<ScalarPattern>
scalarWordFieldOrders(const ScalarPattern &N) {
  std::vector<ScalarPattern> Terms;
  std::function<void(const ScalarPattern &)> Gather =
      [&](const ScalarPattern &V) {
        if (V.isOp("or", 2)) {
          Gather(V.Args[0]);
          Gather(V.Args[1]);
        } else
          Terms.push_back(V);
      };
  if (!N.isOp("or", 2))
    return {};
  Gather(N);
  if (Terms.size() < 4 || Terms.size() > 8)
    return {};
  std::vector<std::pair<uint32_t, ScalarPattern>> Fields;
  for (auto T : Terms) {
    uint32_t Mask = ~scalarKnownZeroBits(T);
    if (!Mask)
      continue;
    for (size_t I = 0; I < Fields.size();) {
      if (Mask & Fields[I].first) {
        Mask |= Fields[I].first;
        T = ScalarPattern::operation("or", {Fields[I].second, std::move(T)});
        Fields.erase(Fields.begin() + I);
        I = 0;
      } else
        ++I;
    }
    Fields.emplace_back(Mask, std::move(T));
  }
  if (Fields.size() < 3 || Fields.size() > 4)
    return {};
  auto FirstBit = [](uint32_t V) {
    unsigned B = 0;
    while (!(V & 1)) {
      ++B;
      V >>= 1;
    }
    return B;
  };
  std::stable_sort(Fields.begin(), Fields.end(),
                   [&](const auto &A, const auto &B) {
                     return FirstBit(A.first) < FirstBit(B.first);
                   });
  std::vector<ScalarPattern> Result;
  for (size_t Start = 0; Start < Fields.size(); ++Start) {
    auto V = Fields[Start].second;
    for (size_t I = 1; I < Fields.size(); ++I)
      V = ScalarPattern::operation(
          "or", {std::move(V), Fields[(Start + I) % Fields.size()].second});
    Result.push_back(std::move(V));
  }
  return Result;
}

// Constants are canonical on the right and do not produce useful commuted
// matches. Count only genuinely branching commutative choices in alternatives.
inline unsigned scalarVariantExpansionCost(const ScalarPattern &N) {
  unsigned Cost = 0;
  if ((N.Op == "and" || N.Op == "or" || N.Op == "xor" || N.Op == "add" ||
       N.Op == "mul") &&
      N.Args.size() == 2 && !N.Args[0].IsConstant && !N.Args[1].IsConstant)
    ++Cost;
  for (const auto &A : N.Args)
    Cost += scalarVariantExpansionCost(A);
  return Cost;
}

} // namespace patterngen
} // namespace llvm
#endif
