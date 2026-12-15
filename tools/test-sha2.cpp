/* Wnka-Software | MIT License | Copyright (c) 2026 Wnka-Software */
// Host-side known-answer tests for kernel/src/crypto/sha2.cpp.
//   g++ -std=c++20 -O2 -Ikernel/include tools/test-sha2.cpp \
//       kernel/src/crypto/sha2.cpp -o /tmp/opencode/test-sha2 && /tmp/opencode/test-sha2
#include "crypto/sha2.h"

#include <cstdio>
#include <cstring>

namespace {

int failures = 0;

void to_hex(const unsigned char* bytes, unsigned length, char* out) {
    static const char digits[] = "0123456789abcdef";
    for (unsigned i = 0; i < length; ++i) {
        out[i * 2] = digits[bytes[i] >> 4];
        out[i * 2 + 1] = digits[bytes[i] & 15];
    }
    out[length * 2] = '\0';
}

void check256(const char* label, const char* input, const char* expected) {
    unsigned char digest[32];
    char hex[65];
    crypto::sha256(input, std::strlen(input), digest);
    to_hex(digest, 32, hex);
    if (std::strcmp(hex, expected) != 0) {
        std::printf("FAIL  %s\n      got %s\n      exp %s\n", label, hex, expected);
        ++failures;
    } else {
        std::printf("PASS  %s\n", label);
    }
}

void check512(const char* label, const char* input, const char* expected) {
    unsigned char digest[64];
    char hex[129];
    crypto::sha512(input, std::strlen(input), digest);
    to_hex(digest, 64, hex);
    if (std::strcmp(hex, expected) != 0) {
        std::printf("FAIL  %s\n      got %s\n      exp %s\n", label, hex, expected);
        ++failures;
    } else {
        std::printf("PASS  %s\n", label);
    }
}

} // namespace

int main() {
    check256("sha256 empty",
             "",
             "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    check256("sha256 abc",
             "abc",
             "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    check256("sha256 448-bit message",
             "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
             "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    check512("sha512 empty",
             "",
             "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
             "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");
    check512("sha512 abc",
             "abc",
             "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
             "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    check512("sha512 896-bit message",
             "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
             "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
             "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
             "501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909");

    if (failures != 0) {
        std::printf("\n%d SHA-2 test(s) failed\n", failures);
        return 1;
    }
    std::printf("\nSHA-2 PASS\n");
    return 0;
}
