#include "backend.h"

#include <QClipboard>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeDatabase>
#include <QMimeType>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <functional>

struct NostrMention {
    QString uri;
    QString hrp;
    QByteArray eventId;
    QByteArray pubkey;
    QStringList relays;
    QString identifier;
    int kind = -1;
    bool valid = false;
};

namespace {

constexpr int kNoteKind = 1;
constexpr int kProfileKind = 0;
constexpr int kContactsKind = 3;
constexpr int kEncryptedDmKind = 4;
constexpr int kSealKind = 13;
constexpr int kPrivateChatKind = 14;
constexpr int kPrivateFileKind = 15;
constexpr int kGiftWrapKind = 1059;
constexpr int kDeletionKind = 5;
constexpr int kRepostKind = 6;
constexpr int kGenericRepostKind = 16;
constexpr int kReactionKind = 7;
constexpr int kBadgeAwardKind = 8;
constexpr int kPictureKind = 20;
constexpr int kVideoKind = 21;
constexpr int kShortVideoKind = 22;
constexpr int kCommentKind = 1111;
constexpr int kFileMetadataKind = 1063;
constexpr int kReportKind = 1984;
constexpr int kHighlightKind = 9802;
constexpr int kMuteListKind = 10000;
constexpr int kBookmarkListKind = 10003;
constexpr int kBlossomListKind = 10063;
constexpr int kProfileBadgesKind = 10008;
constexpr int kLongFormKind = 30023;
constexpr int kEmojiKind = 30030;
constexpr int kBadgeDefinitionKind = 30009;
constexpr int kBadgeSetKind = 30008;
constexpr int kStatusKind = 30315;
constexpr int kAddressableVideoKind = 34235;
constexpr int kAddressableShortVideoKind = 34236;
constexpr int kRelayListKind = 10002;
constexpr int kDmInboxKind = 10050;
constexpr int kAuthKind = 22242;
constexpr int kBlossomAuthKind = 24242;
constexpr int kAddressableKindMin = 30000;
constexpr int kAddressableKindMax = 40000;
constexpr int kPublicFeedLimit = 100;
constexpr int kHashtagFeedLimit = 200;
constexpr int kUserFeedLimit = 100;
constexpr int kContactFetchLimit = 5;
constexpr int kPrivateFeedLimit = 100;
constexpr int kSentDmLimit = 50;
constexpr int kMaxEvents = 2000;
constexpr int kMaxMediaPerNote = 8;
constexpr int kMaxLinkPreviewsPerNote = 3;
constexpr int kMetaFeedLimit = 400;
constexpr int kSearchFeedLimit = 200;
constexpr int kMaxCustomEmoji = 400;
constexpr int kEventsPerFlush = 50;
constexpr int kEventFlushIntervalMs = 16;
constexpr int kLinkPreviewTimeoutMs = 8000;
constexpr qsizetype kMaxLinkPreviewBytes = 2 * 1024 * 1024;
constexpr qint64 kMaxUploadBytes = 100 * 1024 * 1024;
constexpr int kUploadAuthLifetimeSeconds = 300;
constexpr int kPublishTimeoutMs = 12000;
constexpr int kContactTimeoutMs = 12000;
constexpr int kLoadingTimeoutMs = 15000;

const QStringList kDefaultRelays{
    QStringLiteral("wss://relay.damus.io"),
    QStringLiteral("wss://nos.lol"),
    QStringLiteral("wss://relay.primal.net"),
};

const QString kDefaultBlossomServer = QStringLiteral("https://blossom.primal.net");

QString statePath(const QString &directory, const QString &name) {
    return directory + QLatin1Char('/') + name;
}

QJsonArray tagsToJson(const QList<QStringList> &tags) {
    QJsonArray array;
    for (const QStringList &tag : tags) {
        QJsonArray inner;
        for (const QString &value : tag)
            inner.append(value);
        array.append(inner);
    }
    return array;
}

QList<QStringList> tagsFromJson(const QJsonValue &value) {
    QList<QStringList> tags;
    for (const QJsonValue &entry : value.toArray()) {
        QStringList tag;
        for (const QJsonValue &item : entry.toArray())
            tag << item.toString();
        if (!tag.isEmpty())
            tags << tag;
    }
    return tags;
}

bool isAddressableKind(int kind) {
    return kind >= kAddressableKindMin && kind < kAddressableKindMax;
}

bool isFeedKind(int kind) {
    return kind == kNoteKind || kind == kCommentKind || kind == kLongFormKind
           || kind == kHighlightKind || kind == kPictureKind || kind == kVideoKind
           || kind == kShortVideoKind || kind == kAddressableVideoKind
           || kind == kAddressableShortVideoKind || kind == kFileMetadataKind;
}

bool hasProtectedTag(const QList<QStringList> &tags) {
    for (const QStringList &tag : tags) {
        if (!tag.isEmpty() && tag.first() == QLatin1String("-"))
            return true;
    }
    return false;
}

QString exactTagValue(const QList<QStringList> &tags, const QString &name) {
    for (const QStringList &tag : tags) {
        if (tag.size() >= 2 && tag.first() == name)
            return tag.at(1).trimmed();
    }
    return {};
}

bool isHttpUrl(const QString &text, QUrl *urlOut = nullptr) {
    const QUrl url(text.trimmed());
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || url.host().isEmpty() || (scheme != QLatin1String("http") && scheme != QLatin1String("https")))
        return false;
    if (urlOut)
        *urlOut = url;
    return true;
}

const QRegularExpression &urlPattern() {
    static const QRegularExpression pattern(QStringLiteral("https?://[^\\s<>\"']+"),
                                             QRegularExpression::CaseInsensitiveOption);
    return pattern;
}

const QRegularExpression &richPattern() {
    static const QRegularExpression pattern(
        QStringLiteral("(https?://[^\\s<>\"']+)|(nostr:[A-Za-z0-9]+)|(@?(?:npub|nprofile|note|nevent|naddr|nrelay)1[02-9ac-hj-np-z]+)|(#[\\p{L}\\p{N}_]+(?:-[\\p{L}\\p{N}_]+)*)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    return pattern;
}

QString nostrToken(const QRegularExpressionMatch &match) {
    return !match.captured(2).isEmpty() ? match.captured(2) : match.captured(3);
}

QString defaultNostrLabel(const NostrMention &mention);

NostrMention parseNostrMention(const QString &token) {
    NostrMention mention;
    QString encoded = token.trimmed();
    if (encoded.startsWith(QLatin1Char('@')))
        encoded = encoded.mid(1).trimmed();
    if (encoded.startsWith(QLatin1String("nostr:"), Qt::CaseInsensitive))
        encoded = encoded.mid(6).trimmed();
    if (encoded.isEmpty())
        return mention;
    const nostr::Entity entity = nostr::decodeBech32(encoded);
    if (!entity.valid || entity.hrp == QLatin1String("nsec")
        || entity.hrp == QLatin1String("hex") || entity.hrp == QLatin1String("hex64"))
        return mention;
    mention.uri = QStringLiteral("nostr:") + encoded.toLower();
    mention.hrp = entity.hrp;
    mention.eventId = entity.eventId;
    mention.pubkey = entity.pubkey;
    mention.relays = entity.relays;
    mention.kind = entity.kind;
    mention.identifier = entity.identifier;
    mention.valid = true;
    return mention;
}

bool nostrMentionBoundary(const QString &text, qsizetype start) {
    if (start <= 0)
        return true;
    const QChar previous = text.at(start - 1);
    return !(previous.isLetterOrNumber() || previous == QLatin1Char('_')
             || previous == QLatin1Char('/') || previous == QLatin1Char(':'));
}

bool hashtagBoundary(const QString &text, qsizetype start) {
    if (start <= 0)
        return true;
    const QChar previous = text.at(start - 1);
    return !(previous.isLetterOrNumber() || previous == QLatin1Char('_')
             || previous == QLatin1Char('/') || previous == QLatin1Char(':')
             || previous == QLatin1Char('&'));
}

QString normalizeHashtag(const QString &input) {
    QString value = input.trimmed();
    if (value.startsWith(QLatin1String("hashtag:"), Qt::CaseInsensitive))
        value = value.mid(8);
    value = QUrl::fromPercentEncoding(value.toUtf8()).trimmed();
    if (value.startsWith(QLatin1Char('#')))
        value = value.mid(1).trimmed();
    value = value.toLower();
    static const QRegularExpression valid(
        QStringLiteral("^[\\p{L}\\p{N}_]+(?:-[\\p{L}\\p{N}_]+)*$"),
        QRegularExpression::UseUnicodePropertiesOption);
    return valid.match(value).hasMatch() ? value : QString();
}

bool contentHasHashtag(const QString &content, const QString &hashtag) {
    auto matches = richPattern().globalMatch(content);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        if (!match.captured(1).isEmpty() || !nostrToken(match).isEmpty())
            continue;
        const QString raw = match.captured(4);
        if (raw.isEmpty() || !hashtagBoundary(content, match.capturedStart()))
            continue;
        if (raw.mid(1).toLower() == hashtag)
            return true;
    }
    return false;
}

bool eventHasHashtag(const QList<QStringList> &tags, const QString &content, const QString &hashtag) {
    const QString wanted = normalizeHashtag(hashtag);
    if (wanted.isEmpty())
        return false;
    for (const QStringList &tag : tags) {
        if (tag.size() >= 2 && tag.first().compare(QLatin1String("t"), Qt::CaseInsensitive) == 0
            && tag.at(1).trimmed().toLower() == wanted)
            return true;
    }
    return contentHasHashtag(content, wanted);
}

QList<NostrMention> mentionsIn(const QString &content) {
    QList<NostrMention> mentions;
    QSet<QString> seen;
    auto matches = richPattern().globalMatch(content);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        const QString token = nostrToken(match);
        if (!match.captured(1).isEmpty() || token.isEmpty()
            || !nostrMentionBoundary(content, match.capturedStart()))
            continue;
        const NostrMention mention = parseNostrMention(token);
        if (!mention.valid || seen.contains(mention.uri))
            continue;
        seen.insert(mention.uri);
        mentions.append(mention);
    }
    return mentions;
}

QString readableNoteText(const QString &content,
                         const std::function<QString(const NostrMention &)> &labelFor = {}) {
    QString out;
    qsizetype last = 0;
    auto matches = richPattern().globalMatch(content);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        const QString token = nostrToken(match);
        if (!match.captured(1).isEmpty() || token.isEmpty()
            || !nostrMentionBoundary(content, match.capturedStart()))
            continue;
        const NostrMention mention = parseNostrMention(token);
        if (!mention.valid)
            continue;
        out += content.mid(last, match.capturedStart() - last);
        out += labelFor ? labelFor(mention) : defaultNostrLabel(mention);
        last = match.capturedEnd();
    }
    out += content.mid(last);
    return out;
}

QString shortenEntity(const QString &text) {
    return text.size() > 18 ? text.left(10) + QChar(0x2026) + text.right(6) : text;
}

QString defaultNostrLabel(const NostrMention &mention) {
    if ((mention.hrp == QLatin1String("note") || mention.hrp == QLatin1String("nevent"))
        && mention.eventId.size() == 32)
        return QChar(0x2197) + QStringLiteral(" ") + shortenEntity(nostr::encodeNote(mention.eventId));
    if ((mention.hrp == QLatin1String("npub") || mention.hrp == QLatin1String("nprofile"))
        && mention.pubkey.size() == 32)
        return QLatin1Char('@') + shortenEntity(nostr::encodeNpub(mention.pubkey));
    return shortenEntity(mention.uri);
}

QString previewText(const QString &text, int maxChars = 320) {
    const QString trimmed = text.trimmed();
    if (trimmed.size() <= maxChars)
        return trimmed;
    return trimmed.left(maxChars).trimmed() + QChar(0x2026);
}

QString trimUrlEnd(const QString &url) {
    QString trimmed = url;
    while (!trimmed.isEmpty()) {
        const QChar last = trimmed.back();
        if (QStringLiteral(".,;:!?").contains(last)) {
            trimmed.chop(1);
        } else if ((last == QLatin1Char(')') && trimmed.count(QLatin1Char('(')) < trimmed.count(QLatin1Char(')')))
                   || (last == QLatin1Char(']') && trimmed.count(QLatin1Char('[')) < trimmed.count(QLatin1Char(']')))
                   || (last == QLatin1Char('}') && trimmed.count(QLatin1Char('{')) < trimmed.count(QLatin1Char('}')))) {
            trimmed.chop(1);
        } else {
            break;
        }
    }
    return trimmed;
}

QString decodeHtmlEntities(const QString &text) {
    if (!text.contains(QLatin1Char('&')))
        return text;
    QString out;
    out.reserve(text.size());
    for (int i = 0; i < text.size(); ++i) {
        if (text.at(i) != QLatin1Char('&')) {
            out += text.at(i);
            continue;
        }
        const int semi = text.indexOf(QLatin1Char(';'), i + 1);
        if (semi < 0 || semi - i > 16) {
            out += text.at(i);
            continue;
        }
        const QString entity = text.mid(i + 1, semi - i - 1);
        QString replacement;
        if (entity.startsWith(QLatin1Char('#'))) {
            const bool hex = entity.size() > 1
                             && (entity.at(1) == QLatin1Char('x') || entity.at(1) == QLatin1Char('X'));
            bool ok = false;
            const uint code = entity.mid(hex ? 2 : 1).toUInt(&ok, hex ? 16 : 10);
            if (ok && code > 0 && code <= 0x10FFFF && !(code >= 0xD800 && code <= 0xDFFF)) {
                const char32_t codepoint = static_cast<char32_t>(code);
                replacement = QString::fromUcs4(&codepoint, 1);
            }
        } else {
            const QString key = entity.toLower();
            if (key == QLatin1String("amp"))
                replacement = QStringLiteral("&");
            else if (key == QLatin1String("lt"))
                replacement = QStringLiteral("<");
            else if (key == QLatin1String("gt"))
                replacement = QStringLiteral(">");
            else if (key == QLatin1String("quot"))
                replacement = QStringLiteral("\"");
            else if (key == QLatin1String("apos"))
                replacement = QStringLiteral("'");
            else if (key == QLatin1String("nbsp"))
                replacement = QStringLiteral(" ");
        }
        if (replacement.isEmpty()) {
            out += text.at(i);
        } else {
            out += replacement;
            i = semi;
        }
    }
    return out;
}

QString cleanPreviewText(const QString &text, int maxChars) {
    QString cleaned = text;
    cleaned.replace(QChar(0x00A0), QLatin1Char(' '));
    cleaned = cleaned.simplified();
    return previewText(cleaned, maxChars);
}

QHash<QString, QString> parseTagAttributes(const QString &attributes) {
    QHash<QString, QString> result;
    int i = 0;
    const int n = attributes.size();
    while (i < n) {
        while (i < n && (attributes.at(i).isSpace() || attributes.at(i) == QLatin1Char('/')))
            ++i;
        if (i >= n)
            break;
        const int nameStart = i;
        while (i < n && !attributes.at(i).isSpace() && attributes.at(i) != QLatin1Char('=')
               && attributes.at(i) != QLatin1Char('/') && attributes.at(i) != QLatin1Char('>'))
            ++i;
        if (i == nameStart) {
            ++i;
            continue;
        }
        const QString name = attributes.mid(nameStart, i - nameStart).toLower();
        while (i < n && attributes.at(i).isSpace())
            ++i;
        if (i >= n || attributes.at(i) != QLatin1Char('=')) {
            result.insert(name, QString());
            continue;
        }
        ++i;
        while (i < n && attributes.at(i).isSpace())
            ++i;
        QString value;
        if (i < n && (attributes.at(i) == QLatin1Char('"') || attributes.at(i) == QLatin1Char('\''))) {
            const QChar quote = attributes.at(i++);
            const int valueStart = i;
            while (i < n && attributes.at(i) != quote)
                ++i;
            value = attributes.mid(valueStart, i - valueStart);
            if (i < n)
                ++i;
        } else {
            const int valueStart = i;
            while (i < n && !attributes.at(i).isSpace() && attributes.at(i) != QLatin1Char('>'))
                ++i;
            value = attributes.mid(valueStart, i - valueStart);
        }
        result.insert(name, decodeHtmlEntities(value).trimmed());
    }
    return result;
}

struct OpenGraphData {
    QString title;
    QString description;
    QString image;
    QString siteName;
    bool hasOpenGraph = false;
};

OpenGraphData parseOpenGraph(const QString &html, const QUrl &baseUrl) {
    OpenGraphData result;
    QHash<QString, QString> og;
    QString fallbackTitle;
    QString fallbackDescription;
    QString fallbackImage;
    QString twitterTitle;
    QString twitterDescription;
    QString twitterImage;

    const int scanLimit = static_cast<int>(qMin<qsizetype>(html.size(), kMaxLinkPreviewBytes));
    int pos = 0;
    while (pos < scanLimit) {
        const int lt = html.indexOf(QLatin1Char('<'), pos);
        if (lt < 0 || lt >= scanLimit)
            break;
        if (html.mid(lt, 4) == QLatin1String("<!--")) {
            const int end = html.indexOf(QStringLiteral("-->"), lt + 4);
            if (end < 0 || end >= scanLimit)
                break;
            pos = end + 3;
            continue;
        }
        int i = lt + 1;
        if (i >= scanLimit)
            break;
        bool closing = false;
        if (html.at(i) == QLatin1Char('/')) {
            closing = true;
            ++i;
        }
        if (i >= scanLimit || !html.at(i).isLetter()) {
            pos = i;
            continue;
        }
        const int nameStart = i;
        while (i < scanLimit
               && (html.at(i).isLetterOrNumber() || html.at(i) == QLatin1Char('-')
                   || html.at(i) == QLatin1Char(':')))
            ++i;
        const QString tagName = html.mid(nameStart, i - nameStart).toLower();
        int end = i;
        QChar quote;
        while (end < scanLimit) {
            const QChar ch = html.at(end);
            if (!quote.isNull()) {
                if (ch == quote)
                    quote = QChar();
            } else if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) {
                quote = ch;
            } else if (ch == QLatin1Char('>')) {
                break;
            }
            ++end;
        }
        if (end >= scanLimit)
            break;
        if (closing) {
            if (tagName == QLatin1String("head"))
                break;
            pos = end + 1;
            continue;
        }
        const QString attributeText = html.mid(i, end - i);
        if (tagName == QLatin1String("meta")) {
            const QHash<QString, QString> attributes = parseTagAttributes(attributeText);
            QString key = attributes.value(QStringLiteral("property")).toLower();
            if (key.isEmpty())
                key = attributes.value(QStringLiteral("name")).toLower();
            const QString content = attributes.value(QStringLiteral("content")).trimmed();
            if (!key.isEmpty() && !content.isEmpty()) {
                if (key.startsWith(QLatin1String("og:"))) {
                    result.hasOpenGraph = true;
                    if (!og.contains(key))
                        og.insert(key, content);
                } else if (key == QLatin1String("description") && fallbackDescription.isEmpty()) {
                    fallbackDescription = content;
                } else if (key == QLatin1String("twitter:title") && twitterTitle.isEmpty()) {
                    twitterTitle = content;
                } else if (key == QLatin1String("twitter:description") && twitterDescription.isEmpty()) {
                    twitterDescription = content;
                } else if (key == QLatin1String("twitter:image") && twitterImage.isEmpty()) {
                    twitterImage = content;
                }
            }
        } else if (tagName == QLatin1String("title")) {
            const int close = html.indexOf(QStringLiteral("</title"), end + 1, Qt::CaseInsensitive);
            if (close > end && close < scanLimit) {
                QString title = html.mid(end + 1, close - end - 1);
                title.remove(QRegularExpression(QStringLiteral("<[^>]*>")));
                fallbackTitle = decodeHtmlEntities(title).simplified();
            }
        } else if (tagName == QLatin1String("link")) {
            const QHash<QString, QString> attributes = parseTagAttributes(attributeText);
            const QString rel = attributes.value(QStringLiteral("rel")).toLower();
            const QString href = attributes.value(QStringLiteral("href")).trimmed();
            if (!href.isEmpty() && fallbackImage.isEmpty() && rel.split(QLatin1Char(' ')).contains(QStringLiteral("image_src")))
                fallbackImage = href;
        }
        pos = end + 1;
    }

    if (!result.hasOpenGraph)
        return result;

    const auto pick = [&og](const QString &key) { return og.value(key).trimmed(); };
    QString title = pick(QStringLiteral("og:title"));
    if (title.isEmpty())
        title = twitterTitle;
    if (title.isEmpty())
        title = fallbackTitle;
    result.title = cleanPreviewText(title, 200);

    QString description = pick(QStringLiteral("og:description"));
    if (description.isEmpty())
        description = twitterDescription;
    if (description.isEmpty())
        description = fallbackDescription;
    result.description = cleanPreviewText(description, 420);

    QString image = pick(QStringLiteral("og:image"));
    if (image.isEmpty())
        image = pick(QStringLiteral("og:image:secure_url"));
    if (image.isEmpty())
        image = pick(QStringLiteral("og:image:url"));
    if (image.isEmpty())
        image = twitterImage;
    if (image.isEmpty())
        image = fallbackImage;
    if (!image.isEmpty()) {
        const QUrl resolved = baseUrl.resolved(QUrl(image));
        if (isHttpUrl(resolved.toString()))
            result.image = resolved.toString();
    }

    result.siteName = cleanPreviewText(pick(QStringLiteral("og:site_name")), 100);
    if (result.siteName.isEmpty()) {
        QString host = baseUrl.host().toLower();
        if (host.startsWith(QLatin1String("www.")))
            host = host.mid(4);
        result.siteName = host;
    }
    return result;
}

QString escapeHtml(const QString &text) {
    QString out;
    out.reserve(text.size() + 16);
    for (const QChar ch : text) {
        switch (ch.unicode()) {
        case '&': out += QStringLiteral("&amp;"); break;
        case '<': out += QStringLiteral("&lt;"); break;
        case '>': out += QStringLiteral("&gt;"); break;
        case '"': out += QStringLiteral("&quot;"); break;
        case '\'': out += QStringLiteral("&#39;"); break;
        default: out += ch; break;
        }
    }
    return out;
}

QString escapeHtmlWithBreaks(const QString &text) {
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    QString out;
    out.reserve(normalized.size() + 16);
    for (const QChar ch : normalized) {
        if (ch == QLatin1Char('\n')) {
            out += QStringLiteral("<br/>");
        } else {
            switch (ch.unicode()) {
            case '&': out += QStringLiteral("&amp;"); break;
            case '<': out += QStringLiteral("&lt;"); break;
            case '>': out += QStringLiteral("&gt;"); break;
            case '"': out += QStringLiteral("&quot;"); break;
            default: out += ch; break;
            }
        }
    }
    return out;
}

QString styledNoteContent(const QString &content,
                          const std::function<QString(const NostrMention &)> &labelFor = {},
                          const QHash<QString, QString> *emoji = nullptr) {
    const auto appendText = [&](const QString &text, QString *target) {
        if (emoji && !emoji->isEmpty() && text.contains(QLatin1Char(':'))) {
            const QRegularExpression shortcodePattern(QStringLiteral(":([A-Za-z0-9_+-]{1,32}):"));
            qsizetype pos = 0;
            auto matches = shortcodePattern.globalMatch(text);
            bool any = false;
            while (matches.hasNext()) {
                const QRegularExpressionMatch match = matches.next();
                const QString url = emoji->value(match.captured(1));
                if (url.isEmpty() || !isHttpUrl(url))
                    continue;
                any = true;
                *target += escapeHtmlWithBreaks(text.mid(pos, match.capturedStart() - pos));
                *target += QStringLiteral("<img src=\"") + escapeHtml(url)
                           + QStringLiteral("\" alt=\"") + escapeHtml(match.captured(0))
                           + QStringLiteral("\" width=\"20\" height=\"20\" />");
                pos = match.capturedEnd();
            }
            if (any) {
                *target += escapeHtmlWithBreaks(text.mid(pos));
                return;
            }
        }
        *target += escapeHtmlWithBreaks(text);
    };
    QString out;
    qsizetype last = 0;
    auto matches = richPattern().globalMatch(content);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        const QString raw = match.captured(0);
        const qsizetype start = match.capturedStart();
        if (start < last)
            continue;
        if (!match.captured(1).isEmpty()) {
            const QString url = trimUrlEnd(raw);
            if (!isHttpUrl(url))
                continue;
            const qsizetype end = start + url.size();
            if (end > content.size())
                continue;
            appendText(content.mid(last, start - last), &out);
            out += QStringLiteral("<a href=\"") + escapeHtml(url) + QStringLiteral("\">") + escapeHtml(url)
                   + QStringLiteral("</a>");
            last = end;
            continue;
        }
        const QString hashtag = match.captured(4);
        if (!hashtag.isEmpty()) {
            if (!hashtagBoundary(content, start))
                continue;
            const QString normalized = hashtag.mid(1).toLower();
            const QString href = QStringLiteral("hashtag:")
                                 + QString::fromLatin1(QUrl::toPercentEncoding(normalized));
            appendText(content.mid(last, start - last), &out);
            out += QStringLiteral("<a href=\"") + escapeHtml(href) + QStringLiteral("\">")
                   + escapeHtml(hashtag) + QStringLiteral("</a>");
            last = match.capturedEnd();
            continue;
        }
        const QString token = nostrToken(match);
        if (token.isEmpty() || !nostrMentionBoundary(content, start))
            continue;
        const NostrMention mention = parseNostrMention(token);
        if (!mention.valid)
            continue;
        const qsizetype end = match.capturedEnd();
        const QString label = labelFor ? labelFor(mention) : defaultNostrLabel(mention);
        appendText(content.mid(last, start - last), &out);
        out += QStringLiteral("<a href=\"") + escapeHtml(mention.uri) + QStringLiteral("\">")
               + escapeHtml(label.isEmpty() ? defaultNostrLabel(mention) : label) + QStringLiteral("</a>");
        last = end;
    }
    appendText(content.mid(last), &out);
    return out;
}

