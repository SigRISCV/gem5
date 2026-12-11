/*
 * CrypDom ISA Extension (xcrypdom0p1) Static & Macro/Micro Instruction Implementations
 */
#include "arch/riscv/insts/crypdom.hh"

#include <cinttypes>
#include <cstdio>
#include <sstream>

#include "arch/generic/memhelpers.hh"
#include "arch/riscv/faults.hh"
#include "arch/riscv/isa.hh"
#include "arch/riscv/mmu.hh"
#include "arch/riscv/regs/misc.hh"
#include "arch/riscv/utility.hh"
#include "base/bitfield.hh"
#include "cpu/exec_context.hh"
#include "mem/packet_access.hh"
#include "sim/sim_exit.hh"

namespace gem5
{
namespace RiscvISA
{

namespace
{

inline RegId
intRegOrInvalid(RegIndex idx)
{
    return (idx == 0) ? RegId() : intRegClass[idx];
}

inline RegId
ccRegOrInvalid(RegIndex idx)
{
    return (idx == 0) ? RegId() : ccRegClass[idx];
}

inline Fault
makeCrypDomFault(ExecContext *xc, ISA *isa, Addr tval, const char *reason)
{
    if (isa && isa->crypdomTraceFaults()) {
        std::fprintf(stderr,
                     "[CRYPDOM FAULT] pc=0x%" PRIx64 " priv=%d cdcsr=0x%" PRIx64
                     " tval=0x%" PRIx64 " reason=%s\n",
                     static_cast<uint64_t>(xc->pcState().instAddr()),
                     static_cast<int>(xc->tcBase()->readMiscRegNoEffect(MISCREG_PRV)),
                     static_cast<uint64_t>(xc->tcBase()->readMiscRegNoEffect(MISCREG_CDCSR)),
                     static_cast<uint64_t>(tval), reason);
    }
    return std::make_shared<CrypDomFault>(tval);
}

inline Fault
makeCrypDomFaultTC(ThreadContext *tc, Addr tval, const char *reason)
{
    auto *isa = static_cast<ISA *>(tc->getIsaPtr());
    if (isa && isa->crypdomTraceFaults()) {
        std::fprintf(stderr,
                     "[CRYPDOM FAULT] pc=0x%" PRIx64 " priv=%d cdcsr=0x%" PRIx64
                     " tval=0x%" PRIx64 " reason=%s\n",
                     static_cast<uint64_t>(tc->pcState().instAddr()),
                     static_cast<int>(tc->readMiscRegNoEffect(MISCREG_PRV)),
                     static_cast<uint64_t>(tc->readMiscRegNoEffect(MISCREG_CDCSR)),
                     static_cast<uint64_t>(tval), reason);
    }
    return std::make_shared<CrypDomFault>(tval);
}

inline CrypDomTweakTag
buildTweakTag(ThreadContext *tc, RegVal base_sr, uint8_t r, uint8_t fid)
{
    CrypDomTweakTag tag;
    tag.active = true;
    tag.r = r;
    tag.fid = fid;
    uint8_t prv = static_cast<uint8_t>(tc->readMiscRegNoEffect(MISCREG_PRV));
    tag.priv = prv;
    tag.oid = (prv == PRV_U)
                  ? static_cast<uint32_t>(base_sr & CRYPDOM_SR_OID_MASK)
                  : 0;
    return tag;
}

inline Fault
checkKeyAndOid(ExecContext *xc, ISA *isa, ExtMachInst machInst, RegVal base_sr,
               Addr ea, uint64_t &kh, uint64_t &kl, uint32_t &oid)
{
    if (!isa->enableCrypDom()) {
        return std::make_shared<IllegalInstFault>("CrypDom disabled", machInst);
    }
    if (xc->tcBase()->readMiscRegNoEffect(MISCREG_PRV) == PRV_U) {
        if (!xc->crypdomEffectiveEn()) {
            return makeCrypDomFault(xc, isa, ea,
                                    "field-domain access with CDCSR.EN==0");
        }
        uint32_t base_oid = static_cast<uint32_t>(base_sr & CRYPDOM_SR_OID_MASK);
        if ((base_sr & CRYPDOM_SR_VALID) == 0 || base_oid == 0) {
            return makeCrypDomFault(xc, isa, ea,
                                    "invalid base ShadowReg (V==0 or OID==0)");
        }
        oid = base_oid;
        kl = xc->tcBase()->readMiscRegNoEffect(MISCREG_SKEYL);
        kh = xc->tcBase()->readMiscRegNoEffect(MISCREG_SKEYH);
    } else {
        oid = 0;
        kl = xc->tcBase()->readMiscRegNoEffect(MISCREG_MKEYL);
        kh = xc->tcBase()->readMiscRegNoEffect(MISCREG_MKEYH);
    }
    return NoFault;
}

// ---- Micro-ops for CSR-free CalleeSaveMacro ----

class CdCsSaveRegMicro : public RiscvMicroInst
{
  private:
    RegId _srcRegIdx[4]; // Rs1, SrRs1, CsReg, SrCsReg
    int64_t _slotOff;
    int64_t _baseOff;
    int _regIdx;
    Request::Flags _memAccessFlags;

  public:
    CdCsSaveRegMicro(ExtMachInst machInst, int64_t base_off, int64_t slot_off,
                     int reg_idx)
        : RiscvMicroInst("cd_cs_save", machInst, MemWriteOp),
          _slotOff(slot_off), _baseOff(base_off), _regIdx(reg_idx),
          _memAccessFlags(MMU::DoubleWordAlign)
    {
        setRegIdxArrays(
            reinterpret_cast<RegIdArrayPtr>(
                &std::remove_pointer_t<decltype(this)>::_srcRegIdx),
            nullptr);
        setSrcRegIdx(0, intRegOrInvalid(machInst.rs1));
        setSrcRegIdx(1, intRegOrInvalid(_regIdx));
        setSrcRegIdx(2, ccRegOrInvalid(machInst.rs1));
        setSrcRegIdx(3, ccRegOrInvalid(_regIdx));
        _numSrcRegs = 4;
        _numDestRegs = 0;
        flags[IsStore] = true;
        
    }

    bool isCrypDomStore() const override { return true; }
    bool
    crypdomStoreNeedsEncryptTC(ThreadContext *tc) const override
    {
        return (tc->readMiscRegNoEffect(MISCREG_PRV) == PRV_U) &&
               ((tc->getReg(ccRegClass[_regIdx]) & CRYPDOM_SR_VALID) != 0);
    }
    void
    getCrypDomStoreTweak(ExecContext *xc, CrypDomTweakTag &tag) const override
    {
        bool is_u = (xc->tcBase()->readMiscRegNoEffect(MISCREG_PRV) == PRV_U);
        if (is_u && ((xc->getRegOperand(this, 3) & CRYPDOM_SR_VALID) != 0)) {
            tag = buildTweakTag(xc->tcBase(), xc->getRegOperand(this, 2),
                                1, CRYPDOM_FID_CS);
        } else {
            tag = CrypDomTweakTag{};
        }
    }
    void
    getCrypDomStoreTweakTC(ThreadContext *tc,
                           CrypDomTweakTag &tag) const override
    {
        bool is_u = (tc->readMiscRegNoEffect(MISCREG_PRV) == PRV_U);
        if (is_u && ((tc->getReg(ccRegClass[_regIdx]) & CRYPDOM_SR_VALID) != 0)) {
            RegVal base_sr =
                (machInst.rs1 == 0) ? 0 : tc->getReg(ccRegClass[machInst.rs1]);
            tag = buildTweakTag(tc, base_sr, 1, CRYPDOM_FID_CS);
        } else {
            tag = CrypDomTweakTag{};
        }
    }

