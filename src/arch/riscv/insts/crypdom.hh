/*
 * CrypDom ISA Extension (xcrypdom0p1) Static & Macro/Micro Instructions
 */
#ifndef __ARCH_RISCV_INSTS_CRYPDOM_HH__
#define __ARCH_RISCV_INSTS_CRYPDOM_HH__

#include <cstdint>
#include <string>

#include "arch/riscv/crypdom.hh"
#include "arch/riscv/insts/static_inst.hh"
#include "arch/riscv/regs/int.hh"
#include "mem/request.hh"

namespace gem5
{
namespace RiscvISA
{

class CrypDomLoadInst : public RiscvStaticInst
{
  private:
    RegId _srcRegIdx[2];
    RegId _destRegIdx[2];
    int64_t _off;
    uint8_t _fid;
    bool _isCap;
    Request::Flags _memAccessFlags;

  public:
    CrypDomLoadInst(const char *mnem, ExtMachInst machInst, bool is_cap);

    bool isCrypDomLoad() const override { return true; }
    void getCrypDomLoadTweak(ExecContext *xc,
                             CrypDomTweakTag &tag) const override;
    void getCrypDomLoadTweakTC(ThreadContext *tc,
                               CrypDomTweakTag &tag) const override;
    Fault makeCrypDomStlfFault(ExecContext *xc, Addr tval) const override;
    Fault makeCrypDomStlfFaultTC(ThreadContext *tc, Addr tval) const override;

    Fault execute(ExecContext *xc, trace::InstRecord *traceData) const override;
    Fault initiateAcc(ExecContext *xc,
                      trace::InstRecord *traceData) const override;
    Fault completeAcc(PacketPtr pkt, ExecContext *xc,
                      trace::InstRecord *traceData) const override;
    std::string generateDisassembly(
        Addr pc, const loader::SymbolTable *symtab) const override;
};

class CrypDomStoreInst : public RiscvStaticInst
{
  private:
    RegId _srcRegIdx[4];
    int64_t _off;
    uint8_t _fid;
    bool _isCap;
    Request::Flags _memAccessFlags;

  public:
    CrypDomStoreInst(const char *mnem, ExtMachInst machInst, bool is_cap);

    bool isCrypDomStore() const override { return true; }
    void getCrypDomStoreTweak(ExecContext *xc,
                              CrypDomTweakTag &tag) const override;
    void getCrypDomStoreTweakTC(ThreadContext *tc,
                                CrypDomTweakTag &tag) const override;

    Fault execute(ExecContext *xc, trace::InstRecord *traceData) const override;
    Fault initiateAcc(ExecContext *xc,
                      trace::InstRecord *traceData) const override;
    Fault completeAcc(PacketPtr pkt, ExecContext *xc,
                      trace::InstRecord *traceData) const override;
    std::string generateDisassembly(
        Addr pc, const loader::SymbolTable *symtab) const override;
};

class CrypDomSetOidInst : public RiscvStaticInst
{
  private:
    RegId _srcRegIdx[1];
    RegId _destRegIdx[2];

  public:
    CrypDomSetOidInst(ExtMachInst machInst);

    Fault execute(ExecContext *xc, trace::InstRecord *traceData) const override;
    std::string generateDisassembly(
        Addr pc, const loader::SymbolTable *symtab) const override;
};

class CrypDomRstOidInst : public RiscvStaticInst
{
  private:
    RegId _srcRegIdx[1];
    RegId _destRegIdx[2];

  public:
    CrypDomRstOidInst(ExtMachInst machInst);

    Fault execute(ExecContext *xc, trace::InstRecord *traceData) const override;
    std::string generateDisassembly(
        Addr pc, const loader::SymbolTable *symtab) const override;
};

class CrypDomSwitchsInst : public RiscvStaticInst
{
  private:
    RegId _srcRegIdx[2];
    RegId _destRegIdx[1];

  public:
    CrypDomSwitchsInst(ExtMachInst machInst);

    bool isCrypDomSwitchs() const override { return true; }

    Fault execute(ExecContext *xc, trace::InstRecord *traceData) const override;
    std::unique_ptr<PCStateBase> branchTarget(ThreadContext *tc) const override;
    std::string generateDisassembly(
        Addr pc, const loader::SymbolTable *symtab) const override;
};

class CrypDomDebugInst : public RiscvStaticInst
{
  private:
    RegId _srcRegIdx[2];
    RegId _destRegIdx[1];
    int64_t _imm;

  public:
    CrypDomDebugInst(ExtMachInst machInst);

    Fault execute(ExecContext *xc, trace::InstRecord *traceData) const override;
    std::string generateDisassembly(
        Addr pc, const loader::SymbolTable *symtab) const override;
};

// CSR-free, Ureg0-renamed CalleeSave & CalleeRestore macro-ops
class CrypDomCalleeSaveMacro : public RiscvMacroInst
{
  private:
    int64_t _off;
    uint32_t _seq;

  public:
    CrypDomCalleeSaveMacro(ExtMachInst machInst);

    std::string generateDisassembly(
        Addr pc, const loader::SymbolTable *symtab) const override;
};

class CrypDomCalleeRestoreMacro : public RiscvMacroInst
{
  private:
    int64_t _off;
    uint32_t _seq;

  public:
    CrypDomCalleeRestoreMacro(ExtMachInst machInst);

    std::string generateDisassembly(
        Addr pc, const loader::SymbolTable *symtab) const override;
};

} // namespace RiscvISA
} // namespace gem5

#endif // __ARCH_RISCV_INSTS_CRYPDOM_HH__