QStringList extractHttpUrls(const QString &content) {
    QStringList urls;
    auto matches = urlPattern().globalMatch(content);
    while (matches.hasNext()) {
        const QString url = trimUrlEnd(matches.next().captured(0));
        if (isHttpUrl(url) && !urls.contains(url))
            urls << url;
    }
    return urls;
}

QString mediaKindFor(const QUrl &url, const QString &mime) {
    const QString type = mime.section(QLatin1Char(';'), 0, 0).trimmed().toLower();
    if (type.startsWith(QLatin1String("image/")))
        return QStringLiteral("image");
    if (type.startsWith(QLatin1String("video/")))
        return QStringLiteral("video");
    const QString path = url.path().toLower();
    const qsizetype dot = path.lastIndexOf(QLatin1Char('.'));
    const QString extension = dot >= 0 ? path.mid(dot + 1) : QString();
    static const QSet<QString> images{
        QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("png"), QStringLiteral("gif"),
        QStringLiteral("webp"), QStringLiteral("bmp"), QStringLiteral("svg"), QStringLiteral("avif"),
        QStringLiteral("ico"), QStringLiteral("tif"), QStringLiteral("tiff")};
    static const QSet<QString> videos{
        QStringLiteral("mp4"), QStringLiteral("webm"), QStringLiteral("mov"), QStringLiteral("m4v"),
        QStringLiteral("mkv"), QStringLiteral("ogv"), QStringLiteral("avi")};
    if (images.contains(extension))
        return QStringLiteral("image");
    if (videos.contains(extension))
        return QStringLiteral("video");
    return {};
}

QString firstTagValue(const QList<QStringList> &tags, const QString &name);

QVariantList noteMedia(const QList<QStringList> &tags, const QString &content, int kind = 0) {
    QVariantList result;
    QHash<QString, int> indexByUrl;
    const auto addMedia = [&](const QString &rawUrl, const QString &mime, const QString &alt,
                              const QString &dim) {
        QUrl url;
        if (!isHttpUrl(rawUrl, &url))
            return;
        const QString kind = mediaKindFor(url, mime);
        if (kind.isEmpty())
            return;
        const QString key = url.toString();
        const auto existing = indexByUrl.constFind(key);
        if (existing != indexByUrl.constEnd()) {
            QVariantMap map = result.at(existing.value()).toMap();
            if (!mime.isEmpty() && !map.contains(QStringLiteral("mime")))
                map.insert(QStringLiteral("mime"), mime);
            if (!alt.isEmpty() && !map.contains(QStringLiteral("alt")))
                map.insert(QStringLiteral("alt"), alt);
            if (!dim.isEmpty() && !map.contains(QStringLiteral("dim")))
                map.insert(QStringLiteral("dim"), dim);
            result[existing.value()] = map;
            return;
        }
        if (result.size() >= kMaxMediaPerNote)
            return;
        QVariantMap map;
        map.insert(QStringLiteral("url"), key);
        map.insert(QStringLiteral("kind"), kind);
        if (!mime.isEmpty())
            map.insert(QStringLiteral("mime"), mime);
        if (!alt.isEmpty())
            map.insert(QStringLiteral("alt"), alt);
        if (!dim.isEmpty())
            map.insert(QStringLiteral("dim"), dim);
        indexByUrl.insert(key, result.size());
        result.append(map);
    };

    for (const QStringList &tag : tags) {
        if (tag.size() < 3 || tag.first() != QLatin1String("imeta"))
            continue;
        QHash<QString, QString> fields;
        for (int i = 1; i < tag.size(); ++i) {
            const QString entry = tag.at(i);
            const qsizetype space = entry.indexOf(QLatin1Char(' '));
            if (space <= 0)
                continue;
            fields.insert(entry.left(space), entry.mid(space + 1).trimmed());
        }
        if (!fields.contains(QStringLiteral("url")) || fields.size() < 2)
            continue;
        addMedia(fields.value(QStringLiteral("url")), fields.value(QStringLiteral("m")),
                 fields.value(QStringLiteral("alt")), fields.value(QStringLiteral("dim")));
    }
    if (kind == kFileMetadataKind) {
        const QString url = firstTagValue(tags, QStringLiteral("url"));
        const QString mime = firstTagValue(tags, QStringLiteral("m"));
        const QString alt = firstTagValue(tags, QStringLiteral("alt"));
        const QString dim = firstTagValue(tags, QStringLiteral("dim"));
        if (!url.isEmpty())
            addMedia(url, mime, alt, dim);
    }
    for (const QString &url : extractHttpUrls(content))
        addMedia(url, {}, {}, {});
    return result;
}

QString firstTagValue(const QList<QStringList> &tags, const QString &name) {
    for (const QStringList &tag : tags) {
        if (tag.size() >= 2 && tag.first().compare(name, Qt::CaseInsensitive) == 0)
            return tag.at(1).trimmed();
    }
    return {};
}

// NIP-40: `expiration` is a unix timestamp after which the event should be dropped.
bool eventExpired(const QList<QStringList> &tags, qint64 now) {
    const QString value = firstTagValue(tags, QStringLiteral("expiration"));
    if (value.isEmpty())
        return false;
    bool ok = false;
    const qint64 expires = value.toLongLong(&ok);
    return ok && expires > 0 && expires <= now;
}

// NIP-14 `subject` and NIP-36 `content-warning` arrive as plain tags.
QString contentWarningFor(const QList<QStringList> &tags) {
    for (const QStringList &tag : tags) {
        if (tag.size() >= 1 && tag.first().compare(QStringLiteral("content-warning"), Qt::CaseInsensitive) == 0)
            return tag.size() >= 2 && !tag.at(1).trimmed().isEmpty()
                       ? tag.at(1).trimmed()
                       : QStringLiteral("sensitive");
    }
    return {};
}

bool parseRumor(const QJsonObject &object, nostr::Event *rumor) {
    if (!object.value(QStringLiteral("pubkey")).isString()
        || !nostr::isValidPubkey(object.value(QStringLiteral("pubkey")).toString()))
        return false;
    if (!object.value(QStringLiteral("created_at")).isDouble() || !object.value(QStringLiteral("kind")).isDouble()
        || !object.value(QStringLiteral("content")).isString()
        || !object.value(QStringLiteral("tags")).isArray())
        return false;
    const qint64 createdAt = static_cast<qint64>(object.value(QStringLiteral("created_at")).toDouble());
    if (createdAt < 0)
        return false;
    rumor->pubkey = object.value(QStringLiteral("pubkey")).toString().toLower();
    rumor->createdAt = createdAt;
    rumor->kind = object.value(QStringLiteral("kind")).toInt();
    rumor->content = object.value(QStringLiteral("content")).toString();
    rumor->tags = tagsFromJson(object.value(QStringLiteral("tags")));
    rumor->id = object.value(QStringLiteral("id")).toString().toLower();
    if (!nostr::isValidEventId(rumor->id))
        rumor->id = rumor->computeId();
    rumor->sig.clear();
    return true;
}

} // namespace

Backend::Backend(const QString &configDirectory, const QString &stateDirectory, QObject *parent)
    : QObject(parent),
      m_configDirectory(configDirectory.isEmpty()
                            ? QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation)
                            : configDirectory),
      m_stateDirectory(stateDirectory.isEmpty()
                           ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                           : stateDirectory) {
    m_stateSaveTimer.setSingleShot(true);
    m_stateSaveTimer.setInterval(120);
    connect(&m_stateSaveTimer, &QTimer::timeout, this, &Backend::saveStateNow);

    m_eventTimer.setSingleShot(true);
    m_eventTimer.setInterval(kEventFlushIntervalMs);
    connect(&m_eventTimer, &QTimer::timeout, this, &Backend::flushPendingEvents);

    m_loadingTimer.setSingleShot(true);
    m_loadingTimer.setInterval(kLoadingTimeoutMs);
    connect(&m_loadingTimer, &QTimer::timeout, this, [this] { setLoading(false); });

    m_metaTimer.setSingleShot(true);
    m_metaTimer.setInterval(250);
    connect(&m_metaTimer, &QTimer::timeout, this, &Backend::requestUnknownProfiles);

    m_refTimer.setSingleShot(true);
    m_refTimer.setInterval(300);
    connect(&m_refTimer, &QTimer::timeout, this, &Backend::requestReferencedEvents);

    m_linkTimer.setSingleShot(true);
    m_linkTimer.setInterval(250);
    connect(&m_linkTimer, &QTimer::timeout, this, &Backend::requestLinkPreviews);

    m_flashTimer.setSingleShot(true);
    m_flashTimer.setInterval(4500);
    connect(&m_flashTimer, &QTimer::timeout, this, [this] {
        m_flash = Flash::None;
        m_flashArgument.clear();
        emit statusChanged();
    });

    m_publishTimer.setSingleShot(true);
    m_publishTimer.setInterval(kPublishTimeoutMs);
    connect(&m_publishTimer, &QTimer::timeout, this, &Backend::handlePublishTimeout);

    m_contactTimer.setSingleShot(true);
    m_contactTimer.setInterval(kContactTimeoutMs);
    connect(&m_contactTimer, &QTimer::timeout, this, &Backend::handleContactTimeout);

    m_verifyTimer.setSingleShot(true);
    m_verifyTimer.setInterval(1200);
    connect(&m_verifyTimer, &QTimer::timeout, this, &Backend::runVerification);

    m_badgeTimer.setSingleShot(true);
    m_badgeTimer.setInterval(250);
    connect(&m_badgeTimer, &QTimer::timeout, this, &Backend::requestBadgeAssets);

    m_statusTimer.setSingleShot(true);
    m_statusTimer.setInterval(300);
    connect(&m_statusTimer, &QTimer::timeout, this, &Backend::requestStatuses);

    m_emojiTimer.setSingleShot(true);
    m_emojiTimer.setInterval(400);
    connect(&m_emojiTimer, &QTimer::timeout, this, &Backend::requestEmojiSets);
    connect(&m_pool, &RelayPool::authRequested, this, &Backend::sendRelayAuth);

    connect(&m_pool, &RelayPool::eventReceived, this, [this](const QJsonObject &object) {
        const QString id = object.value(QStringLiteral("id")).toString().toLower();
        if (!id.isEmpty() && (m_pendingEventIds.contains(id) || m_events.contains(id)))
            return;
        if (!id.isEmpty())
            m_pendingEventIds.insert(id);
        m_pendingEvents.append(object);
        if (!m_eventTimer.isActive())
            m_eventTimer.start();
    });
    connect(&m_pool, &RelayPool::eoseReceived, this, [this](const QString &subscriptionId) {
        if (subscriptionId == m_feedSubId)
            setLoading(false);
        if (subscriptionId == m_refSubId && !m_refSubId.isEmpty()) {
            m_pool.unsubscribe(m_refSubId);
            m_refSubId.clear();
        }
    });
    connect(&m_pool, &RelayPool::okReceived, this, &Backend::handleOk);
    connect(&m_pool, &RelayPool::statesChanged, this, [this] {
        if (m_started && connectedRelays() > 0)
            setLoading(false);
        emit relaysChanged();
    });
    connect(&m_pool, &RelayPool::noticeReceived, this, [this](const QString &, const QString &message) {
        if (!message.isEmpty())
            setError(message);
    });

    loadConfig();
    loadState();
}

Backend::~Backend() {
    flushState();
    cancelUpload();
    for (QNetworkReply *reply : std::as_const(m_linkReplies)) {
        if (!reply)
            continue;
        reply->disconnect(this);
        reply->abort();
    }
    m_linkReplies.clear();
}

void Backend::start() {
    if (m_started)
        return;
    m_started = true;
    m_pool.start();
    if (m_publicMode) {
        subscribePublic();
    } else if (hasIdentity()) {
        subscribeIdentity();
    } else {
        subscribePublic();
    }
    scheduleReferenceRequest();
    scheduleLinkPreviewRequest();
}

void Backend::flushState() {
    if (m_stateDirty)
        saveStateNow();
}

void Backend::retranslate() {
    emit statusChanged();
    if (!m_error.isEmpty())
        emit errorChanged();
    rebuildFeed();
}

// --- Identity and config ----------------------------------------------------

void Backend::loadConfig() {
    QFile file(statePath(m_configDirectory, QStringLiteral("config.json")));
    QStringList relays = kDefaultRelays;
    if (file.open(QIODevice::ReadOnly)) {
        const QJsonObject object = QJsonDocument::fromJson(file.readAll()).object();
        const QJsonArray relayArray = object.value(QStringLiteral("relays")).toArray();
        if (object.value(QStringLiteral("relays")).isArray()) {
            relays.clear();
            for (const QJsonValue &value : relayArray) {
                const QString raw = value.toString();
                QUrl normalized;
                if (RelayPool::normalizeRelayUrl(raw, &normalized).isEmpty()
                    && !relays.contains(normalized.toString()))
                    relays << normalized.toString();
            }
        }
    }
    m_pool.setRelays(relays);
}

bool Backend::saveConfig() {
    const QString path = statePath(m_configDirectory, QStringLiteral("config.json"));
    if (!QDir().mkpath(m_configDirectory)) {
        setError(tr("Couldn't save to %1.").arg(m_configDirectory));
        return false;
    }
    QJsonObject object;
    QJsonArray relayArray;
    for (const QString &relay : m_pool.relays())
        relayArray.append(relay);
    object.insert(QStringLiteral("relays"), relayArray);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(object).toJson(QJsonDocument::Indented)) < 0
        || !file.commit()) {
        setError(tr("Couldn't save to %1.").arg(path));
        return false;
    }
    return true;
}

void Backend::loadState() {
    QFile identityFile(statePath(m_stateDirectory, QStringLiteral("identity.json")));
    if (identityFile.open(QIODevice::ReadOnly)) {
        const QJsonObject object = QJsonDocument::fromJson(identityFile.readAll()).object();
        const QString pubkey = object.value(QStringLiteral("pubkey")).toString().toLower();
        const QString secretHex = object.value(QStringLiteral("seckey")).toString();
        const QByteArray secret = nostr::hexToBytes(secretHex);
        QByteArray derived;
        if (nostr::isValidPubkey(pubkey)
            && (secret.isEmpty()
                || (nostr::derivePubkey(secret, &derived) && nostr::bytesToHex(derived) == pubkey))) {
            m_pubkey = pubkey;
            m_secret = secret;
        }
    }
    QFile contactsFile(statePath(m_stateDirectory, QStringLiteral("contacts.json")));
    if (contactsFile.open(QIODevice::ReadOnly)) {
        const QJsonObject object = QJsonDocument::fromJson(contactsFile.readAll()).object();
        for (auto it = object.begin(); it != object.end(); ++it) {
            const QJsonObject entry = it.value().toObject();
            ContactState state;
            state.createdAt = static_cast<qint64>(entry.value(QStringLiteral("created_at")).toDouble());
            state.content = entry.value(QStringLiteral("content")).toString();
            state.tags = tagsFromJson(entry.value(QStringLiteral("tags")));
            m_contacts.insert(it.key(), state);
        }
    }
    QFile cacheFile(statePath(m_stateDirectory, QStringLiteral("cache.json")));
    if (cacheFile.open(QIODevice::ReadOnly)) {
        const QJsonObject object = QJsonDocument::fromJson(cacheFile.readAll()).object();
        for (const QJsonValue &value : object.value(QStringLiteral("profiles")).toArray()) {
            const QJsonObject profile = value.toObject();
            const QString pubkey = profile.value(QStringLiteral("pubkey")).toString().toLower();
            if (!nostr::isValidPubkey(pubkey))
                continue;
            Profile entry;
            entry.createdAt = static_cast<qint64>(profile.value(QStringLiteral("created_at")).toDouble());
            entry.updatedAt = static_cast<qint64>(profile.value(QStringLiteral("updated_at")).toDouble());
            entry.name = profile.value(QStringLiteral("name")).toString();
            entry.displayName = profile.value(QStringLiteral("display_name")).toString();
            entry.about = profile.value(QStringLiteral("about")).toString();
            entry.picture = profile.value(QStringLiteral("picture")).toString();
            entry.nip05 = profile.value(QStringLiteral("nip05")).toString();
            entry.website = profile.value(QStringLiteral("website")).toString();
            m_profiles.insert(pubkey, entry);
        }
        for (const QJsonValue &value : object.value(QStringLiteral("events")).toArray()) {
            bool ok = false;
            const nostr::Event event = nostr::Event::fromJson(value.toObject(), &ok);
            if (ok && event.verifyId())
                m_events.insert(event.id, event);
        }
        for (const QJsonValue &value : object.value(QStringLiteral("reactions")).toArray()) {
            const QJsonObject entry = value.toObject();
            const QString target = entry.value(QStringLiteral("id")).toString().toLower();
            const QString pubkey = entry.value(QStringLiteral("pubkey")).toString().toLower();
            if (target.isEmpty() || !nostr::isValidPubkey(pubkey))
                continue;
            Reaction reaction;
            reaction.createdAt = static_cast<qint64>(entry.value(QStringLiteral("created_at")).toDouble());
            reaction.pubkey = pubkey;
            reaction.content = entry.value(QStringLiteral("content")).toString();
            if (reaction.content.isEmpty())
                reaction.content = QStringLiteral("+");
            m_reactions[target].append(reaction);
        }
        for (const QJsonValue &value : object.value(QStringLiteral("deletions")).toArray()) {
            const QJsonObject entry = value.toObject();
            const QString id = entry.value(QStringLiteral("id")).toString().toLower();
            if (id.isEmpty())
                continue;
            m_deleted.insert(id);
            const QString author = entry.value(QStringLiteral("author")).toString().toLower();
            if (!author.isEmpty())
                m_deletedBy.insert(id, author);
            if (entry.value(QStringLiteral("own")).toBool())
                m_ownDeletions.insert(id);
        }
        const QJsonObject emoji = object.value(QStringLiteral("emoji")).toObject();
        for (auto it = emoji.begin(); it != emoji.end(); ++it) {
            if (!it.value().isString() || !isHttpUrl(it.value().toString()))
                continue;
            m_customEmoji.insert(it.key(), it.value().toString());
        }
        const QJsonArray relayList = object.value(QStringLiteral("relayList")).toArray();
        for (const QJsonValue &value : relayList) {
            const QString url = value.toString();
            QUrl normalized;
            if (RelayPool::normalizeRelayUrl(url, &normalized).isEmpty()
                && !m_relayList.contains(normalized.toString()))
                m_relayList << normalized.toString();
        }
        m_relayListAt = static_cast<qint64>(object.value(QStringLiteral("relayListAt")).toDouble());
        const QJsonObject verified = object.value(QStringLiteral("nip05")).toObject();
        for (auto it = verified.begin(); it != verified.end(); ++it) {
            if (it.value().isString())
                m_verifiedNip05.insert(it.key(), it.value().toString());
        }
        for (const QJsonValue &value : object.value(QStringLiteral("linkPreviews")).toArray()) {
            const QJsonObject entry = value.toObject();
            const QString url = entry.value(QStringLiteral("url")).toString();
            if (!isHttpUrl(url))
                continue;
            LinkPreview preview;
            preview.url = url;
            preview.title = entry.value(QStringLiteral("title")).toString();
            preview.description = entry.value(QStringLiteral("description")).toString();
            preview.image = entry.value(QStringLiteral("image")).toString();
            if (!preview.image.isEmpty() && !isHttpUrl(preview.image))
                preview.image.clear();
            preview.siteName = entry.value(QStringLiteral("site_name")).toString();
            if (preview.title.isEmpty() && preview.description.isEmpty() && preview.image.isEmpty())
                continue;
            m_linkPreviews.insert(url, preview);
        }
        m_muteTags = tagsFromJson(object.value(QStringLiteral("muteTags")));
        m_muteAt = static_cast<qint64>(object.value(QStringLiteral("muteAt")).toDouble());
        m_bookmarkItems = tagsFromJson(object.value(QStringLiteral("bookmarkItems")));
        m_bookmarkAt = static_cast<qint64>(object.value(QStringLiteral("bookmarkAt")).toDouble());
    }
    reindexLoadedEvents();
    loadContactsFor(m_pubkey);
    rebuildFeed();
}

void Backend::saveStateNow() {
    m_stateSaveTimer.stop();
    m_stateDirty = false;
    if (!QDir().mkpath(m_stateDirectory)) {
        setError(tr("Couldn't save to %1.").arg(m_stateDirectory));
        return;
    }
    const auto writeFile = [this](const QString &path, const QByteArray &contents) {
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(contents) < 0 || !file.commit()) {
            setError(tr("Couldn't save to %1.").arg(path));
            return false;
        }
        return true;
    };

    if (hasIdentity()) {
        QJsonObject object;
        object.insert(QStringLiteral("pubkey"), m_pubkey);
        if (!m_secret.isEmpty())
            object.insert(QStringLiteral("seckey"), nostr::bytesToHex(m_secret));
        const QString path = statePath(m_stateDirectory, QStringLiteral("identity.json"));
        if (writeFile(path, QJsonDocument(object).toJson(QJsonDocument::Indented)) && !m_secret.isEmpty()) {
            // The identity file holds the secret key, so only its owner may read it.
            QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        }
    } else {
        QFile::remove(statePath(m_stateDirectory, QStringLiteral("identity.json")));
    }

    QJsonObject contactsObject;
    for (auto it = m_contacts.begin(); it != m_contacts.end(); ++it) {
        const ContactState &state = it.value();
        QJsonObject entry;
        entry.insert(QStringLiteral("created_at"), state.createdAt);
        entry.insert(QStringLiteral("content"), state.content);
        entry.insert(QStringLiteral("tags"), tagsToJson(state.tags));
        contactsObject.insert(it.key(), entry);
    }
    writeFile(statePath(m_stateDirectory, QStringLiteral("contacts.json")),
              QJsonDocument(contactsObject).toJson(QJsonDocument::Indented));

    QList<nostr::Event> events = m_events.values();
    std::sort(events.begin(), events.end(), [](const nostr::Event &a, const nostr::Event &b) {
        return a.createdAt > b.createdAt;
    });
    QJsonArray eventArray;
    for (const nostr::Event &event : events)
        eventArray.append(event.toJson());
    QJsonArray profileArray;
    for (auto it = m_profiles.begin(); it != m_profiles.end(); ++it) {
        QJsonObject entry;
        entry.insert(QStringLiteral("pubkey"), it.key());
        entry.insert(QStringLiteral("created_at"), it.value().createdAt);
        entry.insert(QStringLiteral("updated_at"), it.value().updatedAt);
        entry.insert(QStringLiteral("name"), it.value().name);
        entry.insert(QStringLiteral("display_name"), it.value().displayName);
        entry.insert(QStringLiteral("about"), it.value().about);
        entry.insert(QStringLiteral("picture"), it.value().picture);
        entry.insert(QStringLiteral("nip05"), it.value().nip05);
        entry.insert(QStringLiteral("website"), it.value().website);
        profileArray.append(entry);
    }
    QJsonArray previewArray;
    QStringList previewUrls = m_linkPreviews.keys();
    previewUrls.sort();
    for (const QString &url : std::as_const(previewUrls)) {
        const LinkPreview &preview = m_linkPreviews.value(url);
        QJsonObject entry;
        entry.insert(QStringLiteral("url"), preview.url);
        entry.insert(QStringLiteral("title"), preview.title);
        entry.insert(QStringLiteral("description"), preview.description);
        entry.insert(QStringLiteral("image"), preview.image);
        entry.insert(QStringLiteral("site_name"), preview.siteName);
        previewArray.append(entry);
    }
    QJsonArray reactionArray;
    QStringList reactionIds = m_reactions.keys();
    reactionIds.sort();
    for (const QString &id : std::as_const(reactionIds)) {
        for (const Reaction &reaction : m_reactions.value(id)) {
            QJsonObject entry;
            entry.insert(QStringLiteral("id"), id);
            entry.insert(QStringLiteral("pubkey"), reaction.pubkey);
            entry.insert(QStringLiteral("created_at"), reaction.createdAt);
            entry.insert(QStringLiteral("content"), reaction.content);
            reactionArray.append(entry);
        }
    }
    QJsonArray deletionArray;
    QStringList deletedIds = m_deleted.values();
    deletedIds.sort();
    for (const QString &id : std::as_const(deletedIds)) {
        QJsonObject entry;
        entry.insert(QStringLiteral("id"), id);
        entry.insert(QStringLiteral("author"), m_deletedBy.value(id));
        entry.insert(QStringLiteral("own"), m_ownDeletions.contains(id));
        deletionArray.append(entry);
    }
    QJsonObject emojiObject;
    for (auto it = m_customEmoji.begin(); it != m_customEmoji.end(); ++it)
        emojiObject.insert(it.key(), it.value());
    QJsonArray relayListArray;
    for (const QString &url : std::as_const(m_relayList))
        relayListArray.append(url);
    QJsonObject verifiedObject;
    for (auto it = m_verifiedNip05.begin(); it != m_verifiedNip05.end(); ++it)
        verifiedObject.insert(it.key(), it.value());
    QJsonObject cache;
    cache.insert(QStringLiteral("events"), eventArray);
    cache.insert(QStringLiteral("reactions"), reactionArray);
    cache.insert(QStringLiteral("deletions"), deletionArray);
    cache.insert(QStringLiteral("emoji"), emojiObject);
    cache.insert(QStringLiteral("relayList"), relayListArray);
    cache.insert(QStringLiteral("relayListAt"), m_relayListAt);
    cache.insert(QStringLiteral("nip05"), verifiedObject);
    cache.insert(QStringLiteral("muteTags"), tagsToJson(m_muteTags));
    cache.insert(QStringLiteral("muteAt"), static_cast<double>(m_muteAt));
    cache.insert(QStringLiteral("bookmarkItems"), tagsToJson(m_bookmarkItems));
    cache.insert(QStringLiteral("bookmarkAt"), static_cast<double>(m_bookmarkAt));
    cache.insert(QStringLiteral("profiles"), profileArray);
    cache.insert(QStringLiteral("linkPreviews"), previewArray);
    writeFile(statePath(m_stateDirectory, QStringLiteral("cache.json")),
              QJsonDocument(cache).toJson(QJsonDocument::Indented));
    saveConfig();
}

