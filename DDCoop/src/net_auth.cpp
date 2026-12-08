// net_auth.cpp -- see net_auth.h.

#include "net_auth.h"

#include <windows.h>
#include <bcrypt.h>
#include <cstring>
#include <string>

#pragma comment(lib, "bcrypt.lib")

namespace ddc {
namespace {

const char kSalt[] = "DDCoop/direct-ip/v1";
constexpr ULONGLONG kRounds = 100000;

std::string g_password;     // normalised
uint8_t g_key[32] = {};
bool g_have_key = false;

BCRYPT_ALG_HANDLE HmacAlg() {
    static BCRYPT_ALG_HANDLE h = nullptr;
    if (!h) {
        BCryptOpenAlgorithmProvider(&h, BCRYPT_SHA256_ALGORITHM, nullptr,
                                    BCRYPT_ALG_HANDLE_HMAC_FLAG);
    }
    return h;
}

BCRYPT_ALG_HANDLE AesGcm() {
    static BCRYPT_ALG_HANDLE h = nullptr;
    if (!h && BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&h, BCRYPT_AES_ALGORITHM, nullptr, 0))) {
        BCryptSetProperty(h, BCRYPT_CHAINING_MODE,
                          reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                          sizeof(BCRYPT_CHAIN_MODE_GCM), 0);
    }
    return h;
}

void Hmac(const uint8_t* key, size_t key_len, const void* data, size_t len, uint8_t out[32]) {
    memset(out, 0, 32);
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (!BCRYPT_SUCCESS(BCryptCreateHash(HmacAlg(), &hash, nullptr, 0, const_cast<PUCHAR>(key),
                                         static_cast<ULONG>(key_len), 0))) {
        return;
    }
    BCryptHashData(hash, static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(len), 0);
    BCryptFinishHash(hash, out, 32, 0);
    BCryptDestroyHash(hash);
}

void* MakeKey(const uint8_t k[32]) {
    BCRYPT_KEY_HANDLE key = nullptr;
    if (!BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(AesGcm(), &key, nullptr, 0,
                                                   const_cast<PUCHAR>(k), 32, 0))) {
        return nullptr;
    }
    return key;
}

void NonceFor(uint64_t ctr, uint8_t nonce[12]) {
    memset(nonce, 0, 12);
    memcpy(nonce + 4, &ctr, 8);
}

} // namespace

void AuthSetPassword(const char* typed) {
    std::string norm;
    for (const char* c = typed ? typed : ""; *c; ++c) {
        if (*c == ' ' || *c == '\t' || *c == '-') continue;
        norm += (*c >= 'a' && *c <= 'z') ? static_cast<char>(*c - 'a' + 'A') : *c;
    }
    if (g_have_key && norm == g_password) return;
    g_password = norm;
    g_have_key = false;
    if (norm.empty()) return;
    // Once per password, not per connection: a flood of dials costs the host an
    // HMAC each, not 100,000 rounds.
    if (BCRYPT_SUCCESS(BCryptDeriveKeyPBKDF2(
            HmacAlg(), reinterpret_cast<PUCHAR>(const_cast<char*>(norm.data())),
            static_cast<ULONG>(norm.size()), reinterpret_cast<PUCHAR>(const_cast<char*>(kSalt)),
            static_cast<ULONG>(sizeof(kSalt) - 1), kRounds, g_key, sizeof(g_key), 0))) {
        g_have_key = true;
    }
}

bool AuthHavePassword() { return g_have_key; }