    Fault
    prepareStore(ExecContext *xc, Addr &ea, uint64_t &ct) const
    {
        auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
        Addr base = xc->getRegOperand(this, 0);
        RegVal val = xc->getRegOperand(this, 1);
        RegVal base_sr = xc->getRegOperand(this, 2);
        RegVal val_sr = xc->getRegOperand(this, 3);
        Addr ea0 = base + _baseOff;
        if ((ea0 & 7) != 0)
            return std::make_shared<AddressFault>(ea0, STORE_ADDR_MISALIGNED);
        ea = base + _slotOff;
        uint64_t kh = 0, kl = 0;
        uint32_t base_oid = 0;
        Fault f = checkKeyAndOid(xc, isa, machInst, base_sr, ea0, kh, kl,
                                 base_oid);
        if (f != NoFault)
            return f;
        bool is_u = (xc->tcBase()->readMiscRegNoEffect(MISCREG_PRV) == PRV_U);
        uint8_t v = (is_u && (val_sr & CRYPDOM_SR_VALID)) ? 1 : 0;
        uint64_t plain = 0;
        if (v) {
            uint32_t oid = static_cast<uint32_t>(val_sr & CRYPDOM_SR_OID_MASK);
            if (oid == 0) {
                return makeCrypDomFault(xc, isa, ea0,
                                        "calleesave V==1 with OID==0");
            }
            plain = (static_cast<uint64_t>(oid) << CRYPDOM_VA_BITS) |
                    (val & CRYPDOM_VA_MASK);
        } else {
            plain = val;
        }
        ct = v ? isa->crypdomEnc(plain, 1, base_oid, CRYPDOM_FID_CS, ea, kh, kl)
               : plain;
        return NoFault;
    }

    Fault
    execute(ExecContext *xc, trace::InstRecord *traceData) const override
    {
        Addr ea = 0;
        uint64_t ct = 0;
        Fault f = prepareStore(xc, ea, ct);
        if (f != NoFault)
            return f;
        return writeMemAtomicLE(xc, traceData, ct, ea, _memAccessFlags, nullptr);
    }

    Fault
    initiateAcc(ExecContext *xc, trace::InstRecord *traceData) const override
    {
        Addr ea = 0;
        uint64_t ct = 0;
        Fault f = prepareStore(xc, ea, ct);
        if (f != NoFault)
            return f;
        return writeMemTimingLE(xc, traceData, ct, ea, _memAccessFlags, nullptr);
    }

    Fault
    completeAcc(PacketPtr pkt, ExecContext *xc,
                trace::InstRecord *traceData) const override
    {
        return NoFault;
    }

    std::string
    generateDisassembly(Addr pc, const loader::SymbolTable *symtab) const override
    {
        return csprintf("cd_cs_save %s, %lld(%s)",
                        registerName(intRegClass[_regIdx]),
                        static_cast<long long>(_slotOff),
                        registerName(intRegClass[machInst.rs1]));
    }
};

class CdVmapStoreMicro : public RiscvMicroInst
{
  private:
    RegId _srcRegIdx[15]; // Rs1, SrRs1, SrCsReg[0..n-1]
    int64_t _baseOff;
    unsigned _nRegs;
    Request::Flags _memAccessFlags;

  public:
    CdVmapStoreMicro(ExtMachInst machInst, int64_t base_off, bool has_ra,
                     unsigned n_regs)
        : RiscvMicroInst("cd_vmap_store", machInst, MemWriteOp),
          _baseOff(base_off), _nRegs(n_regs),
          _memAccessFlags(MMU::DoubleWordAlign)
    {
        setRegIdxArrays(
            reinterpret_cast<RegIdArrayPtr>(
                &std::remove_pointer_t<decltype(this)>::_srcRegIdx),
            nullptr);
        setSrcRegIdx(0, intRegOrInvalid(machInst.rs1));
        setSrcRegIdx(1, ccRegOrInvalid(machInst.rs1));
        for (unsigned k = 0; k < _nRegs; ++k) {
            int r_idx = cdCalleeRegIndex(k, has_ra);
            setSrcRegIdx(2 + k, ccRegOrInvalid(r_idx));
        }
        _numSrcRegs = 2 + _nRegs;
        _numDestRegs = 0;
        flags[IsStore] = true;
    }

    bool isCrypDomStore() const override { return true; }
    bool isCrypDomVmapStore() const override { return true; }
    bool crypdomStoreNeedsEncryptTC(ThreadContext *tc) const override
    {
        return false;
    }
    void
    getCrypDomStoreTweak(ExecContext *xc, CrypDomTweakTag &tag) const override
    {
        tag = buildTweakTag(xc->tcBase(), xc->getRegOperand(this, 1),
                            0, CRYPDOM_FID_CS);
    }
    void
    getCrypDomStoreTweakTC(ThreadContext *tc,
                           CrypDomTweakTag &tag) const override
    {
        RegVal base_sr =
            (machInst.rs1 == 0) ? 0 : tc->getReg(ccRegClass[machInst.rs1]);
        tag = buildTweakTag(tc, base_sr, 0, CRYPDOM_FID_CS);
    }

    Fault
    prepareStore(ExecContext *xc, Addr &ea0, uint64_t &ct) const
    {
        auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
        Addr base = xc->getRegOperand(this, 0);
        RegVal base_sr = xc->getRegOperand(this, 1);
        ea0 = base + _baseOff;
        if ((ea0 & 7) != 0)
            return std::make_shared<AddressFault>(ea0, STORE_ADDR_MISALIGNED);
        uint64_t kh = 0, kl = 0;
        uint32_t base_oid = 0;
        Fault f = checkKeyAndOid(xc, isa, machInst, base_sr, ea0, kh, kl,
                                 base_oid);
        if (f != NoFault)
            return f;
        bool is_u = (xc->tcBase()->readMiscRegNoEffect(MISCREG_PRV) == PRV_U);
        uint64_t vmap = 0;
        for (unsigned k = 0; k < _nRegs; ++k) {
            RegVal sr = xc->getRegOperand(this, 2 + k);
            if (is_u && (sr & CRYPDOM_SR_VALID)) {
                if ((sr & CRYPDOM_SR_OID_MASK) == 0) {
                    return makeCrypDomFault(xc, isa, ea0,
                                            "calleesave V==1 with OID==0");
                }
                vmap |= (1ULL << k);
            }
        }
        ct = isa->crypdomEnc(vmap, 0, base_oid, CRYPDOM_FID_CS, ea0, kh, kl);
        return NoFault;
    }

    Fault
    execute(ExecContext *xc, trace::InstRecord *traceData) const override
    {
        Addr ea0 = 0;
        uint64_t ct = 0;
        Fault f = prepareStore(xc, ea0, ct);
        if (f != NoFault)
            return f;
        return writeMemAtomicLE(xc, traceData, ct, ea0, _memAccessFlags, nullptr);
    }