void Backend::scheduleStateSave() {
    m_stateDirty = true;
    m_stateSaveTimer.start();
}

void Backend::loadContactsFor(const QString &pubkey) {
    m_contactTags.clear();
    m_contactContent.clear();
    m_contactCreatedAt = 0;
    m_follows.clear();
    if (pubkey.isEmpty())
        return;
    const auto it = m_contacts.constFind(pubkey);
    if (it != m_contacts.constEnd())
        applyContactState(it->tags, it->content, it->createdAt);
}

void Backend::storeContactsFor(const QString &pubkey, const ContactState &state) {
    m_contacts.insert(pubkey, state);
    scheduleStateSave();
}

void Backend::applyContactState(const QList<QStringList> &tags, const QString &content, qint64 createdAt) {
    m_contactTags = tags;
    m_contactContent = content;
    m_contactCreatedAt = createdAt;
    m_follows.clear();
    for (const QStringList &tag : tags) {
        if (tag.size() >= 2 && tag.first() == QLatin1String("p"))
            m_follows.insert(tag.at(1).toLower());
    }
    if (!m_pubkey.isEmpty())
        storeContactsFor(m_pubkey, ContactState{createdAt, content, tags});
}

// --- Identity actions -------------------------------------------------------

QString Backend::npub() const {
    return m_pubkey.isEmpty() ? QString() : nostr::encodeNpub(nostr::hexToBytes(m_pubkey));
}
QString Backend::nsec() const {
    return m_secret.isEmpty() ? QString() : nostr::encodeNsec(m_secret);
}

QString Backend::displayName() const {
    if (m_pubkey.isEmpty())
        return QString();
    const QString name = profileName(m_pubkey);
    return name.isEmpty() ? shortNpubFor(m_pubkey) : name;
}

QVariantMap Backend::identityProfile() const {
    return profileMap(m_pubkey);
}

bool Backend::generateIdentity() {
    cancelPendingOperations();
    QByteArray secret;
    if (!nostr::createSeckey(&secret))
        return false;
    QByteArray pubkey;
    if (!nostr::derivePubkey(secret, &pubkey))
        return false;
    m_secret = secret;
    m_pubkey = nostr::bytesToHex(pubkey);
    m_publicMode = false;
    m_error.clear();
    clearIdentityLists();
    reindexLoadedEvents();
    loadContactsFor(m_pubkey);
    rebuildFeed();
    scheduleStateSave();
    setFlash(Flash::IdentityCreated);
    emit identityChanged();
    emit modeChanged();
    if (m_started)
        subscribeIdentity();
    return true;
}

bool Backend::importIdentity(const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        setError(tr("Paste an nsec key or a public key."));
        return false;
    }
    const nostr::Entity entity = nostr::parseInput(trimmed);
    if (!entity.valid) {
        setError(tr("That isn't a valid Nostr key."));
        return false;
    }
    QByteArray secret;
    QString pubkey;
    if (entity.hrp == QLatin1String("nsec")) {
        secret = entity.data;
        QByteArray derived;
        if (!nostr::derivePubkey(secret, &derived)) {
            setError(tr("That isn't a valid Nostr key."));
            return false;
        }
        pubkey = nostr::bytesToHex(derived);
    } else if (entity.hrp == QLatin1String("npub")
               || (entity.hrp == QLatin1String("hex") && entity.data.size() == 32)) {
        pubkey = nostr::bytesToHex(entity.data);
    } else if (entity.hrp == QLatin1String("nprofile") && entity.pubkey.size() == 32) {
        pubkey = nostr::bytesToHex(entity.pubkey);
    } else {
        setError(tr("That isn't a valid Nostr key."));
        return false;
    }
    cancelPendingOperations();
    m_secret = secret;
    m_pubkey = pubkey;
    m_publicMode = false;
    m_error.clear();
    clearIdentityLists();
    reindexLoadedEvents();
    loadContactsFor(m_pubkey);
    rebuildFeed();
    scheduleStateSave();
    setFlash(secret.isEmpty() ? Flash::ReadOnlyImported : Flash::IdentityImported);
    emit identityChanged();
    emit modeChanged();
    if (m_started)
        subscribeIdentity();
    return true;
}

void Backend::logout() {
    cancelPendingOperations();
    m_secret.clear();
    m_pubkey.clear();
    m_publicMode = false;
    const bool hadHashtag = !m_hashtagFilter.isEmpty();
    m_hashtagFilter.clear();
    if (hadHashtag)
        emit hashtagChanged();
    const bool hadTimeline = !m_timelinePubkey.isEmpty();
    m_timelinePubkey.clear();
    if (hadTimeline)
        emit timelineChanged();
    cancelReply();
    clearIdentityLists();
    m_follows.clear();
    m_contactTags.clear();
    m_contactContent.clear();
    m_contactCreatedAt = 0;
    m_events.clear();
    m_profiles.clear();
    m_contacts.clear();
    m_shortNpubCache.clear();
    m_selected = -1;
    m_notes.clear();
    m_lastMetaSignature.clear();
    m_pool.unsubscribeAll();
    m_feedSubId.clear();
    m_identitySubId.clear();
    m_privateSubId.clear();
    m_sentDmSubId.clear();
    m_metaSubId.clear();
    m_refSubId.clear();
    m_lastRefSignature.clear();
    m_refTimer.stop();
    clearLinkPreviewRequests();
    scheduleStateSave();
    setFlash(Flash::LoggedOut);
    setLoading(false);
    emit notesChanged();
    emit selectionChanged();
    emit identityChanged();
    emit modeChanged();
    emit relaysChanged();
    if (m_started)
        subscribePublic();
}

void Backend::browsePublic() {
    cancelPendingOperations();
    m_publicMode = true;
    const bool hadHashtag = !m_hashtagFilter.isEmpty();
    m_hashtagFilter.clear();
    const bool hadTimeline = !m_timelinePubkey.isEmpty();
    m_timelinePubkey.clear();
    const bool hadBookmarks = m_bookmarkMode;
    m_bookmarkMode = false;
    emit modeChanged();
    if (hadHashtag)
        emit hashtagChanged();
    if (hadTimeline)
        emit timelineChanged();
    if (hadBookmarks)
        emit bookmarkModeChanged();
    rebuildFeed();
    if (m_started)
        subscribePublic();
}

void Backend::leavePublic() {
    if (!m_publicMode && m_hashtagFilter.isEmpty() && m_timelinePubkey.isEmpty() && !m_bookmarkMode)
        return;
    cancelPendingOperations();
    m_publicMode = false;
    const bool hadHashtag = !m_hashtagFilter.isEmpty();
    m_hashtagFilter.clear();
    const bool hadTimeline = !m_timelinePubkey.isEmpty();
    m_timelinePubkey.clear();
    const bool hadBookmarks = m_bookmarkMode;
    m_bookmarkMode = false;
    emit modeChanged();
    if (hadHashtag)
        emit hashtagChanged();
    if (hadTimeline)
        emit timelineChanged();
    if (hadBookmarks)
        emit bookmarkModeChanged();
    rebuildFeed();
    if (m_started) {
        if (hasIdentity())
            subscribeIdentity();
        else
            subscribePublic();
    }
}

// --- Subscriptions ----------------------------------------------------------

void Backend::replaceSubscription(QString &slot, const QString &id, const QJsonObject &filter) {
    if (!slot.isEmpty() && slot != id)
        m_pool.unsubscribe(slot);
    slot = id;
    m_pool.subscribe(id, filter);
}

void Backend::subscribeIdentity() {
    if (m_pubkey.isEmpty())
        return;
    ++m_subSerial;
    QJsonObject filter;
    filter.insert(QStringLiteral("authors"), QJsonArray{m_pubkey});
    filter.insert(QStringLiteral("kinds"),
                  QJsonArray{kContactsKind, kProfileKind, kMuteListKind, kBookmarkListKind,
                             kBlossomListKind});
    filter.insert(QStringLiteral("limit"), kContactFetchLimit);
    replaceSubscription(m_identitySubId, QStringLiteral("identity-%1").arg(m_subSerial), filter);
    QJsonObject dmInbox;
    dmInbox.insert(QStringLiteral("authors"), QJsonArray{m_pubkey});
    dmInbox.insert(QStringLiteral("kinds"), QJsonArray{kDmInboxKind});
    dmInbox.insert(QStringLiteral("limit"), 1);
    replaceSubscription(m_dmSubId, QStringLiteral("dminbox-%1").arg(++m_subSerial), dmInbox);
    if (!readOnly()) {
        QJsonObject received;
        received.insert(QStringLiteral("kinds"), QJsonArray{kEncryptedDmKind, kGiftWrapKind});
        received.insert(QStringLiteral("#p"), QJsonArray{m_pubkey});
        received.insert(QStringLiteral("limit"), kPrivateFeedLimit);
        replaceSubscription(m_privateSubId, QStringLiteral("private-%1").arg(++m_subSerial), received);

        QJsonObject sent;
        sent.insert(QStringLiteral("authors"), QJsonArray{m_pubkey});
        sent.insert(QStringLiteral("kinds"), QJsonArray{kEncryptedDmKind});
        sent.insert(QStringLiteral("limit"), kSentDmLimit);
        replaceSubscription(m_sentDmSubId, QStringLiteral("sent-dm-%1").arg(++m_subSerial), sent);
        subscribePublic();
    } else {
        const auto drop = [this](QString &slot) {
            if (!slot.isEmpty()) {
                m_pool.unsubscribe(slot);
                slot.clear();
            }
        };
        drop(m_privateSubId);
        drop(m_sentDmSubId);
        setLoading(false);
    }
}

void Backend::subscribePublic() {
    if (m_bookmarkMode) {
        subscribeBookmarks();
        return;
    }
    if (!m_hashtagFilter.isEmpty()) {
        subscribeHashtag();
        return;
    }
    if (!m_timelinePubkey.isEmpty()) {
        subscribeUserTimeline();
        return;
    }
    ++m_subSerial;
    QJsonObject filter;
    QJsonArray authors;
    if (!m_publicMode && !m_follows.isEmpty()) {
        for (const QString &pubkey : m_follows)
            authors.append(pubkey);
        if (!authors.contains(QJsonValue(m_pubkey)))
            authors.append(m_pubkey);
    }
    if (!authors.isEmpty())
        filter.insert(QStringLiteral("authors"), authors);
    filter.insert(QStringLiteral("kinds"),
                  QJsonArray{kNoteKind, kLongFormKind, kCommentKind, kRepostKind, kGenericRepostKind,
                             kHighlightKind, kPictureKind, kVideoKind, kShortVideoKind,
                             kAddressableVideoKind, kAddressableShortVideoKind, kFileMetadataKind});
    filter.insert(QStringLiteral("limit"), kPublicFeedLimit);
    replaceSubscription(m_feedSubId, QStringLiteral("feed-%1").arg(m_subSerial), filter);
    setLoading(true);
    m_loadingTimer.start();
}

void Backend::subscribeBookmarks() {
    if (!m_bookmarkMode) {
        subscribePublic();
        return;
    }
    QJsonArray ids;
    for (const QStringList &tag : std::as_const(m_bookmarkItems)) {
        if (tag.size() >= 2 && tag.first() == QLatin1String("e"))
            ids.append(tag.at(1).toLower());
    }
    ++m_subSerial;
    QJsonObject filter;
    if (!ids.isEmpty())
        filter.insert(QStringLiteral("ids"), ids);
    filter.insert(QStringLiteral("kinds"),
                  QJsonArray{kNoteKind, kLongFormKind, kCommentKind, kRepostKind, kGenericRepostKind,
                             kHighlightKind, kPictureKind, kVideoKind, kShortVideoKind,
                             kAddressableVideoKind, kAddressableShortVideoKind, kFileMetadataKind});
    filter.insert(QStringLiteral("limit"), kHashtagFeedLimit);
    replaceSubscription(m_feedSubId, QStringLiteral("bookmarks-%1").arg(m_subSerial), filter);
    setLoading(true);
    m_loadingTimer.start();
}

void Backend::subscribeHashtag() {
    if (m_hashtagFilter.isEmpty()) {
        subscribePublic();
        return;
    }
    ++m_subSerial;
    QJsonObject filter;
    filter.insert(QStringLiteral("#t"), QJsonArray{m_hashtagFilter});
    filter.insert(QStringLiteral("kinds"),
                  QJsonArray{kNoteKind, kLongFormKind, kHighlightKind, kPictureKind, kVideoKind,
                             kShortVideoKind});
    filter.insert(QStringLiteral("limit"), kHashtagFeedLimit);
    replaceSubscription(m_feedSubId, QStringLiteral("hashtag-%1").arg(m_subSerial), filter);
    setLoading(true);
    m_loadingTimer.start();
}

void Backend::subscribeUserTimeline() {
    if (m_timelinePubkey.isEmpty()) {
        subscribePublic();
        return;
    }
    ++m_subSerial;
    QJsonObject filter;
    filter.insert(QStringLiteral("authors"), QJsonArray{m_timelinePubkey});
    filter.insert(QStringLiteral("kinds"),
                  QJsonArray{kNoteKind, kLongFormKind, kCommentKind, kRepostKind, kGenericRepostKind,
                             kHighlightKind, kPictureKind, kVideoKind, kShortVideoKind,
                             kAddressableVideoKind, kAddressableShortVideoKind, kFileMetadataKind});
    filter.insert(QStringLiteral("limit"), kUserFeedLimit);
    replaceSubscription(m_feedSubId, QStringLiteral("user-%1").arg(m_subSerial), filter);
    setLoading(true);
    m_loadingTimer.start();
}

void Backend::scheduleMetadataRequest() {
    m_metaTimer.start();
}

void Backend::requestUnknownProfiles() {
    QJsonArray authors;
    QSet<QString> requested;
    const auto addAuthor = [&](const QString &pubkey) {
        if (pubkey.isEmpty() || m_profiles.contains(pubkey) || requested.contains(pubkey))
            return;
        requested.insert(pubkey);
        authors.append(pubkey);
    };
    addAuthor(m_timelinePubkey);
    for (const QVariant &value : m_notes) {
        const QVariantMap note = value.toMap();
        addAuthor(note.value(QStringLiteral("pubkey")).toString());
        if (note.value(QStringLiteral("locked")).toBool())
            continue;
        for (const NostrMention &mention : mentionsIn(note.value(QStringLiteral("content")).toString())) {
            if ((mention.hrp == QLatin1String("npub") || mention.hrp == QLatin1String("nprofile"))
                && mention.pubkey.size() == 32)
                addAuthor(nostr::bytesToHex(mention.pubkey));
        }
    }
    if (authors.isEmpty())
        return;
    const QString signature = QString::fromUtf8(QJsonDocument(authors).toJson(QJsonDocument::Compact));
    if (signature == m_lastMetaSignature)
        return;
    m_lastMetaSignature = signature;
    replaceSubscription(m_metaSubId, QStringLiteral("meta-%1").arg(++m_subSerial),
                        QJsonObject{{QStringLiteral("authors"), authors},
                                    {QStringLiteral("kinds"), QJsonArray{kProfileKind}},
                                    {QStringLiteral("limit"), static_cast<int>(authors.size())}});
}

void Backend::scheduleReferenceRequest() {
    if (m_started)
        m_refTimer.start();
}

void Backend::requestReferencedEvents() {
    QJsonArray ids;
    QSet<QString> seen;
    for (const QVariant &value : std::as_const(m_notes)) {
        const QVariantMap note = value.toMap();
        if (note.value(QStringLiteral("locked")).toBool())
            continue;
        for (const NostrMention &mention : mentionsIn(note.value(QStringLiteral("content")).toString())) {
            if (mention.eventId.size() != 32)
                continue;
            const QString id = nostr::bytesToHex(mention.eventId);
            if (m_events.contains(id) || seen.contains(id))
                continue;
            seen.insert(id);
            ids.append(id);
            if (ids.size() >= 20)
                break;
        }
        if (ids.size() >= 20)
            break;
    }
    if (ids.isEmpty())
        return;
    const QString signature = QString::fromUtf8(QJsonDocument(ids).toJson(QJsonDocument::Compact));
    if (signature == m_lastRefSignature)
        return;
    m_lastRefSignature = signature;
    replaceSubscription(m_refSubId, QStringLiteral("ref-%1").arg(++m_subSerial),
                        QJsonObject{{QStringLiteral("ids"), ids},
                                    {QStringLiteral("kinds"),
                                     QJsonArray{kNoteKind, kLongFormKind, kCommentKind, kHighlightKind,
                                                kPictureKind, kVideoKind, kShortVideoKind,
                                                kAddressableVideoKind, kAddressableShortVideoKind,
                                                kFileMetadataKind}},
                                    {QStringLiteral("limit"), static_cast<int>(ids.size())}});
}

bool Backend::isReferencedEvent(const QString &id) const {
    for (const QVariant &value : std::as_const(m_notes)) {
        const QVariantMap note = value.toMap();
        if (note.value(QStringLiteral("locked")).toBool())
            continue;
        for (const NostrMention &mention : mentionsIn(note.value(QStringLiteral("content")).toString())) {
            if (mention.eventId.size() == 32 && nostr::bytesToHex(mention.eventId) == id)
                return true;
        }
    }
    return false;
}

QVariantList Backend::noteReferences(const QString &content) const {
    QVariantList references;
    QSet<QString> seen;
    for (const NostrMention &mention : mentionsIn(content)) {
        if ((mention.hrp != QLatin1String("note") && mention.hrp != QLatin1String("nevent"))
            || mention.eventId.size() != 32)
            continue;
        const QString id = nostr::bytesToHex(mention.eventId);
        if (seen.contains(id))
            continue;
        seen.insert(id);
        const auto it = m_events.constFind(id);
        if (it == m_events.constEnd() || !isFeedKind(it->kind))
            continue;
        const QString name = profileName(it->pubkey);
        QVariantMap reference;
        reference.insert(QStringLiteral("id"), id);
        reference.insert(QStringLiteral("uri"), mention.uri);
        reference.insert(QStringLiteral("pubkey"), it->pubkey);
        reference.insert(QStringLiteral("author"), name.isEmpty() ? shortNpubFor(it->pubkey) : name);
        reference.insert(QStringLiteral("createdAt"), static_cast<double>(it->createdAt));
        reference.insert(QStringLiteral("content"), previewText(it->content));
        reference.insert(QStringLiteral("relays"), mention.relays);
        references.append(reference);
    }
    return references;
}

QString Backend::mentionLabel(const NostrMention &mention) const {
    if ((mention.hrp == QLatin1String("npub") || mention.hrp == QLatin1String("nprofile"))
        && mention.pubkey.size() == 32) {
        const QString pubkey = nostr::bytesToHex(mention.pubkey);
        const QString name = profileName(pubkey);
        if (!name.isEmpty())
            return QLatin1Char('@') + name;
        return QLatin1Char('@') + shortenEntity(nostr::encodeNpub(mention.pubkey));
    }
    if ((mention.hrp == QLatin1String("note") || mention.hrp == QLatin1String("nevent"))
        && mention.eventId.size() == 32) {
        const auto it = m_events.constFind(nostr::bytesToHex(mention.eventId));
        if (it != m_events.constEnd() && isFeedKind(it->kind)) {
            const QString name = profileName(it->pubkey);
            if (!name.isEmpty())
                return QChar(0x2197) + QStringLiteral(" ") + name;
        }
    }
    return defaultNostrLabel(mention);
}

QString Backend::richContentFor(const QString &content) const {
    return styledNoteContent(content, [this](const NostrMention &mention) {
        return mentionLabel(mention);
    });
}

QHash<QString, QString> Backend::emojiMapFor(const nostr::Event &event) const {
    QHash<QString, QString> map;
    for (const QStringList &tag : event.tags) {
        if (tag.size() < 3 || tag.first() != QLatin1String("emoji"))
            continue;
        const QString shortcode = tag.at(1).trimmed();
        const QString url = tag.at(2).trimmed();
        if (shortcode.isEmpty() || !isHttpUrl(url))
            continue;
        map.insert(shortcode, url);
    }
    for (auto it = m_customEmoji.constBegin(); it != m_customEmoji.constEnd(); ++it) {
        if (!map.contains(it.key()))
            map.insert(it.key(), it.value());
    }
    return map;
}

QString Backend::richContentFor(const nostr::Event &event) const {
    if (event.kind == kLongFormKind)
        return longFormHtmlFor(event.content);
    const QHash<QString, QString> emoji = emojiMapFor(event);
    return styledNoteContent(
        event.content,
        [this](const NostrMention &mention) { return mentionLabel(mention); },
        emoji.isEmpty() ? nullptr : &emoji);
}

QString Backend::longFormHtmlFor(const QString &markdown) const {
    // A small Markdown subset for NIP-23 long-form posts: headings, lists,
    // quotes, code blocks, images, links, and inline emphasis.
    QString html;
    const QStringList lines = markdown.split(QLatin1Char('\n'));
    bool inCode = false;
    bool inList = false;
    const auto closeList = [&]() {
        if (inList) {
            html += QStringLiteral("</ul>");
            inList = false;
        }
    };
    const auto inlineFormat = [](const QString &text) {
        QString escaped = escapeHtml(text);
        escaped.replace(QRegularExpression(QStringLiteral("`([^`]+)`")),
                        QStringLiteral("<code>\\1</code>"));
        escaped.replace(QRegularExpression(QStringLiteral("\\*\\*([^*]+)\\*\\*")),
                        QStringLiteral("<b>\\1</b>"));
        escaped.replace(QRegularExpression(QStringLiteral("(?<!\\*)\\*([^*]+)\\*(?!\\*)")),
                        QStringLiteral("<i>\\1</i>"));
        escaped.replace(QRegularExpression(QStringLiteral("\\[([^\\]]+)\\]\\((https?://[^)\\s]+)\\)")),
                        QStringLiteral("<a href=\"\\2\">\\1</a>"));
        return escaped;
    };
    for (const QString &rawLine : lines) {
        const QString line = rawLine;
        if (line.trimmed().startsWith(QLatin1String("```"))) {
            closeList();
            html += inCode ? QStringLiteral("</pre>") : QStringLiteral("<pre>");
            inCode = !inCode;
            continue;
        }
        if (inCode) {
            html += escapeHtml(line + QLatin1Char('\n'));
            continue;
        }
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty()) {
            closeList();
            continue;
        }
        if (trimmed.startsWith(QLatin1Char('#'))) {
            int level = 0;
            while (level < trimmed.size() && trimmed.at(level) == QLatin1Char('#') && level < 6)
                ++level;
            if (level >= 1 && level <= 6 && trimmed.size() > level
                && trimmed.at(level) == QLatin1Char(' ')) {
                closeList();
                const QString heading = trimmed.mid(level + 1).trimmed();
                html += QStringLiteral("<h%1>%2</h%1>").arg(level).arg(inlineFormat(heading));
                continue;
            }
        }
        if (trimmed.startsWith(QLatin1String("> "))) {
            closeList();
            html += QStringLiteral("<blockquote>") + inlineFormat(trimmed.mid(2)) + QStringLiteral("</blockquote>");
            continue;
        }
        if (trimmed.startsWith(QLatin1String("- ")) || trimmed.startsWith(QLatin1String("* "))) {
            if (!inList) {
                html += QStringLiteral("<ul>");
                inList = true;
            }
            html += QStringLiteral("<li>") + inlineFormat(trimmed.mid(2)) + QStringLiteral("</li>");
            continue;
        }
        const QRegularExpression imagePattern(QStringLiteral("^!\\[[^\\]]*\\]\\((https?://[^)\\s]+)\\)$"));
        const QRegularExpressionMatch imageMatch = imagePattern.match(trimmed);
        if (imageMatch.hasMatch()) {
            closeList();
            html += QStringLiteral("<p><img src=\"") + escapeHtml(imageMatch.captured(1))
                    + QStringLiteral("\" /></p>");
            continue;
        }
        closeList();
        html += QStringLiteral("<p>") + inlineFormat(trimmed) + QStringLiteral("</p>");
    }
    if (inCode)
        html += QStringLiteral("</pre>");
    closeList();
    return html;
}

void Backend::openNostrUri(const QString &uri) {
    const NostrMention mention = parseNostrMention(uri);
    if (!mention.valid) {
        setError(tr("That Nostr reference isn't valid."));
        return;
    }
    if ((mention.hrp == QLatin1String("npub") || mention.hrp == QLatin1String("nprofile"))
        && mention.pubkey.size() == 32) {
        viewUserTimeline(nostr::bytesToHex(mention.pubkey));
        return;
    }
    if ((mention.hrp == QLatin1String("note") || mention.hrp == QLatin1String("nevent"))
        && mention.eventId.size() == 32) {
        const QString id = nostr::bytesToHex(mention.eventId);
        for (int i = 0; i < m_notes.size(); ++i) {
            if (m_notes.at(i).toMap().value(QStringLiteral("id")).toString() == id) {
                selectIndex(i);
                return;
            }
        }
    }
    const QUrl external(QStringLiteral("https://njump.me/") + mention.uri);
    if (!external.isValid() || !QDesktopServices::openUrl(external))
        setError(tr("Couldn't open the link."));
}

