#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

// Self-contained Nostr cryptography on Qt's base primitives: secp256k1
// arithmetic, BIP-340 Schnorr signatures, and NIP-19 bech32 entities.
namespace nostr {

QByteArray hexToBytes(const QString &hex, bool *ok = nullptr);
QString bytesToHex(const QByteArray &bytes);
bool isValidHex(const QString &hex, int expectedBytes);

bool createSeckey(QByteArray *seckey);
bool derivePubkey(const QByteArray &seckey, QByteArray *pubkey);
bool signSchnorr(const QByteArray &msg32, const QByteArray &seckey, QByteArray *sig64,
                 const QByteArray &aux32 = {});
bool verifySchnorr(const QByteArray &msg32, const QByteArray &pubkey32, const QByteArray &sig64);

// NIP-04 (AES-256-CBC) and NIP-44 v2 (ChaCha20 + HMAC-SHA256) encryption.
bool ecdhSharedX(const QByteArray &seckey, const QByteArray &pubkey32, QByteArray *sharedX);
bool nip04Encrypt(const QString &plaintext, const QByteArray &seckey, const QByteArray &pubkey32,
                  QString *payload);
bool nip04Decrypt(const QString &payload, const QByteArray &seckey, const QByteArray &pubkey32,
                  QString *plaintext);
bool nip44Encrypt(const QString &plaintext, const QByteArray &seckey, const QByteArray &pubkey32,
                  QString *payload, const QByteArray &nonce = {});
bool nip44Decrypt(const QString &payload, const QByteArray &seckey, const QByteArray &pubkey32,
                  QString *plaintext);

struct Entity {
    QString hrp;
    QByteArray data;
    QByteArray pubkey;
    QByteArray eventId;
    QString identifier; // naddr: the "d" tag value of the addressable event
    QStringList relays;
    int kind = -1;
    bool valid = false;
};

QString encodeBech32(const QString &hrp, const QByteArray &data);
Entity decodeBech32(const QString &text);
QString encodeNpub(const QByteArray &pubkey);
QString encodeNsec(const QByteArray &seckey);
QString encodeNote(const QByteArray &eventId);
QString encodeNevent(const QByteArray &eventId, const QStringList &relays = {},
                     const QByteArray &author = {});
QString encodeNprofile(const QByteArray &pubkey, const QStringList &relays = {});
// NIP-19 naddr: the coordinate of an addressable event (kind:pubkey:d).
QString encodeNaddr(int kind, const QByteArray &pubkey, const QString &identifier,
                    const QStringList &relays = {});
// NIP-49 encrypted private keys (scrypt + XChaCha20-Poly1305).
QString encryptNcryptsec(const QByteArray &seckey, const QString &password, quint8 logN = 16);
bool decryptNcryptsec(const QString &token, const QString &password, QByteArray *seckey);

// Accepts npub/nsec/note/nevent/nprofile, or raw 64-character hex.
Entity parseInput(const QString &text);

} // namespace nostr
