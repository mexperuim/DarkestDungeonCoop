#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ddc {

// A SESSION PASSWORD AND AN ENCRYPTED LINK (2026-10-23, user: "some users port
// forward and that can be dangerous to end point security if theres no
// encryption. do it like we did in menace co-op").
//
// Before this the host took ANY connection on its port and trusted every
// message: a stranger who found a forwarded port could join, give orders, send a
// campaign that a guest would load, and read the whole session in clear.
//
// THE HANDSHAKE, before any game message (net.cpp):
//   1. each side sends a fresh 32-byte random number (its nonce);
//   2. the guest proves it knows the password: HMAC(key, "proof|2|" Nhost Nguest);
//   3. the host checks that, and only then proves itself the same way ("proof|1|").
// The password never crosses the wire, a recorded handshake is useless next time
// (both nonces are fresh), and the guest knows it reached the real host. The host
// answers only a guest that has already proved itself, so a stranger dialling in
// gets nothing to try passwords against offline. key = PBKDF2-SHA256(password,
// fixed salt, 100,000 rounds).
//
// AFTER IT every message is sealed with AES-256-GCM, one key per direction
// (derived from the password key and both nonces) and a counter per direction as
// the GCM nonce. The receiver requires exactly the next counter, so a message
// cannot be read, changed, dropped, reordered or replayed without the link
// closing. That rule needs an ordered, reliable stream -- TCP, which this is.
//
// The crypto is Windows' own (CNG, bcrypt.dll): nothing hand-rolled, nothing
// shipped beside the mod.

// The password as typed: case, spaces and dashes do not matter (it is read out
// loud and typed by someone else). Derives the key once per password.
void AuthSetPassword(const char* typed);
bool AuthHavePassword();

// A code to use as the password: 12 characters from 31 that cannot be misread,
// in groups of four (about 59 bits). Generated, so nobody's real password ends
// up in a game's settings file.
void AuthNewCode(char* out, size_t cap);

void AuthRandom(uint8_t* out, size_t n);

// HMAC-SHA256(key, label || a || b), 32 bytes.
void AuthProof(const char* label, const uint8_t a[32], const uint8_t b[32], uint8_t out[32]);
bool AuthSame(const uint8_t* a, const uint8_t* b, size_t n);   // constant time

// One direction-pair of a link.
struct AuthCipher {
    void* send = nullptr;       // BCRYPT_KEY_HANDLE
    void* recv = nullptr;
    uint64_t send_ctr = 0;
    uint64_t recv_ctr = 0;
};
// host: true on the host's side of the link.
bool AuthCipherStart(AuthCipher* c, bool host, const uint8_t nhost[32], const uint8_t nguest[32]);
void AuthCipherStop(AuthCipher* c);

// Wire record: [u32 length of the rest][u64 counter][ciphertext][16-byte tag].
constexpr int kAuthOverhead = 4 + 8 + 16;
// Appends one sealed record of `plain` to `out`.
bool AuthSeal(AuthCipher* c, const void* plain, int len, std::vector<char>* out);
// body: a record without its length word. Writes the plaintext (len - 24 bytes)
// to `plain`. False if it was not the next record or was changed on the way.
bool AuthOpen(AuthCipher* c, const char* body, int len, char* plain);

} // namespace ddc
