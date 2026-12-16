#include "InstrInfo.hpp"
#include <algorithm>
#include <set>
#include <sstream>
#include <algorithm>

std::string EncodingToTablgen(CDSLInstr const& instr)
{
    std::stringstream s;

    uint8_t size = instr.size;
    std::string base = (size == 48 ? "RVInst48" : (size == 16 ? "RVInst16" : "RVInst"));
    std::string LLVMInstr = instr.llvm_instr;
    std::string InstNameO = LLVMInstr.empty() ? instr.name : LLVMInstr;

    s << "class RVInst_" << InstNameO << "<dag outs, dag ins>"
      << " : " << base << "<outs, ins, \"" << instr.mnemonic << "\", \"" << instr.argString << "\", [], InstFormatOther> {\n";

  if (instr.hasProperty(CDSLInstr::MAY_LOAD))
    s << "\tlet mayLoad = 1;\n";
  if (instr.hasProperty(CDSLInstr::MAY_STORE))
    s << "\tlet mayStore = 1;\n";
  if (instr.hasProperty(CDSLInstr::HAS_SIDE_EFFECTS))
    s << "\tlet hasSideEffects = 1;\n";

  for (auto const &f : instr.fields)
    if (f.type & (CDSLInstr::FieldType::NON_CONST)) {
      int len = f.len;
      s << "\tbits<" << len << "> " << f.ident << ";\n";
    }

    for (auto const& f : instr.frags)
    {
        s << "\tlet Inst{" << std::to_string(f.dstOffset + f.len - 1) << "-" << std::to_string(f.dstOffset) << "} = ";
        auto const& field = instr.fields[f.idx];

        if (field.type == CDSLInstr::FieldType::CONST)
            s << "0x" << std::hex << ((field.constV >> f.srcOffset) & ((1UL << f.len) - 1)) << std::dec;
        else
            s << field.ident << "{" << std::to_string(f.srcOffset + f.len - 1) << "-"
              << std::to_string(f.srcOffset) << "}";
        s << ";\n";
    }
    s << "}";
    return s.str();
}

void PrintInstrsAsTableGen(std::vector<CDSLInstr> const &instrs,
                           std::ostream &ostream) {
  std::set<std::string> emitted;
  for (auto const &instr : instrs) {
    std::string targetName =
        instr.llvm_instr.empty() ? instr.name : instr.llvm_instr;

    if (!emitted.insert(targetName).second)
      continue;
    ostream << EncodingToTablgen(instr) << '\n';
  }
}
