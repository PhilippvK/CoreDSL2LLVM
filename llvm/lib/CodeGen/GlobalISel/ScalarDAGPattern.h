//===-- ScalarDAGPattern.h --------------------------------------*- C++ -*-===//
// Build a temporary scalar SelectionDAG so generated rules can also match
// combines that run after PatternGen's GlobalISel extraction point. Unsupported
// nodes leave the original rule intact. Input registers are distinct typed
// virtual registers; no target instruction is selected here.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
#ifndef LLVM_CODEGEN_GLOBALISEL_SCALARDAGPATTERN_H
#define LLVM_CODEGEN_GLOBALISEL_SCALARDAGPATTERN_H
#include "ScalarPatternCanonicalization.h"
#include "llvm/Analysis/OptimizationRemarkEmitter.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/CodeGen/FunctionLoweringInfo.h"
#include "llvm/CodeGen/MachineModuleInfo.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/CodeGen/TargetLowering.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/Transforms/InstCombine/InstCombine.h"
#include "llvm/Transforms/Scalar.h"
#include <map>
#include <optional>
namespace llvm {
namespace patterngen {
inline std::optional<ScalarPattern>
combineScalarDAGPattern(const ScalarPattern &Root, MachineFunction &MF,
                        bool UseRegisterIR = false) {
  using P = ScalarPattern;
  if (MF.getDataLayout().isBigEndian() || MF.empty())
    return std::nullopt;
  MachineModuleInfo MMI(&MF.getTarget());
  OptimizationRemarkEmitter ORE(&MF.getFunction());
  SelectionDAG DAG(MF.getTarget(), CodeGenOptLevel::Aggressive);
  DAG.init(MF, ORE, nullptr, nullptr, nullptr, nullptr, nullptr, MMI, nullptr, /*HasDivergency=*/false);
  FunctionLoweringInfo FLI{};
  FLI.MF = &MF;
  FLI.MBB = &MF.front();
  DAG.setFunctionLoweringInfo(&FLI);
  SDLoc DL;
  const auto *RC =
      MF.getSubtarget().getTargetLowering()->getRegClassFor(MVT::i32);
  std::map<std::string, SDValue> Inputs;
  std::map<Register, std::string> Names;
  const std::map<std::string, unsigned> Ops = {
      {"and", ISD::AND}, {"or", ISD::OR},   {"xor", ISD::XOR},
      {"add", ISD::ADD}, {"sub", ISD::SUB}, {"mul", ISD::MUL},
      {"shl", ISD::SHL}, {"srl", ISD::SRL}, {"sra", ISD::SRA},
      {"smin", ISD::SMIN}, {"smax", ISD::SMAX},
      {"umin", ISD::UMIN}, {"umax", ISD::UMAX}};
  const std::map<std::string, ISD::CondCode> Codes = {
      {"SETEQ", ISD::SETEQ},   {"SETNE", ISD::SETNE},   {"SETLT", ISD::SETLT},
      {"SETLE", ISD::SETLE},   {"SETGT", ISD::SETGT},   {"SETGE", ISD::SETGE},
      {"SETULT", ISD::SETULT}, {"SETULE", ISD::SETULE}, {"SETUGT", ISD::SETUGT},
      {"SETUGE", ISD::SETUGE}};
  std::function<SDValue(const P &)> Build = [&](const P &N) -> SDValue {
    if (N.IsConstant)
      return DAG.getConstant(N.Value, DL, MVT::i32);
    if (N.IsInput) {
      auto It = Inputs.find(N.Op);
      if (It != Inputs.end())
        return It->second;
      auto Reg = MF.getRegInfo().createVirtualRegister(RC);
      Names[Reg] = N.Op;
      return Inputs[N.Op] =
                 DAG.getCopyFromReg(DAG.getEntryNode(), DL, Reg, MVT::i32);
    }
    if (N.isOp("setcc", 3)) {
      auto A = Build(N.Args[0]), B = Build(N.Args[1]);
      auto It = Codes.find(N.Args[2].Op);
      if (!A || !B || It == Codes.end())
        return {};
      return DAG.getSetCC(DL, MVT::i32, A, B, It->second);
    }
    SmallVector<SDValue, 3> A;
    for (const auto &Arg : N.Args) {
      auto V = Build(Arg);
      if (!V)
        return {};
      A.push_back(V);
    }
    if (N.isOp("select", 3))
      return DAG.getNode(ISD::SELECT, DL, MVT::i32, A);
    auto It = Ops.find(N.Op);
    if (It == Ops.end() || A.size() != 2)
      return {};
    return DAG.getNode(It->second, DL, MVT::i32, A);
  };
  auto SupportedType = [](Type *T) {
    if (auto *V = dyn_cast<FixedVectorType>(T))
      return V->getNumElements() <= 4 && V->getElementType()->isIntegerTy() &&
             V->getElementType()->getIntegerBitWidth() <= 32;
    return T->isIntegerTy() && T->getIntegerBitWidth() <= 32;
  };
  std::unique_ptr<Module> RegisterModule;
  Function *RegisterFunction = nullptr;
  std::vector<std::string> ArgumentNames;
  if (UseRegisterIR) {
    if (MF.getFunction().size() != 1)
      return std::nullopt;
    StoreInst *Output = nullptr;
    for (auto &I : MF.getFunction().getEntryBlock()) {
      if (auto *Call = dyn_cast<CallBase>(&I)) {
        auto *Intrinsic = dyn_cast<IntrinsicInst>(Call);
        if (!Intrinsic || (Call->getType()->isVoidTy() &&
                           Intrinsic->getIntrinsicID() !=
                               Intrinsic::experimental_noalias_scope_decl &&
                           !isa<DbgInfoIntrinsic>(Intrinsic)))
          return std::nullopt;
      }
      if (auto *Store = dyn_cast<StoreInst>(&I)) {
        if (Output || Store->isVolatile() || Store->isAtomic() ||
            !isa<Argument>(Store->getPointerOperand()) ||
            !SupportedType(Store->getValueOperand()->getType()) ||
            Store->getValueOperand()->getType()->getPrimitiveSizeInBits() != 32)
          return std::nullopt;
        Output = Store;
      }
    }
    if (!Output)
      return std::nullopt;
    auto &Context = MF.getFunction().getContext();
    RegisterModule = std::make_unique<Module>("register-expression", Context);
    RegisterModule->setDataLayout(MF.getDataLayout());
    auto *I32 = Type::getInt32Ty(Context);
    std::vector<Type *> Types(MF.getFunction().arg_size(), I32);
    RegisterFunction = Function::Create(FunctionType::get(I32, Types, false),
                                        GlobalValue::ExternalLinkage,
                                        "expression", *RegisterModule);
    IRBuilder<> B(BasicBlock::Create(Context, "entry", RegisterFunction));
    std::map<Value *, Value *> Values;
    for (auto &A : MF.getFunction().args())
      ArgumentNames.push_back("GPR:$" + A.getName().str());
    std::function<Value *(Value *)> Clone = [&](Value *V) -> Value * {
      if (isa<Constant>(V) && SupportedType(V->getType()))
        return V;
      auto It = Values.find(V);
      if (It != Values.end())
        return It->second;
      if (auto *Load = dyn_cast<LoadInst>(V)) {
        if (Load->isVolatile() || Load->isAtomic() ||
            !SupportedType(Load->getType()))
          return nullptr;
        int64_t Offset = 0;
        const auto *Arg = dyn_cast<Argument>(GetPointerBaseWithConstantOffset(
            Load->getPointerOperand(), Offset, MF.getDataLayout()));
        unsigned Width = Load->getType()->getPrimitiveSizeInBits();
        if (!Arg || Arg->getParent() != &MF.getFunction() || Offset < 0 ||
            Offset > 4 || Offset * 8 + Width > 32)
          return nullptr;
        Value *X = RegisterFunction->getArg(Arg->getArgNo());
        if (Offset)
          X = B.CreateLShr(X, B.getInt32(Offset * 8));
        if (Width != 32)
          X = B.CreateTrunc(X, IntegerType::get(Context, Width));
        if (Load->getType()->isVectorTy())
          X = B.CreateBitCast(X, Load->getType());
        return Values[V] = X;
      }
      auto *I = dyn_cast<Instruction>(V);
      if (!I || !SupportedType(I->getType()))
        return nullptr;
      switch (I->getOpcode()) {
      case Instruction::And:
      case Instruction::Or:
      case Instruction::Xor:
      case Instruction::Add:
      case Instruction::Sub:
      case Instruction::Mul:
      case Instruction::Shl:
      case Instruction::LShr:
      case Instruction::AShr:
      case Instruction::ICmp:
      case Instruction::Select:
      case Instruction::ZExt:
      case Instruction::SExt:
      case Instruction::Trunc:
      case Instruction::BitCast:
        break;
      case Instruction::Call:
        if (!isa<IntrinsicInst>(I))
          return nullptr;
        break;
      default:
        return nullptr;
      }
      SmallVector<Value *, 3> Args;
      for (auto &O : I->operands()) {
        if (isa<Function>(O))
          continue;
        auto *A = Clone(O);
        if (!A)
          return nullptr;
        Args.push_back(A);
      }
      if (auto *Call = dyn_cast<IntrinsicInst>(I)) {
        auto Callee = RegisterModule->getOrInsertFunction(
            Call->getCalledFunction()->getName(), Call->getFunctionType());
        return Values[V] = B.CreateCall(Callee, Args);
      }
      auto *Copy = I->clone();
      for (unsigned J = 0; J < Args.size(); ++J)
        Copy->setOperand(J, Args[J]);
      B.Insert(Copy);
      return Values[V] = Copy;
    };
    auto *Result = Clone(Output->getValueOperand());
    if (!Result)
      return std::nullopt;
    B.CreateRet(B.CreateBitCast(Result, I32));
    legacy::FunctionPassManager PM(RegisterModule.get());
    PM.add(createInstructionCombiningPass());
    PM.add(createEarlyCSEPass());
    PM.add(createInstructionCombiningPass());
    PM.doInitialization();
    PM.run(*RegisterFunction);
    PM.doFinalization();
  }
  std::map<Value *, SDValue> IRValues;
  std::function<SDValue(Value *)> BuildIR = [&](Value *V) -> SDValue {
    if (!SupportedType(V->getType()))
      return {};
    auto It = IRValues.find(V);
    if (It != IRValues.end())
      return It->second;
    auto VT = EVT::getEVT(V->getType());
    if (auto *C = dyn_cast<ConstantInt>(V))
      return DAG.getConstant(C->getZExtValue(), DL, VT);
    if (auto *C = dyn_cast<Constant>(V)) {
      if (!VT.isVector())
        return {};
      SmallVector<SDValue, 4> Elements;
      for (unsigned I = 0; I < VT.getVectorNumElements(); ++I) {
        auto *Element = C->getAggregateElement(I);
        if (!Element || !isa<ConstantInt>(Element))
          return {};
        Elements.push_back(DAG.getConstant(cast<ConstantInt>(Element)->getValue(),
                                          DL, VT.getVectorElementType()));
      }
      return DAG.getBuildVector(VT, DL, Elements);
    }
    if (auto *Load = dyn_cast<LoadInst>(V)) {
      int64_t Offset = 0;
      const Value *Base = GetPointerBaseWithConstantOffset(
          Load->getPointerOperand(), Offset, MF.getDataLayout());
      const auto *Arg = dyn_cast<Argument>(Base);
      if (!Arg || Arg->getParent() != &MF.getFunction() || Offset < 0 ||
          Offset > 4 || Offset * 8 + VT.getSizeInBits() > 32)
        return {};
      auto X = Build(P::input("GPR:$" + Arg->getName().str()));
      if (Offset)
        X = DAG.getNode(ISD::SRL, DL, MVT::i32, X,
                        DAG.getConstant(Offset * 8, DL, MVT::i32));
      if (VT != MVT::i32)
        X = DAG.getNode(ISD::TRUNCATE, DL, VT, X);
      return IRValues[V] = X;
    }
    if (auto *Arg = dyn_cast<Argument>(V))
      return Build(P::input(ArgumentNames[Arg->getArgNo()]));
    auto *I = dyn_cast<Instruction>(V);
    if (!I)
      return {};
    SmallVector<SDValue, 3> Args;
    for (auto &O : I->operands()) {
      if (isa<Function>(O))
        continue;
      auto A = BuildIR(O);
      if (!A)
        return {};
      Args.push_back(A);
    }
    unsigned Opcode = 0;
    if (auto *C = dyn_cast<ICmpInst>(I)) {
      ISD::CondCode Code = ISD::SETCC_INVALID;
      switch (C->getPredicate()) {
#define CC(IR, DAGCC)                                                          \
  case CmpInst::ICMP_##IR:                                                     \
    Code = ISD::SET##DAGCC;                                                    \
    break;
        CC(EQ, EQ)
        CC(NE, NE)
        CC(SLT, LT)
        CC(SLE, LE) CC(SGT, GT) CC(SGE, GE) CC(ULT, ULT) CC(ULE, ULE)
            CC(UGT, UGT) CC(UGE, UGE)
#undef CC
                default : return {};
      }
      return IRValues[V] = DAG.getSetCC(DL, VT, Args[0], Args[1], Code);
    }
    if (auto *Call = dyn_cast<IntrinsicInst>(I)) {
      switch (Call->getIntrinsicID()) {
      case Intrinsic::smin:
        Opcode = ISD::SMIN;
        break;
      case Intrinsic::smax:
        Opcode = ISD::SMAX;
        break;
      case Intrinsic::umin:
        Opcode = ISD::UMIN;
        break;
      case Intrinsic::umax:
        Opcode = ISD::UMAX;
        break;
      case Intrinsic::abs:
        Opcode = ISD::ABS;
        Args.resize(1);
        break;
      case Intrinsic::bswap:
        Opcode = ISD::BSWAP;
        break;
      case Intrinsic::fshl:
        Opcode = ISD::FSHL;
        break;
      case Intrinsic::fshr:
        Opcode = ISD::FSHR;
        break;
      default:
        return {};
      }
    } else
      switch (I->getOpcode()) {
#define OP(IR, DAGOP)                                                          \
  case Instruction::IR:                                                        \
    Opcode = ISD::DAGOP;                                                       \
    break;
        OP(And, AND)
        OP(Or, OR)
        OP(Xor, XOR)
        OP(Add, ADD) OP(Sub, SUB) OP(Mul, MUL) OP(Shl, SHL) OP(LShr, SRL)
            OP(AShr, SRA) OP(Select, SELECT) OP(ZExt, ZERO_EXTEND)
                OP(SExt, SIGN_EXTEND) OP(Trunc, TRUNCATE) OP(BitCast, BITCAST)
#undef OP
                    default : return {};
      }
    return IRValues[V] = DAG.getNode(Opcode, DL, VT, Args);
  };
  SDValue Value;
  if (UseRegisterIR) {
    Value = BuildIR(
        cast<ReturnInst>(RegisterFunction->getEntryBlock().getTerminator())
            ->getReturnValue());
  } else
    Value = Build(Root);
  if (!Value)
    return std::nullopt;
  auto Out = MF.getRegInfo().createVirtualRegister(RC);
  DAG.setRoot(DAG.getCopyToReg(DAG.getEntryNode(), DL, Out, Value));
  DAG.Combine(BeforeLegalizeTypes, nullptr, CodeGenOptLevel::Aggressive);
  DAG.LegalizeTypes();
  DAG.Combine(AfterLegalizeTypes, nullptr, CodeGenOptLevel::Aggressive);
  if (DAG.LegalizeVectors()) {
    DAG.LegalizeTypes();
    DAG.Combine(AfterLegalizeVectorOps, nullptr, CodeGenOptLevel::Aggressive);
  }
  DAG.Legalize();
  DAG.Combine(AfterLegalizeDAG, nullptr, CodeGenOptLevel::Aggressive);
  std::function<std::optional<P>(SDValue)> Read =
      [&](SDValue V) -> std::optional<P> {
    if (auto *C = dyn_cast<ConstantSDNode>(V)) {
      if (V.getValueType() == MVT::i32)
        return P::constant(C->getZExtValue());
      return P::leaf("(" + V.getValueType().getEVTString() + " " +
                     std::to_string(C->getSExtValue()) + ")");
    }
    auto *N = V.getNode();
    unsigned Opcode = N->getOpcode();
    if (Opcode == ISD::CopyFromReg) {
      auto R = cast<RegisterSDNode>(N->getOperand(1))->getReg();
      auto It = Names.find(R);
      if (It == Names.end())
        return std::nullopt;
      return P::input(It->second);
    }
    if (Opcode == ISD::CONDCODE) {
      auto CC = cast<CondCodeSDNode>(N)->get();
      for (auto &E : Codes)
        if (E.second == CC)
          return P::leaf(E.first);
      return std::nullopt;
    }
    std::string Name;
    for (auto &E : Ops)
      if (E.second == Opcode)
        Name = E.first;
    if (Opcode == ISD::BITCAST)
      Name = "bitconvert";
    if (Opcode == ISD::BUILD_VECTOR)
      Name = "build_vector";
    if (Opcode == ISD::ABS)
      Name = "abs";
    // ScalarPattern explicitly types SETCC operands as i32. Vector
    // comparisons need a separate typed representation; fail closed here.
    if (Opcode == ISD::SETCC && V.getValueType().isVector())
      return std::nullopt;
    if (Opcode == ISD::SETCC)
      Name = "setcc";
    if (Opcode == ISD::SELECT)
      Name = "select";
    if (N->getOperationName(&DAG) == "RISCVISD::SELECT_CC")
      Name = "riscv_selectcc";
    if (Name.empty())
      return std::nullopt;
    std::vector<P> A;
    for (const auto &Op : N->ops()) {
      auto Child = Read(Op);
      if (!Child)
        return std::nullopt;
      A.push_back(std::move(*Child));
    }
    auto Result = P::operation(Name, std::move(A));
    if (V.getValueType().isVector())
      return P::operation(V.getValueType().getEVTString(), {Result});
    return Result;
  };
  if (DAG.getRoot().getOpcode() != ISD::CopyToReg)
    return std::nullopt;
  return Read(DAG.getRoot().getOperand(2));
}
} // namespace patterngen
} // namespace llvm
#endif
