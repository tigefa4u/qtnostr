#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace nostr {

struct Event {
    QString id;
    QString pubkey;
    qint64 createdAt = 0;
    int kind = 0;
    QList<QStringList> tags;
    QString content;
    QString sig;

    QJsonObject toJson() const;
    static Event fromJson(const QJsonObject &object, bool *ok = nullptr);

    // NIP-01 canonical serialization: [0,pubkey,created_at,kind,tags,content].
    QString serializeForId() const;
    QString computeId() const;
    bool verifyId() const;
    bool verifySignature() const;

    static Event createSigned(int kind, const QString &content, const QList<QStringList> &tags,
                              const QByteArray &seckey, qint64 createdAt = 0, bool *ok = nullptr);
};

QString jsonEscape(const QString &text);
bool isValidEventId(const QString &id);
bool isValidPubkey(const QString &pubkey);

} // namespace nostr
