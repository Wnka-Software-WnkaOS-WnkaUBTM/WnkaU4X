/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
#include "crypto/sha2.h"

#include "core/string.h"

namespace crypto {
namespace {

constexpr u32 K256[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu,
    0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
    0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u,
    0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u,
    0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u,
    0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u,
    0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu,
    0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

constexpr u64 K512[80] = {
    0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full,
    0xe9b5dba58189dbbcull, 0x3956c25bf348b538ull, 0x59f111f1b605d019ull,
    0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull, 0xd807aa98a3030242ull,
    0x12835b0145706fbeull, 0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull,
    0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull,
    0xc19bf174cf692694ull, 0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull,
    0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull, 0x2de92c6f592b0275ull,
    0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
    0x983e5152ee66dfabull, 0xa831c66d2db43210ull, 0xb00327c898fb213full,
    0xbf597fc7beef0ee4ull, 0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull,
    0x06ca6351e003826full, 0x142929670a0e6e70ull, 0x27b70a8546d22ffcull,
    0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull,
    0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull,
    0x92722c851482353bull, 0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull,
    0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull, 0xd192e819d6ef5218ull,
    0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
    0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull, 0x2748774cdf8eeb99ull,
    0x34b0bcb5e19b48a8ull, 0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull,
    0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull, 0x748f82ee5defb2fcull,
    0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
    0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull,
    0xc67178f2e372532bull, 0xca273eceea26619cull, 0xd186b8c721c0c207ull,
    0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull, 0x06f067aa72176fbaull,
    0x0a637dc5a2c898a6ull, 0x113f9804bef90daeull, 0x1b710b35131c471bull,
    0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull,
    0x431d67c49c100d4cull, 0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull,
    0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull,
};

inline u32 rotr32(u32 value, u32 count) {
    return (value >> count) | (value << (32 - count));
}

inline u64 rotr64(u64 value, u64 count) {
    return (value >> count) | (value << (64 - count));
}

inline u32 load_be32(const u8* p) {
    return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) |
           (static_cast<u32>(p[2]) << 8) | static_cast<u32>(p[3]);
}

inline u64 load_be64(const u8* p) {
    return (static_cast<u64>(load_be32(p)) << 32) | load_be32(p + 4);
}

inline void store_be32(u8* p, u32 value) {
    p[0] = static_cast<u8>(value >> 24);
    p[1] = static_cast<u8>(value >> 16);
    p[2] = static_cast<u8>(value >> 8);
    p[3] = static_cast<u8>(value);
}

inline void store_be64(u8* p, u64 value) {
    store_be32(p, static_cast<u32>(value >> 32));
    store_be32(p + 4, static_cast<u32>(value));
}

void sha256_block(u32 state[8], const u8 block[64]) {
    u32 w[64];
    for (usize i = 0; i < 16; ++i) w[i] = load_be32(block + i * 4);
    for (usize i = 16; i < 64; ++i) {
        const u32 s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^
                       (w[i - 15] >> 3);
        const u32 s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^
                       (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    u32 a = state[0], b = state[1], c = state[2], d = state[3];
    u32 e = state[4], f = state[5], g = state[6], h = state[7];
    for (usize i = 0; i < 64; ++i) {
        const u32 s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        const u32 ch = (e & f) ^ (~e & g);
        const u32 temp1 = h + s1 + ch + K256[i] + w[i];
        const u32 s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        const u32 maj = (a & b) ^ (a & c) ^ (b & c);
        const u32 temp2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

void sha512_block(u64 state[8], const u8 block[128]) {
    u64 w[80];
    for (usize i = 0; i < 16; ++i) w[i] = load_be64(block + i * 8);
    for (usize i = 16; i < 80; ++i) {
        const u64 s0 = rotr64(w[i - 15], 1) ^ rotr64(w[i - 15], 8) ^
                       (w[i - 15] >> 7);
        const u64 s1 = rotr64(w[i - 2], 19) ^ rotr64(w[i - 2], 61) ^
                       (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    u64 a = state[0], b = state[1], c = state[2], d = state[3];
    u64 e = state[4], f = state[5], g = state[6], h = state[7];
    for (usize i = 0; i < 80; ++i) {
        const u64 s1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
        const u64 ch = (e & f) ^ (~e & g);
        const u64 temp1 = h + s1 + ch + K512[i] + w[i];
        const u64 s0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
        const u64 maj = (a & b) ^ (a & c) ^ (b & c);
        const u64 temp2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

} // namespace

void sha256(const void* data, usize length, u8 out[32]) {
    u32 state[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    const u8* bytes = static_cast<const u8*>(data);

    usize offset = 0;
    for (; offset + 64 <= length; offset += 64) {
        sha256_block(state, bytes + offset);
    }

    u8 tail[128];
    const usize remaining = length - offset;
    if (remaining != 0) memcpy(tail, bytes + offset, remaining);
    tail[remaining] = 0x80;
    const usize padded = remaining + 1 <= 56 ? 64 : 128;
    for (usize i = remaining + 1; i < padded; ++i) tail[i] = 0;

    const u64 bits = static_cast<u64>(length) * 8;
    store_be64(tail + padded - 8, bits);
    sha256_block(state, tail);
    if (padded == 128) sha256_block(state, tail + 64);

    for (usize i = 0; i < 8; ++i) store_be32(out + i * 4, state[i]);
}

void sha512(const void* data, usize length, u8 out[64]) {
    u64 state[8] = {
        0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull,
        0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull,
        0x510e527fade682d1ull, 0x9b05688c2b3e6c1full,
        0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull,
    };
    const u8* bytes = static_cast<const u8*>(data);

    usize offset = 0;
    for (; offset + 128 <= length; offset += 128) {
        sha512_block(state, bytes + offset);
    }

    u8 tail[256];
    const usize remaining = length - offset;
    if (remaining != 0) memcpy(tail, bytes + offset, remaining);
    tail[remaining] = 0x80;
    const usize padded = remaining + 1 <= 112 ? 128 : 256;
    for (usize i = remaining + 1; i < padded; ++i) tail[i] = 0;

    // The length is a 128-bit big-endian integer.  Account passwords fit in
    // the low 64 bits, so the high half stays zero.
    const u64 bits = static_cast<u64>(length) * 8;
    store_be64(tail + padded - 8, bits);
    sha512_block(state, tail);
    if (padded == 256) sha512_block(state, tail + 128);

    for (usize i = 0; i < 8; ++i) store_be64(out + i * 8, state[i]);
}

} // namespace crypto
