// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#include "../../../lib/CodeGen/GlobalISel/ScalarDAGPattern.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Target/TargetMachine.h"
#include "gtest/gtest.h"
using namespace llvm;
using namespace llvm::patterngen;
namespace {
using P = ScalarPattern;
P c(uint32_t V) { return P::constant(V); }
P x() { return P::input("GPR:$x"); }
P op(std::string O, std::vector<P> A) {
  return P::operation(std::move(O), std::move(A));
}
class ScalarDAGPatternTest : public testing::Test {
protected:
  LLVMContext Context;
  std::unique_ptr<TargetMachine> TM;
  std::unique_ptr<Module> M;
  std::unique_ptr<MachineModuleInfo> MMI;
  std::unique_ptr<MachineFunction> MF;
  void SetUp() override {
    InitializeAllTargetInfos();
    InitializeAllTargets();
    InitializeAllTargetMCs();
    std::string Error;
    const auto *T = TargetRegistry::lookupTarget("riscv32", Error);
    if (!T)
      GTEST_SKIP() << Error;
    TM.reset(T->createTargetMachine(Triple("riscv32"), "generic-rv32", "+m",
                                    TargetOptions(), Reloc::Static));
    ASSERT_TRUE(TM);
    M = std::make_unique<Module>("dag-pattern-test", Context);
    M->setDataLayout(TM->createDataLayout());
    auto *I32 = Type::getInt32Ty(Context);
    auto *F = Function::Create(FunctionType::get(I32, {I32}, false),
                               GlobalValue::ExternalLinkage, "f", *M);
    auto *BB = BasicBlock::Create(Context, "entry", F);
    IRBuilder<> B(BB);
    B.CreateRet(F->getArg(0));
    MMI = std::make_unique<MachineModuleInfo>(TM.get());
    MF = std::make_unique<MachineFunction>(*F, *TM, *TM->getSubtargetImpl(*F),
                                           MMI->getContext(), 0);
    MF->push_back(MF->CreateMachineBasicBlock(BB));
  }
  void bind(Function *F) {
    MF = std::make_unique<MachineFunction>(*F, *TM, *TM->getSubtargetImpl(*F),
                                           MMI->getContext(), 1);
    MF->push_back(MF->CreateMachineBasicBlock(&F->getEntryBlock()));
  }
  Function *packed(unsigned Width, Intrinsic::ID ID, uint32_t K) {
    auto *Ptr = PointerType::get(Context, 0);
    auto *F = Function::Create(
        FunctionType::get(Type::getVoidTy(Context), {Ptr, Ptr}, false),
        GlobalValue::ExternalLinkage, "packed", *M);
    F->getArg(0)->setName("rd");
    F->getArg(1)->setName("rs1");
    IRBuilder<> B(BasicBlock::Create(Context, "entry", F));
    auto *Ty = Type::getIntNTy(Context, Width);
    Value *Result = B.getInt32(0);
    for (unsigned I = 0; I < 32 / Width; ++I) {
      auto *Address =
          B.CreateConstGEP1_32(B.getInt8Ty(), F->getArg(1), I * (Width / 8));
      auto *V = B.CreateLoad(Ty, Address);
      auto *Lane = B.CreateBinaryIntrinsic(ID, V, ConstantInt::get(Ty, K));
      Value *Word = B.CreateZExt(Lane, B.getInt32Ty());
      if (I)
        Word = B.CreateShl(Word, I * Width);
      Result = B.CreateOr(Result, Word);
    }
    B.CreateStore(Result, F->getArg(0));
    B.CreateRetVoid();
    return F;
  }
};
TEST_F(ScalarDAGPatternTest, UsesTargetMaskAndShiftCombines) {
  auto N = op("or", {op("shl", {op("and", {x(), c(255)}), c(24)}),
                     op("and", {op("srl", {x(), c(8)}), c(255)})});
  auto R = combineScalarDAGPattern(N, *MF);
  ASSERT_TRUE(R);
  EXPECT_EQ(R->str(), "(and (or (shl GPR:$x, (i32 24)), (srl GPR:$x, (i32 "
                      "8))), (i32 -16776961))");
}
TEST_F(ScalarDAGPatternTest, RejectsOpaqueExpressions) {
  EXPECT_FALSE(combineScalarDAGPattern(P::leaf("(load GPR:$address)"), *MF));
}
TEST_F(ScalarDAGPatternTest, PreservesDistinctInputRegisters) {
  auto R = combineScalarDAGPattern(op("xor", {x(), P::input("GPR:$y")}), *MF);
  ASSERT_TRUE(R);
  EXPECT_EQ(R->str(), "(xor GPR:$x, GPR:$y)");
}
TEST_F(ScalarDAGPatternTest, RegisterIRPreservesSignedHalfwordMax) {
  bind(packed(16, Intrinsic::smax, 0));
  auto R = combineScalarDAGPattern(P::leaf("opaque-original-tree"), *MF, true);
  ASSERT_TRUE(R);
  EXPECT_NE(R->str().find("(sub (i32 0)"), std::string::npos);
  EXPECT_EQ(R->str().find("(i32 65535)"), std::string::npos);
}
TEST_F(ScalarDAGPatternTest, RegisterIRPreservesBytePredicateWidth) {
  bind(packed(8, Intrinsic::umin, 1));
  auto R = combineScalarDAGPattern(P::leaf("opaque-original-tree"), *MF, true);
  ASSERT_TRUE(R);
  EXPECT_NE(R->str().find("(setcc"), std::string::npos);
  EXPECT_EQ(R->str().find("riscv_selectcc"), std::string::npos);
}
TEST_F(ScalarDAGPatternTest, RegisterIRRejectsDynamicRegisterAddress) {
  auto *Ptr = PointerType::get(Context, 0);
  auto *I32 = Type::getInt32Ty(Context);
  auto *F = Function::Create(
      FunctionType::get(Type::getVoidTy(Context), {Ptr, Ptr, I32}, false),
      GlobalValue::ExternalLinkage, "dynamic", *M);
  IRBuilder<> B(BasicBlock::Create(Context, "entry", F));
  auto *Address = B.CreateGEP(B.getInt8Ty(), F->getArg(1), F->getArg(2));
  B.CreateStore(B.CreateLoad(I32, Address), F->getArg(0));
  B.CreateRetVoid();
  bind(F);
  EXPECT_FALSE(
      combineScalarDAGPattern(P::leaf("opaque-original-tree"), *MF, true));
}
TEST_F(ScalarDAGPatternTest, RegisterIRRejectsUnmodeledCalls) {
  auto *F = packed(16, Intrinsic::smax, 0);
  auto *Side =
      Function::Create(FunctionType::get(Type::getVoidTy(Context), false),
                       GlobalValue::ExternalLinkage, "sideeffect", *M);
  IRBuilder<> B(F->getEntryBlock().getTerminator());
  B.CreateCall(Side, {});
  bind(F);
  EXPECT_FALSE(
      combineScalarDAGPattern(P::leaf("opaque-original-tree"), *MF, true));
}
TEST_F(ScalarDAGPatternTest, RegisterIRRejectsVolatileWriteback) {
  auto *F = packed(16, Intrinsic::smax, 0);
  for (auto &I : F->getEntryBlock())
    if (auto *Store = dyn_cast<StoreInst>(&I))
      Store->setVolatile(true);
  bind(F);
  EXPECT_FALSE(
      combineScalarDAGPattern(P::leaf("opaque-original-tree"), *MF, true));
}
TEST_F(ScalarDAGPatternTest, RegisterIRAcceptsAliasScopeMarkers) {
  auto *F = packed(8, Intrinsic::umin, 1);
  auto Decl = M->getOrInsertFunction(
      "llvm.experimental.noalias.scope.decl",
      FunctionType::get(Type::getVoidTy(Context),
                        {Type::getMetadataTy(Context)}, false));
  MDBuilder MD(Context);
  auto *Domain = MD.createAnonymousAliasScopeDomain();
  auto *Scope = MD.createAnonymousAliasScope(Domain);
  auto *Scopes = MDNode::get(Context, {Scope});
  IRBuilder<> B(F->getEntryBlock().getTerminator());
  B.CreateCall(Decl, {MetadataAsValue::get(Context, Scopes)});
  bind(F);
  EXPECT_TRUE(
      combineScalarDAGPattern(P::leaf("opaque-original-tree"), *MF, true));
}
} // namespace
