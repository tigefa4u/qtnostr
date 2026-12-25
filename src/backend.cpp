#include "backend.h"

#include <QClipboard>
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
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#include <algorithm>
#include <functional>

struct NostrMention {
    QString uri;
    QString hrp;
    QByteArray eventId;
    QByteArray pubkey;
    QStringList relays;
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
constexpr int kPublicFeedLimit = 100;
constexpr int kHashtagFeedLimit = 200;
constexpr int kUserFeedLimit = 100;
constexpr int kContactFetchLimit = 5;
constexpr int kPrivateFeedLimit = 100;
constexpr int kSentDmLimit = 50;
constexpr int kMaxEvents = 2000;
constexpr int kMaxMediaPerNote = 8;
constexpr int kMaxLinkPreviewsPerNote = 3;
constexpr int kEventsPerFlush = 50;
constexpr int kLinkPreviewTimeoutMs = 8000;
constexpr qsizetype kMaxLinkPreviewBytes = 2 * 1024 * 1024;
constexpr int kPublishTimeoutMs = 12000;
constexpr int kContactTimeoutMs = 12000;
constexpr int kLoadingTimeoutMs = 15000;

const QStringList kDefaultRelays{
    QStringLiteral("wss://relay.damus.io"),
    QStringLiteral("wss://nos.lol"),
    QStringLiteral("wss://relay.primal.net"),
};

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
                          const std::function<QString(const NostrMention &)> &labelFor = {}) {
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
            out += escapeHtmlWithBreaks(content.mid(last, start - last));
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
            out += escapeHtmlWithBreaks(content.mid(last, start - last));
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
        out += escapeHtmlWithBreaks(content.mid(last, start - last));
        out += QStringLiteral("<a href=\"") + escapeHtml(mention.uri) + QStringLiteral("\">")
               + escapeHtml(label.isEmpty() ? defaultNostrLabel(mention) : label) + QStringLiteral("</a>");
        last = end;
    }
    out += escapeHtmlWithBreaks(content.mid(last));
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