void Backend::openHashtag(const QString &tag) {
    const QString normalized = normalizeHashtag(tag);
    if (normalized.isEmpty() || normalized == m_hashtagFilter)
        return;
    const bool hadTimeline = !m_timelinePubkey.isEmpty();
    m_timelinePubkey.clear();
    const bool hadBookmarks = m_bookmarkMode;
    m_bookmarkMode = false;
    m_hashtagFilter = normalized;
    if (hadTimeline)
        emit timelineChanged();
    if (hadBookmarks)
        emit bookmarkModeChanged();
    emit hashtagChanged();
    rebuildFeed();
    if (m_started)
        subscribeHashtag();
}

void Backend::clearHashtag() {
    if (m_hashtagFilter.isEmpty())
        return;
    m_hashtagFilter.clear();
    emit hashtagChanged();
    rebuildFeed();
    if (m_started)
        subscribePublic();
}

QString Backend::timelineAuthor() const {
    if (m_timelinePubkey.isEmpty())
        return QString();
    const QString name = profileName(m_timelinePubkey);
    return name.isEmpty() ? shortNpubFor(m_timelinePubkey) : name;
}

void Backend::viewUserTimeline(const QString &pubkey) {
    const QString wanted = pubkey.trimmed().toLower();
    if (wanted.isEmpty() || !nostr::isValidPubkey(wanted) || wanted == m_timelinePubkey)
        return;
    const bool hadHashtag = !m_hashtagFilter.isEmpty();
    m_hashtagFilter.clear();
    const bool hadBookmarks = m_bookmarkMode;
    m_bookmarkMode = false;
    m_timelinePubkey = wanted;
    if (hadHashtag)
        emit hashtagChanged();
    if (hadBookmarks)
        emit bookmarkModeChanged();
    emit timelineChanged();
    rebuildFeed();
    scheduleMetadataRequest();
    if (m_started)
        subscribeUserTimeline();
}

void Backend::clearUserTimeline() {
    if (m_timelinePubkey.isEmpty())
        return;
    m_timelinePubkey.clear();
    emit timelineChanged();
    rebuildFeed();
    if (m_started)
        subscribePublic();
}

QVariantMap Backend::replyTarget() const {
    if (m_replyToId.isEmpty())
        return {};
    QVariantMap map;
    map.insert(QStringLiteral("id"), m_replyToId);
    map.insert(QStringLiteral("pubkey"), m_replyToPubkey);
    const QString name = profileName(m_replyToPubkey);
    map.insert(QStringLiteral("author"), name.isEmpty() ? shortNpubFor(m_replyToPubkey) : name);
    map.insert(QStringLiteral("preview"), m_replyToPreview);
    return map;
}

bool Backend::startReply() {
    if (!canPublish()) {
        setError(readOnly() ? tr("This is a read-only identity. Import an nsec key to publish.")
                            : tr("Create or import an identity first."));
        return false;
    }
    const QVariantMap note = selectedNote();
    if (note.isEmpty() || note.value(QStringLiteral("encrypted")).toBool()
        || note.value(QStringLiteral("locked")).toBool())
        return false;
    const QString id = note.value(QStringLiteral("id")).toString();
    const QString pubkey = note.value(QStringLiteral("pubkey")).toString().toLower();
    if (id.isEmpty() || pubkey.isEmpty())
        return false;

    const auto eventIt = m_events.constFind(id);
    QString rootId;
    QString rootPubkey;
    QString firstEId;
    QString firstEPubkey;
    if (eventIt != m_events.constEnd() && eventIt->kind == kNoteKind) {
        for (const QStringList &tag : eventIt->tags) {
            if (tag.size() < 2 || tag.first() != QLatin1String("e"))
                continue;
            const QString marker = tag.size() >= 4 ? tag.at(3) : QString();
            const QString tagPubkey = tag.size() >= 5 ? tag.at(4).toLower() : QString();
            if (firstEId.isEmpty()) {
                firstEId = tag.at(1).toLower();
                firstEPubkey = tagPubkey;
            }
            if (marker == QLatin1String("root") && rootId.isEmpty()) {
                rootId = tag.at(1).toLower();
                rootPubkey = tagPubkey;
            }
        }
    }
    if (rootId.isEmpty()) {
        rootId = firstEId;
        rootPubkey = firstEPubkey;
    }

    QList<QStringList> tags;
    const auto eTag = [](const QString &eventId, const QString &marker, const QString &author) {
        QStringList tag{QStringLiteral("e"), eventId, QString(), marker};
        if (!author.isEmpty())
            tag << author;
        return tag;
    };
    if (!rootId.isEmpty()) {
        tags << eTag(rootId, QStringLiteral("root"), rootPubkey);
        if (id != rootId)
            tags << eTag(id, QStringLiteral("reply"), pubkey);
    } else {
        tags << eTag(id, QStringLiteral("root"), pubkey);
    }

    QSet<QString> mentioned;
    mentioned.insert(pubkey);
    tags << QStringList{QStringLiteral("p"), pubkey};
    if (eventIt != m_events.constEnd() && eventIt->kind == kNoteKind) {
        for (const QStringList &tag : eventIt->tags) {
            if (tag.size() < 2 || tag.first() != QLatin1String("p"))
                continue;
            const QString key = tag.at(1).toLower();
            if (key.isEmpty() || mentioned.contains(key))
                continue;
            mentioned.insert(key);
            tags << QStringList{QStringLiteral("p"), key};
        }
    }

    m_replyToId = id;
    m_replyToPubkey = pubkey;
    m_replyToPreview = previewText(note.value(QStringLiteral("preview")).toString(), 180);
    m_replyTags = tags;
    emit replyTargetChanged();
    return true;
}

void Backend::cancelReply() {
    if (m_replyToId.isEmpty() && m_replyToPubkey.isEmpty() && m_replyTags.isEmpty())
        return;
    m_replyToId.clear();
    m_replyToPubkey.clear();
    m_replyToPreview.clear();
    m_replyTags.clear();
    emit replyTargetChanged();
}

void Backend::scheduleLinkPreviewRequest() {
    if (m_started)
        m_linkTimer.start();
}

QVariantList Backend::noteLinkPreviews(const QString &content, const QVariantList &media) const {
    QSet<QString> mediaUrls;
    for (const QVariant &value : media) {
        const QString url = value.toMap().value(QStringLiteral("url")).toString();
        if (url.isEmpty())
            continue;
        mediaUrls.insert(url);
        mediaUrls.insert(QUrl(url).toString());
    }
    QVariantList previews;
    for (const QString &url : extractHttpUrls(content)) {
        const QString canonical = QUrl(url).toString();
        if (mediaUrls.contains(url) || mediaUrls.contains(canonical)
            || !mediaKindFor(QUrl(url), {}).isEmpty())
            continue;
        const auto it = m_linkPreviews.constFind(url);
        if (it == m_linkPreviews.constEnd())
            continue;
        if (it->title.isEmpty() && it->description.isEmpty() && it->image.isEmpty())
            continue;
        QVariantMap map;
        map.insert(QStringLiteral("url"), it->url);
        map.insert(QStringLiteral("title"), it->title);
        map.insert(QStringLiteral("description"), it->description);
        map.insert(QStringLiteral("image"), it->image);
        map.insert(QStringLiteral("siteName"), it->siteName);
        previews.append(map);
        if (previews.size() >= kMaxLinkPreviewsPerNote)
            break;
    }
    return previews;
}

void Backend::requestLinkPreviews() {
    if (!m_started)
        return;
    const QVariantMap note = selectedNote();
    if (note.isEmpty() || note.value(QStringLiteral("locked")).toBool())
        return;
    QSet<QString> mediaUrls;
    for (const QVariant &value : note.value(QStringLiteral("media")).toList()) {
        const QString url = value.toMap().value(QStringLiteral("url")).toString();
        if (url.isEmpty())
            continue;
        mediaUrls.insert(url);
        mediaUrls.insert(QUrl(url).toString());
    }
    int accepted = 0;
    for (const QString &url : extractHttpUrls(note.value(QStringLiteral("content")).toString())) {
        if (accepted >= kMaxLinkPreviewsPerNote)
            break;
        const QString canonical = QUrl(url).toString();
        if (mediaUrls.contains(url) || mediaUrls.contains(canonical)
            || !mediaKindFor(QUrl(url), {}).isEmpty())
            continue;
        if (m_linkPreviews.contains(url)) {
            ++accepted;
            continue;
        }
        if (m_linkAttempted.contains(url) || m_linkReplies.contains(url))
            continue;
        fetchLinkPreview(url);
        ++accepted;
    }
}

void Backend::fetchLinkPreview(const QString &url) {
    QUrl parsed;
    if (!isHttpUrl(url, &parsed) || m_linkReplies.contains(url))
        return;
    m_linkAttempted.insert(url);
    QNetworkRequest request(parsed);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Qtnostr/0.1"));
    request.setRawHeader("Accept", "text/html,application/xhtml+xml;q=0.9,*/*;q=0.1");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setMaximumRedirectsAllowed(5);
    request.setTransferTimeout(kLinkPreviewTimeoutMs);
    QNetworkReply *reply = m_network.get(request);
    m_linkReplies.insert(url, reply);
    connect(reply, &QNetworkReply::downloadProgress, this, [reply](qint64 received, qint64) {
        if (received > kMaxLinkPreviewBytes)
            reply->abort();
    });
    connect(reply, &QNetworkReply::readyRead, this, [reply]() {
        if (reply->bytesAvailable() > kMaxLinkPreviewBytes)
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, url, reply]() {
        if (m_linkReplies.value(url) == reply)
            m_linkReplies.remove(url);
        const QNetworkReply::NetworkError error = reply->error();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString contentType = reply->header(QNetworkRequest::ContentTypeHeader).toString().toLower();
        const QUrl finalUrl = reply->url();
        const QByteArray body = error == QNetworkReply::NoError ? reply->readAll() : QByteArray();
        reply->deleteLater();
        m_linkAttempted.insert(url);
        if (error != QNetworkReply::NoError || status < 200 || status >= 300)
            return;
        const QString mime = contentType.section(QLatin1Char(';'), 0, 0).trimmed();
        if (!mime.isEmpty() && mime != QLatin1String("text/html")
            && mime != QLatin1String("application/xhtml+xml"))
            return;
        if (body.isEmpty() || body.size() > kMaxLinkPreviewBytes)
            return;
        const OpenGraphData og = parseOpenGraph(QString::fromUtf8(body), finalUrl);
        if (!og.hasOpenGraph || (og.title.isEmpty() && og.description.isEmpty() && og.image.isEmpty()))
            return;
        LinkPreview preview;
        preview.url = url;
        preview.title = og.title;
        preview.description = og.description;
        preview.image = og.image;
        preview.siteName = og.siteName;
        m_linkPreviews.insert(url, preview);
        scheduleStateSave();
        rebuildFeed();
    });
}

