/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "drivers/random.h"
#include "arch/arch.h"
#include "core/string.h"

namespace {

u64 g_state = 0x9E3779B97F4A7C15ull;

bool cpuid_bit(u32 leaf, u32 subleaf, u32 reg, u32 bit) {
    u32 eax = 0;
    u32 ebx = 0;
    u32 ecx = 0;
    u32 edx = 0;
    asm volatile("cpuid"
                 : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                 : "a"(leaf), "c"(subleaf));
    u32 value = 0;
    if (reg == 0) value = eax;
    else if (reg == 1) value = ebx;
    else if (reg == 2) value = ecx;
    else value = edx;
    return (value & (1u << bit)) != 0;
}

bool rdrand64(u64& out) {
    u8 ok = 0;
    asm volatile("rdrand %0; setc %1" : "=r"(out), "=qm"(ok) : : "cc");
    return ok != 0;
}

bool rdseed64(u64& out) {
    u8 ok = 0;
    asm volatile("rdseed %0; setc %1" : "=r"(out), "=qm"(ok) : : "cc");
    return ok != 0;
}

u64 fallback_next() {
    if (g_state == 0) {
        g_state = static_cast<u64>(timer::ticks());
        if (g_state == 0) g_state = 0x9E3779B97F4A7C15ull;
    }
    g_state ^= g_state << 13;
    g_state ^= g_state >> 7;
    g_state ^= g_state << 17;
    return g_state * 0x2545F4914F6CDD1Dull;
}

// ---- ChaCha20 DRBG --------------------------------------------------------
// The seed comes only from hardware entropy; there is deliberately no
// time/xorshift fallback here (see random::secure_bytes).

struct DrbgState {
    u32 key[8];
    u32 nonce[2];
    u64 counter;
    bool ready;
};

DrbgState g_drbg = {};
bool g_drbg_from_rdseed = false;

bool hardware_words(u64 words[5], bool& from_rdseed) {
    // RDSEED is preferred; if it is advertised but transiently fails, RDRAND
    // is still a hardware entropy source.  Never fall back to xorshift here.
    if (random::rdseed_available()) {
        bool ok = true;
        for (usize i = 0; i < 5; ++i) {
            ok = false;
            for (int attempt = 0; attempt < 16; ++attempt) {
                if (rdseed64(words[i])) { ok = true; break; }
            }
            if (!ok) break;
        }
        if (ok) {
            from_rdseed = true;
            return true;
        }
    }
    if (random::rdrand_available()) {
        for (usize i = 0; i < 5; ++i) {
            bool ok = false;
            for (int attempt = 0; attempt < 16; ++attempt) {
                if (rdrand64(words[i])) { ok = true; break; }
            }
            if (!ok) return false;
        }
        from_rdseed = false;
        return true;
    }
    return false;
}

bool init_drbg() {
    u64 words[5];
    bool from_rdseed = false;
    if (!hardware_words(words, from_rdseed)) return false;

    for (usize i = 0; i < 4; ++i) {
        g_drbg.key[2 * i] = static_cast<u32>(words[i]);
        g_drbg.key[2 * i + 1] = static_cast<u32>(words[i] >> 32);
    }
    g_drbg.nonce[0] = static_cast<u32>(words[4]);
    g_drbg.nonce[1] = static_cast<u32>(words[4] >> 32);
    g_drbg.counter = 0;
    g_drbg_from_rdseed = from_rdseed;
    g_drbg.ready = true;
    return true;
}

inline u32 rotl32(u32 value, int bits) {
    return (value << bits) | (value >> (32 - bits));
}

void quarter_round(u32 state[16], usize a, usize b, usize c, usize d) {
    state[a] += state[b]; state[d] ^= state[a]; state[d] = rotl32(state[d], 16);
    state[c] += state[d]; state[b] ^= state[c]; state[b] = rotl32(state[b], 12);
    state[a] += state[b]; state[d] ^= state[a]; state[d] = rotl32(state[d], 8);
    state[c] += state[d]; state[b] ^= state[c]; state[b] = rotl32(state[b], 7);
}

void chacha20_block(const DrbgState& source, u8 output[64]) {
    u32 initial[16];
    initial[0] = 0x61707865u; initial[1] = 0x3320646eu;
    initial[2] = 0x79622d32u; initial[3] = 0x6b206574u;
    for (usize i = 0; i < 8; ++i) initial[4 + i] = source.key[i];
    initial[12] = static_cast<u32>(source.counter);
    initial[13] = static_cast<u32>(source.counter >> 32);
    initial[14] = source.nonce[0];
    initial[15] = source.nonce[1];

    u32 working[16];
    for (usize i = 0; i < 16; ++i) working[i] = initial[i];
    for (int round = 0; round < 10; ++round) {
        quarter_round(working, 0, 4, 8, 12);
        quarter_round(working, 1, 5, 9, 13);
        quarter_round(working, 2, 6, 10, 14);
        quarter_round(working, 3, 7, 11, 15);
        quarter_round(working, 0, 5, 10, 15);
        quarter_round(working, 1, 6, 11, 12);
        quarter_round(working, 2, 7, 8, 13);
        quarter_round(working, 3, 4, 9, 14);
    }
    for (usize i = 0; i < 16; ++i) {
        const u32 value = working[i] + initial[i];
        output[4 * i] = static_cast<u8>(value & 0xffu);
        output[4 * i + 1] = static_cast<u8>((value >> 8) & 0xffu);
        output[4 * i + 2] = static_cast<u8>((value >> 16) & 0xffu);
        output[4 * i + 3] = static_cast<u8>((value >> 24) & 0xffu);
    }
}

} // namespace

namespace random {

bool rdrand_available() {
    return cpuid_bit(1, 0, 2, 30); // ECX.RDRAND
}

bool rdseed_available() {
    return cpuid_bit(7, 0, 1, 18); // EBX.RDSEED
}

bool next(u64& out) {
    if (rdrand_available()) {
        for (int attempt = 0; attempt < 16; ++attempt) {
            if (rdrand64(out)) return true;
        }
    }
    out = fallback_next();
    return true;
}

bool seed(u64& out) {
    if (rdseed_available()) {
        for (int attempt = 0; attempt < 16; ++attempt) {
            if (rdseed64(out)) return true;
        }
    }
    return next(out);
}

const char* source() {
    if (rdrand_available()) return "RDRAND";
    if (rdseed_available()) return "RDSEED";
    return "xorshift64* (fallback)";
}

bool secure_bytes(void* buffer, usize length) {
    if (length == 0) return true;
    if (buffer == nullptr) return false;
    if (!g_drbg.ready && !init_drbg()) return false;

    auto* output = static_cast<u8*>(buffer);
    while (length != 0) {
        u8 block[64];
        chacha20_block(g_drbg, block);
        const usize count = length < sizeof(block) ? length : sizeof(block);
        memcpy(output, block, count);
        output += count;
        length -= count;
        ++g_drbg.counter;
    }
    return true;
}

const char* secure_source() {
    if (!g_drbg.ready && !init_drbg()) return nullptr;
    return g_drbg_from_rdseed ? "ChaCha20(RDSEED)" : "ChaCha20(RDRAND)";
}

} // namespace random