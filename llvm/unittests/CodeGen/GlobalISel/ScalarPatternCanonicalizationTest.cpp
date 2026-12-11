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

TEST(ScalarPatternCanonicalization, PromotesOnlyExactNarrowExtractions) {
  auto N = op("and", {op("srl", {x(), c(8)}), c(255)});
  EXPECT_EQ(promotedNarrowScalarPattern(N).str(),
            op("srl", {op("and", {x(), c(65535)}), c(8)}).str());
  // Unrecognized masks and shifts must not acquire a different extraction.
  for (auto M : {0u, 254u, 256u, 0xffffffffu}) {
    auto Other = op("and", {op("srl", {x(), c(8)}), c(M)});
    EXPECT_EQ(promotedNarrowScalarPattern(Other).str(), Other.str());
  }
  auto BadShift = op("and", {op("srl", {x(), c(32)}), c(255)});
  EXPECT_EQ(promotedNarrowScalarPattern(BadShift).str(), BadShift.str());
  for (uint32_t V = 0; V < 65536; ++V)
    ASSERT_EQ((V >> 8) & 255, (V & 65535) >> 8);
}

TEST(ScalarPatternCanonicalization, SignExtendsOnlyRangeBoundedProducts) {
  auto U = op("and", {x(), c(255)});
  auto S = op("sra", {op("shl", {P::input("GPR:$y"), c(24)}), c(24)});
  auto Product = op("mul", {U, S});
  EXPECT_EQ(promotedNarrowScalarPattern(Product).str(),
            op("sra", {op("shl", {Product, c(16)}), c(16)}).str());
  auto Unsigned = op("mul", {U, U});
  EXPECT_EQ(promotedNarrowScalarPattern(Unsigned).str(), Unsigned.str());
  auto Unbounded = op("mul", {x(), S});
  EXPECT_EQ(promotedNarrowScalarPattern(Unbounded).str(), Unbounded.str());
  auto TooWide = op("mul", {op("and", {x(), c(511)}), S});
  EXPECT_EQ(promotedNarrowScalarPattern(TooWide).str(), TooWide.str());
  for (int32_t A = 0; A <= 255; ++A)
    for (int32_t B = -128; B <= 127; ++B)
      ASSERT_EQ(A * B, int32_t(int16_t(A * B)));
}

TEST(ScalarPatternCanonicalization, AbsoluteValueRequiresMatchingSignAndInput) {
  auto Sign = op("sra", {x(), c(31)});
  auto Abs = op("xor", {op("add", {x(), Sign}), Sign});
  EXPECT_EQ(promotedNarrowScalarPattern(Abs).str(),
            op("smax", {x(), op("sub", {c(0), x()})}).str());
  auto Wrong = op("xor", {op("add", {P::input("GPR:$y"), Sign}), Sign});
  EXPECT_EQ(promotedNarrowScalarPattern(Wrong).str(), Wrong.str());
  for (uint32_t V : {0u, 1u, 0x7fffffffu, 0x80000000u, 0xffffffffu}) {
    uint32_t Mask = V & 0x80000000u ? 0xffffffffu : 0;
    uint32_t Result = (V + Mask) ^ Mask;
    EXPECT_EQ(Result, uint32_t(std::max(int32_t(V), int32_t(0u - V))));
  }
}