void Backend::clearLinkPreviewRequests() {
    m_linkTimer.stop();
    const auto replies = m_linkReplies;
    m_linkReplies.clear();
    for (QNetworkReply *reply : replies) {
        if (!reply)
            continue;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    m_linkAttempted.clear();
    m_linkPreviews.clear();
}

void Backend::refresh() {
    cancelPendingOperations();
    m_error.clear();
    emit errorChanged();
    m_lastRefSignature.clear();
    m_linkAttempted.clear();
    if (m_publicMode)
        subscribePublic();
    else if (hasIdentity())
        subscribeIdentity();
    else
        subscribePublic();
    scheduleReferenceRequest();
    scheduleLinkPreviewRequest();
    if (connectedRelays() == 0)
        setLoading(false);
}

// --- Feed -------------------------------------------------------------------

void Backend::ingestEvent(const QJsonObject &object) {
    handleEventObject(object);
}

void Backend::flushPendingEvents() {
    QList<QJsonObject> pending;
    pending.swap(m_pendingEvents);
    if (pending.isEmpty())
        return;
    const int batch = qMin(pending.size(), kEventsPerFlush);
    m_batchingEvents = true;
    for (int i = 0; i < batch; ++i) {
        const QJsonObject &object = pending.at(i);
        handleEventObject(object);
        const QString id = object.value(QStringLiteral("id")).toString().toLower();
        if (!id.isEmpty())
            m_pendingEventIds.remove(id);
    }
    m_batchingEvents = false;
    for (int i = batch; i < pending.size(); ++i)
        m_pendingEvents.append(pending.at(i));
    if (m_feedRebuildPending) {
        m_feedRebuildPending = false;
        rebuildFeed();
    }
    if (!m_pendingEvents.isEmpty())
        m_eventTimer.start();
}

void Backend::handleEventObject(const QJsonObject &object) {
    bool ok = false;
    const nostr::Event event = nostr::Event::fromJson(object, &ok);
    if (!ok || m_events.contains(event.id) || !event.verifyId() || !event.verifySignature())
        return;
    if (isProtectedEvent(event) && event.pubkey != m_pubkey)
        return;
    if (event.kind == kProfileKind)
        ingestProfile(event);
    else if (event.kind == kContactsKind)
        ingestContactList(event);
    else if (event.kind == kRelayListKind)
        ingestRelayList(event);
    else if (event.kind == kDmInboxKind)
        ingestDmInbox(event);
    else if (event.kind == kMuteListKind || event.kind == kBookmarkListKind)
        ingestList(event);
    else if (event.kind == kBlossomListKind)
        ingestBlossomServers(event);
    else if (event.kind == kBadgeDefinitionKind)
        ingestBadgeDefinition(event);
    else if (event.kind == kBadgeAwardKind)
        ingestBadgeAward(event);
    else if (event.kind == kProfileBadgesKind)
        ingestProfileBadges(event);
    else if (event.kind == kBadgeSetKind) {
        if (exactTagValue(event.tags, QStringLiteral("d")) == QLatin1String("profile_badges"))
            ingestProfileBadges(event);
    } else if (event.kind == kStatusKind)
        ingestStatus(event);
    else if (event.kind == kNoteKind)
        ingestNote(event);
    else if (event.kind == kRepostKind || event.kind == kGenericRepostKind)
        ingestRepost(event);
    else if (event.kind == kLongFormKind || event.kind == kCommentKind) {
        if (event.kind == kLongFormKind) {
            if (!shouldReplaceAddressable(event))
                return;
            removeAddressableVersions(event);
        }
        ingestLongForm(event);
    }
    else if (event.kind == kEmojiKind) {
        if (!shouldReplaceAddressable(event))
            return;
        removeAddressableVersions(event);
        indexEventMeta(event);
        m_events.insert(event.id, event);
        rebuildFeed();
        scheduleStateSave();
        scheduleEmojiRequest();
    }
    else if (event.kind == kAddressableVideoKind || event.kind == kAddressableShortVideoKind) {
        if (!shouldReplaceAddressable(event))
            return;
        removeAddressableVersions(event);
        ingestNote(event);
    }
    else if (event.kind == kPictureKind || event.kind == kVideoKind || event.kind == kShortVideoKind
             || event.kind == kHighlightKind || event.kind == kFileMetadataKind)
        ingestNote(event);
    else if (event.kind == kReactionKind)
        ingestReaction(event);
    else if (event.kind == kDeletionKind)
        ingestDeletion(event);
    else if (event.kind == kEncryptedDmKind || event.kind == kGiftWrapKind)
        ingestPrivateEvent(event);
    else if (isReferencedEvent(event.id)) {
        m_events.insert(event.id, event);
        if (m_events.size() > kMaxEvents)
            pruneEvents(event.id);
        rebuildFeed();
        scheduleMetadataRequest();
        scheduleStateSave();
    }
}

void Backend::ingestProfile(const nostr::Event &event) {
    const auto existing = m_profiles.constFind(event.pubkey);
    if (existing != m_profiles.constEnd() && existing->updatedAt >= event.createdAt) {
        if (event.createdAt > 0 && (existing->createdAt == 0 || event.createdAt < existing->createdAt)) {
            Profile older = *existing;
            older.createdAt = event.createdAt;
            m_profiles.insert(event.pubkey, older);
            scheduleStateSave();
        }
        return;
    }
    const QJsonObject meta = QJsonDocument::fromJson(event.content.toUtf8()).object();
    Profile profile;
    profile.createdAt = existing != m_profiles.constEnd() && existing->createdAt > 0
                            ? existing->createdAt
                            : event.createdAt;
    profile.updatedAt = event.createdAt;
    profile.name = meta.value(QStringLiteral("name")).toString();
    profile.displayName = meta.value(QStringLiteral("display_name")).toString();
    profile.about = meta.value(QStringLiteral("about")).toString();
    profile.picture = meta.value(QStringLiteral("picture")).toString();
    profile.nip05 = meta.value(QStringLiteral("nip05")).toString();
    profile.website = meta.value(QStringLiteral("website")).toString();
    m_profiles.insert(event.pubkey, profile);
    m_events.insert(event.id, event);
    scheduleStateSave();
    if (event.pubkey == m_pubkey)
        emit identityChanged();
    if (event.pubkey == m_timelinePubkey)
        emit timelineChanged();
    if (event.pubkey == m_replyToPubkey)
        emit replyTargetChanged();
    rebuildFeed();
    emit profileUpdated(event.pubkey);
}

void Backend::ingestContactList(const nostr::Event &event) {
    const auto existing = m_contacts.constFind(event.pubkey);
    if (existing != m_contacts.constEnd() && existing->createdAt > event.createdAt)
        return;
    if (event.pubkey == m_pubkey) {
        if (m_pendingContact)
            return;
        if (existing != m_contacts.constEnd() && existing->createdAt >= event.createdAt)
            return;
        applyContactState(event.tags, event.content, event.createdAt);
        m_events.insert(event.id, event);
        rebuildFeed();
        emit identityChanged();
        emit selectionChanged();
        if (m_started && !readOnly() && !m_publicMode)
            subscribePublic();
    } else {
        m_contacts.insert(event.pubkey, ContactState{event.createdAt, event.content, event.tags});
        scheduleStateSave();
    }
}

void Backend::ingestNote(const nostr::Event &event) {
    if (m_events.contains(event.id))
        return;
    indexEventMeta(event);
    const bool referenced = isReferencedEvent(event.id);
    const bool inFeed = includeInFeed(event);
    if (inFeed)
        m_pendingFeedIds.insert(event.id);
    m_events.insert(event.id, event);
    if (m_events.size() > kMaxEvents)
        pruneEvents(event.id);
    if (inFeed || referenced) {
        rebuildFeed();
        scheduleMetadataRequest();
        scheduleVerification();
        scheduleStateSave();
    }
}

void Backend::ingestPrivateEvent(const nostr::Event &event) {
    if (m_events.contains(event.id))
        return;
    const PrivateNote privateNote = decryptPrivateNote(event);
    if (!privateNote.involved)
        return;
    const bool inFeed = includeInFeed(event);
    if (inFeed)
        m_pendingFeedIds.insert(event.id);
    m_events.insert(event.id, event);
    if (m_events.size() > kMaxEvents)
        pruneEvents(event.id);
    if (inFeed) {
        rebuildFeed();
        scheduleMetadataRequest();
        scheduleStateSave();
    }
}

Backend::PrivateNote Backend::decryptPrivateNote(const nostr::Event &event) const {
    PrivateNote result;
    if (m_pubkey.isEmpty())
        return result;

    if (event.kind == kEncryptedDmKind) {
        bool involved = event.pubkey == m_pubkey;
        for (const QStringList &tag : event.tags) {
            if (tag.size() >= 2 && tag.first() == QLatin1String("p")
                && tag.at(1).toLower() == m_pubkey) {
                involved = true;
                break;
            }
        }
        if (!involved)
            return result;
        result.involved = true;
        result.kind = event.kind;
        result.sender = event.pubkey;
        result.createdAt = event.createdAt;
        result.tags = event.tags;
        if (m_secret.isEmpty()) {
            result.locked = true;
            return result;
        }
        QString peer;
        QString firstPeer;
        if (event.pubkey == m_pubkey) {
            for (const QStringList &tag : event.tags) {
                if (tag.size() < 2 || tag.first() != QLatin1String("p"))
                    continue;
                const QString candidate = tag.at(1).toLower();
                if (!nostr::isValidPubkey(candidate))
                    continue;
                if (firstPeer.isEmpty())
                    firstPeer = candidate;
                if (candidate != m_pubkey) {
                    peer = candidate;
                    break;
                }
            }
            if (peer.isEmpty())
                peer = firstPeer;
        } else {
            peer = event.pubkey;
        }
        if (!nostr::isValidPubkey(peer)) {
            result.locked = true;
            return result;
        }
        QString plain;
        if (nostr::nip04Decrypt(event.content, m_secret, nostr::hexToBytes(peer), &plain))
            result.content = plain;
        else
            result.locked = true;
        return result;
    }

    if (event.kind == kGiftWrapKind) {
        bool addressed = false;
        for (const QStringList &tag : event.tags) {
            if (tag.size() >= 2 && tag.first() == QLatin1String("p")
                && tag.at(1).toLower() == m_pubkey) {
                addressed = true;
                break;
            }
        }
        if (!addressed)
            return result;
        result.involved = true;
        result.kind = event.kind;
        result.createdAt = event.createdAt;
        if (m_secret.isEmpty()) {
            result.locked = true;
            return result;
        }
        QString sealJson;
        if (!nostr::nip44Decrypt(event.content, m_secret, nostr::hexToBytes(event.pubkey), &sealJson)) {
            result.locked = true;
            return result;
        }
        QJsonParseError parseError;
        const QJsonDocument sealDocument = QJsonDocument::fromJson(sealJson.toUtf8(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !sealDocument.isObject()) {
            result.locked = true;
            return result;
        }
        bool ok = false;
        const nostr::Event seal = nostr::Event::fromJson(sealDocument.object(), &ok);
        if (!ok || seal.kind != kSealKind || !seal.verifyId() || !seal.verifySignature()) {
            result.locked = true;
            return result;
        }
        QString rumorJson;
        if (!nostr::nip44Decrypt(seal.content, m_secret, nostr::hexToBytes(seal.pubkey), &rumorJson)) {
            result.locked = true;
            return result;
        }
        const QJsonDocument rumorDocument = QJsonDocument::fromJson(rumorJson.toUtf8(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !rumorDocument.isObject()) {
            result.locked = true;
            return result;
        }
        nostr::Event rumor;
        if (!parseRumor(rumorDocument.object(), &rumor) || rumor.pubkey != seal.pubkey
            || (rumor.kind != kPrivateChatKind && rumor.kind != kPrivateFileKind
                && rumor.kind != kNoteKind)) {
            result.locked = true;
            return result;
        }
        result.content = rumor.content;
        result.sender = rumor.pubkey;
        result.kind = rumor.kind;
        result.createdAt = rumor.createdAt > 0 ? rumor.createdAt : event.createdAt;
        result.tags = rumor.tags;
        result.locked = false;
        return result;
    }

    return result;
}

bool Backend::includeInFeed(const nostr::Event &event) const {
    if (isDeleted(event.id) || isExpired(event))
        return false;
    if (m_deleted.contains(event.id) && !m_ownDeletions.contains(event.id))
        return false;
    if (isProtectedEvent(event) && event.pubkey != m_pubkey)
        return false;
    if (m_bookmarkMode)
        return isBookmarkedEvent(event);
    if (!m_hashtagFilter.isEmpty())
        return isFeedKind(event.kind) && eventHasHashtag(event.tags, event.content, m_hashtagFilter);
    if (!m_timelinePubkey.isEmpty())
        return isFeedKind(event.kind) && event.pubkey.toLower() == m_timelinePubkey;
    if (event.kind == kEncryptedDmKind || event.kind == kGiftWrapKind) {
        if (m_publicMode || m_pubkey.isEmpty())
            return false;
        return decryptPrivateNote(event).involved;
    }
    if (event.pubkey != m_pubkey && m_muted.contains(event.pubkey))
        return false;
    if (!isFeedKind(event.kind) && event.kind != kRepostKind && event.kind != kGenericRepostKind)
        return false;
    if (m_publicMode || m_follows.isEmpty())
        return true;
    return m_follows.contains(event.pubkey) || event.pubkey == m_pubkey;
}

void Backend::pruneEvents(const QString &keepId) {
    constexpr int kPruneSlack = 64;
    if (m_events.size() <= kMaxEvents + kPruneSlack)
        return;
    QList<QPair<qint64, QString>> candidates;
    candidates.reserve(m_events.size());
    for (auto it = m_events.constBegin(); it != m_events.constEnd(); ++it) {
        if (it.key() == keepId || m_feedEventIds.contains(it.key())
            || m_pendingFeedIds.contains(it.key()))
            continue;
        candidates.append({it->createdAt, it.key()});
    }
    std::sort(candidates.begin(), candidates.end(), [](const auto &a, const auto &b) {
        if (a.first != b.first)
            return a.first < b.first;
        return a.second < b.second;
    });
    int excess = int(m_events.size()) - kMaxEvents;
    for (int i = 0; i < candidates.size() && excess > 0; ++i, --excess)
        m_events.remove(candidates.at(i).second);
}

QString Backend::profileName(const QString &pubkey) const {
    const auto it = m_profiles.constFind(pubkey);
    if (it != m_profiles.constEnd()) {
        if (!it->displayName.isEmpty())
            return it->displayName;
        if (!it->name.isEmpty())
            return it->name;
    }
    return QString();
}

QVariantMap Backend::profileMap(const QString &pubkey) const {
    QVariantMap map;
    const QString key = pubkey.trimmed().toLower();
    if (!nostr::isValidPubkey(key))
        return map;
    const auto it = m_profiles.constFind(key);
    const bool hasProfile = it != m_profiles.constEnd();
    const Profile profile = hasProfile ? *it : Profile{};
    const QString name = profileName(key);
    const QString display = name.isEmpty() ? shortNpubFor(key) : name;
    const QString picture = isHttpUrl(profile.picture) ? profile.picture.trimmed() : QString();
    const QString website = isHttpUrl(profile.website) ? profile.website.trimmed() : QString();
    map.insert(QStringLiteral("pubkey"), key);
    map.insert(QStringLiteral("npub"), npubFor(key));
    map.insert(QStringLiteral("shortNpub"), shortNpubFor(key));
    map.insert(QStringLiteral("name"), profile.name);
    map.insert(QStringLiteral("displayName"), display);
    map.insert(QStringLiteral("author"), display);
    map.insert(QStringLiteral("initial"), initialFor(display));
    map.insert(QStringLiteral("avatar"), picture);
    map.insert(QStringLiteral("nip05"), profile.nip05.trimmed());
    map.insert(QStringLiteral("about"), profile.about.trimmed());
    map.insert(QStringLiteral("website"), website);
    map.insert(QStringLiteral("createdAt"), static_cast<double>(profile.createdAt));
    map.insert(QStringLiteral("updatedAt"), static_cast<double>(profile.updatedAt));
    map.insert(QStringLiteral("followed"), m_follows.contains(key));
    map.insert(QStringLiteral("own"), key == m_pubkey);
    map.insert(QStringLiteral("hasProfile"), hasProfile);
    const auto status = m_statuses.constFind(key);
    map.insert(QStringLiteral("status"),
               status != m_statuses.constEnd() ? status->content : QString());
    map.insert(QStringLiteral("statusUrl"),
               status != m_statuses.constEnd() ? status->url : QString());
    map.insert(QStringLiteral("muted"), m_muted.contains(key));
    QVariantList badges;
    const QList<QPair<QString, QString>> pairs = m_profileBadges.value(key);
    for (const QPair<QString, QString> &pair : pairs) {
        const auto definition = m_badges.constFind(pair.first);
        if (definition == m_badges.constEnd())
            continue;
        const auto award = m_badgeAwards.constFind(pair.second);
        if (award != m_badgeAwards.constEnd() && !award->definition.isEmpty()
            && award->definition != pair.first)
            continue;
        QVariantMap badge;
        badge.insert(QStringLiteral("name"),
                     definition->name.isEmpty() ? definition->identifier : definition->name);
        badge.insert(QStringLiteral("image"),
                     isHttpUrl(definition->image)
                         ? definition->image.trimmed()
                         : (isHttpUrl(definition->thumb) ? definition->thumb.trimmed() : QString()));
        badge.insert(QStringLiteral("description"), definition->description);
        badge.insert(QStringLiteral("issuer"), definition->issuer);
        badge.insert(QStringLiteral("award"), pair.second);
        badges.append(badge);
    }
    map.insert(QStringLiteral("badges"), badges);
    return map;
}

QString Backend::initialFor(const QString &name) {
    const QString trimmed = name.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("?") : trimmed.left(1).toUpper();
}

QString Backend::shortNpubFor(const QString &pubkey) const {
    const auto cached = m_shortNpubCache.constFind(pubkey);
    if (cached != m_shortNpubCache.constEnd())
        return *cached;
    const QString encoded = nostr::encodeNpub(nostr::hexToBytes(pubkey));
    const QString shortForm = encoded.size() > 18
                                  ? encoded.left(10) + QChar(0x2026) + encoded.right(6)
                                  : encoded;
    m_shortNpubCache.insert(pubkey, shortForm);
    return shortForm;
}

QVariantMap Backend::noteToMap(const nostr::Event &event) const {
    QVariantMap map;
    const auto addProfileMetadata = [this, &map](const QString &pubkey) {
        const auto it = m_profiles.constFind(pubkey);
        if (it == m_profiles.constEnd()) {
            map.insert(QStringLiteral("avatar"), QString());
            map.insert(QStringLiteral("nip05"), QString());
            map.insert(QStringLiteral("about"), QString());
            map.insert(QStringLiteral("website"), QString());
            map.insert(QStringLiteral("profileCreatedAt"), 0.0);
            return;
        }
        map.insert(QStringLiteral("avatar"), isHttpUrl(it->picture) ? it->picture.trimmed() : QString());
        map.insert(QStringLiteral("nip05"), it->nip05.trimmed());
        map.insert(QStringLiteral("about"), it->about.trimmed());
        map.insert(QStringLiteral("website"), isHttpUrl(it->website) ? it->website.trimmed() : QString());
        map.insert(QStringLiteral("profileCreatedAt"), static_cast<double>(it->createdAt));
    };
    if (event.kind == kEncryptedDmKind || event.kind == kGiftWrapKind) {
        const PrivateNote privateNote = decryptPrivateNote(event);
        const QString sender = !privateNote.sender.isEmpty()
                                   ? privateNote.sender
                                   : event.kind == kEncryptedDmKind ? event.pubkey : QString();
        const QString name = sender.isEmpty() ? QString() : profileName(sender);
        const QString display = !name.isEmpty()
                                   ? name
                                   : !sender.isEmpty()
                                         ? shortNpubFor(sender)
                                         : tr("Encrypted message");
        const QString content = privateNote.locked ? tr("Couldn't decrypt this message.")
                                                   : privateNote.content;
        const QVariantList media = privateNote.locked ? QVariantList{} : noteMedia(privateNote.tags, content, privateNote.kind);
        map.insert(QStringLiteral("id"), event.id);
        map.insert(QStringLiteral("pubkey"), sender);
        map.insert(QStringLiteral("createdAt"),
                   static_cast<double>(privateNote.createdAt > 0 ? privateNote.createdAt : event.createdAt));
        map.insert(QStringLiteral("content"), content);
        map.insert(QStringLiteral("preview"),
                   privateNote.locked
                       ? content
                       : readableNoteText(content, [this](const NostrMention &mention) {
                             return mentionLabel(mention);
                         }));
        map.insert(QStringLiteral("richContent"),
                   privateNote.locked ? escapeHtmlWithBreaks(content) : richContentFor(content));
        map.insert(QStringLiteral("references"),
                   privateNote.locked ? QVariantList{} : noteReferences(content));
        map.insert(QStringLiteral("media"), media);
        map.insert(QStringLiteral("linkPreviews"),
                   privateNote.locked ? QVariantList{} : noteLinkPreviews(content, media));
        map.insert(QStringLiteral("links"), privateNote.locked ? QStringList{} : extractHttpUrls(content));
        map.insert(QStringLiteral("author"), display);
        map.insert(QStringLiteral("initial"), initialFor(display));
        addProfileMetadata(sender);
        map.insert(QStringLiteral("followed"), !sender.isEmpty() && m_follows.contains(sender));
        map.insert(QStringLiteral("own"), sender == m_pubkey);
        map.insert(QStringLiteral("replyTo"), QStringList{});
        map.insert(QStringLiteral("encrypted"), true);
        map.insert(QStringLiteral("locked"), privateNote.locked);
        return map;
    }

    const QString name = profileName(event.pubkey);
    const QString display = name.isEmpty() ? shortNpubFor(event.pubkey) : name;
    map.insert(QStringLiteral("id"), event.id);
    map.insert(QStringLiteral("pubkey"), event.pubkey);
    map.insert(QStringLiteral("createdAt"), static_cast<double>(event.createdAt));
    map.insert(QStringLiteral("content"), event.content);
    map.insert(QStringLiteral("preview"),
               readableNoteText(event.content, [this](const NostrMention &mention) {
                   return mentionLabel(mention);
               }));
    map.insert(QStringLiteral("richContent"), richContentFor(event));
    map.insert(QStringLiteral("references"), noteReferences(event.content));
    const QVariantList media = noteMedia(event.tags, event.content, event.kind);
    map.insert(QStringLiteral("media"), media);
    map.insert(QStringLiteral("linkPreviews"), noteLinkPreviews(event.content, media));
    map.insert(QStringLiteral("links"), extractHttpUrls(event.content));
    map.insert(QStringLiteral("author"), display);
    map.insert(QStringLiteral("initial"), initialFor(display));
    addProfileMetadata(event.pubkey);
    map.insert(QStringLiteral("followed"), m_follows.contains(event.pubkey));
    map.insert(QStringLiteral("own"), event.pubkey == m_pubkey);
    map.insert(QStringLiteral("encrypted"), false);
    map.insert(QStringLiteral("locked"), false);
    QStringList replyTo;
    for (const QStringList &tag : event.tags) {
        if (tag.size() >= 2 && tag.first() == QLatin1String("e"))
            replyTo << tag.at(1);
    }
    map.insert(QStringLiteral("replyTo"), replyTo);
    map.insert(QStringLiteral("kind"), event.kind);
    map.insert(QStringLiteral("subject"), firstTagValue(event.tags, QStringLiteral("subject")));
    map.insert(QStringLiteral("title"), firstTagValue(event.tags, QStringLiteral("title")));
    map.insert(QStringLiteral("summary"), firstTagValue(event.tags, QStringLiteral("summary")));
    map.insert(QStringLiteral("coverImage"),
               isHttpUrl(firstTagValue(event.tags, QStringLiteral("image")))
                   ? firstTagValue(event.tags, QStringLiteral("image"))
                   : QString());
    const QString warning = contentWarningFor(event.tags);
    map.insert(QStringLiteral("contentWarning"), warning.isEmpty() ? QString() : warning);
    map.insert(QStringLiteral("reactions"), reactionSummary(event.id));
    map.insert(QStringLiteral("longForm"), event.kind == kLongFormKind);
    map.insert(QStringLiteral("comment"), event.kind == kCommentKind);
    map.insert(QStringLiteral("highlight"), event.kind == kHighlightKind);
    map.insert(QStringLiteral("highlightSource"), highlightSourceFor(event));
    map.insert(QStringLiteral("bridgedFrom"), bridgedFromFor(event));
    map.insert(QStringLiteral("file"), fileMetaFor(event));
    map.insert(QStringLiteral("protected"), isProtectedEvent(event));
    map.insert(QStringLiteral("bookmarked"), isBookmarkedEvent(event));
    map.insert(QStringLiteral("muted"), m_muted.contains(event.pubkey));
    map.insert(QStringLiteral("rootId"),
               event.kind == kCommentKind ? exactTagValue(event.tags, QStringLiteral("E")) : QString());
    const auto status = m_statuses.constFind(event.pubkey);
    map.insert(QStringLiteral("authorStatus"),
               status != m_statuses.constEnd() ? status->content : QString());
    const QString repostTarget = repostTargetId(event);
    const bool isRepost = event.kind == kRepostKind || event.kind == kGenericRepostKind;
    map.insert(QStringLiteral("repost"), isRepost);
    map.insert(QStringLiteral("repostOf"), isRepost ? repostTarget : QString());
    if (isRepost) {
        const auto target = m_events.constFind(repostTarget);
        if (target != m_events.constEnd() && target->kind != kRepostKind
            && target->kind != kGenericRepostKind) {
            QVariantMap inner = noteToMap(*target);
            inner.insert(QStringLiteral("nested"), true);
            map.insert(QStringLiteral("repostNote"), inner);
        }
    }
    if (event.kind == kNoteKind || event.kind == kCommentKind) {
        const QString quote = quotedNoteId(event.content);
        if (!quote.isEmpty()) {
            const auto target = m_events.constFind(quote);
            if (target != m_events.constEnd()) {
                QVariantMap quoted = noteToMap(*target);
                quoted.insert(QStringLiteral("nested"), true);
                map.insert(QStringLiteral("quotedNote"), quoted);
            }
        }
    }
    map.insert(QStringLiteral("repostedByMe"), m_repostedAt.contains(event.id));
    map.insert(QStringLiteral("nip05Verified"),
               !m_profiles.value(event.pubkey).nip05.isEmpty()
                   && m_verifiedNip05.value(event.pubkey) == m_profiles.value(event.pubkey).nip05);
    return map;
}

void Backend::rebuildFeed() {
    if (m_batchingEvents) {
        m_feedRebuildPending = true;
        return;
    }
    const QString previousId = selectedNote().value(QStringLiteral("id")).toString();
    struct VisibleNote {
        nostr::Event event;
        qint64 order = 0;
    };
    QList<VisibleNote> visible;
    for (const nostr::Event &event : std::as_const(m_events)) {
        qint64 order = event.createdAt;
        if (event.kind == kEncryptedDmKind || event.kind == kGiftWrapKind) {
            if (!m_hashtagFilter.isEmpty() || !m_timelinePubkey.isEmpty() || m_publicMode || m_pubkey.isEmpty())
                continue;
            const PrivateNote privateNote = decryptPrivateNote(event);
            if (!privateNote.involved)
                continue;
            if (privateNote.createdAt > 0)
                order = privateNote.createdAt;
        } else if (!includeInFeed(event)) {
            continue;
        }
        visible.append(VisibleNote{event, order});
    }
    std::sort(visible.begin(), visible.end(), [](const VisibleNote &a, const VisibleNote &b) {
        if (a.order != b.order)
            return a.order > b.order;
        return a.event.id < b.event.id;
    });
    if (visible.size() > 300)
        visible.resize(300);
    QSet<QString> feedIds;
    feedIds.reserve(visible.size());
    for (const VisibleNote &entry : visible)
        feedIds.insert(entry.event.id);
    m_feedEventIds = feedIds;
    m_pendingFeedIds.clear();
    QVariantList notes;
    notes.reserve(visible.size());
    for (const VisibleNote &entry : visible)
        notes.append(noteToMap(entry.event));
    const int oldSelected = m_selected;
    int nextSelected = -1;
    if (!previousId.isEmpty()) {
        for (int i = 0; i < notes.size(); ++i) {
            if (notes.at(i).toMap().value(QStringLiteral("id")).toString() == previousId) {
                nextSelected = i;
                break;
            }
        }
    }
    if (nextSelected < 0 && !notes.isEmpty())
        nextSelected = qBound(0, oldSelected, notes.size() - 1);
    const bool unchanged = m_notes == notes && m_selected == nextSelected;
    m_notes = notes;
    m_selected = nextSelected;
    scheduleReferenceRequest();
    scheduleLinkPreviewRequest();
    scheduleStatusRequest();
    if (unchanged)
        return;
    emit notesChanged();
    emit selectionChanged();
}

QVariantMap Backend::selectedNote() const {
    if (m_selected < 0 || m_selected >= m_notes.size())
        return {};
    return m_notes.at(m_selected).toMap();
}

bool Backend::selectedFollowing() const {
    const QString pubkey = selectedNote().value(QStringLiteral("pubkey")).toString();
    return !pubkey.isEmpty() && m_follows.contains(pubkey);
}

void Backend::selectNoteId(const QString &id) {
    for (int i = 0; i < m_notes.size(); ++i) {
        if (m_notes.at(i).toMap().value(QStringLiteral("id")).toString() == id) {
            selectIndex(i);
            return;
        }
    }
}

void Backend::selectIndex(int index) {
    if (m_notes.isEmpty()) {
        if (m_selected != -1) {
            m_selected = -1;
            emit selectionChanged();
        }
        return;
    }
    const int bounded = qBound(0, index, m_notes.size() - 1);
    if (bounded == m_selected)
        return;
    m_selected = bounded;
    scheduleLinkPreviewRequest();
    emit selectionChanged();
}

void Backend::selectRelative(int delta) {
    if (m_notes.isEmpty())
        return;
    if (m_selected < 0) {
        selectIndex(delta > 0 ? 0 : m_notes.size() - 1);
        return;
    }
    selectIndex(m_selected + delta);
}

void Backend::setLoading(bool loading) {
    if (m_loading == loading)
        return;
    m_loading = loading;
    if (!loading)
        m_loadingTimer.stop();
    emit loadingChanged();
}

void Backend::setError(const QString &message) {
    if (m_error == message)
        return;
    m_error = message;
    emit errorChanged();
}

void Backend::clearErrorInternal() {
    if (m_error.isEmpty())
        return;
    m_error.clear();
    emit errorChanged();
}

void Backend::clearError() { clearErrorInternal(); }

void Backend::clearStatus() {
    m_flashTimer.stop();
    m_flash = Flash::None;
    m_flashArgument.clear();
    emit statusChanged();
}

void Backend::setFlash(Flash flash, const QString &argument) {
    m_flash = flash;
    m_flashArgument = argument;
    emit statusChanged();
    if (flash != Flash::None)
        m_flashTimer.start();
}

QString Backend::statusText() const {
    switch (m_flash) {
    case Flash::Published: return tr("Published");
    case Flash::Following: return tr("Following");
    case Flash::Unfollowed: return tr("Unfollowed");
    case Flash::IdentityCreated: return tr("New identity created");
    case Flash::IdentityImported: return tr("Key imported");
    case Flash::ReadOnlyImported: return tr("Public key added (read-only)");
    case Flash::LoggedOut: return tr("Logged out");
    case Flash::Copied: return tr("Copied");
    case Flash::None: return {};
    }
    return {};
}

// --- Publishing -------------------------------------------------------------

QString Backend::firstRelayHint() const {
    const QVariantList states = m_pool.relayStates();
    for (const QVariant &value : states) {
        const QVariantMap state = value.toMap();
        if (state.value(QStringLiteral("connected")).toBool()) {
            const QString url = state.value(QStringLiteral("url")).toString();
            if (!url.isEmpty())
                return url;
        }
    }
    for (const QVariant &value : states) {
        const QString url = value.toMap().value(QStringLiteral("url")).toString();
        if (!url.isEmpty())
            return url;
    }
    for (const QString &url : m_relayList) {
        if (!url.isEmpty())
            return url;
    }
    return {};
}

void Backend::addComposeTags(const QString &content, QList<QStringList> *tags) const {
    QSet<QString> seenPubkeys;
    QSet<QString> seenEvents;
    QSet<QString> seenAddresses;
    for (const QStringList &tag : std::as_const(*tags)) {
        if (tag.size() < 2)
            continue;
        if (tag.first() == QLatin1String("p"))
            seenPubkeys.insert(tag.at(1).toLower());
        else if (tag.first() == QLatin1String("e") || tag.first() == QLatin1String("q"))
            seenEvents.insert(tag.at(1).toLower());
        else if (tag.first() == QLatin1String("a"))
            seenAddresses.insert(tag.at(1));
    }
    const QString relay = firstRelayHint();
    for (const NostrMention &mention : mentionsIn(content)) {
        if ((mention.hrp == QLatin1String("npub") || mention.hrp == QLatin1String("nprofile"))
            && mention.pubkey.size() == 32) {
            const QString pubkey = nostr::bytesToHex(mention.pubkey);
            if (!seenPubkeys.contains(pubkey)) {
                seenPubkeys.insert(pubkey);
                tags->append(QStringList{QStringLiteral("p"), pubkey, relay});
            }
        } else if ((mention.hrp == QLatin1String("note") || mention.hrp == QLatin1String("nevent"))
                   && mention.eventId.size() == 32) {
            const QString id = nostr::bytesToHex(mention.eventId);
            if (!seenEvents.contains(id)) {
                seenEvents.insert(id);
                QStringList tag{QStringLiteral("e"), id, relay};
                tags->append(tag);
                const auto it = m_events.constFind(id);
                if (it != m_events.constEnd() && !seenPubkeys.contains(it->pubkey)) {
                    seenPubkeys.insert(it->pubkey);
                    tags->append(QStringList{QStringLiteral("p"), it->pubkey, relay});
                }
            }
        } else if (mention.hrp == QLatin1String("naddr") && mention.pubkey.size() == 32) {
            const QString coordinate = QStringLiteral("%1:%2:%3")
                                           .arg(mention.kind)
                                           .arg(nostr::bytesToHex(mention.pubkey), mention.identifier);
            if (!seenAddresses.contains(coordinate)) {
                seenAddresses.insert(coordinate);
                tags->append(QStringList{QStringLiteral("a"), coordinate, relay});
            }
        }
    }
    if (!m_customEmoji.isEmpty() && content.contains(QLatin1Char(':'))) {
        const QRegularExpression shortcodePattern(QStringLiteral(":([A-Za-z0-9_+-]{1,32}):"));
        auto matches = shortcodePattern.globalMatch(content);
        QSet<QString> added;
        while (matches.hasNext()) {
            const QString code = matches.next().captured(1);
            if (added.contains(code) || !m_customEmoji.contains(code))
                continue;
            added.insert(code);
            tags->append(QStringList{QStringLiteral("emoji"), code, m_customEmoji.value(code)});
        }
    }
}

void Backend::addAttachmentTags(const QString &content, const QVariantList &attachments,
                                QList<QStringList> *tags) const {
    QSet<QString> seen;
    for (const QVariant &value : attachments) {
        const QVariantMap attachment = value.toMap();
        const QString url = attachment.value(QStringLiteral("url")).toString().trimmed();
        if (url.isEmpty() || !content.contains(url) || seen.contains(url))
            continue;
        seen.insert(url);
        QStringList tag{QStringLiteral("imeta"), QStringLiteral("url ") + url};
        const QString mime = attachment.value(QStringLiteral("mime")).toString().trimmed();
        if (!mime.isEmpty())
            tag << QStringLiteral("m ") + mime;
        const QString sha256 = attachment.value(QStringLiteral("sha256")).toString().trimmed().toLower();
        if (!sha256.isEmpty())
            tag << QStringLiteral("x ") + sha256;
        const qint64 size = static_cast<qint64>(attachment.value(QStringLiteral("size")).toDouble());
        if (size > 0)
            tag << QStringLiteral("size ") + QString::number(size);
        tags->append(tag);
    }
}

void Backend::sendRelayAuth(const QString &url, const QString &challenge) {
    if (url.isEmpty() || challenge.isEmpty() || m_secret.isEmpty())
        return;
    if (m_lastAuthChallenge.value(url) == challenge)
        return;
    m_lastAuthChallenge.insert(url, challenge);
    QList<QStringList> tags;
    tags << QStringList{QStringLiteral("relay"), url};
    tags << QStringList{QStringLiteral("challenge"), challenge};
    const nostr::Event event =
        nostr::Event::createSigned(22242, QString(), tags, m_secret);
    if (event.id.isEmpty())
        return;
    m_pool.sendAuth(url, event.toJson());
}

void Backend::scheduleEmojiRequest() {
    if (!m_emojiTimer.isActive())
        m_emojiTimer.start();
}

void Backend::requestEmojiSets() {
    QJsonArray authors;
    QSet<QString> seen;
    const auto addAuthor = [&](const QString &pubkey) {
        if (pubkey.isEmpty() || seen.contains(pubkey))
            return;
        seen.insert(pubkey);
        authors.append(pubkey);
    };
    for (const QVariant &value : std::as_const(m_notes)) {
        const QVariantMap note = value.toMap();
        if (note.value(QStringLiteral("locked")).toBool())
            continue;
        addAuthor(note.value(QStringLiteral("pubkey")).toString());
    }
    if (authors.isEmpty())
        return;
    const QString signature = QString::fromUtf8(QJsonDocument(authors).toJson(QJsonDocument::Compact));
    if (signature == m_lastEmojiSignature)
        return;
    m_lastEmojiSignature = signature;
    replaceSubscription(m_emojiSubId, QStringLiteral("emoji-%1").arg(++m_subSerial),
                        QJsonObject{{QStringLiteral("authors"), authors},
                                    {QStringLiteral("kinds"), QJsonArray{kEmojiKind}},
                                    {QStringLiteral("limit"), static_cast<int>(authors.size())}});
}

void Backend::ingestDmInbox(const nostr::Event &event) {
    QStringList relays;
    for (const QStringList &tag : event.tags) {
        if (tag.size() >= 2 && (tag.first() == QLatin1String("relay") || tag.first() == QLatin1String("r"))) {
            QUrl normalized;
            const QString url = RelayPool::normalizeRelayUrl(tag.at(1).trimmed(), &normalized);
            if (!url.isEmpty() && !relays.contains(normalized.toString()))
                relays << normalized.toString();
        }
    }
    const auto existing = m_dmInbox.constFind(event.pubkey);
    Q_UNUSED(existing)
    m_dmInbox.insert(event.pubkey, relays);
    if (event.pubkey == m_pubkey)
        scheduleStateSave();
}

bool Backend::publishDmInbox() {
    if (!canPublish())
        return false;
    QStringList relays = m_dmInbox.value(m_pubkey);
    if (relays.isEmpty()) {
        for (const QVariant &value : m_pool.relayStates()) {
            const QString url = value.toMap().value(QStringLiteral("url")).toString();
            if (!url.isEmpty())
                relays << url;
        }
    }
    QList<QStringList> tags;
    for (const QString &url : std::as_const(relays))
        tags << QStringList{QStringLiteral("relay"), url};
    nostr::Event event;
    if (!publishEventWithTags(&event, tags, kDmInboxKind))
        return false;
    m_dmInbox.insert(m_pubkey, relays);
    return true;
}

bool Backend::sendMessage(const QString &pubkey, const QString &text, const QString &subject,
                          const QString &replyToId) {
    const QString recipient = pubkey.trimmed().toLower();
    const QString body = text.trimmed();
    if (body.isEmpty()) {
        setError(tr("Nothing to publish yet."));
        return false;
    }
    if (!nostr::isValidPubkey(recipient)) {
        setError(tr("That public key isn't valid."));
        return false;
    }
    if (!canPublish()) {
        setError(readOnly() ? tr("This is a read-only identity. Import an nsec key to publish.")
                            : tr("Create or import an identity first."));
        return false;
    }
    if (connectedRelays() == 0) {
        setError(tr("No relays are connected. Check your connection and try again."));
        return false;
    }
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    QList<QStringList> rumorTags;
    rumorTags << QStringList{QStringLiteral("p"), recipient};
    if (recipient != m_pubkey)
        rumorTags << QStringList{QStringLiteral("p"), m_pubkey};
    if (!subject.trimmed().isEmpty())
        rumorTags << QStringList{QStringLiteral("subject"), subject.trimmed()};
    if (!replyToId.trimmed().isEmpty())
        rumorTags << QStringList{QStringLiteral("e"), replyToId.trimmed()};
    QJsonObject rumor;
    rumor.insert(QStringLiteral("pubkey"), m_pubkey);
    rumor.insert(QStringLiteral("created_at"), static_cast<double>(now));
    rumor.insert(QStringLiteral("kind"), kPrivateChatKind);
    rumor.insert(QStringLiteral("tags"), tagsToJson(rumorTags));
    rumor.insert(QStringLiteral("content"), body);
    const QString rumorJson = QString::fromUtf8(QJsonDocument(rumor).toJson(QJsonDocument::Compact));

    const QByteArray recipientKey = nostr::hexToBytes(recipient);
    const QStringList targets = recipient == m_pubkey ? QStringList{m_pubkey}
                                                      : QStringList{recipient, m_pubkey};
    QStringList dmRelays = m_dmInbox.value(recipient);
    if (dmRelays.isEmpty())
        dmRelays = m_dmInbox.value(m_pubkey);
    if (dmRelays.isEmpty())
        dmRelays = m_pool.relays();

    bool anySent = false;
    for (const QString &target : targets) {
        const QByteArray targetKey = nostr::hexToBytes(target);
        const qint64 sealTime = now - (QRandomGenerator::global()->bounded(2 * 86400));
        QString sealed;
        if (!nostr::nip44Encrypt(rumorJson, m_secret, targetKey, &sealed))
            continue;
        const nostr::Event seal = nostr::Event::createSigned(kSealKind, sealed, {}, m_secret, sealTime);
        if (seal.id.isEmpty())
            continue;
        QByteArray ephemeralSecret;
        QByteArray ephemeralPub;
        if (!nostr::createSeckey(&ephemeralSecret) || !nostr::derivePubkey(ephemeralSecret, &ephemeralPub))
            continue;
        const QString sealJson = QString::fromUtf8(QJsonDocument(seal.toJson()).toJson(QJsonDocument::Compact));
        QString wrapped;
        if (!nostr::nip44Encrypt(sealJson, ephemeralSecret, targetKey, &wrapped))
            continue;
        QList<QStringList> wrapTags;
        wrapTags << QStringList{QStringLiteral("p"), target};
        const qint64 wrapTime = now - QRandomGenerator::global()->bounded(3 * 3600);
        const nostr::Event wrap =
            nostr::Event::createSigned(kGiftWrapKind, wrapped, wrapTags, ephemeralSecret, wrapTime);
        if (wrap.id.isEmpty())
            continue;
        if (dmRelays.isEmpty())
            m_pool.publish(wrap.toJson());
        else
            m_pool.publishTo(dmRelays, wrap.toJson());
        registerPendingEvent(wrap);
        anySent = true;
        Q_UNUSED(recipientKey)
    }
    if (!anySent) {
        setError(tr("Could not sign the note."));
        return false;
    }
    setFlash(Flash::Published);
    return true;
}

bool Backend::publishNote(const QString &content, const QString &subject, bool sensitive,
                          bool protectedEvent, const QVariantList &attachments) {
    const QString body = content.trimmed();
    if (body.isEmpty()) {
        setError(tr("Nothing to publish yet."));
        return false;
    }
    if (!canPublish()) {
        setError(readOnly() ? tr("This is a read-only identity. Import an nsec key to publish.")
                            : tr("Create or import an identity first."));
        return false;
    }
    if (m_uploading) {
        setError(tr("Wait for the upload to finish."));
        return false;
    }
    if (connectedRelays() == 0) {
        setError(tr("No relays are connected. Check your connection and try again."));
        return false;
    }
    const bool comment = !m_commentTargetId.isEmpty();
    QList<QStringList> tags = comment ? m_commentTags : m_replyTags;
    if (!subject.trimmed().isEmpty())
        tags << QStringList{QStringLiteral("subject"), subject.trimmed()};
    if (sensitive)
        tags << QStringList{QStringLiteral("content-warning"), QString()};
    if (protectedEvent)
        tags << QStringList{QStringLiteral("-")};
    addComposeTags(body, &tags);
    addAttachmentTags(body, attachments, &tags);
    const int kind = comment ? kCommentKind : kNoteKind;
    const nostr::Event event = nostr::Event::createSigned(kind, body, tags, m_secret);
    if (event.id.isEmpty()) {
        setError(tr("Could not sign the note."));
        return false;
    }
    m_error.clear();
    emit errorChanged();
    m_pool.publish(event.toJson());
    m_publishing = true;
    emit publishingChanged();
    m_pendingNoteId = event.id;
    m_pendingNote = event;
    m_pendingNoteRejects = 0;
    m_pendingNoteRejectError.clear();
    m_publishTimer.start();
    return true;
}

void Backend::cancelUpload() {
    if (m_uploadReply) {
        QNetworkReply *reply = m_uploadReply;
        m_uploadReply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (m_uploading || !qFuzzyIsNull(m_uploadProgress)) {
        m_uploading = false;
        m_uploadProgress = 0;
        emit uploadingChanged();
        emit uploadProgressChanged();
    }
}

bool Backend::uploadFile(const QString &fileUrl) {
    if (m_uploading) {
        setError(tr("Another upload is already running."));
        return false;
    }
    if (!canPublish()) {
        setError(readOnly() ? tr("This is a read-only identity. Import an nsec key to publish.")
                            : tr("Create or import an identity first."));
        return false;
    }
    QString localPath;
    const QString trimmed = fileUrl.trimmed();
    if (trimmed.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) {
        const QUrl url(trimmed);
        if (url.isLocalFile())
            localPath = url.toLocalFile();
    } else {
        localPath = trimmed;
    }
    if (localPath.isEmpty()) {
        setError(tr("Choose a file to upload."));
        return false;
    }
    const QFileInfo info(localPath);
    if (!info.exists() || !info.isFile()) {
        setError(tr("Choose a file to upload."));
        return false;
    }
    if (info.size() <= 0) {
        setError(tr("The file is empty."));
        return false;
    }
    if (info.size() > kMaxUploadBytes) {
        setError(tr("That file is too large to upload."));
        return false;
    }
    QFile file(localPath);
    if (!file.open(QIODevice::ReadOnly)) {
        setError(tr("Couldn't read the file."));
        return false;
    }
    const QByteArray bytes = file.readAll();
    if (bytes.isEmpty() || bytes.size() > kMaxUploadBytes) {
        setError(bytes.isEmpty() ? tr("Couldn't read the file.")
                                 : tr("That file is too large to upload."));
        return false;
    }
    const qint64 size = bytes.size();
    const QString sha256 =
        QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    const QMimeDatabase mimeDatabase;
    const QMimeType mimeType = mimeDatabase.mimeTypeForFileNameAndData(info.fileName(), bytes);
    const QString mimeName = mimeType.isValid() && !mimeType.name().isEmpty()
                                 ? mimeType.name()
                                 : QStringLiteral("application/octet-stream");

    const QString server =
        m_blossomServers.isEmpty() ? kDefaultBlossomServer : m_blossomServers.first();
    QUrl target(server);
    if (!isHttpUrl(target.toString())) {
        setError(tr("The upload server address is not valid."));
        return false;
    }
    QString path = target.path();
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    target.setPath(path + QStringLiteral("/upload"));
    target.setQuery(QString());
    target.setFragment(QString());

    const qint64 now = QDateTime::currentSecsSinceEpoch();
    QList<QStringList> authTags;
    authTags << QStringList{QStringLiteral("t"), QStringLiteral("upload")};
    authTags << QStringList{QStringLiteral("x"), sha256};
    authTags << QStringList{QStringLiteral("expiration"),
                           QString::number(now + kUploadAuthLifetimeSeconds)};
    QString authServer = target.host();
    if (target.port() != -1)
        authServer += QLatin1Char(':') + QString::number(target.port());
    authTags << QStringList{QStringLiteral("server"), authServer};
    const nostr::Event authEvent = nostr::Event::createSigned(
        kBlossomAuthKind, QStringLiteral("Upload file"), authTags, m_secret, now);
    if (authEvent.id.isEmpty()) {
        setError(tr("Could not sign the note."));
        return false;
    }
    const QByteArray authorization =
        QJsonDocument(authEvent.toJson()).toJson(QJsonDocument::Compact).toBase64();

    QNetworkRequest request(target);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Qtnostr/0.1"));
    request.setHeader(QNetworkRequest::ContentTypeHeader, mimeName);
    request.setRawHeader("Authorization", QByteArrayLiteral("Nostr ") + authorization);
    request.setRawHeader("X-SHA-256", sha256.toLatin1());
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);

    m_error.clear();
    emit errorChanged();
    m_uploading = true;
    m_uploadProgress = 0;
    emit uploadingChanged();
    emit uploadProgressChanged();

    QNetworkReply *reply = m_network.put(request, bytes);
    m_uploadReply = reply;
    connect(reply, &QNetworkReply::uploadProgress, this, [this, reply](qint64 sent, qint64 total) {
        if (m_uploadReply != reply || total <= 0)
            return;
        const qreal progress = qBound<qreal>(0, static_cast<qreal>(sent) / total, 1);
        if (qFuzzyCompare(m_uploadProgress + 1, progress + 1))
            return;
        m_uploadProgress = progress;
        emit uploadProgressChanged();
    });
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, sha256, mimeName, size]() {
        if (m_uploadReply != reply)
            return;
        m_uploadReply = nullptr;
        const QNetworkReply::NetworkError networkError = reply->error();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        const QString networkErrorText = reply->errorString();
        reply->deleteLater();
        m_uploading = false;
        m_uploadProgress = 0;
        emit uploadingChanged();
        emit uploadProgressChanged();

        const auto fail = [this](const QString &message) {
            setError(message);
            emit uploadFinished({}, message);
        };
        if (networkError != QNetworkReply::NoError || status < 200 || status >= 300) {
            const QString detail = networkError != QNetworkReply::NoError
                                       ? networkErrorText
                                       : tr("HTTP %1").arg(status);
            fail(tr("Upload failed: %1").arg(detail));
            return;
        }
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            fail(tr("The upload server sent an unexpected answer."));
            return;
        }
        const QJsonObject object = document.object();
        const QString url = object.value(QStringLiteral("url")).toString().trimmed();
        if (!isHttpUrl(url)) {
            fail(tr("The upload server sent an unexpected answer."));
            return;
        }
        const QString returnedSha =
            object.value(QStringLiteral("sha256")).toString().trimmed().toLower();
        if (!returnedSha.isEmpty() && returnedSha != sha256) {
            fail(tr("The upload server returned a different file."));
            return;
        }
        const QString returnedMime = object.value(QStringLiteral("type")).toString().trimmed();
        const qint64 returnedSize =
            static_cast<qint64>(object.value(QStringLiteral("size")).toDouble());
        QVariantMap attachment;
        attachment.insert(QStringLiteral("url"), url);
        attachment.insert(QStringLiteral("sha256"),
                          returnedSha.isEmpty() ? sha256 : returnedSha);
        attachment.insert(QStringLiteral("mime"),
                          returnedMime.isEmpty() ? mimeName : returnedMime);
        attachment.insert(QStringLiteral("size"), returnedSize > 0 ? returnedSize : size);
        emit uploadFinished(attachment, {});
    });
    return true;
}

