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

struct Entity {
    QString hrp;
    QByteArray data;
    QByteArray pubkey;
    QByteArray eventId;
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
// Accepts npub/nsec/note/nevent/nprofile, or raw 64-character hex.
Entity parseInput(const QString &text);

} // namespace nostr
