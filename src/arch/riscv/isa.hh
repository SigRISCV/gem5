/*
 * Copyright (c) 2009 The Regents of The University of Michigan
 * Copyright (c) 2009 The University of Edinburgh
 * Copyright (c) 2014 Sven Karlsson
 * Copyright (c) 2016 RISC-V Foundation
 * Copyright (c) 2016 The University of Virginia
 * Copyright (c) 2020 Barkhausen Institut
 * Coypright (c) 2024 University of Rostock
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met: redistributions of source code must retain the above copyright
 * notice, this list of conditions and the following disclaimer;
 * redistributions in binary form must reproduce the above copyright
 * notice, this list of conditions and the following disclaimer in the
 * documentation and/or other materials provided with the distribution;
 * neither the name of the copyright holders nor the names of its
 * contributors may be used to endorse or promote products derived from
 * this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#ifndef __ARCH_RISCV_ISA_HH__
#define __ARCH_RISCV_ISA_HH__

#include <string>
#include <unordered_map>
#include <vector>

#include "arch/generic/isa.hh"
#include "arch/riscv/crypdom.hh"
#include "arch/riscv/pcstate.hh"
#include "arch/riscv/regs/misc.hh"
#include "arch/riscv/types.hh"
#include "base/types.hh"
#include "cpu/static_inst.hh"

namespace gem5
{

struct RiscvISAParams;
class Checkpoint;

namespace RiscvISA
{

enum PrivilegeMode
{
    PRV_U = 0,
    PRV_S = 1,
    // NEVER SET prv = PRV_HS!
    PRV_HS = 2, // H-extension
    PRV_M = 3
};

enum FPUStatus
{
    OFF = 0,
    INITIAL = 1,
    CLEAN = 2,
    DIRTY = 3,
};

using VPUStatus = FPUStatus;

class ISA : public BaseISA
{
  protected:
    RiscvType _rvType;
    std::vector<RegVal> miscRegFile;
    bool enableRvv;

    bool hpmCounterEnabled(int counter) const;

    // Load reserve - store conditional monitor
    const int WARN_FAILURE = 10000;
    const Addr INVALID_RESERVATION_ADDR = (Addr)-1;
    std::unordered_map<int, Addr> load_reservation_addrs;

    /** Length of each vector register in bits.
     *  VLEN in Ch. 2 of RISC-V vector spec
     */
    unsigned vlen;

    /** Length of each vector element in bits.
     *  ELEN in Ch. 2 of RISC-V vector spec
    */
    unsigned elen;

    /** The combination of privilege modes
     *  in Privilege Levels section of RISC-V privileged spec
     */
    PrivilegeModeSet _privilegeModeSet;

    /**
     * The WFI instruction can halt the execution of a hart.
     * If this variable is set true, the execution resumes if
     * an interrupt becomes pending. If this variable is set
     * to false, the execution only resumes if an locally enabled
     * interrupt becomes pending.
    */
    const bool _wfiResumeOnPending;

    /**
     * Enable Zcd extensions.
     * Set the option to false implies the Zcmp and Zcmt is enable as c.fsdsp
     * is overlap with them.
     * Refs: https://github.com/riscv/riscv-isa-manual/blob/main/src/zc.adoc
     */
    bool _enableZcd;

    /**
     * Resumable non-maskable interrupt
     * Set true to make NMI recoverable
     */
    bool _enableSmrnmi;

    // CrypDom configuration & active-mode tracking
    bool _enableCrypDom;
    unsigned _crypdomRounds;
    Cycles _crypdomEncLatency;
    Cycles _crypdomDecLatency;
    bool _crypdomBypassCipher;
    bool _crypdomTraceFaults;
    bool _crypdomFrameCache;
    bool _cdActive = false;

    // On-chip CrypDom Frame Cache (~3.5 KB SRAM, paddr-coherent):
    //  - Vmap Cache: 16 sets x 4 ways (64 entries), holds encrypted V-bitmap
    //    (fid == CRYPDOM_FID_CS, r == 0) for 1-cycle hit without L1D latency.
    //  - Callee-Save Slot Cache: 64 sets x 4 ways (256 entries), tracks clean
    //    callee-save slots (fid == CRYPDOM_FID_CS, r == 1) to bypass QARMA
    //    decrypt latency while still reading and verifying L1D ciphertext.
    static constexpr unsigned CD_VMAP_SETS = 16;
    static constexpr unsigned CD_VMAP_WAYS = 4;
    static constexpr unsigned CD_CS_SETS = 64;
    static constexpr unsigned CD_CS_WAYS = 4;

    struct CdVmapEntry
    {
        bool valid = false;
        Addr paddr = 0;
        Addr vaddr = 0;
        CrypDomTweakTag tag;
        uint64_t kh = 0;
        uint64_t kl = 0;
        uint64_t ct = 0;
        mutable uint64_t lru = 0;
    };

    struct CdCsEntry
    {
        bool valid = false;
        Addr paddr = 0;
        Addr vaddr = 0;
        CrypDomTweakTag tag;
        uint64_t kh = 0;
        uint64_t kl = 0;
        mutable uint64_t lru = 0;
    };

    std::array<std::array<CdVmapEntry, CD_VMAP_WAYS>, CD_VMAP_SETS> _cdVmapCache{};
    std::array<std::array<CdCsEntry, CD_CS_WAYS>, CD_CS_SETS> _cdCsCache{};
    mutable uint64_t _cdFrameLruClock = 0;

  public:
    using Params = RiscvISAParams;

    void clear() override;

    PCStateBase*
    newPCState(Addr new_inst_addr=0) const override
    {
        return new PCState(rvSext(new_inst_addr), _rvType);
    }

  public:
    RegVal readMiscRegNoEffect(RegIndex idx) const override;
    RegVal readMiscReg(RegIndex idx) override;
    void setMiscRegNoEffect(RegIndex idx, RegVal val) override;
    void setMiscReg(RegIndex idx, RegVal val) override;

    // Derived class could provide knowledge of non-standard CSRs to other
    // components by overriding the two getCSRxxxMap here and properly
    // implementing the corresponding read/set function. However, customized
    // maps should always be compatible with the standard maps.
    virtual const std::unordered_map<int, CSRMetadata>&
    getCSRDataMap() const
    {
        return CSRData;
    }
    virtual const std::unordered_map<int, RegVal>&
    getCSRMaskMap() const
    {
        return CSRMasks[_rvType][_privilegeModeSet];
    }

    virtual const std::unordered_map<int, RegVal>&
    getCSRWriteMaskMap() const
    {
        return CSRWriteMasks[_rvType][_privilegeModeSet];
    }

    bool inUserMode() const override;
    void copyRegsFrom(ThreadContext *src) override;

    void serialize(CheckpointOut &cp) const override;
    void unserialize(CheckpointIn &cp) override;

    ISA(const Params &p);

    void handleLockedRead(const RequestPtr &req) override;

    bool handleLockedWrite(const RequestPtr &req,
            Addr cacheBlockMask) override;

    void handleLockedSnoop(PacketPtr pkt, Addr cacheBlockMask) override;

    void globalClearExclusive() override;

    void resetThread() override;

    RiscvType rvType() const { return _rvType; }

    bool getEnableRvv() const { return enableRvv; }

    bool virtualizationEnabled() const;

    void
    clearLoadReservation(ContextID cid)
    {
        Addr& load_reservation_addr = load_reservation_addrs[cid];
        load_reservation_addr = INVALID_RESERVATION_ADDR;
    }

    /** Methods for getting VLEN, VLENB and ELEN values */
    unsigned getVecLenInBits() { return vlen; }
    unsigned getVecLenInBytes() { return vlen >> 3; }
    unsigned getVecElemLenInBits() { return elen; }

    int64_t getVectorLengthInBytes() const override { return vlen >> 3; }

    PrivilegeModeSet getPrivilegeModeSet() { return _privilegeModeSet; }

    bool resumeOnPending() { return _wfiResumeOnPending; }

    bool enableZcd() { return _enableZcd; }

    bool enableSmrnmi() { return _enableSmrnmi; }

    bool enableCrypDom() const { return _enableCrypDom; }
    unsigned crypdomRounds() const { return _crypdomRounds; }
    Cycles crypdomEncLatency() const override
    {
        return _enableCrypDom ? _crypdomEncLatency : Cycles(0);
    }
    Cycles crypdomDecLatency() const override
    {
        return _enableCrypDom ? _crypdomDecLatency : Cycles(0);
    }
    bool crypdomBypassCipher() const { return _crypdomBypassCipher; }
    bool crypdomTraceFaults() const { return _crypdomTraceFaults; }
    bool isCrypDomActive() const { return _cdActive; }
    bool crypdomIsUserMode() const override
    {
        return _enableCrypDom && (miscRegFile[MISCREG_PRV] == PRV_U);
    }
    bool crypdomSpecEnFromCsr() const override
    {
        return _enableCrypDom &&
               (miscRegFile[MISCREG_PRV] == PRV_U) &&
               ((miscRegFile[MISCREG_CDCSR] & CRYPDOM_CDCSR_EN) != 0);
    }
    bool crypdomSpecFrozenFromCsr(Addr &exit_pc) const override
    {
        if (_enableCrypDom &&
            miscRegFile[MISCREG_PRV] == PRV_U &&
            (miscRegFile[MISCREG_CDCSR] & CRYPDOM_CDCSR_EN) == 0) {
            exit_pc = miscRegFile[MISCREG_CD_EXIT_PC];
            return true;
        }
        exit_pc = 0;
        return false;
    }
    bool crypdomIsExitTargetFromCsr(Addr target_pc) const override
    {
        return crypdomIsExitTarget(target_pc);
    }
    bool crypdomVmapCacheLookup(Addr paddr, Addr vaddr,
                                const CrypDomTweakTag &tag,
                                uint64_t &ct_out) const override;
    bool crypdomCsCacheLookup(Addr paddr, Addr vaddr,
                              const CrypDomTweakTag &tag) const override;
    void crypdomFrameCacheOnStore(Addr paddr, unsigned size, Addr vaddr,
                                  const CrypDomTweakTag &tag, uint64_t ct,
                                  bool is_vmap_store, bool is_cd_store,
                                  bool can_populate) override;
    void crypdomFrameCacheInvalidate(Addr paddr, unsigned size) override;
    void crypdomFrameCacheSnoop(Addr paddr, Addr cache_block_mask) override;
    void crypdomFrameCacheFlush() override;

    void syncCrypDomActiveState();
    uint64_t crypdomXoshiroNext();
    uint32_t crypdomSampleOid();
    uint64_t crypdomEnc(uint64_t plain, uint8_t form_r, uint32_t oid,
                        uint8_t fid, uint64_t ea, uint64_t kh,
                        uint64_t kl) const;
    uint64_t crypdomDec(uint64_t cipher, uint8_t form_r, uint32_t oid,
                        uint8_t fid, uint64_t ea, uint64_t kh,
                        uint64_t kl) const;
    bool crypdomIsExitTarget(Addr target_pc) const
    {
        return _enableCrypDom &&
               miscRegFile[MISCREG_PRV] == PRV_U &&
               (miscRegFile[MISCREG_CDCSR] & CRYPDOM_CDCSR_EN) == 0 &&
               target_pc == miscRegFile[MISCREG_CD_EXIT_PC];
    }

    virtual Addr getFaultHandlerAddr(
        RegIndex idx, uint64_t cause, bool intr) const;

    Addr rvSext(Addr addr) const
    {
        return (_rvType == RV32) ? sext<32>(addr) : addr;
    }

    void swapToVirtCSR(uint64_t& csr, RegIndex& midx, std::string& csrName);

    Fault hpmCounterCheck(int counter, ExtMachInst machInst) const;
    Fault tvmChecks(uint64_t csr, PrivilegeMode pm, ExtMachInst machInst);

    RegVal backdoorReadCSRAllBits(ExecContext *xc, uint64_t csr);
    RegVal readCSR(ExecContext *xc, uint64_t csr);
    void writeCSR(ExecContext *xc, uint64_t csr, RegVal writeData);
};

// V-bit utilities (H-extension)

bool virtualizationEnabled(ExecContext *xc);
bool virtualizationEnabled(ThreadContext *tc);

void setV(ExecContext *xc);
void setV(ThreadContext *tc);

void resetV(ExecContext *xc);
void resetV(ThreadContext *tc);

Fault updateFPUStatus(
    ExecContext *xc, ExtMachInst machInst, bool set_dirty);

Fault updateVPUStatus(
    ExecContext *xc, ExtMachInst machInst, bool set_dirty, bool check_vill);

} // namespace RiscvISA
} // namespace gem5

std::ostream &operator<<(std::ostream &os, gem5::RiscvISA::PrivilegeMode pm);

#endif // __ARCH_RISCV_ISA_HH__
