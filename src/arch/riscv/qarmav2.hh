/*
 * QARMAv2-64-128 Reference Implementation (Avanzi et al., IACR ToSC 2023)
 * Bit-for-bit shared with QEMU CrypDom (KAT-verified for r=4 and r=9).
 */
#ifndef __ARCH_RISCV_QARMAV2_HH__
#define __ARCH_RISCV_QARMAV2_HH__

#include <cstdint>

namespace gem5
{
namespace RiscvISA
{

inline constexpr uint8_t qarmav2_sbox[16] = {
    4, 7, 9, 11, 12, 6, 14, 15, 0, 5, 1, 13, 8, 3, 2, 10
};

inline constexpr uint8_t qarmav2_sbox_inv[16] = {
    8, 10, 14, 13, 0, 9, 5, 1, 12, 2, 15, 3, 4, 11, 6, 7
};

inline constexpr uint8_t qarmav2_tau[16] = {
    0, 11, 6, 13, 10, 1, 12, 7, 5, 14, 3, 8, 15, 4, 9, 2
};

inline constexpr uint8_t qarmav2_tau_inv[16] = {
    0, 5, 15, 10, 13, 8, 2, 7, 11, 14, 4, 1, 6, 3, 9, 12
};

inline constexpr uint8_t qarmav2_tau_f[16] = {
    1, 10, 14, 6, 2, 9, 13, 5, 0, 8, 12, 4, 3, 11, 15, 7
};

inline constexpr uint8_t qarmav2_tau_b[16] = {
    8, 0, 4, 12, 11, 7, 3, 15, 9, 5, 1, 13, 10, 6, 2, 14
};

inline uint64_t qarmav2_rotr64(uint64_t x, unsigned n)
{
    return (x >> n) | (x << (64 - n));
}

inline uint64_t qarmav2_rotl64(uint64_t x, unsigned n)
{
    return (x << n) | (x >> (64 - n));
}

inline uint8_t qarmav2_rotl4(uint8_t x, unsigned n)
{
    return static_cast<uint8_t>(((x << n) | (x >> (4 - n))) & 0xF);
}

inline uint64_t qarmav2_update_const(uint64_t c)
{
    uint64_t spill = c >> 51;
    uint64_t tmp =
        (c << 13) ^ (spill << 50) ^ (spill << 33) ^ (spill << 19) ^ spill;
    spill = tmp >> 54;
    tmp = (tmp << 10) ^ (spill << 50) ^ (spill << 33) ^ (spill << 19) ^ spill;
    return tmp;
}

inline uint64_t qarmav2_o_fwd(uint64_t k)
{
    return qarmav2_rotr64(k, 1) ^ (k >> 63);
}

inline uint64_t qarmav2_o_inv(uint64_t k)
{
    return qarmav2_rotl64(k ^ ((k << 1) >> 63), 1);
}

inline uint64_t qarmav2_sub_cells(uint64_t s, const uint8_t sbox[16])
{
    uint64_t out = 0;
    for (int i = 0; i < 16; i++) {
        uint8_t nib = static_cast<uint8_t>((s >> (60 - 4 * i)) & 0xF);
        out |= static_cast<uint64_t>(sbox[nib]) << (60 - 4 * i);
    }
    return out;
}

inline uint64_t qarmav2_perm_cells(uint64_t s, const uint8_t perm[16])
{
    uint64_t out = 0;
    for (int i = 0; i < 16; i++) {
        uint8_t nib = static_cast<uint8_t>((s >> (60 - 4 * perm[i])) & 0xF);
        out |= static_cast<uint64_t>(nib) << (60 - 4 * i);
    }
    return out;
}

inline uint64_t qarmav2_mix_columns(uint64_t s)
{
    uint64_t out = 0;
    for (int col = 0; col < 4; col++) {
        uint8_t c0 = static_cast<uint8_t>((s >> (60 - 4 * (col + 0))) & 0xF);
        uint8_t c1 = static_cast<uint8_t>((s >> (60 - 4 * (col + 4))) & 0xF);
        uint8_t c2 = static_cast<uint8_t>((s >> (60 - 4 * (col + 8))) & 0xF);
        uint8_t c3 = static_cast<uint8_t>((s >> (60 - 4 * (col + 12))) & 0xF);

        uint8_t o0 =
            qarmav2_rotl4(c1, 1) ^ qarmav2_rotl4(c2, 2) ^ qarmav2_rotl4(c3, 3);
        uint8_t o1 =
            qarmav2_rotl4(c2, 1) ^ qarmav2_rotl4(c3, 2) ^ qarmav2_rotl4(c0, 3);
        uint8_t o2 =
            qarmav2_rotl4(c3, 1) ^ qarmav2_rotl4(c0, 2) ^ qarmav2_rotl4(c1, 3);
        uint8_t o3 =
            qarmav2_rotl4(c0, 1) ^ qarmav2_rotl4(c1, 2) ^ qarmav2_rotl4(c2, 3);

        out |= static_cast<uint64_t>(o0) << (60 - 4 * (col + 0));
        out |= static_cast<uint64_t>(o1) << (60 - 4 * (col + 4));
        out |= static_cast<uint64_t>(o2) << (60 - 4 * (col + 8));
        out |= static_cast<uint64_t>(o3) << (60 - 4 * (col + 12));
    }
    return out;
}

inline uint64_t qarmav2_64_128(uint64_t block,
                               uint64_t k0, uint64_t k1,
                               uint64_t t0, uint64_t t1,
                               int rounds, bool enc)
{
    const uint64_t alpha = 0x13198A2E03707344ULL;
    const uint64_t beta  = qarmav2_update_const(alpha);

    uint64_t rc[16];
    rc[0] = 0;
    if (rounds > 1) {
        rc[1] = 0x243F6A8885A308D3ULL;
        for (int i = 2; i < rounds; i++) {
            rc[i] = qarmav2_update_const(rc[i - 1]);
        }
    }

    uint64_t K[2]  = { k0, k1 };
    uint64_t L[2]  = { qarmav2_o_fwd(k0), qarmav2_o_inv(k1) };
    uint64_t W[2]  = { qarmav2_o_fwd(L[0]), qarmav2_o_inv(L[1]) };
    uint64_t Kp[2] = { L[0] ^ alpha, L[1] ^ beta };

    uint64_t tw[2] = { t0, t1 };
    for (int i = 0; i < rounds - 1; i++) {
        tw[0] = qarmav2_perm_cells(tw[0], qarmav2_tau_f);
    }

    if (enc) {
        uint64_t s = qarmav2_sub_cells(block ^ K[0], qarmav2_sbox);
        for (int i = 1; i <= rounds; i++) {
            int idx = i & 1;
            s ^= K[idx] ^ tw[idx] ^ rc[i - 1];
            tw[idx] = qarmav2_perm_cells(
                tw[idx], idx ? qarmav2_tau_f : qarmav2_tau_b);
            s = qarmav2_perm_cells(s, qarmav2_tau);
            s = qarmav2_mix_columns(s);
            s = qarmav2_sub_cells(s, qarmav2_sbox);
        }
        s = qarmav2_perm_cells(s, qarmav2_tau) ^ W[(rounds + 1) & 1];
        s = qarmav2_mix_columns(s) ^ W[rounds & 1];
        s = qarmav2_perm_cells(s, qarmav2_tau_inv);
        for (int i = rounds; i >= 1; i--) {
            int idx = (i + 1) & 1;
            s = qarmav2_sub_cells(s, qarmav2_sbox_inv);
            s = qarmav2_mix_columns(s);
            s = qarmav2_perm_cells(s, qarmav2_tau_inv);
            uint64_t t_use = (i == 1) ? t0 : tw[idx];
            s ^= Kp[idx] ^ t_use ^ rc[i - 1];
            if (i > 1) {
                tw[idx] = qarmav2_perm_cells(
                    tw[idx], idx ? qarmav2_tau_f : qarmav2_tau_b);
            }
        }
        return qarmav2_sub_cells(s, qarmav2_sbox_inv) ^ Kp[1];
    } else {
        uint64_t tw_fwd[16], tw_bwd[16];
        uint64_t tw_sim[2] = { tw[0], tw[1] };
        for (int i = 1; i <= rounds; i++) {
            int idx = i & 1;
            tw_fwd[i] = tw_sim[idx];
            tw_sim[idx] = qarmav2_perm_cells(
                tw_sim[idx], idx ? qarmav2_tau_f : qarmav2_tau_b);
        }
        for (int i = rounds; i >= 1; i--) {
            int idx = (i + 1) & 1;
            tw_bwd[i] = (i == 1) ? t0 : tw_sim[idx];
            if (i > 1) {
                tw_sim[idx] = qarmav2_perm_cells(
                    tw_sim[idx], idx ? qarmav2_tau_f : qarmav2_tau_b);
            }
        }
        uint64_t s = qarmav2_sub_cells(block ^ Kp[1], qarmav2_sbox);
        for (int i = 1; i <= rounds; i++) {
            int idx = (i + 1) & 1;
            s ^= Kp[idx] ^ tw_bwd[i] ^ rc[i - 1];
            s = qarmav2_perm_cells(s, qarmav2_tau);
            s = qarmav2_mix_columns(s);
            s = qarmav2_sub_cells(s, qarmav2_sbox);
        }
        s = qarmav2_perm_cells(s, qarmav2_tau) ^ W[rounds & 1];
        s = qarmav2_mix_columns(s) ^ W[(rounds + 1) & 1];
        s = qarmav2_perm_cells(s, qarmav2_tau_inv);
        for (int i = rounds; i >= 1; i--) {
            int idx = i & 1;
            s = qarmav2_sub_cells(s, qarmav2_sbox_inv);
            s = qarmav2_mix_columns(s);
            s = qarmav2_perm_cells(s, qarmav2_tau_inv);
            s ^= K[idx] ^ tw_fwd[i] ^ rc[i - 1];
        }
        return qarmav2_sub_cells(s, qarmav2_sbox_inv) ^ K[0];
    }
}

inline void crypdomBuildTweak(uint8_t r, uint32_t oid, uint8_t fid,
                              uint64_t ea, uint64_t &t_high, uint64_t &t_low)
{
    uint64_t oid64 = static_cast<uint64_t>(oid & 0x1FFFFFFu);
    uint64_t fid64 = static_cast<uint64_t>(fid & 0x7u);
    uint64_t ea39  = ea & 0x7FFFFFFFFFULL;
    t_low  = (oid64 << 42) | (fid64 << 39) | ea39;
    t_high = (static_cast<uint64_t>(r & 1u) << 3) | (oid64 >> 22);
}

} // namespace RiscvISA
} // namespace gem5

#endif // __ARCH_RISCV_QARMAV2_HH__
