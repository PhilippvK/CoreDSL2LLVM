// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#include "../../../lib/CodeGen/GlobalISel/ScalarPatternCanonicalization.h"
#include "gtest/gtest.h"
using namespace llvm::patterngen;
namespace {
using P = ScalarPattern;
P c(uint32_t V) { return P::constant(V); }
P x() { return P::input("GPR:$x"); }
P op(std::string O, std::vector<P> A) {
  return P::operation(std::move(O), std::move(A));
}
TEST(ScalarPatternCanonicalization, CombinesOnlyAndMasks) {
  auto N = op("and", {op("and", {x(), c(65535)}), c(65280)});
  EXPECT_EQ(normalizeScalarAndMasks(N).str(), op("and", {x(), c(65280)}).str());
  EXPECT_EQ(normalizeScalarAndMasks(op("and", {N, c(255)})).str(), c(0).str());
}
TEST(ScalarPatternCanonicalization, DistributesAndWithoutChangingOperands) {
  auto Y = P::input("GPR:$y"), Z = P::input("GPR:$z");
  auto N = op("and", {x(), op("or", {Y, Z})});
  EXPECT_EQ(distributeScalarAnd(N).str(),
            op("or", {op("and", {x(), Y}), op("and", {x(), Z})}).str());
}
TEST(ScalarPatternCanonicalization, GeneratesOnlyBoundedDisjointFieldOrders) {
  std::vector<P> F;
  for (unsigned I = 0; I < 4; ++I)
    F.push_back(op("and", {x(), c(255u << (8 * I))}));
  auto N = op("or", {op("or", {op("or", {F[1], F[0]}), F[2]}), F[3]});
  auto Orders = scalarWordFieldOrders(N);
  ASSERT_EQ(Orders.size(), 4u);
  EXPECT_EQ(Orders[3].str(),
            op("or", {op("or", {op("or", {F[3], F[0]}), F[1]}), F[2]}).str());
  // Unknown overlapping fields must not be assigned independent bit positions.
  auto Overlap = op("or", {op("or", {op("or", {x(), x()}), x()}), x()});
  EXPECT_TRUE(scalarWordFieldOrders(Overlap).empty());
}
TEST(ScalarPatternCanonicalization, CountsOnlyNonconstantCommutations) {
  EXPECT_EQ(scalarVariantExpansionCost(op("and", {x(), c(255)})), 0u);
  EXPECT_EQ(scalarVariantExpansionCost(op("and", {x(), P::input("GPR:$y")})),
            1u);
}
} // namespace

TEST(ScalarPatternCanonicalization, TypesComparisonOperandsIndependentlyOfResult) {
  auto N = P::operation("setcc", {P::input("GPR:$x"), P::input("GPR:$y"),
                                    P::leaf("SETLT")});
  EXPECT_EQ(N.str(), "(i32 (setcc (i32 GPR:$x), (i32 GPR:$y), SETLT))");
}