    Fault
    initiateAcc(ExecContext *xc, trace::InstRecord *traceData) const override
    {
        Addr ea0 = 0;
        uint64_t ct = 0;
        Fault f = prepareStore(xc, ea0, ct);
        if (f != NoFault)
            return f;
        return writeMemTimingLE(xc, traceData, ct, ea0, _memAccessFlags, nullptr);
    }

    Fault
    completeAcc(PacketPtr pkt, ExecContext *xc,
                trace::InstRecord *traceData) const override
    {
        return NoFault;
    }

    std::string
    generateDisassembly(Addr pc, const loader::SymbolTable *symtab) const override
    {
        return csprintf("cd_vmap_store ureg0, %lld(%s)",
                        static_cast<long long>(_baseOff),
                        registerName(intRegClass[machInst.rs1]));
    }
};

// ---- Micro-ops for CSR-free CalleeRestoreMacro ----

class CdVmapLoadMicro : public RiscvMicroInst
{
  private:
    RegId _srcRegIdx[2]; // Rs1, SrRs1
    RegId _destRegIdx[1]; // Ureg0
    int64_t _baseOff;
    unsigned _nRegs;
    Request::Flags _memAccessFlags;

  public:
    CdVmapLoadMicro(ExtMachInst machInst, int64_t base_off, unsigned n_regs)
        : RiscvMicroInst("cd_vmap_load", machInst, MemReadOp),
          _baseOff(base_off), _nRegs(n_regs),
          _memAccessFlags(MMU::DoubleWordAlign)
    {
        setRegIdxArrays(
            reinterpret_cast<RegIdArrayPtr>(
                &std::remove_pointer_t<decltype(this)>::_srcRegIdx),
            reinterpret_cast<RegIdArrayPtr>(
                &std::remove_pointer_t<decltype(this)>::_destRegIdx));
        setSrcRegIdx(0, intRegOrInvalid(machInst.rs1));
        setSrcRegIdx(1, ccRegOrInvalid(machInst.rs1));
        _numSrcRegs = 2;
        setDestRegIdx(0, int_reg::Ureg0);
        _numDestRegs = 1;
        _numTypedDestRegs[IntRegClass] = 1;
        flags[IsLoad] = true;
        
    }

    bool isCrypDomLoad() const override { return true; }
    bool isCrypDomVmapLoad() const override { return true; }
    bool crypdomLoadNeedsDecrypt(ExecContext *xc) const override
    {
        return false;
    }
    bool crypdomLoadNeedsDecryptTC(ThreadContext *tc) const override
    {
        return false;
    }
    void
    getCrypDomLoadTweak(ExecContext *xc, CrypDomTweakTag &tag) const override
    {
        tag = buildTweakTag(xc->tcBase(), xc->getRegOperand(this, 1),
                            0, CRYPDOM_FID_CS);
    }
    void
    getCrypDomLoadTweakTC(ThreadContext *tc,
                          CrypDomTweakTag &tag) const override
    {
        RegVal base_sr =
            (machInst.rs1 == 0) ? 0 : tc->getReg(ccRegClass[machInst.rs1]);
        tag = buildTweakTag(tc, base_sr, 0, CRYPDOM_FID_CS);
    }
    Fault
    makeCrypDomStlfFault(ExecContext *xc, Addr tval) const override
    {
        auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
        return makeCrypDomFault(xc, isa, tval, "STLF tweak mismatch");
    }
    Fault
    makeCrypDomStlfFaultTC(ThreadContext *tc, Addr tval) const override
    {
        return makeCrypDomFaultTC(tc, tval, "STLF tweak mismatch");
    }

    Fault
    checkAndAddr(ExecContext *xc, Addr &ea0, uint64_t &kh, uint64_t &kl,
                 uint32_t &base_oid) const
    {
        auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
        Addr base = xc->getRegOperand(this, 0);
        RegVal base_sr = xc->getRegOperand(this, 1);
        ea0 = base + _baseOff;
        if ((ea0 & 7) != 0)
            return std::make_shared<AddressFault>(ea0, LOAD_ADDR_MISALIGNED);
        return checkKeyAndOid(xc, isa, machInst, base_sr, ea0, kh, kl,
                              base_oid);
    }

    Fault
    finishVmap(ExecContext *xc, Addr ea0, uint64_t ct, uint64_t kh, uint64_t kl,
               uint32_t base_oid) const
    {
        auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
        uint64_t vmap =
            isa->crypdomDec(ct, 0, base_oid, CRYPDOM_FID_CS, ea0, kh, kl);
        if ((vmap >> _nRegs) != 0) {
            return makeCrypDomFault(xc, isa, ea0,
                                    "calleerestore tampered V-bitmap");
        }
        xc->setRegOperand(this, 0, vmap);
        return NoFault;
    }

    Fault
    execute(ExecContext *xc, trace::InstRecord *traceData) const override
    {
        Addr ea0 = 0;
        uint64_t kh = 0, kl = 0;
        uint32_t base_oid = 0;
        Fault f = checkAndAddr(xc, ea0, kh, kl, base_oid);
        if (f != NoFault)
            return f;
        uint64_t ct = 0;
        f = readMemAtomicLE(xc, traceData, ea0, ct, _memAccessFlags);
        if (f != NoFault)
            return f;
        return finishVmap(xc, ea0, ct, kh, kl, base_oid);
    }

    Fault
    initiateAcc(ExecContext *xc, trace::InstRecord *traceData) const override
    {
        Addr ea0 = 0;
        uint64_t kh = 0, kl = 0;
        uint32_t base_oid = 0;
        Fault f = checkAndAddr(xc, ea0, kh, kl, base_oid);
        if (f != NoFault)
            return f;
        uint64_t dummy = 0;
        return initiateMemRead(xc, traceData, ea0, dummy, _memAccessFlags);
    }

    Fault
    completeAcc(PacketPtr pkt, ExecContext *xc,
                trace::InstRecord *traceData) const override
    {
        Addr ea0 = 0;
        uint64_t kh = 0, kl = 0;
        uint32_t base_oid = 0;
        Fault f = checkAndAddr(xc, ea0, kh, kl, base_oid);
        if (f != NoFault)
            return f;
        uint64_t ct = 0;
        getMemLE(pkt, ct, traceData);
        return finishVmap(xc, ea0, ct, kh, kl, base_oid);
    }

    std::string
    generateDisassembly(Addr pc, const loader::SymbolTable *symtab) const override
    {
        return csprintf("cd_vmap_load ureg0, %lld(%s)",
                        static_cast<long long>(_baseOff),
                        registerName(intRegClass[machInst.rs1]));
    }
};

class CdCsRestoreRegMicro : public RiscvMicroInst
{
  private:
    RegId _srcRegIdx[3]; // Rs1, Ureg0, SrRs1
    RegId _destRegIdx[2]; // CsReg, SrCsReg
    int64_t _slotOff;
    int64_t _baseOff;
    unsigned _k;
    int _regIdx;
    Request::Flags _memAccessFlags;