void Backend::handleOk(const QString &eventId, bool accepted, const QString &message) {
    if (!m_pendingNoteId.isEmpty() && eventId == m_pendingNoteId) {
        if (!accepted) {
            ++m_pendingNoteRejects;
            if (m_pendingNoteRejectError.isEmpty())
                m_pendingNoteRejectError = message;
            if (m_pendingNoteRejects >= qMax(1, connectedRelays()))
                finishPublish(false, m_pendingNoteRejectError);
            return;
        }
        finishPublish(true, {});
        return;
    }
    if (m_pendingContact && eventId == m_pendingContactId) {
        if (!accepted) {
            ++m_pendingContactRejects;
            if (m_pendingContactRejectError.isEmpty())
                m_pendingContactRejectError = message;
            if (m_pendingContactRejects >= qMax(1, connectedRelays()))
                finishContactPublish(false, m_pendingContactRejectError);
            return;
        }
        finishContactPublish(true, {});
        return;
    }
    if (!m_pendingExtraId.isEmpty() && eventId == m_pendingExtraId) {
        if (!accepted) {
            ++m_pendingExtraRejects;
            if (m_pendingExtraError.isEmpty())
                m_pendingExtraError = message;
            if (m_pendingExtraRejects >= qMax(1, connectedRelays()))
                finishExtraEvent(false, m_pendingExtraError);
            return;
        }
        finishExtraEvent(true, {});
    }
}

void Backend::inflatePublishedNote() {
    if (m_pendingNote.id.isEmpty())
        return;
    ingestNote(m_pendingNote);
    selectNoteId(m_pendingNote.id);
}

void Backend::finishPublish(bool ok, const QString &message) {
    m_publishTimer.stop();
    m_publishing = false;
    m_lastPublishOk = ok;
    QString error;
    if (ok) {
        inflatePublishedNote();
        cancelReply();
        cancelComment();
        setFlash(Flash::Published);
    } else {
        error = message.isEmpty() ? tr("The relays did not accept the note.") : message;
        setError(tr("Publishing failed: %1").arg(error));
    }
    m_pendingNoteId.clear();
    m_pendingNote = nostr::Event{};
    emit publishingChanged();
    emit publishFinished(ok, error);
}

void Backend::handlePublishTimeout() {
    if (!m_pendingExtraId.isEmpty()) {
        finishExtraEvent(false, m_pendingExtraError.isEmpty() ? tr("No relay answered in time.")
                                                              : m_pendingExtraError);
        return;
    }
    if (m_pendingNoteId.isEmpty() || !m_publishing)
        return;
    finishPublish(false, m_pendingNoteRejectError.isEmpty() ? tr("No relay answered in time.")
                                                            : m_pendingNoteRejectError);
}

bool Backend::waitForPublish(int timeoutMs) {
    m_lastPublishOk = false;
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    connect(this, &Backend::publishFinished, &loop, &QEventLoop::quit);
    timer.start(timeoutMs);
    loop.exec();
    return m_lastPublishOk;
}

// --- Follows ----------------------------------------------------------------

bool Backend::isFollowing(const QString &pubkey) const {
    return !pubkey.isEmpty() && m_follows.contains(pubkey.toLower());
}

void Backend::toggleFollow() {
    if (!canPublish()) {
        if (readOnly())
            setError(tr("This is a read-only identity. Import an nsec key to follow people."));
        else
            setError(tr("Create or import an identity first."));
        return;
    }
    if (m_pendingContact)
        return;
    const QVariantMap note = selectedNote();
    const QString target = note.value(QStringLiteral("pubkey")).toString();
    if (target.isEmpty())
        return;
    if (target == m_pubkey) {
        setError(tr("You can't follow yourself."));
        emit followFinished(false, m_error);
        return;
    }
    const bool adding = !m_follows.contains(target);
    QList<QStringList> tags = m_contactTags;
    if (adding) {
        bool present = false;
        for (const QStringList &tag : tags) {
            if (tag.size() >= 2 && tag.first() == QLatin1String("p") && tag.at(1).toLower() == target) {
                present = true;
                break;
            }
        }
        if (!present)
            tags.append(QStringList{QStringLiteral("p"), target});
    } else {
        for (int i = tags.size() - 1; i >= 0; --i) {
            const QStringList &tag = tags.at(i);
            if (tag.size() >= 2 && tag.first() == QLatin1String("p") && tag.at(1).toLower() == target)
                tags.removeAt(i);
        }
    }
    if (connectedRelays() == 0) {
        setError(tr("No relays are connected. Check your connection and try again."));
        emit followFinished(false, m_error);
        return;
    }
    const nostr::Event event = nostr::Event::createSigned(kContactsKind, m_contactContent, tags, m_secret);
    if (event.id.isEmpty()) {
        setError(tr("Could not sign the follow list."));
        emit followFinished(false, m_error);
        return;
    }
    m_pendingFollowTarget = target;
    m_pendingFollowAdding = adding;
    m_pendingContact = true;
    m_pendingContactId = event.id;
    m_pendingContactEvent = event;
    m_pendingContactTags = tags;
    m_pendingContactContent = m_contactContent;
    m_pendingContactRejects = 0;
    m_pendingContactRejectError.clear();
    m_contactTimer.start();
    m_pool.publish(event.toJson());
}

void Backend::finishContactPublish(bool ok, const QString &message) {
    m_contactTimer.stop();
    m_pendingContact = false;
    m_pendingContactId.clear();
    QString error;
    if (ok) {
        const qint64 createdAt = m_pendingContactEvent.createdAt;
        m_contactTags = m_pendingContactTags;
        m_contactContent = m_pendingContactContent;
        m_contactCreatedAt = createdAt;
        m_follows.clear();
        for (const QStringList &tag : m_contactTags) {
            if (tag.size() >= 2 && tag.first() == QLatin1String("p"))
                m_follows.insert(tag.at(1).toLower());
        }
        if (!m_pubkey.isEmpty())
            storeContactsFor(m_pubkey, ContactState{createdAt, m_contactContent, m_contactTags});
        setFlash(m_pendingFollowAdding ? Flash::Following : Flash::Unfollowed);
        emit followFinished(true, {});
        if (m_started && !m_publicMode && !readOnly())
            subscribePublic();
    } else {
        error = message.isEmpty() ? tr("The relays did not accept the follow list.") : message;
        setError(tr("Following failed: %1").arg(error));
        emit followFinished(false, error);
    }
    m_pendingContactTags.clear();
    m_pendingContactContent.clear();
    m_pendingFollowTarget.clear();
    m_pendingFollowAdding = false;
    m_pendingContactEvent = nostr::Event{};
    rebuildFeed();
}

void Backend::handleContactTimeout() {
    if (!m_pendingContact)
        return;
    finishContactPublish(false, m_pendingContactRejectError.isEmpty() ? tr("No relay answered in time.")
                                                                      : m_pendingContactRejectError);
}

// --- Relays -----------------------------------------------------------------

QString Backend::relayErrorText(const QString &input, QUrl *normalized) const {
    const QString error = RelayPool::normalizeRelayUrl(input, normalized);
    if (error.isEmpty())
        return {};
    if (error == QLatin1String("Enter a relay address"))
        return tr("Enter a relay address.");
    if (error == QLatin1String("Not a valid relay address"))
        return tr("That isn't a valid relay address.");
    if (error == QLatin1String("A relay address must start with ws:// or wss://"))
        return tr("A relay address must start with ws:// or wss://.");
    if (error == QLatin1String("The relay address needs a host name"))
        return tr("The relay address needs a host name.");
    if (error == QLatin1String("A relay address can't have a query or fragment"))
        return tr("A relay address can't have a query or fragment.");
    if (error == QLatin1String("A relay address can't have a path"))
        return tr("A relay address can't have a path.");
    return tr("That isn't a valid relay address.");
}

bool Backend::addRelay(const QString &url) {
    QUrl normalized;
    const QString error = relayErrorText(url, &normalized);
    if (!error.isEmpty()) {
        setError(error);
        return false;
    }
    const QString text = normalized.toString();
    if (m_pool.hasRelay(text)) {
        setError(tr("That relay is already in the list."));
        return false;
    }
    m_pool.addRelay(text);
    if (!saveConfig()) {
        m_pool.removeRelay(text);
        return false;
    }
    emit relaysChanged();
    return true;
}

void Backend::removeRelay(const QString &url) {
    if (!m_pool.hasRelay(url))
        return;
    m_pool.removeRelay(url);
    if (!saveConfig())
        m_pool.addRelay(url);
    emit relaysChanged();
}

// --- NIP-09, NIP-25, NIP-18, NIP-23, NIP-30, NIP-36, NIP-40, NIP-65 ----------

QString Backend::repostTargetId(const nostr::Event &event) const {
    for (const QStringList &tag : event.tags) {
        if (tag.size() >= 2 && tag.first() == QLatin1String("e"))
            return tag.at(1).toLower();
    }
    return {};
}

QString Backend::quotedNoteId(const QString &content) const {
    for (const NostrMention &mention : mentionsIn(content)) {
        if (mention.eventId.size() == 32)
            return nostr::bytesToHex(mention.eventId);
    }
    return {};
}

bool Backend::isDeleted(const QString &id) const { return m_deleted.contains(id); }

bool Backend::isExpired(const nostr::Event &event) const {
    return eventExpired(event.tags, QDateTime::currentSecsSinceEpoch());
}

QString Backend::addressOfEvent(const nostr::Event &event) const {
    QString identifier;
    for (const QStringList &tag : event.tags) {
        if (tag.size() >= 2 && tag.first() == QLatin1String("d")) {
            identifier = tag.at(1);
            break;
        }
    }
    return QStringLiteral("%1:%2:%3").arg(event.kind).arg(event.pubkey).arg(identifier);
}

bool Backend::shouldReplaceAddressable(const nostr::Event &event) const {
    const QString address = addressOfEvent(event);
    for (auto it = m_events.constBegin(); it != m_events.constEnd(); ++it) {
        if (it->kind != event.kind || it->pubkey != event.pubkey)
            continue;
        if (addressOfEvent(*it) != address)
            continue;
        if (it->id == event.id)
            continue;
        if (it->createdAt >= event.createdAt)
            return false;
    }
    return true;
}

void Backend::removeAddressableVersions(const nostr::Event &event) {
    const QString address = addressOfEvent(event);
    QStringList doomed;
    for (auto it = m_events.constBegin(); it != m_events.constEnd(); ++it) {
        if (it->kind != event.kind || it->pubkey != event.pubkey)
            continue;
        if (addressOfEvent(*it) == address && it->id != event.id)
            doomed << it->id;
    }
    for (const QString &id : std::as_const(doomed))
        m_events.remove(id);
}

void Backend::deleteAddressable(const QStringList &tag, const QString &author, qint64 deletedAt) {
    if (tag.size() < 2)
        return;
    const QString address = tag.at(1).trimmed();
    const QStringList parts = address.split(QLatin1Char(':'));
    if (parts.size() < 3)
        return;
    bool ok = false;
    const int kind = parts.at(0).toInt(&ok);
    if (!ok)
        return;
    const QString pubkey = parts.at(1).toLower();
    if (!author.isEmpty() && author != pubkey)
        return;
    const QString identifier = parts.mid(2).join(QLatin1Char(':'));
    m_deletedAddresses.insert(address);
    QStringList doomed;
    for (auto it = m_events.constBegin(); it != m_events.constEnd(); ++it) {
        if (it->kind != kind || it->pubkey != pubkey)
            continue;
        if (addressOfEvent(*it) != address)
            continue;
        if (deletedAt > 0 && it->createdAt > deletedAt)
            continue;
        doomed << it->id;
    }
    for (const QString &id : std::as_const(doomed)) {
        m_deleted.insert(id);
        m_deletedBy.insert(id, author);
    }
    Q_UNUSED(identifier)
}

void Backend::applyDeletion(const QString &targetId, const QString &author) {
    if (targetId.isEmpty())
        return;
    const auto it = m_events.constFind(targetId);
    if (it != m_events.constEnd() && !author.isEmpty() && it->pubkey != author)
        return;
    m_deleted.insert(targetId);
    if (!author.isEmpty())
        m_deletedBy.insert(targetId, author);
}

void Backend::indexEventMeta(const nostr::Event &event) {
    if (event.kind == kEmojiKind) {
        for (const QStringList &tag : event.tags) {
            if (tag.size() < 3 || tag.first() != QLatin1String("emoji"))
                continue;
            const QString shortcode = tag.at(1).trimmed();
            const QString url = tag.at(2).trimmed();
            if (shortcode.isEmpty() || !isHttpUrl(url))
                continue;
            if (m_customEmoji.size() >= kMaxCustomEmoji && !m_customEmoji.contains(shortcode))
                continue;
            m_customEmoji.insert(shortcode, url);
        }
        return;
    }
    if (event.kind == kDeletionKind) {
        for (const QStringList &tag : event.tags) {
            if (tag.size() >= 2 && tag.first() == QLatin1String("e"))
                applyDeletion(tag.at(1).toLower(), event.pubkey);
        }
    }
}

void Backend::ingestRepost(const nostr::Event &event) { ingestNote(event); }

void Backend::ingestLongForm(const nostr::Event &event) {
    indexEventMeta(event);
    ingestNote(event);
}

void Backend::ingestReaction(const nostr::Event &event) {
    QString target;
    for (const QStringList &tag : event.tags) {
        if (tag.size() >= 2 && tag.first() == QLatin1String("e")) {
            target = tag.at(1).toLower();
            break;
        }
    }
    if (target.isEmpty())
        return;
    const QString emoji = event.content.trimmed().isEmpty() ? QStringLiteral("+") : event.content.trimmed();
    QList<Reaction> &list = m_reactions[target];
    for (int i = list.size() - 1; i >= 0; --i) {
        if (list.at(i).pubkey != event.pubkey)
            continue;
        if (list.at(i).createdAt >= event.createdAt)
            return;
        list.removeAt(i);
    }
    Reaction reaction;
    reaction.createdAt = event.createdAt;
    reaction.pubkey = event.pubkey;
    reaction.content = emoji;
    list.append(reaction);
    if (list.size() > 256)
        list.removeFirst();
    rebuildFeed();
    scheduleStateSave();
}

void Backend::ingestDeletion(const nostr::Event &event) {
    bool changed = false;
    for (const QStringList &tag : event.tags) {
        if (tag.size() >= 2 && tag.first() == QLatin1String("a")) {
            deleteAddressable(tag, event.pubkey, event.createdAt);
            changed = true;
            continue;
        }
        if (tag.size() < 2 || tag.first() != QLatin1String("e"))
            continue;
        const QString target = tag.at(1).toLower();
        if (target.isEmpty())
            continue;
        const auto it = m_events.constFind(target);
        if (it != m_events.constEnd() && it->pubkey != event.pubkey)
            continue;
        m_deleted.insert(target);
        m_deletedBy.insert(target, event.pubkey);
        if (event.pubkey == m_pubkey)
            m_ownDeletions.insert(target);
        changed = true;
    }
    if (!changed)
        return;
    m_events.insert(event.id, event);
    if (m_events.size() > kMaxEvents)
        pruneEvents();
    rebuildFeed();
    scheduleStateSave();
}