void AuthRandom(uint8_t* out, size_t n) {
    BCryptGenRandom(nullptr, out, static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
}

void AuthNewCode(char* out, size_t cap) {
    static const char kAlphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ2345679";
    const size_t n = sizeof(kAlphabet) - 1;
    std::string code;
    for (int i = 0; i < 12; ++i) {
        if (i && i % 4 == 0) code += '-';
        uint32_t r = 0;
        do { AuthRandom(reinterpret_cast<uint8_t*>(&r), sizeof(r)); }
        while (r >= 0xFFFFFFFFu - 0xFFFFFFFFu % n);     // no bias toward the first letters
        code += kAlphabet[r % n];
    }
    strncpy_s(out, cap, code.c_str(), _TRUNCATE);
}

void AuthProof(const char* label, const uint8_t a[32], const uint8_t b[32], uint8_t out[32]) {
    std::string buf(label);
    buf.append(reinterpret_cast<const char*>(a), 32);
    buf.append(reinterpret_cast<const char*>(b), 32);
    Hmac(g_key, sizeof(g_key), buf.data(), buf.size(), out);
}

bool AuthSame(const uint8_t* a, const uint8_t* b, size_t n) {
    uint8_t d = 0;
    for (size_t i = 0; i < n; ++i) d |= static_cast<uint8_t>(a[i] ^ b[i]);
    return d == 0;
}

bool AuthCipherStart(AuthCipher* c, bool host, const uint8_t nhost[32], const uint8_t nguest[32]) {
    AuthCipherStop(c);
    uint8_t h2g[32], g2h[32];
    AuthProof("key|h2g|", nhost, nguest, h2g);
    AuthProof("key|g2h|", nhost, nguest, g2h);
    c->send = MakeKey(host ? h2g : g2h);
    c->recv = MakeKey(host ? g2h : h2g);
    SecureZeroMemory(h2g, sizeof(h2g));
    SecureZeroMemory(g2h, sizeof(g2h));
    c->send_ctr = c->recv_ctr = 0;
    if (!c->send || !c->recv) {
        AuthCipherStop(c);
        return false;
    }
    return true;
}

void AuthCipherStop(AuthCipher* c) {
    if (c->send) BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(c->send));
    if (c->recv) BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(c->recv));
    c->send = c->recv = nullptr;
    c->send_ctr = c->recv_ctr = 0;
}

bool AuthSeal(AuthCipher* c, const void* plain, int len, std::vector<char>* out) {
    if (!c->send || len < 0) return false;
    const uint64_t ctr = c->send_ctr++;
    const uint32_t body = static_cast<uint32_t>(8 + len + 16);
    const size_t at = out->size();
    out->resize(at + 4 + body);
    char* p = out->data() + at;
    memcpy(p, &body, 4);
    memcpy(p + 4, &ctr, 8);
    uint8_t nonce[12];
    NonceFor(ctr, nonce);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce;
    info.cbNonce = sizeof(nonce);
    info.pbTag = reinterpret_cast<PUCHAR>(p + 12 + len);
    info.cbTag = 16;
    ULONG done = 0;
    const NTSTATUS st = BCryptEncrypt(static_cast<BCRYPT_KEY_HANDLE>(c->send),
                                      static_cast<PUCHAR>(const_cast<void*>(plain)),
                                      static_cast<ULONG>(len), &info, nullptr, 0,
                                      reinterpret_cast<PUCHAR>(p + 12), static_cast<ULONG>(len),
                                      &done, 0);
    if (!BCRYPT_SUCCESS(st)) {
        out->resize(at);
        return false;
    }
    return true;
}

bool AuthOpen(AuthCipher* c, const char* body, int len, char* plain) {
    if (!c->recv || len < 24) return false;
    uint64_t ctr = 0;
    memcpy(&ctr, body, 8);
    if (ctr != c->recv_ctr) return false;
    const int n = len - 24;
    uint8_t nonce[12];
    NonceFor(ctr, nonce);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce;
    info.cbNonce = sizeof(nonce);
    info.pbTag = reinterpret_cast<PUCHAR>(const_cast<char*>(body + 8 + n));
    info.cbTag = 16;
    ULONG done = 0;
    const NTSTATUS st = BCryptDecrypt(static_cast<BCRYPT_KEY_HANDLE>(c->recv),
                                      reinterpret_cast<PUCHAR>(const_cast<char*>(body + 8)),
                                      static_cast<ULONG>(n), &info, nullptr, 0,
                                      reinterpret_cast<PUCHAR>(plain), static_cast<ULONG>(n), &done, 0);
    if (!BCRYPT_SUCCESS(st)) return false;
    ++c->recv_ctr;
    return true;
}

} // namespace ddc
