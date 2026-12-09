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
// the host's random salt, 100,000 rounds) -- the salt was fixed until 2026-12-09.
// What remains: whoever a guest dials gets the guest's proof, so a WEAK password can
// be guessed offline from it (a generated 12-character code cannot). Only a PAKE
// would close that; CNG has none, and hand-rolled crypto is the bigger risk.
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
// The host's Steam invite code (2026-12-09): a second secret, accepted only on connections that
// came through this host's own Steam link -- so the invite Steam shows to friends no longer carries
// the password, and the code is useless for a direct-IP join.
void AuthSetInvite(const char* code);
bool AuthHaveInvite();
// The host's salt for key derivation: random, once per run. The host sends it after its hello
// ("DDS1" record); a guest derives its key with it before proving anything.
const uint8_t* AuthHostSalt();
constexpr int kSecretPassword = 0;
constexpr int kSecretInvite = 1;
// key = PBKDF2-SHA256(secret, salt, 100,000 rounds), cached per (secret, salt). False: no secret.
bool AuthKey(int which, const uint8_t salt[32], uint8_t key[32]);

// A code to use as the password: 12 characters from 31 that cannot be misread,
// in groups of four (about 59 bits). Generated, so nobody's real password ends
// up in a game's settings file.
void AuthNewCode(char* out, size_t cap);

void AuthRandom(uint8_t* out, size_t n);

// HMAC-SHA256(key, label || a || b), 32 bytes.
void AuthProof(const uint8_t key[32], const char* label, const uint8_t a[32], const uint8_t b[32],
               uint8_t out[32]);
bool AuthSame(const uint8_t* a, const uint8_t* b, size_t n);   // constant time

// One direction-pair of a link.
struct AuthCipher {
    void* send = nullptr;       // BCRYPT_KEY_HANDLE
    void* recv = nullptr;
    uint64_t send_ctr = 0;
    uint64_t recv_ctr = 0;
};
// host: true on the host's side of the link.
bool AuthCipherStart(AuthCipher* c, const uint8_t key[32], bool host, const uint8_t nhost[32],
                     const uint8_t nguest[32]);
void AuthCipherStop(AuthCipher* c);

// Wire record: [u32 length of the rest][u64 counter][ciphertext][16-byte tag].
constexpr int kAuthOverhead = 4 + 8 + 16;
// Appends one sealed record of `plain` to `out`.
bool AuthSeal(AuthCipher* c, const void* plain, int len, std::vector<char>* out);
// body: a record without its length word. Writes the plaintext (len - 24 bytes)
// to `plain`. False if it was not the next record or was changed on the way.
bool AuthOpen(AuthCipher* c, const char* body, int len, char* plain);

} // namespace ddc