void Backend::ingestRelayList(const nostr::Event &event) {
    if (event.pubkey != m_pubkey)
        return;
    if (!m_relayListTags.isEmpty() && event.createdAt < m_relayListAt)
        return;
    m_relayListAt = event.createdAt;
    m_relayListTags = event.tags;
    m_relayList.clear();
    for (const QStringList &tag : event.tags) {
        if (tag.size() < 2 || tag.first() != QLatin1String("r"))
            continue;
        QUrl normalized;
        if (RelayPool::normalizeRelayUrl(tag.at(1), &normalized).isEmpty()
            && !m_relayList.contains(normalized.toString()))
            m_relayList << normalized.toString();
    }
    m_events.insert(event.id, event);
    scheduleStateSave();
    emit relayListChanged();
    emit relaysChanged();
}

QVariantList Backend::reactionSummary(const QString &noteId) const {
    QVariantList summary;
    const QList<Reaction> reactions = m_reactions.value(noteId);
    if (reactions.isEmpty())
        return summary;
    QHash<QString, int> counts;
    QStringList order;
    for (const Reaction &reaction : reactions) {
        if (!counts.contains(reaction.content))
            order << reaction.content;
        counts[reaction.content] += 1;
    }
    for (const QString &emoji : std::as_const(order)) {
        bool own = false;
        for (const Reaction &reaction : reactions) {
            if (reaction.content == emoji && reaction.pubkey == m_pubkey) {
                own = true;
                break;
            }
        }
        QVariantMap entry;
        entry.insert(QStringLiteral("emoji"), emoji);
        entry.insert(QStringLiteral("count"), counts.value(emoji));
        entry.insert(QStringLiteral("own"), own);
        summary.append(entry);
    }
    return summary;
}

QVariantList Backend::relayInfo() const {
    QVariantList list;
    const QStringList relays = m_pool.relays();
    for (const QString &url : relays) {
        QVariantMap entry;
        entry.insert(QStringLiteral("url"), url);
        const RelayInfo info = m_relayInfo.value(url);
        entry.insert(QStringLiteral("name"), info.name);
        entry.insert(QStringLiteral("description"), info.description);
        entry.insert(QStringLiteral("contact"), info.contact);
        entry.insert(QStringLiteral("software"), info.software);
        entry.insert(QStringLiteral("version"), info.version);
        entry.insert(QStringLiteral("supportedNips"), info.supportedNips);
        entry.insert(QStringLiteral("authRequired"), info.authRequired);
        entry.insert(QStringLiteral("paymentRequired"), info.paymentRequired);
        entry.insert(QStringLiteral("restrictedWrites"), info.restrictedWrites);
        entry.insert(QStringLiteral("loaded"), info.loaded);
        entry.insert(QStringLiteral("error"), info.error);
        list.append(entry);
    }
    return list;
}

bool Backend::identityVerified() const {
    if (m_pubkey.isEmpty())
        return false;
    return m_verifiedNip05.value(m_pubkey) == m_profiles.value(m_pubkey).nip05;
}

void Backend::requestRelayInfo() {
    for (const QString &url : m_pool.relays())
        fetchRelayInfo(url);
}

void Backend::fetchRelayInfo(const QString &url) {
    QUrl parsed(url);
    if (!parsed.isValid() || parsed.scheme().isEmpty())
        return;
    parsed.setScheme(parsed.scheme() == QLatin1String("wss") ? QStringLiteral("https")
                                                             : QStringLiteral("http"));
    parsed.setPath(QStringLiteral("/"));
    if (m_relayInfoReplies.contains(url))
        return;
    QNetworkRequest request(parsed);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Qtnostr/0.1"));
    request.setRawHeader("Accept", "application/nostr+json");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setMaximumRedirectsAllowed(3);
    request.setTransferTimeout(kLinkPreviewTimeoutMs);
    QNetworkReply *reply = m_network.get(request);
    m_relayInfoReplies.insert(url, reply);
    connect(reply, &QNetworkReply::finished, this, [this, url, reply]() {
        if (m_relayInfoReplies.value(url) == reply)
            m_relayInfoReplies.remove(url);
        const QNetworkReply::NetworkError error = reply->error();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = error == QNetworkReply::NoError ? reply->readAll() : QByteArray();
        reply->deleteLater();
        RelayInfo info;
        info.url = url;
        if (error != QNetworkReply::NoError || status < 200 || status >= 300 || body.isEmpty()
            || body.size() > kMaxLinkPreviewBytes) {
            info.error = tr("Relay information is unavailable.");
            m_relayInfo.insert(url, info);
            emit relayInfoChanged();
            return;
        }
        const QJsonObject object = QJsonDocument::fromJson(body).object();
        info.loaded = true;
        info.name = object.value(QStringLiteral("name")).toString();
        info.description = object.value(QStringLiteral("description")).toString();
        info.contact = object.value(QStringLiteral("contact")).toString();
        info.software = object.value(QStringLiteral("software")).toString();
        info.version = object.value(QStringLiteral("version")).toString();
        const QJsonArray nips = object.value(QStringLiteral("supported_nips")).toArray();
        for (const QJsonValue &nip : nips)
            info.supportedNips.append(nip.toInt());
        const QJsonObject limitation = object.value(QStringLiteral("limitation")).toObject();
        info.authRequired = limitation.value(QStringLiteral("auth_required")).toBool();
        info.paymentRequired = limitation.value(QStringLiteral("payment_required")).toBool();
        info.restrictedWrites = limitation.value(QStringLiteral("restricted_writes")).toBool();
        m_relayInfo.insert(url, info);
        emit relayInfoChanged();
    });
}

bool Backend::publishEventWithTags(nostr::Event *event, QList<QStringList> tags, int kind,
                                   const QString &content) {
    if (!canPublish()) {
        setError(readOnly() ? tr("This is a read-only identity. Import an nsec key to publish.")
                            : tr("Create or import an identity first."));
        return false;
    }
    if (connectedRelays() == 0) {
        setError(tr("No relays are connected. Check your connection and try again."));
        return false;
    }
    const nostr::Event signedEvent = nostr::Event::createSigned(kind, content, tags, m_secret);
    if (signedEvent.id.isEmpty()) {
        setError(tr("Could not sign the note."));
        return false;
    }
    m_error.clear();
    emit errorChanged();
    registerPendingEvent(signedEvent);
    m_pool.publish(signedEvent.toJson());
    if (event)
        *event = signedEvent;
    return true;
}

void Backend::registerPendingEvent(const nostr::Event &event) {
    m_pendingExtraId = event.id;
    m_pendingExtra = event;
    m_pendingExtraRejects = 0;
    m_pendingExtraError.clear();
    m_publishTimer.start();
}

void Backend::finishExtraEvent(bool ok, const QString &message) {
    m_publishTimer.stop();
    const nostr::Event event = m_pendingExtra;
    m_pendingExtraId.clear();
    m_pendingExtra = nostr::Event{};
    m_pendingExtraRejects = 0;
    m_pendingExtraError.clear();
    if (ok) {
        handleEventObject(event.toJson());
        setFlash(Flash::Published);
    } else {
        setError(message.isEmpty() ? tr("The relays did not accept the note.") : message);
    }
}

bool Backend::react(const QString &emoji) {
    return reactTo(selectedNote().value(QStringLiteral("id")).toString(), emoji);
}

QVariantMap Backend::customEmoji() const {
    QVariantMap map;
    for (auto it = m_customEmoji.begin(); it != m_customEmoji.end(); ++it)
        map.insert(it.key(), it.value());
    return map;
}

bool Backend::reactTo(const QString &noteId, const QString &emoji) {
    const auto target = m_events.constFind(noteId);
    if (noteId.isEmpty() || target == m_events.constEnd())
        return false;
    const QString id = noteId;
    if (target->kind == kEncryptedDmKind || target->kind == kGiftWrapKind)
        return false;
    const QVariantMap note = noteToMap(*target);
    const QString body = emoji.trimmed().isEmpty() ? QStringLiteral("+") : emoji.trimmed();
    QList<QStringList> tags;
    tags << QStringList{QStringLiteral("e"), id};
    tags << QStringList{QStringLiteral("p"), note.value(QStringLiteral("pubkey")).toString()};
    tags << QStringList{QStringLiteral("k"), QString::number(target->kind)};
    if (!publishEventWithTags(nullptr, tags, kReactionKind))
        return false;
    Q_UNUSED(note)
    Reaction reaction;
    reaction.createdAt = QDateTime::currentSecsSinceEpoch();
    reaction.pubkey = m_pubkey;
    reaction.content = body;
    m_reactions[id].append(reaction);
    rebuildFeed();
    return true;
}

bool Backend::repostNote() {
    return repostNoteById(selectedNote().value(QStringLiteral("id")).toString());
}

bool Backend::repostNoteById(const QString &noteId) {
    const auto target = m_events.constFind(noteId);
    if (noteId.isEmpty() || target == m_events.constEnd())
        return false;
    if (target->kind == kEncryptedDmKind || target->kind == kGiftWrapKind)
        return false;
    const QString id = noteId;
    const QString author = target->pubkey;
    const QString original = target->content;
    QList<QStringList> tags;
    tags << QStringList{QStringLiteral("e"), id, QString(), QStringLiteral("root")};
    tags << QStringList{QStringLiteral("p"), author};
    if (!canPublish()) {
        setError(readOnly() ? tr("This is a read-only identity. Import an nsec key to publish.")
                            : tr("Create or import an identity first."));
        return false;
    }
    const auto it = m_events.constFind(id);
    const QJsonObject source = it != m_events.constEnd() ? it->toJson() : QJsonObject{};
    const bool protectedTarget = it != m_events.constEnd() && isProtectedEvent(*it);
    const QString json = protectedTarget
                             ? QString()
                             : source.isEmpty()
                                   ? QStringLiteral("{\"content\":\"%1\"}").arg(nostr::jsonEscape(original))
                                   : QString::fromUtf8(QJsonDocument(source).toJson(QJsonDocument::Compact));
    const int originalKind = it != m_events.constEnd() ? it->kind : kNoteKind;
    const int kind = originalKind == kNoteKind ? kRepostKind : kGenericRepostKind;
    if (kind == kGenericRepostKind)
        tags << QStringList{QStringLiteral("k"), QString::number(originalKind)};
    const nostr::Event signedEvent =
        nostr::Event::createSigned(kind, json, tags, m_secret);
    if (signedEvent.id.isEmpty()) {
        setError(tr("Could not sign the note."));
        return false;
    }
    if (connectedRelays() == 0) {
        setError(tr("No relays are connected. Check your connection and try again."));
        return false;
    }
    m_pool.publish(signedEvent.toJson());
    registerPendingEvent(signedEvent);
    m_repostedAt.insert(id, signedEvent.createdAt);
    rebuildFeed();
    return true;
}

bool Backend::deleteNote() {
    return deleteNoteById(selectedNote().value(QStringLiteral("id")).toString());
}

bool Backend::deleteNoteById(const QString &noteId) {
    const auto target = m_events.constFind(noteId);
    if (noteId.isEmpty() || target == m_events.constEnd())
        return false;
    const QString id = noteId;
    const QString author = target->pubkey;
    if (author != m_pubkey) {
        setError(tr("You can only delete your own notes."));
        return false;
    }
    QList<QStringList> tags;
    tags << QStringList{QStringLiteral("e"), id};
    tags << QStringList{QStringLiteral("k"), QString::number(target->kind)};
    if (!publishEventWithTags(nullptr, tags, kDeletionKind))
        return false;
    m_deleted.insert(id);
    m_ownDeletions.insert(id);
    rebuildFeed();
    return true;
}

void Backend::search(const QString &query) {
    const QString trimmed = query.trimmed();
    if (trimmed.isEmpty()) {
        clearSearch();
        return;
    }
    m_searchQuery = trimmed;
    const bool hadBookmarks = m_bookmarkMode;
    m_bookmarkMode = false;
    emit searchChanged();
    if (hadBookmarks)
        emit bookmarkModeChanged();
    if (m_started && !m_searchQuery.isEmpty()) {
        ++m_subSerial;
        QJsonObject filter;
        filter.insert(QStringLiteral("search"), m_searchQuery);
        filter.insert(QStringLiteral("kinds"), QJsonArray{kNoteKind});
        filter.insert(QStringLiteral("limit"), kSearchFeedLimit);
        replaceSubscription(m_feedSubId, QStringLiteral("search-%1").arg(m_subSerial), filter);
        setLoading(true);
        m_loadingTimer.start();
    }
}

void Backend::clearSearch() {
    if (m_searchQuery.isEmpty())
        return;
    m_searchQuery.clear();
    emit searchChanged();
    rebuildFeed();
    if (m_started)
        subscribePublic();
}

QString Backend::exportNcryptsec(const QString &password) const {
    if (!canPublish()) {
        return {};
    }
    return nostr::encryptNcryptsec(m_secret, password, 16);
}

bool Backend::importNcryptsec(const QString &token, const QString &password) {
    QByteArray secret;
    if (!nostr::decryptNcryptsec(token, password, &secret)) {
        setError(tr("Couldn't decrypt that key. Check the password."));
        return false;
    }
    QByteArray derived;
    if (!nostr::derivePubkey(secret, &derived)) {
        setError(tr("That isn't a valid Nostr key."));
        return false;
    }
    cancelPendingOperations();
    m_secret = secret;
    m_pubkey = nostr::bytesToHex(derived);
    m_publicMode = false;
    m_error.clear();
    loadContactsFor(m_pubkey);
    rebuildFeed();
    scheduleStateSave();
    setFlash(Flash::IdentityImported);
    emit identityChanged();
    emit modeChanged();
    if (m_started)
        subscribeIdentity();
    return true;
}

bool Backend::verifyNip05(const QString &pubkey) {
    const QString key = pubkey.toLower();
    if (key.isEmpty() || m_verifyingNip05.contains(key))
        return false;
    const auto it = m_profiles.constFind(key);
    if (it == m_profiles.constEnd())
        return false;
    const QString nip05 = it->nip05.trimmed();
    const int at = nip05.lastIndexOf(QLatin1Char('@'));
    if (at <= 0 || at + 1 >= nip05.size())
        return false;
    const QString local = nip05.left(at);
    const QString domain = nip05.mid(at + 1);
    if (local.isEmpty() || domain.isEmpty())
        return false;
    QUrl url(QStringLiteral("https://%1/.well-known/nostr.json").arg(domain));
    if (!url.isValid())
        return false;
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("name"), local);
    url.setQuery(query);
    m_verifyingNip05.insert(key);
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Qtnostr/0.1"));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setMaximumRedirectsAllowed(3);
    request.setTransferTimeout(kLinkPreviewTimeoutMs);
    QNetworkReply *reply = m_network.get(request);
    m_verifyReplies.insert(key, reply);
    connect(reply, &QNetworkReply::finished, this, [this, key, local, reply]() {
        if (m_verifyReplies.value(key) == reply)
            m_verifyReplies.remove(key);
        m_verifyingNip05.remove(key);
        const QNetworkReply::NetworkError error = reply->error();
        const QByteArray body = error == QNetworkReply::NoError ? reply->readAll() : QByteArray();
        reply->deleteLater();
        if (error != QNetworkReply::NoError || body.isEmpty() || body.size() > kMaxLinkPreviewBytes) {
            m_rejectedNip05.insert(key);
            rebuildFeed();
            return;
        }
        const QJsonObject object = QJsonDocument::fromJson(body).object();
        const QJsonObject names = object.value(QStringLiteral("names")).toObject();
        const QString resolved = names.value(local).toString().toLower();
        if (resolved == key) {
            m_verifiedNip05.insert(key, m_profiles.value(key).nip05.trimmed());
            m_rejectedNip05.remove(key);
        } else {
            m_rejectedNip05.insert(key);
        }
        rebuildFeed();
        if (key == m_pubkey)
            emit identityChanged();
    });
    return true;
}

void Backend::scheduleVerification() {
    if (!m_verifyTimer.isActive())
        m_verifyTimer.start();
}

void Backend::runVerification() {
    for (auto it = m_profiles.constBegin(); it != m_profiles.constEnd(); ++it) {
        if (it->nip05.trimmed().isEmpty())
            continue;
        if (m_verifiedNip05.contains(it.key()) || m_rejectedNip05.contains(it.key()))
            continue;
        verifyNip05(it.key());
        if (m_verifyingNip05.size() >= 4)
            break;
    }
}

bool Backend::publishRelayList() {
    if (!canPublish()) {
        setError(readOnly() ? tr("This is a read-only identity. Import an nsec key to publish.")
                            : tr("Create or import an identity first."));
        return false;
    }
    QList<QStringList> tags;
    for (const QString &url : m_pool.relays())
        tags << QStringList{QStringLiteral("r"), url};
    nostr::Event event;
    if (!publishEventWithTags(&event, tags, kRelayListKind))
        return false;
    m_relayList.clear();
    for (const QString &url : m_pool.relays())
        m_relayList << url;
    m_relayListTags = tags;
    m_relayListAt = event.createdAt;
    emit relayListChanged();
    return true;
}

// --- NIP-51 lists, NIP-56 reports, NIP-84 highlights, NIP-22 comments -------

bool Backend::publishListEvent(int kind, const QList<QStringList> &publicTags,
                               const QList<QStringList> &privateTags) {
    QString content;
    if (!privateTags.isEmpty()) {
        if (m_secret.isEmpty())
            return false;
        const QString json = QString::fromUtf8(
            QJsonDocument(tagsToJson(privateTags)).toJson(QJsonDocument::Compact));
        if (!nostr::nip44Encrypt(json, m_secret, nostr::hexToBytes(m_pubkey), &content))
            return false;
    }
    nostr::Event event;
    return publishEventWithTags(&event, publicTags, kind, content);
}

void Backend::ingestList(const nostr::Event &event) {
    if (event.pubkey != m_pubkey)
        return;
    QList<QStringList> privateTags;
    if (!event.content.trimmed().isEmpty() && !m_secret.isEmpty()) {
        QString plain;
        const QByteArray selfKey = nostr::hexToBytes(m_pubkey);
        if (nostr::nip44Decrypt(event.content, m_secret, selfKey, &plain)
            || nostr::nip04Decrypt(event.content, m_secret, selfKey, &plain)) {
            const QJsonDocument document = QJsonDocument::fromJson(plain.toUtf8());
            if (document.isArray())
                privateTags = tagsFromJson(document.array());
        }
    }
    if (event.kind == kMuteListKind) {
        if (event.createdAt < m_muteAt)
            return;
        m_muteAt = event.createdAt;
        m_muteTags = event.tags;
        m_mutePrivateTags = privateTags;
        m_muted.clear();
        for (const QList<QStringList> *lists : {&m_muteTags, &m_mutePrivateTags})
            for (const QStringList &tag : *lists)
                if (tag.size() >= 2 && tag.first() == QLatin1String("p"))
                    m_muted.insert(tag.at(1).toLower());
        emit mutedChanged();
    } else if (event.kind == kBookmarkListKind) {
        if (event.createdAt < m_bookmarkAt)
            return;
        m_bookmarkAt = event.createdAt;
        m_bookmarkItems = event.tags;
        m_bookmarkPrivateItems = privateTags;
    }
    m_events.insert(event.id, event);
    if (m_events.size() > kMaxEvents)
        pruneEvents();
    rebuildFeed();
    scheduleStateSave();
    emit profileUpdated(QString());
}

void Backend::applyBlossomList(const nostr::Event &event) {
    m_blossomAt = event.createdAt;
    m_blossomServers.clear();
    for (const QStringList &tag : event.tags) {
        if (tag.size() < 2 || tag.first() != QLatin1String("server"))
            continue;
        QUrl url;
        if (!isHttpUrl(tag.at(1), &url))
            continue;
        url.setPath(QString());
        url.setQuery(QString());
        url.setFragment(QString());
        const QString server = url.toString(QUrl::StripTrailingSlash);
        if (!server.isEmpty() && !m_blossomServers.contains(server))
            m_blossomServers.append(server);
    }
}

void Backend::ingestBlossomServers(const nostr::Event &event) {
    if (event.pubkey != m_pubkey)
        return;
    if (event.createdAt < m_blossomAt)
        return;
    applyBlossomList(event);
    m_events.insert(event.id, event);
    if (m_events.size() > kMaxEvents)
        pruneEvents();
    scheduleStateSave();
}

bool Backend::isBookmarkedEvent(const nostr::Event &event) const {
    const QString address = isAddressableKind(event.kind) ? addressOfEvent(event) : QString();
    const auto matches = [&](const QList<QStringList> &items) {
        for (const QStringList &tag : items) {
            if (tag.size() < 2)
                continue;
            if (tag.first() == QLatin1String("e") && tag.at(1).toLower() == event.id)
                return true;
            if (!address.isEmpty() && tag.first() == QLatin1String("a") && tag.at(1) == address)
                return true;
        }
        return false;
    };
    return matches(m_bookmarkItems) || matches(m_bookmarkPrivateItems);
}

bool Backend::isProtectedEvent(const nostr::Event &event) const {
    return hasProtectedTag(event.tags);
}

QVariantMap Backend::highlightSourceFor(const nostr::Event &event) const {
    QVariantMap source;
    if (event.kind != kHighlightKind)
        return source;
    QString type;
    QString value;
    for (const QString &name : {QStringLiteral("e"), QStringLiteral("a"), QStringLiteral("i"),
                                QStringLiteral("r")}) {
        const QString candidate = exactTagValue(event.tags, name);
        if (!candidate.isEmpty()) {
            type = name;
            value = candidate;
            break;
        }
    }
    const QString context = exactTagValue(event.tags, QStringLiteral("context"));
    if (type.isEmpty() && context.isEmpty())
        return source;
    const QString pubkey = exactTagValue(event.tags, QStringLiteral("p")).toLower();
    if (nostr::isValidPubkey(pubkey)) {
        const QString name = profileName(pubkey);
        source.insert(QStringLiteral("pubkey"), pubkey);
        source.insert(QStringLiteral("author"), name.isEmpty() ? shortNpubFor(pubkey) : name);
    }
    source.insert(QStringLiteral("type"), type);
    source.insert(QStringLiteral("value"), value);
    source.insert(QStringLiteral("context"), context);
    if (type == QLatin1String("e") && nostr::isValidEventId(value))
        source.insert(QStringLiteral("uri"), QStringLiteral("nostr:") + nostr::encodeNote(nostr::hexToBytes(value)));
    if ((type == QLatin1String("r") || type == QLatin1String("i")) && isHttpUrl(value))
        source.insert(QStringLiteral("url"), value);
    return source;
}

QVariantMap Backend::bridgedFromFor(const nostr::Event &event) const {
    QVariantMap bridge;
    for (const QStringList &tag : event.tags) {
        if (tag.size() < 3 || tag.first() != QLatin1String("proxy"))
            continue;
        const QString id = tag.at(1).trimmed();
        const QString protocol = tag.at(2).trimmed();
        if (protocol.isEmpty())
            continue;
        bridge.insert(QStringLiteral("id"), id);
        bridge.insert(QStringLiteral("protocol"), protocol);
        if (isHttpUrl(id))
            bridge.insert(QStringLiteral("url"), id);
        break;
    }
    return bridge;
}

QVariantMap Backend::fileMetaFor(const nostr::Event &event) const {
    QVariantMap file;
    if (event.kind != kFileMetadataKind)
        return file;
    const QString url = firstTagValue(event.tags, QStringLiteral("url"));
    if (!isHttpUrl(url))
        return file;
    file.insert(QStringLiteral("url"), url.trimmed());
    file.insert(QStringLiteral("mime"), firstTagValue(event.tags, QStringLiteral("m")));
    file.insert(QStringLiteral("hash"), firstTagValue(event.tags, QStringLiteral("x")));
    file.insert(QStringLiteral("size"), firstTagValue(event.tags, QStringLiteral("size")));
    file.insert(QStringLiteral("alt"), firstTagValue(event.tags, QStringLiteral("alt")));
    file.insert(QStringLiteral("summary"), firstTagValue(event.tags, QStringLiteral("summary")));
    const QString image = firstTagValue(event.tags, QStringLiteral("image"));
    const QString thumb = firstTagValue(event.tags, QStringLiteral("thumb"));
    if (isHttpUrl(image))
        file.insert(QStringLiteral("image"), image.trimmed());
    else if (isHttpUrl(thumb))
        file.insert(QStringLiteral("image"), thumb.trimmed());
    return file;
}

bool Backend::toggleBookmark() {
    const QString id = selectedNote().value(QStringLiteral("id")).toString();
    const auto it = m_events.constFind(id);
    if (id.isEmpty() || it == m_events.constEnd())
        return false;
    if (it->kind == kEncryptedDmKind || it->kind == kGiftWrapKind)
        return false;
    const bool wasBookmarked = isBookmarkedEvent(*it);
    const QString address = isAddressableKind(it->kind) ? addressOfEvent(*it) : QString();
    const auto withoutTarget = [&](const QList<QStringList> &items) {
        QList<QStringList> result;
        for (const QStringList &tag : items) {
            if (tag.size() >= 2
                && ((tag.first() == QLatin1String("e") && tag.at(1).toLower() == id)
                    || (!address.isEmpty() && tag.first() == QLatin1String("a")
                        && tag.at(1) == address)))
                continue;
            result << tag;
        }
        return result;
    };
    QList<QStringList> publicTags = withoutTarget(m_bookmarkItems);
    QList<QStringList> privateTags = withoutTarget(m_bookmarkPrivateItems);
    if (!wasBookmarked) {
        if (!address.isEmpty())
            publicTags << QStringList{QStringLiteral("a"), address, firstRelayHint()};
        else
            publicTags << QStringList{QStringLiteral("e"), id, firstRelayHint()};
    }
    if (!publishListEvent(kBookmarkListKind, publicTags, privateTags))
        return false;
    m_bookmarkItems = publicTags;
    m_bookmarkPrivateItems = privateTags;
    m_bookmarkAt = QDateTime::currentSecsSinceEpoch();
    rebuildFeed();
    scheduleStateSave();
    emit profileUpdated(QString());
    return true;
}

