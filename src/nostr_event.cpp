#include "nostr_event.h"

#include "nostr_crypto.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonArray>

namespace nostr {

QString jsonEscape(const QString &text) {
    QString out;
    out.reserve(text.size() + 2);
    out += QLatin1Char('"');
    for (const QChar ch : text) {
        const ushort code = ch.unicode();
        switch (code) {
        case '"': out += QStringLiteral("\\\""); break;
        case '\\': out += QStringLiteral("\\\\"); break;
        case '\b': out += QStringLiteral("\\b"); break;
        case '\f': out += QStringLiteral("\\f"); break;
        case '\n': out += QStringLiteral("\\n"); break;
        case '\r': out += QStringLiteral("\\r"); break;
        case '\t': out += QStringLiteral("\\t"); break;
        default:
            if (code < 0x20) {
                out += QStringLiteral("\\u%1").arg(code, 4, 16, QLatin1Char('0'));
            } else {
                out += ch;
            }
        }
    }
    out += QLatin1Char('"');
    return out;
}

bool isValidEventId(const QString &id) { return isValidHex(id, 32); }
bool isValidPubkey(const QString &pubkey) { return isValidHex(pubkey, 32); }

QString Event::serializeForId() const {
    QString out = QStringLiteral("[0,");
    out += jsonEscape(pubkey);
    out += QLatin1Char(',');
    out += QString::number(createdAt);
    out += QLatin1Char(',');
    out += QString::number(kind);
    out += QStringLiteral(",[");
    for (int i = 0; i < tags.size(); ++i) {
        if (i)
            out += QLatin1Char(',');
        out += QLatin1Char('[');
        const QStringList &tag = tags.at(i);
        for (int j = 0; j < tag.size(); ++j) {
            if (j)
                out += QLatin1Char(',');
            out += jsonEscape(tag.at(j));
        }
        out += QLatin1Char(']');
    }
    out += QStringLiteral("],");
    out += jsonEscape(content);
    out += QLatin1Char(']');
    return out;
}

QString Event::computeId() const {
    return bytesToHex(QCryptographicHash::hash(serializeForId().toUtf8(), QCryptographicHash::Sha256));
}

bool Event::verifyId() const { return computeId() == id; }

bool Event::verifySignature() const {
    bool ok = false;
    const QByteArray msg = hexToBytes(id, &ok);
    if (!ok || msg.size() != 32)
        return false;
    const QByteArray pub = hexToBytes(pubkey, &ok);
    if (!ok || pub.size() != 32)
        return false;
    const QByteArray signature = hexToBytes(sig, &ok);
    if (!ok || signature.size() != 64)
        return false;
    return verifySchnorr(msg, pub, signature);
}

QJsonObject Event::toJson() const {
    QJsonObject object;
    object.insert(QStringLiteral("id"), id);
    object.insert(QStringLiteral("pubkey"), pubkey);
    object.insert(QStringLiteral("created_at"), createdAt);
    object.insert(QStringLiteral("kind"), kind);
    QJsonArray tagArray;
    for (const QStringList &tag : tags) {
        QJsonArray inner;
        for (const QString &value : tag)
            inner.append(value);
        tagArray.append(inner);
    }
    object.insert(QStringLiteral("tags"), tagArray);
    object.insert(QStringLiteral("content"), content);
    object.insert(QStringLiteral("sig"), sig);
    return object;
}

Event Event::fromJson(const QJsonObject &object, bool *ok) {
    Event event;
    bool valid = true;
    const auto fail = [&] {
        valid = false;
    };
    if (!object.value(QStringLiteral("id")).isString() || !isValidEventId(object.value(QStringLiteral("id")).toString()))
        fail();
    if (!object.value(QStringLiteral("pubkey")).isString() || !isValidPubkey(object.value(QStringLiteral("pubkey")).toString()))
        fail();
    if (!object.value(QStringLiteral("sig")).isString() || !isValidHex(object.value(QStringLiteral("sig")).toString(), 64))
        fail();
    if (!object.value(QStringLiteral("created_at")).isDouble())
        fail();
    if (!object.value(QStringLiteral("kind")).isDouble())
        fail();
    if (!object.value(QStringLiteral("content")).isString())
        fail();
    if (!object.value(QStringLiteral("tags")).isArray())
        fail();
    if (!valid) {
        if (ok)
            *ok = false;
        return event;
    }
    event.id = object.value(QStringLiteral("id")).toString().toLower();
    event.pubkey = object.value(QStringLiteral("pubkey")).toString().toLower();
    event.sig = object.value(QStringLiteral("sig")).toString().toLower();
    event.createdAt = static_cast<qint64>(object.value(QStringLiteral("created_at")).toDouble());
    event.kind = object.value(QStringLiteral("kind")).toInt();
    event.content = object.value(QStringLiteral("content")).toString();
    if (event.createdAt < 0) {
        if (ok)
            *ok = false;
        return event;
    }
    for (const QJsonValue &tagValue : object.value(QStringLiteral("tags")).toArray()) {
        if (!tagValue.isArray())
            continue;
        QStringList tag;
        for (const QJsonValue &entry : tagValue.toArray()) {
            if (!entry.isString()) {
                tag.clear();
                break;
            }
            tag << entry.toString();
        }
        if (!tag.isEmpty())
            event.tags << tag;
    }
    if (ok)
        *ok = valid;
    return event;
}

Event Event::createSigned(int kind, const QString &content, const QList<QStringList> &tags,
                          const QByteArray &seckey, qint64 createdAt, bool *ok) {
    Event event;
    event.kind = kind;
    event.content = content;
    event.tags = tags;
    event.createdAt = createdAt > 0 ? createdAt : QDateTime::currentSecsSinceEpoch();
    QByteArray pubkey;
    if (!derivePubkey(seckey, &pubkey)) {
        if (ok)
            *ok = false;
        return event;
    }
    event.pubkey = bytesToHex(pubkey);
    event.id = event.computeId();
    QByteArray signature;
    const QByteArray msg = hexToBytes(event.id);
    if (!signSchnorr(msg, seckey, &signature)) {
        if (ok)
            *ok = false;
        return event;
    }
    event.sig = bytesToHex(signature);
    if (ok)
        *ok = true;
    return event;
}

} // namespace nostr