  public:
    CdCsRestoreRegMicro(ExtMachInst machInst, int64_t base_off, int64_t slot_off,
                        unsigned k, int reg_idx)
        : RiscvMicroInst("cd_cs_restore", machInst, MemReadOp),
          _slotOff(slot_off), _baseOff(base_off), _k(k), _regIdx(reg_idx),
          _memAccessFlags(MMU::DoubleWordAlign)
    {
        setRegIdxArrays(
            reinterpret_cast<RegIdArrayPtr>(
                &std::remove_pointer_t<decltype(this)>::_srcRegIdx),
            reinterpret_cast<RegIdArrayPtr>(
                &std::remove_pointer_t<decltype(this)>::_destRegIdx));
        setSrcRegIdx(0, intRegOrInvalid(machInst.rs1));
        setSrcRegIdx(1, int_reg::Ureg0);
        setSrcRegIdx(2, ccRegOrInvalid(machInst.rs1));
        _numSrcRegs = 3;
        setDestRegIdx(0, intRegOrInvalid(_regIdx));
        setDestRegIdx(1, ccRegOrInvalid(_regIdx));
        _numDestRegs = 2;
        _numTypedDestRegs[IntRegClass] = 1;
        _numTypedDestRegs[CCRegClass] = 1;
        flags[IsLoad] = true;
        
    }

    bool isCrypDomLoad() const override { return true; }
    bool isCrypDomRestoreReg() const override { return true; }
    bool
    crypdomLoadNeedsDecrypt(ExecContext *xc) const override
    {
        return ((xc->getRegOperand(this, 1) >> _k) & 1ULL) != 0;
    }
    bool
    crypdomLoadNeedsDecryptTC(ThreadContext *tc) const override
    {
        return ((tc->getReg(int_reg::Ureg0) >> _k) & 1ULL) != 0;
    }
    void
    getCrypDomLoadTweak(ExecContext *xc, CrypDomTweakTag &tag) const override
    {
        if (((xc->getRegOperand(this, 1) >> _k) & 1ULL) != 0) {
            tag = buildTweakTag(xc->tcBase(), xc->getRegOperand(this, 2),
                                1, CRYPDOM_FID_CS);
        } else {
            tag = CrypDomTweakTag{};
        }
    }
    void
    getCrypDomLoadTweakTC(ThreadContext *tc,
                          CrypDomTweakTag &tag) const override
    {
        if (((tc->getReg(int_reg::Ureg0) >> _k) & 1ULL) != 0) {
            RegVal base_sr =
                (machInst.rs1 == 0) ? 0 : tc->getReg(ccRegClass[machInst.rs1]);
            tag = buildTweakTag(tc, base_sr, 1, CRYPDOM_FID_CS);
        } else {
            tag = CrypDomTweakTag{};
        }
    }
    Fault
    makeCrypDomStlfFault(ExecContext *xc, Addr tval) const override
    {
        auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
        return makeCrypDomFault(xc, isa, tval, "STLF tweak mismatch");
    }
    Fault
    makeCrypDomStlfFaultTC(ThreadContext *tc, Addr tval) const override
    {
        return makeCrypDomFaultTC(tc, tval, "STLF tweak mismatch");
    }

    Fault
    finishRestore(ExecContext *xc, Addr ea, uint64_t ct, uint64_t vmap,
                  uint64_t kh, uint64_t kl, uint32_t base_oid) const
    {
        auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
        uint8_t v = static_cast<uint8_t>((vmap >> _k) & 1ULL);
        uint64_t pt =
            v ? isa->crypdomDec(ct, 1, base_oid, CRYPDOM_FID_CS, ea, kh, kl)
              : ct;
        bool is_u = (xc->tcBase()->readMiscRegNoEffect(MISCREG_PRV) == PRV_U);
        if (v && is_u) {
            uint32_t oid = static_cast<uint32_t>(
                (pt >> CRYPDOM_VA_BITS) & CRYPDOM_SR_OID_MASK);
            xc->setRegOperand(this, 0, cdSext39(pt));
            xc->setRegOperand(this, 1, oid != 0 ? (CRYPDOM_SR_VALID | oid) : 0);
        } else {
            xc->setRegOperand(this, 0, pt);
            xc->setRegOperand(this, 1, RegVal(0));
        }
        return NoFault;
    }

    Fault
    execute(ExecContext *xc, trace::InstRecord *traceData) const override
    {
        auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
        Addr base = xc->getRegOperand(this, 0);
        uint64_t vmap = xc->getRegOperand(this, 1);
        RegVal base_sr = xc->getRegOperand(this, 2);
        Addr ea0 = base + _baseOff;
        if ((ea0 & 7) != 0)
            return std::make_shared<AddressFault>(ea0, LOAD_ADDR_MISALIGNED);
        Addr ea = base + _slotOff;
        uint64_t kh = 0, kl = 0;
        uint32_t base_oid = 0;
        Fault f = checkKeyAndOid(xc, isa, machInst, base_sr, ea0, kh, kl,
                                 base_oid);
        if (f != NoFault)
            return f;
        uint64_t ct = 0;
        f = readMemAtomicLE(xc, traceData, ea, ct, _memAccessFlags);
        if (f != NoFault)
            return f;
        return finishRestore(xc, ea, ct, vmap, kh, kl, base_oid);
    }

    Fault
    initiateAcc(ExecContext *xc, trace::InstRecord *traceData) const override
    {
        auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
        Addr base = xc->getRegOperand(this, 0);
        RegVal base_sr = xc->getRegOperand(this, 2);
        Addr ea0 = base + _baseOff;
        if ((ea0 & 7) != 0)
            return std::make_shared<AddressFault>(ea0, LOAD_ADDR_MISALIGNED);
        Addr ea = base + _slotOff;
        uint64_t kh = 0, kl = 0;
        uint32_t base_oid = 0;
        Fault f = checkKeyAndOid(xc, isa, machInst, base_sr, ea0, kh, kl,
                                 base_oid);
        if (f != NoFault)
            return f;
        uint64_t dummy = 0;
        return initiateMemRead(xc, traceData, ea, dummy, _memAccessFlags);
    }

    Fault
    completeAcc(PacketPtr pkt, ExecContext *xc,
                trace::InstRecord *traceData) const override
    {
        auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
        Addr base = xc->getRegOperand(this, 0);
        uint64_t vmap = xc->getRegOperand(this, 1);
        RegVal base_sr = xc->getRegOperand(this, 2);
        Addr ea0 = base + _baseOff;
        Addr ea = base + _slotOff;
        uint64_t kh = 0, kl = 0;
        uint32_t base_oid = 0;
        Fault f = checkKeyAndOid(xc, isa, machInst, base_sr, ea0, kh, kl,
                                 base_oid);
        if (f != NoFault)
            return f;
        uint64_t ct = 0;
        getMemLE(pkt, ct, traceData);
        return finishRestore(xc, ea, ct, vmap, kh, kl, base_oid);
    }