QVariantList noteMedia(const QList<QStringList> &tags, const QString &content) {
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
    for (const QString &url : extractHttpUrls(content))
        addMedia(url, {}, {}, {});
    return result;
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
    m_eventTimer.setInterval(50);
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

    connect(&m_pool, &RelayPool::eventReceived, this, [this](const QJsonObject &object) {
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
    }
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
    for (const nostr::Event &event : events) {
        if (eventArray.size() >= kMaxEvents)
            break;
        eventArray.append(event.toJson());
    }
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
    QJsonObject cache;
    cache.insert(QStringLiteral("events"), eventArray);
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
    emit modeChanged();
    if (hadHashtag)
        emit hashtagChanged();
    if (hadTimeline)
        emit timelineChanged();
    rebuildFeed();
    if (m_started)
        subscribePublic();
}

void Backend::leavePublic() {
    if (!m_publicMode && m_hashtagFilter.isEmpty() && m_timelinePubkey.isEmpty())
        return;
    cancelPendingOperations();
    m_publicMode = false;
    const bool hadHashtag = !m_hashtagFilter.isEmpty();
    m_hashtagFilter.clear();
    const bool hadTimeline = !m_timelinePubkey.isEmpty();
    m_timelinePubkey.clear();
    emit modeChanged();
    if (hadHashtag)
        emit hashtagChanged();
    if (hadTimeline)
        emit timelineChanged();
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
    filter.insert(QStringLiteral("kinds"), QJsonArray{kContactsKind, kProfileKind});
    filter.insert(QStringLiteral("limit"), kContactFetchLimit);
    replaceSubscription(m_identitySubId, QStringLiteral("identity-%1").arg(m_subSerial), filter);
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
    filter.insert(QStringLiteral("kinds"), QJsonArray{kNoteKind});
    filter.insert(QStringLiteral("limit"), kPublicFeedLimit);
    replaceSubscription(m_feedSubId, QStringLiteral("feed-%1").arg(m_subSerial), filter);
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
    filter.insert(QStringLiteral("kinds"), QJsonArray{kNoteKind});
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
    filter.insert(QStringLiteral("kinds"), QJsonArray{kNoteKind});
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
                                    {QStringLiteral("kinds"), QJsonArray{kNoteKind}},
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
        if (it == m_events.constEnd() || it->kind != kNoteKind)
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
        if (it != m_events.constEnd() && it->kind == kNoteKind) {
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

void Backend::openNostrUri(const QString &uri) {
    const NostrMention mention = parseNostrMention(uri);
    if (!mention.valid) {
        setError(tr("That Nostr reference isn't valid."));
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
    m_hashtagFilter = normalized;
    if (hadTimeline)
        emit timelineChanged();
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
    m_timelinePubkey = wanted;
    if (hadHashtag)
        emit hashtagChanged();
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
    for (int i = 0; i < batch; ++i)
        handleEventObject(pending.at(i));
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
    if (event.kind == kProfileKind)
        ingestProfile(event);
    else if (event.kind == kContactsKind)
        ingestContactList(event);
    else if (event.kind == kNoteKind)
        ingestNote(event);
    else if (event.kind == kEncryptedDmKind || event.kind == kGiftWrapKind)
        ingestPrivateEvent(event);
    else if (isReferencedEvent(event.id)) {
        m_events.insert(event.id, event);
        if (m_events.size() > kMaxEvents)
            pruneEvents();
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
    const bool referenced = isReferencedEvent(event.id);
    m_events.insert(event.id, event);
    if (m_events.size() > kMaxEvents)
        pruneEvents();
    if (includeInFeed(event) || referenced) {
        rebuildFeed();
        scheduleMetadataRequest();
        scheduleStateSave();
    }
}

void Backend::ingestPrivateEvent(const nostr::Event &event) {
    if (m_events.contains(event.id))
        return;
    const PrivateNote privateNote = decryptPrivateNote(event);
    if (!privateNote.involved)
        return;
    m_events.insert(event.id, event);
    if (m_events.size() > kMaxEvents)
        pruneEvents();
    if (includeInFeed(event)) {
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
    if (!m_hashtagFilter.isEmpty())
        return event.kind == kNoteKind && eventHasHashtag(event.tags, event.content, m_hashtagFilter);
    if (!m_timelinePubkey.isEmpty())
        return event.kind == kNoteKind && event.pubkey.toLower() == m_timelinePubkey;
    if (event.kind == kEncryptedDmKind || event.kind == kGiftWrapKind) {
        if (m_publicMode || m_pubkey.isEmpty())
            return false;
        return decryptPrivateNote(event).involved;
    }
    if (event.kind != kNoteKind)
        return false;
    if (m_publicMode || m_follows.isEmpty())
        return true;
    return m_follows.contains(event.pubkey) || event.pubkey == m_pubkey;
}

void Backend::pruneEvents() {
    QList<QPair<qint64, QString>> ordered;
    ordered.reserve(m_events.size());
    for (auto it = m_events.constBegin(); it != m_events.constEnd(); ++it)
        ordered.append({it->createdAt, it.key()});
    std::sort(ordered.begin(), ordered.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    while (ordered.size() > kMaxEvents)
        m_events.remove(ordered.takeLast().second);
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
        const QVariantList media = privateNote.locked ? QVariantList{} : noteMedia(privateNote.tags, content);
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
    map.insert(QStringLiteral("richContent"), richContentFor(event.content));
    map.insert(QStringLiteral("references"), noteReferences(event.content));
    const QVariantList media = noteMedia(event.tags, event.content);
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
    QVariantList notes;
    notes.reserve(visible.size());
    for (const VisibleNote &entry : visible)
        notes.append(noteToMap(entry.event));
    const int oldSelected = m_selected;
    m_notes = notes;
    int nextSelected = -1;
    if (!previousId.isEmpty()) {
        for (int i = 0; i < m_notes.size(); ++i) {
            if (m_notes.at(i).toMap().value(QStringLiteral("id")).toString() == previousId) {
                nextSelected = i;
                break;
            }
        }
    }
    if (nextSelected < 0 && !m_notes.isEmpty())
        nextSelected = qBound(0, oldSelected, m_notes.size() - 1);
    m_selected = nextSelected;
    scheduleReferenceRequest();
    scheduleLinkPreviewRequest();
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

bool Backend::publishNote(const QString &content) {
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
    if (connectedRelays() == 0) {
        setError(tr("No relays are connected. Check your connection and try again."));
        return false;
    }
    const nostr::Event event = nostr::Event::createSigned(kNoteKind, body, m_replyTags, m_secret);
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
