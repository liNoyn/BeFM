#include "core/crypto/AesGcm.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#endif

#include <cstring>
#include <random>

namespace svc::core::crypto {

namespace {

#ifdef _WIN32
struct AlgHandle {
    BCRYPT_ALG_HANDLE h = nullptr;
    ~AlgHandle() {
        if (h) BCryptCloseAlgorithmProvider(h, 0);
    }
};

struct KeyHandle {
    BCRYPT_KEY_HANDLE h = nullptr;
    ~KeyHandle() {
        if (h) BCryptDestroyKey(h);
    }
};

bool openAesGcmAlg(AlgHandle& alg) {
    if (BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0) return false;
    wchar_t const mode[] = BCRYPT_CHAIN_MODE_GCM;
    if (BCryptSetProperty(
            alg.h,
            BCRYPT_CHAINING_MODE,
            reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(mode)),
            sizeof(mode),
            0
        )
        < 0) {
        return false;
    }
    return true;
}

// The provider configuration is fixed. Reuse it across packets on this
// thread, while keeping the individual packet keys and nonces independent.
BCRYPT_ALG_HANDLE aesProvider() {
    static thread_local AlgHandle provider;
    if (!provider.h && !openAesGcmAlg(provider)) {
        if (provider.h) BCryptCloseAlgorithmProvider(provider.h, 0);
        provider.h = nullptr;
    }
    return provider.h;
}

bool fillRandomBytes(uint8_t* dst, std::size_t len) {
    if (BCryptGenRandom(nullptr, dst, static_cast<ULONG>(len), BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0) {
        return true;
    }
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    for (std::size_t i = 0; i < len; ++i) dst[i] = static_cast<uint8_t>(rng() & 0xFF);
    return true;
}
#endif

} // namespace

Aes128Gcm::Key Aes128Gcm::generateRandomKey() {
    Key key{};
#ifdef _WIN32
    fillRandomBytes(key.data(), key.size());
#endif
    return key;
}

Aes128Gcm::Key Aes128Gcm::deriveSessionKey(std::string_view masterSecret, std::span<uint8_t const> context) {
    Key out{};
#ifdef _WIN32
    BCRYPT_ALG_HANDLE  hAlg  = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) >= 0) {
        std::array<uint8_t, 32> digest{};
        PUCHAR const            secretPtr =
            masterSecret.empty() ? nullptr : reinterpret_cast<PUCHAR>(const_cast<char*>(masterSecret.data()));
        if (BCryptCreateHash(hAlg, &hHash, nullptr, 0, secretPtr, static_cast<ULONG>(masterSecret.size()), 0) >= 0) {
            if (!context.empty()) {
                BCryptHashData(hHash, const_cast<PUCHAR>(context.data()), static_cast<ULONG>(context.size()), 0);
            }
            if (BCryptFinishHash(hHash, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0) {
                std::memcpy(out.data(), digest.data(), out.size());
            }
            BCryptDestroyHash(hHash);
        }
        BCryptCloseAlgorithmProvider(hAlg, 0);
    }
#else
    (void)masterSecret;
    (void)context;
#endif
    return out;
}

std::optional<std::vector<uint8_t>> Aes128Gcm::encrypt(
    Key const&               key,
    std::span<uint8_t const> aad,
    std::span<uint8_t const> plaintext
) {
#ifdef _WIN32
    auto const alg = aesProvider();
    if (!alg) return std::nullopt;

    KeyHandle kh;
    if (BCryptGenerateSymmetricKey(
            alg,
            &kh.h,
            nullptr,
            0,
            const_cast<PUCHAR>(key.data()),
            static_cast<ULONG>(key.size()),
            0
        )
        < 0) {
        return std::nullopt;
    }

    std::vector<uint8_t> out(kNonceBytes + kTagBytes + plaintext.size());
    uint8_t*             noncePtr  = out.data();
    uint8_t*             tagPtr    = out.data() + kNonceBytes;
    uint8_t*             cipherPtr = out.data() + kNonceBytes + kTagBytes;

    fillRandomBytes(noncePtr, kNonceBytes);

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce   = noncePtr;
    authInfo.cbNonce   = static_cast<ULONG>(kNonceBytes);
    authInfo.pbAuthData = aad.empty() ? nullptr : const_cast<PUCHAR>(aad.data());
    authInfo.cbAuthData = static_cast<ULONG>(aad.size());
    authInfo.pbTag     = tagPtr;
    authInfo.cbTag     = static_cast<ULONG>(kTagBytes);

    ULONG cbResult = 0;
    NTSTATUS const status = BCryptEncrypt(
        kh.h,
        plaintext.empty() ? nullptr : const_cast<PUCHAR>(plaintext.data()),
        static_cast<ULONG>(plaintext.size()),
        &authInfo,
        nullptr,
        0,
        plaintext.empty() ? nullptr : cipherPtr,
        static_cast<ULONG>(plaintext.size()),
        &cbResult,
        0
    );
    if (status < 0 || cbResult != plaintext.size()) return std::nullopt;
    return out;
#else
    (void)key;
    (void)aad;
    (void)plaintext;
    return std::nullopt;
#endif
}

std::optional<std::vector<uint8_t>> Aes128Gcm::decrypt(
    Key const&               key,
    std::span<uint8_t const> aad,
    std::span<uint8_t const> sealed
) {
#ifdef _WIN32
    if (sealed.size() < kNonceBytes + kTagBytes) return std::nullopt;

    auto const alg = aesProvider();
    if (!alg) return std::nullopt;

    KeyHandle kh;
    if (BCryptGenerateSymmetricKey(
            alg,
            &kh.h,
            nullptr,
            0,
            const_cast<PUCHAR>(key.data()),
            static_cast<ULONG>(key.size()),
            0
        )
        < 0) {
        return std::nullopt;
    }

    uint8_t const*    noncePtr  = sealed.data();
    uint8_t const*    tagPtr    = sealed.data() + kNonceBytes;
    uint8_t const*    cipherPtr = sealed.data() + kNonceBytes + kTagBytes;
    std::size_t const cipherLen = sealed.size() - kNonceBytes - kTagBytes;

    std::vector<uint8_t> plain(cipherLen);

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce    = const_cast<PUCHAR>(noncePtr);
    authInfo.cbNonce    = static_cast<ULONG>(kNonceBytes);
    authInfo.pbAuthData = aad.empty() ? nullptr : const_cast<PUCHAR>(aad.data());
    authInfo.cbAuthData = static_cast<ULONG>(aad.size());
    authInfo.pbTag      = const_cast<PUCHAR>(tagPtr);
    authInfo.cbTag      = static_cast<ULONG>(kTagBytes);

    ULONG cbResult = 0;
    NTSTATUS const status = BCryptDecrypt(
        kh.h,
        cipherLen == 0 ? nullptr : const_cast<PUCHAR>(cipherPtr),
        static_cast<ULONG>(cipherLen),
        &authInfo,
        nullptr,
        0,
        cipherLen == 0 ? nullptr : plain.data(),
        static_cast<ULONG>(cipherLen),
        &cbResult,
        0
    );
    if (status < 0 || cbResult != cipherLen) return std::nullopt;
    return plain;
#else
    (void)key;
    (void)aad;
    (void)sealed;
    return std::nullopt;
#endif
}

} // namespace svc::core::crypto
