#pragma once

#include <array>
#include <cstddef>
#include <cstring>
#include <openssl/crypto.h>
#include <openssl/evp.h>

namespace quesail {

inline constexpr std::size_t kMySqlNativePasswordScrambleLength = 20;

// Computes the 20-byte MySQL 4.1+ `mysql_native_password` authentication token:
//   SHA1(password) XOR SHA1(challenge[0..19] || SHA1(SHA1(password)))
// Returns false if challenge is null/shorter than 20 bytes, password pointer is
// null with non-zero length, or OpenSSL SHA-1 fails.
inline bool computeMySqlNativePasswordScramble(
    const unsigned char* password,
    std::size_t passwordLen,
    const unsigned char* challenge,
    std::size_t challengeLen,
    std::array<unsigned char, kMySqlNativePasswordScrambleLength>& out) noexcept {
    out.fill(0);
    if (!challenge || challengeLen < kMySqlNativePasswordScrambleLength)
        return false;
    if (passwordLen > 0 && !password)
        return false;

    std::array<unsigned char, kMySqlNativePasswordScrambleLength> stage1{};
    std::array<unsigned char, kMySqlNativePasswordScrambleLength> stage2{};
    std::array<unsigned char, kMySqlNativePasswordScrambleLength * 2> combined{};
    std::array<unsigned char, kMySqlNativePasswordScrambleLength> challengeHash{};

    auto cleanseAll = [&]() noexcept {
        OPENSSL_cleanse(stage1.data(), stage1.size());
        OPENSSL_cleanse(stage2.data(), stage2.size());
        OPENSSL_cleanse(combined.data(), combined.size());
        OPENSSL_cleanse(challengeHash.data(), challengeHash.size());
    };

    const EVP_MD* sha1 = EVP_sha1();
    if (!sha1) {
        cleanseAll();
        return false;
    }

    unsigned int digestLen = 0;
    const unsigned char emptyByte = 0;
    const unsigned char* pwData = passwordLen > 0 ? password : &emptyByte;
    if (EVP_Digest(pwData, passwordLen, stage1.data(), &digestLen, sha1, nullptr) != 1 ||
        digestLen != kMySqlNativePasswordScrambleLength) {
        cleanseAll();
        return false;
    }

    digestLen = 0;
    if (EVP_Digest(stage1.data(), stage1.size(), stage2.data(), &digestLen, sha1, nullptr) != 1 ||
        digestLen != kMySqlNativePasswordScrambleLength) {
        cleanseAll();
        return false;
    }

    std::memcpy(combined.data(), challenge, kMySqlNativePasswordScrambleLength);
    std::memcpy(combined.data() + kMySqlNativePasswordScrambleLength, stage2.data(),
                kMySqlNativePasswordScrambleLength);

    digestLen = 0;
    if (EVP_Digest(combined.data(), combined.size(), challengeHash.data(), &digestLen, sha1, nullptr) != 1 ||
        digestLen != kMySqlNativePasswordScrambleLength) {
        cleanseAll();
        return false;
    }

    for (std::size_t i = 0; i < kMySqlNativePasswordScrambleLength; ++i)
        out[i] = static_cast<unsigned char>(stage1[i] ^ challengeHash[i]);

    cleanseAll();
    return true;
}

}  // namespace quesail