    std::string
    generateDisassembly(Addr pc, const loader::SymbolTable *symtab) const override
    {
        return csprintf("cd_cs_restore %s, %lld(%s)",
                        registerName(intRegClass[_regIdx]),
                        static_cast<long long>(_slotOff),
                        registerName(intRegClass[machInst.rs1]));
    }
};

} // anonymous namespace

// ---- CrypDomLoadInst (lf.d / lf.c) ----

CrypDomLoadInst::CrypDomLoadInst(const char *mnem, ExtMachInst machInst,
                                 bool is_cap)
    : RiscvStaticInst(mnem, machInst, MemReadOp),
      _off(cdDecodeScaledOff(sext<12>(bits(machInst.instBits, 31, 20)))),
      _fid(static_cast<uint8_t>(bits(machInst.instBits, 22, 20))),
      _isCap(is_cap), _memAccessFlags(MMU::DoubleWordAlign)
{
    setRegIdxArrays(
        reinterpret_cast<RegIdArrayPtr>(
            &std::remove_pointer_t<decltype(this)>::_srcRegIdx),
        reinterpret_cast<RegIdArrayPtr>(
            &std::remove_pointer_t<decltype(this)>::_destRegIdx));
    setSrcRegIdx(0, intRegOrInvalid(machInst.rs1));
    setSrcRegIdx(1, ccRegOrInvalid(machInst.rs1));
    _numSrcRegs = 2;
    setDestRegIdx(0, intRegOrInvalid(machInst.rd));
    setDestRegIdx(1, ccRegOrInvalid(machInst.rd));
    _numDestRegs = 2;
    _numTypedDestRegs[IntRegClass] = (machInst.rd != 0) ? 1 : 0;
    _numTypedDestRegs[CCRegClass] = (machInst.rd != 0) ? 1 : 0;
    flags[IsLoad] = true;
    
}

void
CrypDomLoadInst::getCrypDomLoadTweak(ExecContext *xc,
                                     CrypDomTweakTag &tag) const
{
    tag = buildTweakTag(xc->tcBase(), xc->getRegOperand(this, 1),
                        _isCap ? 1 : 0, _fid);
}

void
CrypDomLoadInst::getCrypDomLoadTweakTC(ThreadContext *tc,
                                       CrypDomTweakTag &tag) const
{
    RegVal base_sr =
        (machInst.rs1 == 0) ? 0 : tc->getReg(ccRegClass[machInst.rs1]);
    tag = buildTweakTag(tc, base_sr, _isCap ? 1 : 0, _fid);
}

Fault
CrypDomLoadInst::makeCrypDomStlfFault(ExecContext *xc, Addr tval) const
{
    auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
    return makeCrypDomFault(xc, isa, tval, "STLF tweak mismatch");
}

Fault
CrypDomLoadInst::makeCrypDomStlfFaultTC(ThreadContext *tc, Addr tval) const
{
    return makeCrypDomFaultTC(tc, tval, "STLF tweak mismatch");
}

Fault
CrypDomLoadInst::execute(ExecContext *xc, trace::InstRecord *traceData) const
{
    auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
    Addr base = xc->getRegOperand(this, 0);
    RegVal base_sr = xc->getRegOperand(this, 1);
    Addr ea = base + _off;
    if ((ea & 7) != 0)
        return std::make_shared<AddressFault>(ea, LOAD_ADDR_MISALIGNED);
    uint64_t kh = 0, kl = 0;
    uint32_t oid = 0;
    Fault f = checkKeyAndOid(xc, isa, machInst, base_sr, ea, kh, kl, oid);
    if (f != NoFault)
        return f;

    uint64_t ct = 0;
    f = readMemAtomicLE(xc, traceData, ea, ct, _memAccessFlags);
    if (f != NoFault)
        return f;

    uint64_t pt = isa->crypdomDec(ct, _isCap ? 1 : 0, oid, _fid, ea, kh, kl);
    bool is_u = (xc->tcBase()->readMiscRegNoEffect(MISCREG_PRV) == PRV_U);
    if (_isCap && is_u) {
        uint32_t new_oid = static_cast<uint32_t>(
            (pt >> CRYPDOM_VA_BITS) & CRYPDOM_SR_OID_MASK);
        xc->setRegOperand(this, 0, cdSext39(pt));
        xc->setRegOperand(this, 1,
                          new_oid != 0 ? (CRYPDOM_SR_VALID | new_oid) : 0);
    } else {
        xc->setRegOperand(this, 0, pt);
        xc->setRegOperand(this, 1, RegVal(0));
    }
    return NoFault;
}

Fault
CrypDomLoadInst::initiateAcc(ExecContext *xc,
                             trace::InstRecord *traceData) const
{
    auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
    Addr base = xc->getRegOperand(this, 0);
    RegVal base_sr = xc->getRegOperand(this, 1);
    Addr ea = base + _off;
    if ((ea & 7) != 0)
        return std::make_shared<AddressFault>(ea, LOAD_ADDR_MISALIGNED);
    uint64_t kh = 0, kl = 0;
    uint32_t oid = 0;
    Fault f = checkKeyAndOid(xc, isa, machInst, base_sr, ea, kh, kl, oid);
    if (f != NoFault)
        return f;
    uint64_t dummy = 0;
    return initiateMemRead(xc, traceData, ea, dummy, _memAccessFlags);
}

Fault
CrypDomLoadInst::completeAcc(PacketPtr pkt, ExecContext *xc,
                             trace::InstRecord *traceData) const
{
    auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
    Addr base = xc->getRegOperand(this, 0);
    RegVal base_sr = xc->getRegOperand(this, 1);
    Addr ea = base + _off;
    uint64_t kh = 0, kl = 0;
    uint32_t oid = 0;
    Fault f = checkKeyAndOid(xc, isa, machInst, base_sr, ea, kh, kl, oid);
    if (f != NoFault)
        return f;

    uint64_t ct = 0;
    getMemLE(pkt, ct, traceData);

    uint64_t pt = isa->crypdomDec(ct, _isCap ? 1 : 0, oid, _fid, ea, kh, kl);
    bool is_u = (xc->tcBase()->readMiscRegNoEffect(MISCREG_PRV) == PRV_U);
    if (_isCap && is_u) {
        uint32_t new_oid = static_cast<uint32_t>(
            (pt >> CRYPDOM_VA_BITS) & CRYPDOM_SR_OID_MASK);
        xc->setRegOperand(this, 0, cdSext39(pt));
        xc->setRegOperand(this, 1,
                          new_oid != 0 ? (CRYPDOM_SR_VALID | new_oid) : 0);
    } else {
        xc->setRegOperand(this, 0, pt);
        xc->setRegOperand(this, 1, RegVal(0));
    }
    return NoFault;
}

std::string
CrypDomLoadInst::generateDisassembly(Addr pc,
                                     const loader::SymbolTable *symtab) const
{
    return csprintf("%s %s, %lld(%s), %u", mnemonic,
                    registerName(intRegClass[machInst.rd]),
                    static_cast<long long>(_off),
                    registerName(intRegClass[machInst.rs1]), _fid);
}

// ---- CrypDomStoreInst (sf.d / sf.c) ----

CrypDomStoreInst::CrypDomStoreInst(const char *mnem, ExtMachInst machInst,
                                   bool is_cap)
    : RiscvStaticInst(mnem, machInst, MemWriteOp),
      _off(0), _fid(0), _isCap(is_cap), _memAccessFlags(MMU::DoubleWordAlign)
{
    uint32_t imm12 = (bits(machInst.instBits, 31, 25) << 5) |
                     bits(machInst.instBits, 11, 7);
    _off = cdDecodeScaledOff(sext<12>(imm12));
    _fid = static_cast<uint8_t>(imm12 & 0x7u);

    setRegIdxArrays(
        reinterpret_cast<RegIdArrayPtr>(
            &std::remove_pointer_t<decltype(this)>::_srcRegIdx),
        nullptr);
    setSrcRegIdx(0, intRegOrInvalid(machInst.rs1));
    setSrcRegIdx(1, intRegOrInvalid(machInst.rs2));
    setSrcRegIdx(2, ccRegOrInvalid(machInst.rs1));
    setSrcRegIdx(3, ccRegOrInvalid(machInst.rs2));
    _numSrcRegs = 4;
    _numDestRegs = 0;
    flags[IsStore] = true;
    
}

static Fault
prepareCrypDomStore(const RiscvStaticInst *si, ExecContext *xc, int64_t off,
                    uint8_t fid, bool is_cap, Addr &ea, uint64_t &ct)
{
    auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
    Addr base = xc->getRegOperand(si, 0);
    RegVal val = xc->getRegOperand(si, 1);
    RegVal base_sr = xc->getRegOperand(si, 2);
    RegVal val_sr = xc->getRegOperand(si, 3);
    ea = base + off;
    if ((ea & 7) != 0)
        return std::make_shared<AddressFault>(ea, STORE_ADDR_MISALIGNED);

    uint64_t kh = 0, kl = 0;
    uint32_t oid = 0;
    Fault f = checkKeyAndOid(xc, isa, si->machInst, base_sr, ea, kh, kl, oid);
    if (f != NoFault)
        return f;

    bool is_u = (xc->tcBase()->readMiscRegNoEffect(MISCREG_PRV) == PRV_U);
    uint64_t plain = val;
    if (is_u) {
        if (!is_cap) {
            if ((val_sr & CRYPDOM_SR_VALID) != 0) {
                return makeCrypDomFault(xc, isa, ea,
                                        "sf.d source register has V==1");
            }
        } else {
            if ((val_sr & CRYPDOM_SR_VALID) != 0) {
                uint32_t val_oid =
                    static_cast<uint32_t>(val_sr & CRYPDOM_SR_OID_MASK);
                if (val_oid == 0) {
                    return makeCrypDomFault(
                        xc, isa, ea, "sf.c source has V==1 with OID==0");
                }
                plain = (static_cast<uint64_t>(val_oid) << CRYPDOM_VA_BITS) |
                        (val & CRYPDOM_VA_MASK);
            } else if (val == 0) {
                plain = 0; // Canonical NULL pointer
            } else {
                return makeCrypDomFault(
                    xc, isa, ea,
                    "sf.c source is non-null ordinary data (V==0)");
            }
        }
    }
    ct = isa->crypdomEnc(plain, is_cap ? 1 : 0, oid, fid, ea, kh, kl);
    return NoFault;
}

void
CrypDomStoreInst::getCrypDomStoreTweak(ExecContext *xc,
                                       CrypDomTweakTag &tag) const
{
    tag = buildTweakTag(xc->tcBase(), xc->getRegOperand(this, 2),
                        _isCap ? 1 : 0, _fid);
}

void
CrypDomStoreInst::getCrypDomStoreTweakTC(ThreadContext *tc,
                                         CrypDomTweakTag &tag) const
{
    RegVal base_sr =
        (machInst.rs1 == 0) ? 0 : tc->getReg(ccRegClass[machInst.rs1]);
    tag = buildTweakTag(tc, base_sr, _isCap ? 1 : 0, _fid);
}

Fault
CrypDomStoreInst::execute(ExecContext *xc, trace::InstRecord *traceData) const
{
    Addr ea = 0;
    uint64_t ct = 0;
    Fault f = prepareCrypDomStore(this, xc, _off, _fid, _isCap, ea, ct);
    if (f != NoFault)
        return f;
    return writeMemAtomicLE(xc, traceData, ct, ea, _memAccessFlags, nullptr);
}

Fault
CrypDomStoreInst::initiateAcc(ExecContext *xc,
                              trace::InstRecord *traceData) const
{
    Addr ea = 0;
    uint64_t ct = 0;
    Fault f = prepareCrypDomStore(this, xc, _off, _fid, _isCap, ea, ct);
    if (f != NoFault)
        return f;
    return writeMemTimingLE(xc, traceData, ct, ea, _memAccessFlags, nullptr);
}

Fault
CrypDomStoreInst::completeAcc(PacketPtr pkt, ExecContext *xc,
                              trace::InstRecord *traceData) const
{
    return NoFault;
}

std::string
CrypDomStoreInst::generateDisassembly(Addr pc,
                                      const loader::SymbolTable *symtab) const
{
    return csprintf("%s %s, %lld(%s), %u", mnemonic,
                    registerName(intRegClass[machInst.rs2]),
                    static_cast<long long>(_off),
                    registerName(intRegClass[machInst.rs1]), _fid);
}

// ---- CrypDomSetOidInst / CrypDomRstOidInst ----

CrypDomSetOidInst::CrypDomSetOidInst(ExtMachInst machInst)
    : RiscvStaticInst("setoid", machInst, IntAluOp)
{
    setRegIdxArrays(
        reinterpret_cast<RegIdArrayPtr>(
            &std::remove_pointer_t<decltype(this)>::_srcRegIdx),
        reinterpret_cast<RegIdArrayPtr>(
            &std::remove_pointer_t<decltype(this)>::_destRegIdx));
    setSrcRegIdx(0, intRegOrInvalid(machInst.rs1));
    _numSrcRegs = 1;
    setDestRegIdx(0, intRegOrInvalid(machInst.rd));
    setDestRegIdx(1, ccRegOrInvalid(machInst.rd));
    _numDestRegs = 2;
    _numTypedDestRegs[IntRegClass] = (machInst.rd != 0) ? 1 : 0;
    _numTypedDestRegs[CCRegClass] = (machInst.rd != 0) ? 1 : 0;
    flags[IsInteger] = true;
}

Fault
CrypDomSetOidInst::execute(ExecContext *xc, trace::InstRecord *traceData) const
{
    auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
    if (!isa->enableCrypDom()) {
        return std::make_shared<IllegalInstFault>("CrypDom disabled", machInst);
    }
    RegVal src = xc->getRegOperand(this, 0);
    bool is_u = (xc->tcBase()->readMiscRegNoEffect(MISCREG_PRV) == PRV_U);
    if (is_u) {
        if (!xc->crypdomEffectiveEn()) {
            return makeCrypDomFault(xc, isa, xc->pcState().instAddr(),
                                    "setoid with CDCSR.EN==0");
        }
        uint32_t new_sr =
            (machInst.rd != 0) ? (CRYPDOM_SR_VALID | isa->crypdomSampleOid()) : 0;
        xc->setRegOperand(this, 0, src);
        xc->setRegOperand(this, 1, new_sr);
    } else {
        xc->setRegOperand(this, 0, src);
        xc->setRegOperand(this, 1, RegVal(0));
    }
    return NoFault;
}

std::string
CrypDomSetOidInst::generateDisassembly(Addr pc,
                                       const loader::SymbolTable *symtab) const
{
    return csprintf("setoid %s, %s", registerName(intRegClass[machInst.rd]),
                    registerName(intRegClass[machInst.rs1]));
}

CrypDomRstOidInst::CrypDomRstOidInst(ExtMachInst machInst)
    : RiscvStaticInst("rstoid", machInst, IntAluOp)
{
    setRegIdxArrays(
        reinterpret_cast<RegIdArrayPtr>(
            &std::remove_pointer_t<decltype(this)>::_srcRegIdx),
        reinterpret_cast<RegIdArrayPtr>(
            &std::remove_pointer_t<decltype(this)>::_destRegIdx));
    setSrcRegIdx(0, intRegOrInvalid(machInst.rs1));
    _numSrcRegs = 1;
    setDestRegIdx(0, intRegOrInvalid(machInst.rd));
    setDestRegIdx(1, ccRegOrInvalid(machInst.rd));
    _numDestRegs = 2;
    _numTypedDestRegs[IntRegClass] = (machInst.rd != 0) ? 1 : 0;
    _numTypedDestRegs[CCRegClass] = (machInst.rd != 0) ? 1 : 0;
    flags[IsInteger] = true;
}

Fault
CrypDomRstOidInst::execute(ExecContext *xc, trace::InstRecord *traceData) const
{
    auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
    if (!isa->enableCrypDom()) {
        return std::make_shared<IllegalInstFault>("CrypDom disabled", machInst);
    }
    RegVal src = xc->getRegOperand(this, 0);
    if (xc->tcBase()->readMiscRegNoEffect(MISCREG_PRV) == PRV_U &&
        !xc->crypdomEffectiveEn()) {
        return makeCrypDomFault(xc, isa, xc->pcState().instAddr(),
                                "rstoid with CDCSR.EN==0");
    }
    xc->setRegOperand(this, 0, src);
    xc->setRegOperand(this, 1, RegVal(0));
    return NoFault;
}

std::string
CrypDomRstOidInst::generateDisassembly(Addr pc,
                                       const loader::SymbolTable *symtab) const
{
    return csprintf("rstoid %s, %s", registerName(intRegClass[machInst.rd]),
                    registerName(intRegClass[machInst.rs1]));
}

// ---- CrypDomSwitchsInst (1-cycle commit-serialized SWITCHS) ----

CrypDomSwitchsInst::CrypDomSwitchsInst(ExtMachInst machInst)
    : RiscvStaticInst("switchs", machInst, IntAluOp)
{
    setRegIdxArrays(
        reinterpret_cast<RegIdArrayPtr>(
            &std::remove_pointer_t<decltype(this)>::_srcRegIdx),
        reinterpret_cast<RegIdArrayPtr>(
            &std::remove_pointer_t<decltype(this)>::_destRegIdx));
    setSrcRegIdx(0, intRegOrInvalid(machInst.rs1));
    setSrcRegIdx(1, intRegOrInvalid(machInst.rs2));
    _numSrcRegs = 2;
    setDestRegIdx(0, intRegOrInvalid(machInst.rd));
    _numDestRegs = 1;
    _numTypedDestRegs[IntRegClass] = (machInst.rd != 0) ? 1 : 0;
    flags[IsControl] = true;
    flags[IsIndirectControl] = true;
    flags[IsUncondControl] = true;
    // Compiler-emitted SWITCHS (rs2 == x0 -> exit_pc = pc + 4) runs
    // speculatively at 1-cycle latency using Shadow-RAT freeze in O3::Rename
    // and ExecContext CCReg Write-Enable gating in Minor/Simple CPUs.
    // Custom exit_pc (rs2 != x0) serializes so Rename can resync CD_EXIT_PC.
    if (machInst.rs2 != 0) {
        flags[IsNonSpeculative] = true;
        flags[IsSerializeAfter] = true;
    }
    if (machInst.rd == int_reg::_RaIdx)
        flags[IsCall] = true;
}

Fault
CrypDomSwitchsInst::execute(ExecContext *xc, trace::InstRecord *traceData) const
{
    auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
    if (!isa->enableCrypDom()) {
        return std::make_shared<IllegalInstFault>("CrypDom disabled", machInst);
    }
    RegVal rs1_val = xc->getRegOperand(this, 0);
    RegVal rs2_val = xc->getRegOperand(this, 1);

    auto pc = xc->pcState().as<PCState>();
    Addr link_pc = pc.npc();
    Addr target = rs1_val & ~1ULL;
    Addr exit_pc = (machInst.rs2 == 0) ? link_pc : rs2_val;

    if (xc->tcBase()->readMiscRegNoEffect(MISCREG_PRV) == PRV_U) {
        if (xc->crypdomEffectiveEn()) {
            xc->setMiscReg(MISCREG_CD_EXIT_PC, exit_pc);
            xc->setMiscReg(MISCREG_CDCSR, RegVal(0));
        } else if (xc->crypdomIsExitTarget(target)) {
            xc->setMiscReg(MISCREG_CDCSR, CRYPDOM_CDCSR_EN);
            xc->setMiscReg(MISCREG_CD_EXIT_PC, RegVal(0));
        }
    }

    xc->setRegOperand(this, 0, link_pc);
    pc.npc(target);
    xc->pcState(pc);
    return NoFault;
}

std::unique_ptr<PCStateBase>
CrypDomSwitchsInst::branchTarget(ThreadContext *tc) const
{
    PCStateBase *pc_ptr = tc->pcState().clone();
    pc_ptr->as<PCState>().set(
        rvSext(tc->getReg(intRegClass[machInst.rs1]) & ~1ULL));
    return std::unique_ptr<PCStateBase>{pc_ptr};
}

std::string
CrypDomSwitchsInst::generateDisassembly(Addr pc,
                                        const loader::SymbolTable *symtab) const
{
    return csprintf("switchs %s, %s, %s",
                    registerName(intRegClass[machInst.rd]),
                    registerName(intRegClass[machInst.rs1]),
                    registerName(intRegClass[machInst.rs2]));
}

// ---- CrypDomDebugInst (simulator-only test helper) ----

CrypDomDebugInst::CrypDomDebugInst(ExtMachInst machInst)
    : RiscvStaticInst("crypdebug", machInst, IntAluOp),
      _imm(sext<12>(bits(machInst.instBits, 31, 20)))
{
    setRegIdxArrays(
        reinterpret_cast<RegIdArrayPtr>(
            &std::remove_pointer_t<decltype(this)>::_srcRegIdx),
        reinterpret_cast<RegIdArrayPtr>(
            &std::remove_pointer_t<decltype(this)>::_destRegIdx));
    setSrcRegIdx(0, intRegOrInvalid(machInst.rs1));
    setSrcRegIdx(1, ccRegOrInvalid(machInst.rs1));
    _numSrcRegs = 2;
    setDestRegIdx(0, intRegOrInvalid(machInst.rd));
    _numDestRegs = 1;
    _numTypedDestRegs[IntRegClass] = (machInst.rd != 0) ? 1 : 0;
    flags[IsNonSpeculative] = true;
    flags[IsSerializeAfter] = true;
}

Fault
CrypDomDebugInst::execute(ExecContext *xc, trace::InstRecord *traceData) const
{
    auto *isa = static_cast<ISA *>(xc->tcBase()->getIsaPtr());
    if (!isa->enableCrypDom()) {
        return std::make_shared<IllegalInstFault>("CrypDom disabled", machInst);
    }
    RegVal rs1_val = xc->getRegOperand(this, 0);
    RegVal rs1_sr_live = xc->getRegOperand(this, 1);
    RegVal result = 0;

    auto read_sr = [&](int idx) -> uint32_t {
        if (idx == 0)
            return 0;
        if (isa->isCrypDomActive()) {
            return static_cast<uint32_t>(
                xc->tcBase()->getReg(ccRegClass[idx]) & CRYPDOM_SR_MASK);
        }
        return static_cast<uint32_t>(
            xc->tcBase()->readMiscRegNoEffect(MISCREG_CD_GPR_SR0 + idx) &
            CRYPDOM_SR_MASK);
    };

    switch (_imm) {
      case 0: {
        uint32_t pc_sr = static_cast<uint32_t>(
            xc->tcBase()->readMiscRegNoEffect(MISCREG_CD_PC_SR) & CRYPDOM_SR_MASK);
        std::fprintf(
            stderr,
            "=== CrypDom State ===\n"
            "PRIV=%d PC=0x%" PRIx64 " PC_SR=(V=%u,OID=0x%x) CDCSR=0x%" PRIx64
            " EXIT_PC=0x%" PRIx64 "\n",
            static_cast<int>(xc->tcBase()->readMiscRegNoEffect(MISCREG_PRV)),
            static_cast<uint64_t>(xc->pcState().instAddr()),
            (pc_sr >> CRYPDOM_SR_VALID_SHIFT) & 1u,
            pc_sr & CRYPDOM_SR_OID_MASK,
            static_cast<uint64_t>(xc->readMiscReg(MISCREG_CDCSR)),
            static_cast<uint64_t>(xc->tcBase()->readMiscRegNoEffect(MISCREG_CD_EXIT_PC)));
        for (int i = 0; i < 32; ++i) {
            uint64_t v = (i == 0) ? 0 : xc->tcBase()->getReg(intRegClass[i]);
            uint32_t sr = read_sr(i);
            if (v || sr) {
                std::fprintf(stderr,
                             "  x%-2d: val=0x%016" PRIx64 " V=%u OID=0x%07x\n",
                             i, v, (sr >> CRYPDOM_SR_VALID_SHIFT) & 1u,
                             sr & CRYPDOM_SR_OID_MASK);
            }
        }
        break;
      }
      case 1:
        std::fputc(static_cast<int>(rs1_val & 0xFF), stderr);
        break;
      case 2:
        std::fprintf(stderr, "%" PRId64, static_cast<int64_t>(rs1_val));
        break;
      case 3:
        result = isa->crypdomSpecEnFromCsr()
                     ? (rs1_sr_live & CRYPDOM_SR_MASK)
                     : read_sr(machInst.rs1);
        break;
      case 4:
        result = xc->tcBase()->readMiscRegNoEffect(MISCREG_CD_PC_SR) & CRYPDOM_SR_MASK;
        break;
      case 5:
        exitSimLoop("crypdebug_exit", static_cast<int>(rs1_val & 0xFF));
        break;
      default:
        break;
    }

    if (machInst.rd != 0)
        xc->setRegOperand(this, 0, result);
    return NoFault;
}

std::string
CrypDomDebugInst::generateDisassembly(Addr pc,
                                      const loader::SymbolTable *symtab) const
{
    return csprintf("crypdebug %s, %s, %lld",
                    registerName(intRegClass[machInst.rd]),
                    registerName(intRegClass[machInst.rs1]),
                    static_cast<long long>(_imm));
}

// ---- CrypDomCalleeSaveMacro / CrypDomCalleeRestoreMacro ----

CrypDomCalleeSaveMacro::CrypDomCalleeSaveMacro(ExtMachInst machInst)
    : RiscvMacroInst("calleesave", machInst, MemWriteOp),
      _off(sext<12>(bits(machInst.instBits, 31, 20))),
      _seq(static_cast<uint32_t>(machInst.rd))
{
    bool has_ra = (_seq >> 4) & 1u;
    unsigned s_count = _seq & 0xFu;
    unsigned n = static_cast<unsigned>(has_ra) + s_count;

    // Store each callee-saved register (k = 0..n-1)
    for (unsigned k = 0; k < n; ++k) {
        int r_idx = cdCalleeRegIndex(k, has_ra);
        int64_t slot_off = _off + static_cast<int64_t>((k + 1) * 8);
        StaticInstPtr u = new CdCsSaveRegMicro(machInst, _off, slot_off, r_idx);
        u->setDelayedCommit();
        microops.emplace_back(u);
    }
    // Pack V-bitmap directly from hardware 1-bit V wires and store at ea0
    StaticInstPtr u_map = new CdVmapStoreMicro(machInst, _off, has_ra, n);
    u_map->setDelayedCommit();
    microops.emplace_back(u_map);

    microops.front()->setFirstMicroop();
    microops.back()->setLastMicroop();
}

std::string
CrypDomCalleeSaveMacro::generateDisassembly(
    Addr pc, const loader::SymbolTable *symtab) const
{
    return csprintf("calleesave 0x%x, %lld(%s)", _seq,
                    static_cast<long long>(_off),
                    registerName(intRegClass[machInst.rs1]));
}

CrypDomCalleeRestoreMacro::CrypDomCalleeRestoreMacro(ExtMachInst machInst)
    : RiscvMacroInst("calleerestore", machInst, MemReadOp),
      _off(sext<12>(bits(machInst.instBits, 31, 20))),
      _seq(static_cast<uint32_t>(machInst.rd))
{
    bool has_ra = (_seq >> 4) & 1u;
    unsigned s_count = _seq & 0xFu;
    unsigned n = static_cast<unsigned>(has_ra) + s_count;

    // 1. Load & verify V-bitmap into renamed Ureg0
    StaticInstPtr u_map = new CdVmapLoadMicro(machInst, _off, n);
    u_map->setDelayedCommit();
    microops.emplace_back(u_map);

    // 2. Restore each callee-saved register; defer rs1 itself to last if present
    int deferred_k = -1;
    for (unsigned k = 0; k < n; ++k) {
        int r_idx = cdCalleeRegIndex(k, has_ra);
        if (r_idx == static_cast<int>(machInst.rs1)) {
            deferred_k = static_cast<int>(k);
            continue;
        }
        int64_t slot_off = _off + static_cast<int64_t>((k + 1) * 8);
        StaticInstPtr u =
            new CdCsRestoreRegMicro(machInst, _off, slot_off, k, r_idx);
        u->setDelayedCommit();
        microops.emplace_back(u);
    }
    if (deferred_k >= 0) {
        unsigned k = static_cast<unsigned>(deferred_k);
        int r_idx = cdCalleeRegIndex(k, has_ra);
        int64_t slot_off = _off + static_cast<int64_t>((k + 1) * 8);
        StaticInstPtr u =
            new CdCsRestoreRegMicro(machInst, _off, slot_off, k, r_idx);
        u->setDelayedCommit();
        microops.emplace_back(u);
    }

    microops.front()->setFirstMicroop();
    microops.back()->setLastMicroop();
}

std::string
CrypDomCalleeRestoreMacro::generateDisassembly(
    Addr pc, const loader::SymbolTable *symtab) const
{
    return csprintf("calleerestore 0x%x, %lld(%s)", _seq,
                    static_cast<long long>(_off),
                    registerName(intRegClass[machInst.rs1]));
}

} // namespace RiscvISA
} // namespace gem5
