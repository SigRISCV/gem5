/*
 * CrypDom ISA Extension (xcrypdom0p1) Constants & Helpers
 */
#ifndef __ARCH_RISCV_CRYPDOM_HH__
#define __ARCH_RISCV_CRYPDOM_HH__

#include <cstdint>

#include "arch/riscv/qarmav2.hh"
#include "base/types.hh"

namespace gem5
{
namespace RiscvISA
{

inline constexpr unsigned CRYPDOM_VA_BITS       = 39;
inline constexpr uint64_t CRYPDOM_VA_MASK       = (1ULL << 39) - 1ULL;
inline constexpr unsigned CRYPDOM_SR_VALID_SHIFT = 25;
inline constexpr uint32_t CRYPDOM_SR_VALID      = 1u << 25;
inline constexpr uint32_t CRYPDOM_SR_OID_MASK   = (1u << 25) - 1u;
inline constexpr uint32_t CRYPDOM_SR_MASK       = (1u << 26) - 1u;

inline constexpr uint64_t CRYPDOM_CDCSR_EN      = 1ULL << 0;

inline constexpr uint8_t CRYPDOM_FID_D          = 0;
inline constexpr uint8_t CRYPDOM_FID_CP         = 1;
inline constexpr uint8_t CRYPDOM_FID_DP         = 2;
inline constexpr uint8_t CRYPDOM_FID_SP         = 3;
inline constexpr uint8_t CRYPDOM_FID_CS         = 4;
inline constexpr uint8_t CRYPDOM_FID_GP         = 5;

inline constexpr RegIndex CRYPDOM_NUM_CC_REGS   = 33; // sr0..sr31 + sr_ureg0

inline RegVal
cdPropagateAdd(RegVal sr1, RegVal sr2)
{
    bool v1 = (sr1 & CRYPDOM_SR_VALID) != 0;
    bool v2 = (sr2 & CRYPDOM_SR_VALID) != 0;
    if (v1 && !v2)
        return sr1 & CRYPDOM_SR_MASK;
    if (!v1 && v2)
        return sr2 & CRYPDOM_SR_MASK;
    return 0;
}

inline RegVal
cdPropagateSub(RegVal sr1, RegVal sr2)
{
    bool v1 = (sr1 & CRYPDOM_SR_VALID) != 0;
    bool v2 = (sr2 & CRYPDOM_SR_VALID) != 0;
    return (v1 && !v2) ? (sr1 & CRYPDOM_SR_MASK) : 0;
}

inline int64_t
cdDecodeScaledOff(int64_t imm12_sext)
{
    int64_t off9 = imm12_sext >> 3;
    return off9 << 3;
}

inline uint64_t
cdSext39(uint64_t v)
{
    return static_cast<uint64_t>(static_cast<int64_t>(v << 25) >> 25);
}

inline int
cdCalleeRegIndex(unsigned k, bool has_ra)
{
    if (has_ra) {
        if (k == 0)
            return 1; // ra
        k -= 1;
    }
    if (k == 0)
        return 8; // s0
    if (k == 1)
        return 9; // s1
    return 18 + static_cast<int>(k - 2); // s2..s11
}

} // namespace RiscvISA
} // namespace gem5

#endif // __ARCH_RISCV_CRYPDOM_HH__
