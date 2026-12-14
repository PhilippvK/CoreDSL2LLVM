include "llvm/Target/Target.td"
def TestInstrInfo : InstrInfo;
def TestTarget : Target { let InstructionSet = TestInstrInfo; }
def R : Register<"r">;
def GPR : RegisterClass<"TestTarget", [i32], 32, (add R)>;
def GPR32V4 : RegisterClass<"TestTarget", [v4i8], 32, (add R)>;
def GPR32V2 : RegisterClass<"TestTarget", [v2i16], 32, (add R)>;
def HasVendorXCoreVSimd : Predicate<"true">;
def IsRV32 : Predicate<"true">;
class RVInst_SEAL5_CV_AVGU_B<dag outs, dag ins> : Instruction {
 let Namespace = "TestTarget";
 let OutOperandList = outs;
 let InOperandList = ins;
}
class RVInst_SEAL5_CV_AND_SC_B<dag outs, dag ins> : Instruction {
 let Namespace = "TestTarget";
 let OutOperandList = outs;
 let InOperandList = ins;
}
include "packed-wrap-average-generated.td"
