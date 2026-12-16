#pragma once

#include "llvm/Analysis/ValueTracking.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include <utility>

namespace llvm {

// CoreDSL helpers model one register output as a noalias pointer. SLP can
// leave a halfword broadcast add/sub as two scalar stores. Recover the packed
// operation without relying on SLP profitability or relaxing PatternGen's
// single-output requirement. This is intentionally restricted to pure,
// straight-line helpers with two simple stores and disjoint input buffers.
inline bool combinePackedHalfwordStores(Module &M) {
  bool Changed = false;
  const DataLayout &DL = M.getDataLayout();
  for (Function &F : M) {
    if (F.isDeclaration() || F.size() != 1)
      continue;
    SmallVector<StoreInst *, 2> Stores;
    bool Valid = true;
    for (Instruction &I : F.front()) {
      if (auto *S = dyn_cast<StoreInst>(&I)) {
        if (!S->isSimple() || !S->getValueOperand()->getType()->isIntegerTy(16))
          Valid = false;
        Stores.push_back(S);
      } else if (auto *L = dyn_cast<LoadInst>(&I)) {
        if (!L->isSimple())
          Valid = false;
      } else if (I.mayReadOrWriteMemory() || I.mayHaveSideEffects()) {
        // llvm.assume expresses the immediate's range, not a memory access.
        if (!isa<AssumeInst>(I) && !isa<ReturnInst>(I))
          Valid = false;
      }
    }
    if (!Valid || Stores.size() != 2)
      continue;
    int64_t Offset0 = 0, Offset1 = 0;
    Value *Base = GetPointerBaseWithConstantOffset(
        Stores[0]->getPointerOperand(), Offset0, DL);
    auto *Output = dyn_cast<Argument>(Base);
    if (!Output || !Output->hasNoAliasAttr() || Offset0 != 0 ||
        GetPointerBaseWithConstantOffset(Stores[1]->getPointerOperand(),
                                         Offset1, DL) != Base || Offset1 != 2)
      continue;

    // Reads can move past the first store only when they refer to independent
    // input arguments. Reject aliases, unknown provenance and other effects.
    for (Instruction &I : F.front())
      if (auto *L = dyn_cast<LoadInst>(&I)) {
        auto *Input = dyn_cast<Argument>(getUnderlyingObject(L->getPointerOperand()));
        if (!Input || Input == Output || !L->comesBefore(Stores[1]))
          Valid = false;
      }
    auto *Lo = dyn_cast<BinaryOperator>(Stores[0]->getValueOperand());
    auto *Hi = dyn_cast<BinaryOperator>(Stores[1]->getValueOperand());
    if (!Valid || !Lo || !Hi || Lo->getOpcode() != Hi->getOpcode() ||
        (Lo->getOpcode() != Instruction::Add &&
         Lo->getOpcode() != Instruction::Sub) ||
        Lo->hasNoSignedWrap() || Lo->hasNoUnsignedWrap() ||
        Hi->hasNoSignedWrap() || Hi->hasNoUnsignedWrap())
      continue;

    // Validate both operands before constructing any replacement IR. Each
    // operand is either a shared scalar or two adjacent halfword loads.
    Value *LowOperands[2] = {Lo->getOperand(0), Lo->getOperand(1)};
    Value *HighOperands[2] = {Hi->getOperand(0), Hi->getOperand(1)};
    // InstCombine may place the shared operand on opposite sides of the two
    // adds. Subtraction is ordered and must never take this path.
    if (Lo->getOpcode() == Instruction::Add &&
        (LowOperands[0] == HighOperands[1] ||
         LowOperands[1] == HighOperands[0]))
      std::swap(HighOperands[0], HighOperands[1]);
    LoadInst *FirstLoad[2] = {nullptr, nullptr};
    for (unsigned Op = 0; Op != 2; ++Op) {
      Value *A = LowOperands[Op], *B = HighOperands[Op];
      if (A == B)
        continue;
      auto *LA = dyn_cast<LoadInst>(A);
      auto *LB = dyn_cast<LoadInst>(B);
      int64_t AOffset = 0, BOffset = 0;
      if (!LA || !LB ||
          GetPointerBaseWithConstantOffset(LA->getPointerOperand(), AOffset, DL) !=
              GetPointerBaseWithConstantOffset(LB->getPointerOperand(), BOffset, DL) ||
          BOffset != AOffset + 2) {
        Valid = false;
        break;
      }
      FirstLoad[Op] = LA;
    }
    if (!Valid)
      continue;
    IRBuilder<> B(Stores[1]);
    auto *Ty = FixedVectorType::get(B.getInt16Ty(), 2);
    Value *Operands[2];
    for (unsigned Op = 0; Op != 2; ++Op) {
      auto *L = FirstLoad[Op];
      Operands[Op] = L ? B.CreateAlignedLoad(Ty, L->getPointerOperand(), L->getAlign())
                       : B.CreateVectorSplat(2, LowOperands[Op]);
    }
    Value *Result = B.CreateBinOp(
        static_cast<Instruction::BinaryOps>(Lo->getOpcode()), Operands[0], Operands[1]);
    auto *PackedStore = B.CreateAlignedStore(
        Result, Stores[0]->getPointerOperand(), Stores[0]->getAlign());
    PackedStore->setDebugLoc(Stores[0]->getDebugLoc());
    Stores[0]->eraseFromParent();
    Stores[1]->eraseFromParent();
    Changed = true;
  }
  return Changed;
}

} // namespace llvm