void Backend::showBookmarks() {
    if (m_bookmarkMode)
        return;
    m_bookmarkMode = true;
    const bool hadHashtag = !m_hashtagFilter.isEmpty();
    m_hashtagFilter.clear();
    const bool hadTimeline = !m_timelinePubkey.isEmpty();
    m_timelinePubkey.clear();
    const bool hadSearch = !m_searchQuery.isEmpty();
    m_searchQuery.clear();
    emit bookmarkModeChanged();
    if (hadHashtag)
        emit hashtagChanged();
    if (hadTimeline)
        emit timelineChanged();
    if (hadSearch)
        emit searchChanged();
    rebuildFeed();
    if (m_started)
        subscribeBookmarks();
}

void Backend::clearBookmarks() {
    if (!m_bookmarkMode)
        return;
    m_bookmarkMode = false;
    emit bookmarkModeChanged();
    rebuildFeed();
    if (m_started)
        subscribePublic();
}

bool Backend::toggleMutePubkey(const QString &pubkey) {
    const QString key = pubkey.trimmed().toLower();
    if (!nostr::isValidPubkey(key))
        return false;
    if (key == m_pubkey) {
        setError(tr("You can't mute yourself."));
        return false;
    }
    const bool wasMuted = m_muted.contains(key);
    const auto withoutTarget = [&](const QList<QStringList> &tags) {
        QList<QStringList> result;
        for (const QStringList &tag : tags) {
            if (tag.size() >= 2 && tag.first() == QLatin1String("p") && tag.at(1).toLower() == key)
                continue;
            result << tag;
        }
        return result;
    };
    QList<QStringList> publicTags = withoutTarget(m_muteTags);
    QList<QStringList> privateTags = withoutTarget(m_mutePrivateTags);
    if (!wasMuted)
        publicTags << QStringList{QStringLiteral("p"), key};
    if (!publishListEvent(kMuteListKind, publicTags, privateTags))
        return false;
    m_muteTags = publicTags;
    m_mutePrivateTags = privateTags;
    m_muteAt = QDateTime::currentSecsSinceEpoch();
    if (wasMuted)
        m_muted.remove(key);
    else
        m_muted.insert(key);
    emit mutedChanged();
    emit profileUpdated(key);
    rebuildFeed();
    scheduleStateSave();
    return true;
}

bool Backend::toggleMute() {
    return toggleMutePubkey(selectedNote().value(QStringLiteral("pubkey")).toString());
}

bool Backend::isMuted(const QString &pubkey) const {
    return m_muted.contains(pubkey.trimmed().toLower());
}

QVariantList Backend::mutedAuthors() const {
    QVariantList list;
    QStringList keys = m_muted.values();
    keys.sort();
    for (const QString &key : std::as_const(keys))
        list.append(profileMap(key));
    return list;
}

bool Backend::reportSelected(const QString &reason, const QString &comment) {
    return reportNoteById(selectedNote().value(QStringLiteral("id")).toString(), reason, comment);
}

bool Backend::reportNoteById(const QString &noteId, const QString &reason, const QString &comment) {
    const auto target = m_events.constFind(noteId);
    if (noteId.isEmpty() || target == m_events.constEnd())
        return false;
    if (target->kind == kEncryptedDmKind || target->kind == kGiftWrapKind)
        return false;
    const QString reportType = reason.trimmed().isEmpty()
                                   ? QStringLiteral("other")
                                   : reason.trimmed().toLower();
    QList<QStringList> tags;
    tags << QStringList{QStringLiteral("e"), noteId, reportType};
    tags << QStringList{QStringLiteral("p"), target->pubkey};
    return publishEventWithTags(nullptr, tags, kReportKind, comment.trimmed());
}

bool Backend::highlightNote() {
    const QString id = selectedNote().value(QStringLiteral("id")).toString();
    const auto target = m_events.constFind(id);
    if (id.isEmpty() || target == m_events.constEnd())
        return false;
    if (target->kind == kEncryptedDmKind || target->kind == kGiftWrapKind)
        return false;
    const QString body = target->content.trimmed();
    if (body.isEmpty()) {
        setError(tr("Nothing to highlight."));
        return false;
    }
    const QString relay = firstRelayHint();
    QList<QStringList> tags;
    tags << QStringList{QStringLiteral("e"), id, relay};
    if (isAddressableKind(target->kind))
        tags << QStringList{QStringLiteral("a"), addressOfEvent(*target), relay};
    tags << QStringList{QStringLiteral("p"), target->pubkey, relay};
    return publishEventWithTags(nullptr, tags, kHighlightKind, body);
}

QVariantMap Backend::commentTarget() const {
    if (m_commentTargetId.isEmpty())
        return {};
    QVariantMap map;
    map.insert(QStringLiteral("id"), m_commentTargetId);
    map.insert(QStringLiteral("pubkey"), m_commentTargetPubkey);
    const QString name = profileName(m_commentTargetPubkey);
    map.insert(QStringLiteral("author"),
               name.isEmpty() ? shortNpubFor(m_commentTargetPubkey) : name);
    const auto it = m_events.constFind(m_commentTargetId);
    if (it != m_events.constEnd())
        map.insert(QStringLiteral("preview"), previewText(it->content, 180));
    return map;
}

bool Backend::startComment() {
    if (!canPublish()) {
        setError(readOnly() ? tr("This is a read-only identity. Import an nsec key to publish.")
                            : tr("Create or import an identity first."));
        return false;
    }
    const QVariantMap note = selectedNote();
    const QString id = note.value(QStringLiteral("id")).toString();
    if (id.isEmpty() || note.value(QStringLiteral("encrypted")).toBool()
        || note.value(QStringLiteral("locked")).toBool())
        return false;
    const auto it = m_events.constFind(id);
    if (it == m_events.constEnd())
        return false;
    const nostr::Event &target = *it;
    const QString relay = firstRelayHint();
    QList<QStringList> tags;
    const auto appendRoot = [&](const nostr::Event &root) {
        if (isAddressableKind(root.kind)) {
            tags << QStringList{QStringLiteral("A"), addressOfEvent(root), relay};
        } else {
            tags << QStringList{QStringLiteral("E"), root.id, relay, root.pubkey};
        }
        tags << QStringList{QStringLiteral("K"), QString::number(root.kind)};
        tags << QStringList{QStringLiteral("P"), root.pubkey, relay};
    };
    const auto appendParent = [&](const nostr::Event &parent) {
        if (isAddressableKind(parent.kind)) {
            tags << QStringList{QStringLiteral("a"), addressOfEvent(parent), relay};
            tags << QStringList{QStringLiteral("e"), parent.id, relay, parent.pubkey};
        } else {
            tags << QStringList{QStringLiteral("e"), parent.id, relay, parent.pubkey};
        }
        tags << QStringList{QStringLiteral("k"), QString::number(parent.kind)};
        tags << QStringList{QStringLiteral("p"), parent.pubkey, relay};
    };
    if (target.kind == kCommentKind) {
        for (const QStringList &tag : target.tags) {
            if (tag.size() < 2)
                continue;
            const QString name = tag.first();
            if (name == QLatin1String("A") || name == QLatin1String("E") || name == QLatin1String("I")
                || name == QLatin1String("K") || name == QLatin1String("P"))
                tags << tag;
        }
        if (tags.isEmpty())
            appendRoot(target);
        appendParent(target);
    } else {
        appendRoot(target);
        appendParent(target);
    }
    m_commentTargetId = id;
    m_commentTargetPubkey = target.pubkey;
    m_commentTags = tags;
    emit commentTargetChanged();
    return true;
}

void Backend::cancelComment() {
    if (m_commentTargetId.isEmpty() && m_commentTargetPubkey.isEmpty() && m_commentTags.isEmpty())
        return;
    m_commentTargetId.clear();
    m_commentTargetPubkey.clear();
    m_commentTags.clear();
    emit commentTargetChanged();
}

// --- NIP-58 badges, NIP-38 statuses -----------------------------------------

void Backend::ingestBadgeDefinition(const nostr::Event &event) {
    if (!shouldReplaceAddressable(event))
        return;
    removeAddressableVersions(event);
    BadgeDefinition definition;
    definition.createdAt = event.createdAt;
    definition.issuer = event.pubkey;
    definition.identifier = exactTagValue(event.tags, QStringLiteral("d"));
    definition.name = firstTagValue(event.tags, QStringLiteral("name"));
    definition.image = firstTagValue(event.tags, QStringLiteral("image"));
    definition.thumb = firstTagValue(event.tags, QStringLiteral("thumb"));
    definition.description = firstTagValue(event.tags, QStringLiteral("description"));
    m_badges.insert(addressOfEvent(event), definition);
    m_events.insert(event.id, event);
    if (m_events.size() > kMaxEvents)
        pruneEvents();
    scheduleStateSave();
    emit profileUpdated(QString());
}

void Backend::ingestBadgeAward(const nostr::Event &event) {
    BadgeAward award;
    award.createdAt = event.createdAt;
    award.definition = exactTagValue(event.tags, QStringLiteral("a"));
    for (const QStringList &tag : event.tags) {
        if (tag.size() >= 2 && tag.first() == QLatin1String("p"))
            award.pubkeys << tag.at(1).toLower();
    }
    m_badgeAwards.insert(event.id, award);
    m_events.insert(event.id, event);
    if (m_events.size() > kMaxEvents)
        pruneEvents();
    scheduleStateSave();
    emit profileUpdated(QString());
}

void Backend::ingestProfileBadges(const nostr::Event &event) {
    const auto existing = m_profileBadgesAt.constFind(event.pubkey);
    if (existing != m_profileBadgesAt.constEnd() && existing.value() > event.createdAt)
        return;
    QList<QPair<QString, QString>> pairs;
    QString pendingDefinition;
    for (const QStringList &tag : event.tags) {
        if (tag.size() < 2)
            continue;
        if (tag.first() == QLatin1String("a")) {
            const QString coordinate = tag.at(1).trimmed();
            if (coordinate.startsWith(QLatin1String("30009:")))
                pendingDefinition = coordinate;
            else
                pendingDefinition.clear();
        } else if (tag.first() == QLatin1String("e")) {
            if (pendingDefinition.isEmpty())
                continue;
            const QString awardId = tag.at(1).trimmed().toLower();
            if (!awardId.isEmpty())
                pairs.append({pendingDefinition, awardId});
            pendingDefinition.clear();
        }
    }
    m_profileBadgesAt.insert(event.pubkey, event.createdAt);
    m_profileBadges.insert(event.pubkey, pairs);
    m_events.insert(event.id, event);
    if (m_events.size() > kMaxEvents)
        pruneEvents();
    scheduleStateSave();
    scheduleBadgeRequest();
    if (event.pubkey == m_pubkey)
        emit identityChanged();
    emit profileUpdated(event.pubkey);
}

void Backend::scheduleBadgeRequest() {
    if (!m_badgeTimer.isActive())
        m_badgeTimer.start();
}

void Backend::requestBadgeAssets() {
    if (!m_started)
        return;
    QJsonArray authors;
    QJsonArray ids;
    QSet<QString> authorSet;
    QSet<QString> idSet;
    for (auto it = m_profileBadges.constBegin(); it != m_profileBadges.constEnd(); ++it) {
        for (const QPair<QString, QString> &pair : it.value()) {
            const QStringList parts = pair.first.split(QLatin1Char(':'));
            if (parts.size() >= 2 && nostr::isValidPubkey(parts.at(1))
                && !authorSet.contains(parts.at(1))) {
                authorSet.insert(parts.at(1));
                authors.append(parts.at(1));
            }
            if (!pair.second.isEmpty() && !idSet.contains(pair.second)) {
                idSet.insert(pair.second);
                ids.append(pair.second);
            }
        }
    }
    if (authors.isEmpty() && ids.isEmpty())
        return;
    const QJsonObject signatureObject{{QStringLiteral("authors"), authors}, {QStringLiteral("ids"), ids}};
    const QString signature = QString::fromUtf8(
        QJsonDocument(signatureObject).toJson(QJsonDocument::Compact));
    if (signature == m_lastBadgeSignature)
        return;
    m_lastBadgeSignature = signature;
    if (!authors.isEmpty())
        replaceSubscription(m_badgeDefSubId, QStringLiteral("badgedef-%1").arg(++m_subSerial),
                            QJsonObject{{QStringLiteral("authors"), authors},
                                        {QStringLiteral("kinds"), QJsonArray{kBadgeDefinitionKind}},
                                        {QStringLiteral("limit"), 200}});
    if (!ids.isEmpty())
        replaceSubscription(m_badgeAwardSubId, QStringLiteral("badgeaward-%1").arg(++m_subSerial),
                            QJsonObject{{QStringLiteral("ids"), ids},
                                        {QStringLiteral("kinds"), QJsonArray{kBadgeAwardKind}},
                                        {QStringLiteral("limit"), 200}});
}

void Backend::requestProfileDetails(const QString &pubkey) {
    const QString key = pubkey.trimmed().toLower();
    if (!nostr::isValidPubkey(key))
        return;
    m_profilePubkey = key;
    if (!m_started)
        return;
    replaceSubscription(m_badgeSubId, QStringLiteral("badges-%1").arg(++m_subSerial),
                        QJsonObject{{QStringLiteral("authors"), QJsonArray{key}},
                                    {QStringLiteral("kinds"),
                                     QJsonArray{kProfileBadgesKind, kBadgeSetKind}},
                                    {QStringLiteral("limit"), 20}});
    scheduleBadgeRequest();
    scheduleStatusRequest();
}

void Backend::ingestStatus(const nostr::Event &event) {
    if (eventExpired(event.tags, QDateTime::currentSecsSinceEpoch()))
        return;
    const auto existing = m_statuses.constFind(event.pubkey);
    if (existing != m_statuses.constEnd() && existing->createdAt > event.createdAt)
        return;
    AuthorStatus status;
    status.content = event.content.trimmed();
    status.type = exactTagValue(event.tags, QStringLiteral("d"));
    status.url = exactTagValue(event.tags, QStringLiteral("r"));
    status.createdAt = event.createdAt;
    if (status.content.isEmpty())
        m_statuses.remove(event.pubkey);
    else
        m_statuses.insert(event.pubkey, status);
    m_events.insert(event.id, event);
    if (m_events.size() > kMaxEvents)
        pruneEvents();
    scheduleStateSave();
    if (event.pubkey == m_pubkey)
        emit identityChanged();
    emit profileUpdated(event.pubkey);
    rebuildFeed();
}

void Backend::scheduleStatusRequest() {
    if (m_started && !m_statusTimer.isActive())
        m_statusTimer.start();
}

void Backend::requestStatuses() {
    if (!m_started)
        return;
    QJsonArray authors;
    QSet<QString> seen;
    const auto add = [&](const QString &pubkey) {
        const QString key = pubkey.trimmed().toLower();
        if (!nostr::isValidPubkey(key) || seen.contains(key))
            return;
        seen.insert(key);
        authors.append(key);
    };
    add(m_pubkey);
    add(m_timelinePubkey);
    add(m_profilePubkey);
    for (const QVariant &value : std::as_const(m_notes))
        add(value.toMap().value(QStringLiteral("pubkey")).toString());
    if (authors.isEmpty())
        return;
    const QString signature = QString::fromUtf8(QJsonDocument(authors).toJson(QJsonDocument::Compact));
    if (signature == m_lastStatusSignature)
        return;
    m_lastStatusSignature = signature;
    replaceSubscription(m_statusSubId, QStringLiteral("statuses-%1").arg(++m_subSerial),
                        QJsonObject{{QStringLiteral("authors"), authors},
                                    {QStringLiteral("kinds"), QJsonArray{kStatusKind}},
                                    {QStringLiteral("limit"), static_cast<int>(authors.size() * 2)}});
}

bool Backend::setStatus(const QString &text) {
    if (!canPublish()) {
        setError(readOnly() ? tr("This is a read-only identity. Import an nsec key to publish.")
                            : tr("Create or import an identity first."));
        return false;
    }
    const QString body = text.trimmed();
    QList<QStringList> tags{QStringList{QStringLiteral("d"), QStringLiteral("general")}};
    nostr::Event event;
    if (!publishEventWithTags(&event, tags, kStatusKind, body))
        return false;
    if (body.isEmpty())
        m_statuses.remove(m_pubkey);
    else
        m_statuses.insert(m_pubkey, AuthorStatus{body, QStringLiteral("general"), {},
                                                 QDateTime::currentSecsSinceEpoch()});
    emit identityChanged();
    emit profileUpdated(m_pubkey);
    rebuildFeed();
    return true;
}

void Backend::clearIdentityLists() {
    const auto drop = [this](QString &slot) {
        if (slot.isEmpty())
            return;
        if (m_started)
            m_pool.unsubscribe(slot);
        slot.clear();
    };
    const bool hadBookmarks = m_bookmarkMode;
    m_bookmarkMode = false;
    m_muted.clear();
    m_muteTags.clear();
    m_mutePrivateTags.clear();
    m_muteAt = 0;
    m_bookmarkItems.clear();
    m_bookmarkPrivateItems.clear();
    m_bookmarkAt = 0;
    m_blossomServers.clear();
    m_blossomAt = 0;
    cancelUpload();
    m_badges.clear();
    m_badgeAwards.clear();
    m_profileBadges.clear();
    m_profileBadgesAt.clear();
    m_statuses.clear();
    drop(m_badgeSubId);
    drop(m_badgeDefSubId);
    drop(m_badgeAwardSubId);
    drop(m_statusSubId);
    m_lastBadgeSignature.clear();
    m_lastStatusSignature.clear();
    m_profilePubkey.clear();
    cancelComment();
    if (hadBookmarks)
        emit bookmarkModeChanged();
    emit mutedChanged();
}

void Backend::reindexLoadedEvents() {
    QList<nostr::Event> events = m_events.values();
    std::sort(events.begin(), events.end(), [](const nostr::Event &a, const nostr::Event &b) {
        return a.createdAt < b.createdAt;
    });
    for (const nostr::Event &event : events) {
        if ((event.kind == kMuteListKind || event.kind == kBookmarkListKind)
            && event.pubkey == m_pubkey) {
            QList<QStringList> privateTags;
            if (!event.content.trimmed().isEmpty() && !m_secret.isEmpty()) {
                QString plain;
                const QByteArray selfKey = nostr::hexToBytes(m_pubkey);
                if (nostr::nip44Decrypt(event.content, m_secret, selfKey, &plain)
                    || nostr::nip04Decrypt(event.content, m_secret, selfKey, &plain)) {
                    const QJsonDocument document = QJsonDocument::fromJson(plain.toUtf8());
                    if (document.isArray())
                        privateTags = tagsFromJson(document.array());
                }
            }
            if (event.kind == kMuteListKind && event.createdAt >= m_muteAt) {
                m_muteAt = event.createdAt;
                m_muteTags = event.tags;
                m_mutePrivateTags = privateTags;
            } else if (event.kind == kBookmarkListKind && event.createdAt >= m_bookmarkAt) {
                m_bookmarkAt = event.createdAt;
                m_bookmarkItems = event.tags;
                m_bookmarkPrivateItems = privateTags;
            }
        } else if (event.kind == kBlossomListKind && event.pubkey == m_pubkey) {
            if (event.createdAt >= m_blossomAt)
                applyBlossomList(event);
        } else if (event.kind == kBadgeDefinitionKind) {
            BadgeDefinition definition;
            definition.createdAt = event.createdAt;
            definition.issuer = event.pubkey;
            definition.identifier = exactTagValue(event.tags, QStringLiteral("d"));
            definition.name = firstTagValue(event.tags, QStringLiteral("name"));
            definition.image = firstTagValue(event.tags, QStringLiteral("image"));
            definition.thumb = firstTagValue(event.tags, QStringLiteral("thumb"));
            definition.description = firstTagValue(event.tags, QStringLiteral("description"));
            m_badges.insert(addressOfEvent(event), definition);
        } else if (event.kind == kBadgeAwardKind) {
            BadgeAward award;
            award.createdAt = event.createdAt;
            award.definition = exactTagValue(event.tags, QStringLiteral("a"));
            for (const QStringList &tag : event.tags)
                if (tag.size() >= 2 && tag.first() == QLatin1String("p"))
                    award.pubkeys << tag.at(1).toLower();
            m_badgeAwards.insert(event.id, award);
        } else if (event.kind == kProfileBadgesKind
                   || (event.kind == kBadgeSetKind
                       && exactTagValue(event.tags, QStringLiteral("d"))
                              == QLatin1String("profile_badges"))) {
            QList<QPair<QString, QString>> pairs;
            QString pendingDefinition;
            for (const QStringList &tag : event.tags) {
                if (tag.size() < 2)
                    continue;
                if (tag.first() == QLatin1String("a")) {
                    const QString coordinate = tag.at(1).trimmed();
                    if (coordinate.startsWith(QLatin1String("30009:")))
                        pendingDefinition = coordinate;
                    else
                        pendingDefinition.clear();
                } else if (tag.first() == QLatin1String("e")) {
                    if (pendingDefinition.isEmpty())
                        continue;
                    const QString awardId = tag.at(1).trimmed().toLower();
                    if (!awardId.isEmpty())
                        pairs.append({pendingDefinition, awardId});
                    pendingDefinition.clear();
                }
            }
            const auto existing = m_profileBadgesAt.constFind(event.pubkey);
            if (existing == m_profileBadgesAt.constEnd() || existing.value() <= event.createdAt) {
                m_profileBadgesAt.insert(event.pubkey, event.createdAt);
                m_profileBadges.insert(event.pubkey, pairs);
            }
        } else if (event.kind == kStatusKind) {
            if (eventExpired(event.tags, QDateTime::currentSecsSinceEpoch()))
                continue;
            const auto existing = m_statuses.constFind(event.pubkey);
            if (existing != m_statuses.constEnd() && existing->createdAt > event.createdAt)
                continue;
            const QString content = event.content.trimmed();
            if (content.isEmpty())
                m_statuses.remove(event.pubkey);
            else
                m_statuses.insert(event.pubkey,
                                  AuthorStatus{content,
                                               exactTagValue(event.tags, QStringLiteral("d")),
                                               exactTagValue(event.tags, QStringLiteral("r")),
                                               event.createdAt});
        }
    }
    m_muted.clear();
    for (const QList<QStringList> *lists : {&m_muteTags, &m_mutePrivateTags})
        for (const QStringList &tag : *lists)
            if (tag.size() >= 2 && tag.first() == QLatin1String("p"))
                m_muted.insert(tag.at(1).toLower());
}

QVariantList Backend::relays() const { return m_pool.relayStates(); }
int Backend::relayCount() const { return m_pool.relayCount(); }
int Backend::connectedRelays() const { return m_pool.connectedCount(); }

bool Backend::waitForConnected(int timeoutMs) {
    if (connectedRelays() > 0)
        return true;
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    const QMetaObject::Connection connection = connect(this, &Backend::relaysChanged, &loop, [this, &loop] {
        if (connectedRelays() > 0)
            loop.quit();
    });
    timer.start(timeoutMs);
    loop.exec();
    disconnect(connection);
    return connectedRelays() > 0;
}

// --- Clipboard and presentation ---------------------------------------------

void Backend::copyText(const QString &text) {
    if (text.isEmpty() || !QGuiApplication::clipboard())
        return;
    QGuiApplication::clipboard()->setText(text);
    setFlash(Flash::Copied);
}

void Backend::openUrl(const QString &url) {
    QUrl parsed;
    if (!isHttpUrl(url, &parsed)) {
        setError(tr("Only http and https links can be opened."));
        return;
    }
    if (!QDesktopServices::openUrl(parsed))
        setError(tr("Couldn't open the link."));
}

QString Backend::npubFor(const QString &pubkey) const {
    if (!nostr::isValidHex(pubkey, 32))
        return {};
    return nostr::encodeNpub(nostr::hexToBytes(pubkey.toLower()));
}

QString Backend::noteFor(const QString &id) const {
    if (!nostr::isValidEventId(id))
        return {};
    return nostr::encodeNote(nostr::hexToBytes(id.toLower()));
}

QVariantMap Backend::profileFor(const QString &pubkey) const {
    return profileMap(pubkey);
}

QString Backend::shortKey(const QString &text) const {
    const QString trimmed = text.trimmed();
    return trimmed.size() > 18 ? trimmed.left(10) + QChar(0x2026) + trimmed.right(6) : trimmed;
}

// --- Pending operations -----------------------------------------------------

void Backend::cancelPendingOperations() {
    m_eventTimer.stop();
    m_pendingEvents.clear();
    m_pendingEventIds.clear();
    m_pendingFeedIds.clear();
    m_feedRebuildPending = false;
    m_publishTimer.stop();
    if (m_publishing) {
        m_publishing = false;
        emit publishingChanged();
    }
    m_pendingNoteId.clear();
    m_pendingNote = nostr::Event{};
    m_pendingNoteRejects = 0;
    m_pendingNoteRejectError.clear();
    m_pendingExtraId.clear();
    m_pendingExtra = nostr::Event{};
    m_pendingExtraRejects = 0;
    m_pendingExtraError.clear();
    cancelUpload();

    m_contactTimer.stop();
    m_pendingContact = false;
    m_pendingContactId.clear();
    m_pendingContactEvent = nostr::Event{};
    m_pendingContactTags.clear();
    m_pendingContactContent.clear();
    m_pendingFollowTarget.clear();
    m_pendingFollowAdding = false;
    m_pendingContactRejects = 0;
    m_pendingContactRejectError.clear();
}
