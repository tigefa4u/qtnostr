#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QJsonArray>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include "backend.h"
#include "nostr_crypto.h"
#include "nostr_event.h"
#include "theme.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

QQuickItem *flickableAncestor(QQuickItem *item) {
    for (QQuickItem *parent = item->parentItem(); parent; parent = parent->parentItem()) {
        if (parent->inherits("QQuickFlickable"))
            return parent;
    }
    return nullptr;
}

// True when the item is inside its Flickable's viewport, not merely somewhere
// in the window behind a clipped edge.
bool fullyVisibleInFlickable(QQuickItem *item) {
    QQuickItem *flick = flickableAncestor(item);
    if (!flick)
        return false;
    auto *content = flick->property("contentItem").value<QQuickItem *>();
    if (!content)
        return false;
    const QPointF topLeft = item->mapToItem(content, QPointF(0, 0));
    const qreal contentY = flick->property("contentY").toReal();
    return topLeft.y() >= contentY - 0.5
           && topLeft.y() + item->height() <= contentY + flick->height() + 0.5;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}


QByteArray keyOf(char byte) { return QByteArray(32, byte); }

QString pubkeyOf(const QByteArray &seckey) {
    QByteArray pubkey;
    nostr::derivePubkey(seckey, &pubkey);
    return nostr::bytesToHex(pubkey);
}

QJsonObject profileEvent(const QByteArray &seckey, const QString &name, qint64 createdAt,
                         const QJsonObject &extra = {}) {
    using namespace nostr;
    QJsonObject meta{{QStringLiteral("name"), name}, {QStringLiteral("display_name"), name}};
    for (auto it = extra.begin(); it != extra.end(); ++it)
        meta.insert(it.key(), it.value());
    return Event::createSigned(0, QString::fromUtf8(QJsonDocument(meta).toJson(QJsonDocument::Compact)), {},
                               seckey, createdAt)
        .toJson();
}

// A relay speaking just enough NIP-01 over a plain WebSocket for the app's
// client: handshake, text frames, EVENT/REQ/OK. It accepts published events
// with OK unless a test turns autoOk off.
class FakeRelay : public QObject {
    Q_OBJECT

public:
    explicit FakeRelay(QObject *parent = nullptr) : QObject(parent) {
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                m_sockets << socket;
                m_buffers.insert(socket, {});
                m_handshaken.insert(socket, false);
                connect(socket, &QTcpSocket::readyRead, this, [this, socket] { onReadyRead(socket); });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
    }

    bool listen() { return m_server.listen(QHostAddress::LocalHost, 0); }
    QString url() const { return QStringLiteral("ws://127.0.0.1:%1").arg(m_server.serverPort()); }
    int clientCount() const {
        int count = 0;
        for (const QPointer<QTcpSocket> &socket : m_sockets)
            count += socket ? 1 : 0;
        return count;
    }

    bool autoOk = true;
    QList<QJsonArray> received;

    void sendText(const QString &text) {
        for (const QPointer<QTcpSocket> &socket : std::as_const(m_sockets)) {
            if (socket && m_handshaken.value(socket.data()))
                sendFrame(socket.data(), 0x1, text.toUtf8());
        }
    }

    void sendEvent(const QJsonObject &event, const QString &subscriptionId = QStringLiteral("sub")) {
        const QJsonArray array{QStringLiteral("EVENT"), subscriptionId, event};
        sendText(QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
    }

    void sendOk(const QString &eventId, bool accepted, const QString &message = {}) {
        const QJsonArray array{QStringLiteral("OK"), eventId, accepted, message};
        sendText(QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
    }

    QJsonObject eventOfKind(int kind) const {
        for (int i = received.size() - 1; i >= 0; --i) {
            const QJsonArray &array = received.at(i);
            if (array.size() >= 2 && array.at(0).toString() == QLatin1String("EVENT")
                && array.at(1).toObject().value(QStringLiteral("kind")).toInt() == kind)
                return array.at(1).toObject();
        }
        return {};
    }

    int countEventsOfKind(int kind) const {
        int count = 0;
        for (const QJsonArray &array : received) {
            if (array.size() >= 2 && array.at(0).toString() == QLatin1String("EVENT")
                && array.at(1).toObject().value(QStringLiteral("kind")).toInt() == kind)
                ++count;
        }
        return count;
    }

    bool sawRequest() const {
        for (const QJsonArray &array : received) {
            if (array.size() >= 2 && array.at(0).toString() == QLatin1String("REQ"))
                return true;
        }
        return false;
    }

    bool sawRequestStartingWith(const QString &prefix) const {
        for (const QJsonArray &array : received) {
            if (array.size() >= 2 && array.at(0).toString() == QLatin1String("REQ")
                && array.at(1).toString().startsWith(prefix))
                return true;
        }
        return false;
    }

    QString requestIdStartingWith(const QString &prefix) const {
        for (int i = received.size() - 1; i >= 0; --i) {
            const QJsonArray &array = received.at(i);
            if (array.size() >= 2 && array.at(0).toString() == QLatin1String("REQ")
                && array.at(1).toString().startsWith(prefix))
                return array.at(1).toString();
        }
        return {};
    }

    void sendEose(const QString &subscriptionId) {
        sendText(QString::fromUtf8(
            QJsonDocument(QJsonArray{"EOSE", subscriptionId}).toJson(QJsonDocument::Compact)));
    }

private:
    void onReadyRead(QTcpSocket *socket) {
        QByteArray &buffer = m_buffers[socket];
        buffer += socket->readAll();
        if (!m_handshaken.value(socket)) {
            const int end = buffer.indexOf("\r\n\r\n");
            if (end < 0)
                return;
            const QByteArray head = buffer.left(end);
            buffer.remove(0, end + 4);
            QByteArray key;
            for (const QByteArray &rawLine : head.split('\n')) {
                const QByteArray line = rawLine.trimmed();
                if (line.toLower().startsWith("sec-websocket-key:"))
                    key = line.mid(line.indexOf(':') + 1).trimmed();
            }
            const QByteArray accept = QCryptographicHash::hash(
                                          key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11",
                                          QCryptographicHash::Sha1)
                                          .toBase64();
            socket->write("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                          "Sec-WebSocket-Accept: "
                          + accept + "\r\n\r\n");
            socket->flush();
            m_handshaken[socket] = true;
        }
        while (buffer.size() >= 2) {
            const auto *data = reinterpret_cast<const unsigned char *>(buffer.constData());
            const int opcode = data[0] & 0x0f;
            const bool masked = data[1] & 0x80;
            quint64 length = data[1] & 0x7f;
            int offset = 2;
            if (length == 126) {
                if (buffer.size() < 4)
                    return;
                length = (static_cast<quint64>(data[2]) << 8) | data[3];
                offset = 4;
            } else if (length == 127) {
                if (buffer.size() < 10)
                    return;
                length = 0;
                for (int i = 0; i < 8; ++i)
                    length = (length << 8) | data[2 + i];
                offset = 10;
            }
            QByteArray mask;
            if (masked) {
                if (buffer.size() < offset + 4)
                    return;
                mask = buffer.mid(offset, 4);
                offset += 4;
            }
            if (static_cast<quint64>(buffer.size()) < static_cast<quint64>(offset) + length)
                return;
            QByteArray payload = buffer.mid(offset, static_cast<int>(length));
            buffer.remove(0, offset + static_cast<int>(length));
            if (masked) {
                for (int i = 0; i < payload.size(); ++i)
                    payload[i] = static_cast<char>(payload[i] ^ mask[i % 4]);
            }
            if (opcode == 0x1) {
                const QJsonDocument document = QJsonDocument::fromJson(payload);
                if (!document.isArray())
                    continue;
                const QJsonArray array = document.array();
                received << array;
                if (array.size() >= 2 && array.at(0).toString() == QLatin1String("EVENT")
                    && array.at(1).isObject() && autoOk)
                    sendOk(array.at(1).toObject().value(QStringLiteral("id")).toString(), true);
            } else if (opcode == 0x8) {
                sendFrame(socket, 0x8, payload);
                socket->disconnectFromHost();
            } else if (opcode == 0x9) {
                sendFrame(socket, 0xA, payload);
            }
        }
    }

    void sendFrame(QTcpSocket *socket, unsigned char opcode, const QByteArray &payload) {
        if (!socket || socket->state() != QAbstractSocket::ConnectedState)
            return;
        QByteArray frame;
        frame += static_cast<char>(0x80 | opcode);
        const int length = payload.size();
        if (length < 126) {
            frame += static_cast<char>(length);
        } else if (length <= 0xFFFF) {
            frame += static_cast<char>(126);
            frame += static_cast<char>((length >> 8) & 0xFF);
            frame += static_cast<char>(length & 0xFF);
        } else {
            frame += static_cast<char>(127);
            const quint64 len = static_cast<quint64>(length);
            for (int i = 7; i >= 0; --i)
                frame += static_cast<char>((len >> (8 * i)) & 0xFF);
        }
        frame += payload;
        socket->write(frame);
        socket->flush();
    }

    QTcpServer m_server;
    QList<QPointer<QTcpSocket>> m_sockets;
    QHash<QTcpSocket *, QByteArray> m_buffers;
    QHash<QTcpSocket *, bool> m_handshaken;
};

class FakeHttpServer : public QObject {
    Q_OBJECT

public:
    struct Request {
        QByteArray method;
        QString path;
        QHash<QByteArray, QByteArray> headers;
        QByteArray body;
    };

    explicit FakeHttpServer(QObject *parent = nullptr) : QObject(parent) {
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                m_buffers.insert(socket, {});
                connect(socket, &QTcpSocket::readyRead, this, [this, socket] {
                    QByteArray &buffer = m_buffers[socket];
                    buffer += socket->readAll();
                    const int headerEnd = buffer.indexOf("\r\n\r\n");
                    if (headerEnd < 0)
                        return;
                    const QByteArray headerBlock = buffer.left(headerEnd);
                    const QList<QByteArray> headerLines = headerBlock.split('\n');
                    const QByteArray firstLine = headerLines.value(0).trimmed();
                    const QList<QByteArray> parts = firstLine.split(' ');
                    const QString path = parts.size() > 1 ? QString::fromLatin1(parts.at(1)) : QStringLiteral("/");
                    Request request;
                    request.method = parts.value(0);
                    request.path = path;
                    qint64 contentLength = 0;
                    for (int i = 1; i < headerLines.size(); ++i) {
                        const QByteArray line = headerLines.at(i).trimmed();
                        const int colon = line.indexOf(':');
                        if (colon <= 0)
                            continue;
                        const QByteArray name = line.left(colon).trimmed().toLower();
                        const QByteArray value = line.mid(colon + 1).trimmed();
                        request.headers.insert(name, value);
                        if (name == "content-length")
                            contentLength = value.toLongLong();
                    }
                    if (buffer.size() < headerEnd + 4 + contentLength)
                        return;
                    request.body = buffer.mid(headerEnd + 4, static_cast<int>(contentLength));
                    m_requests << path;
                    m_details << request;
                    const Response response = m_responses.value(path);
                    QByteArray wire = "HTTP/1.1 " + QByteArray::number(response.status) + " " + response.reason
                                      + "\r\n";
                    for (const auto &header : response.headers)
                        wire += header.first + ": " + header.second + "\r\n";
                    wire += "Content-Length: " + QByteArray::number(response.body.size())
                            + "\r\nConnection: close\r\n\r\n";
                    wire += response.body;
                    buffer.clear();
                    socket->write(wire);
                    socket->flush();
                    socket->disconnectFromHost();
                });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
    }

    bool listen() { return m_server.listen(QHostAddress::LocalHost, 0); }
    QString url(const QString &path) const {
        return QStringLiteral("http://127.0.0.1:%1%2").arg(m_server.serverPort()).arg(path);
    }
    void addPage(const QString &path, const QByteArray &body,
                 const QByteArray &contentType = "text/html; charset=utf-8") {
        Response response;
        response.status = 200;
        response.reason = "OK";
        response.headers << qMakePair(QByteArray("Content-Type"), contentType);
        response.body = body;
        m_responses.insert(path, response);
    }
    void addRedirect(const QString &path, const QString &location) {
        Response response;
        response.status = 302;
        response.reason = "Found";
        response.headers << qMakePair(QByteArray("Location"), location.toUtf8());
        m_responses.insert(path, response);
    }
    QStringList requests() const { return m_requests; }
    QList<Request> details() const { return m_details; }

private:
    struct Response {
        int status = 404;
        QByteArray reason = "Not Found";
        QList<QPair<QByteArray, QByteArray>> headers;
        QByteArray body;
    };

    QTcpServer m_server;
    QHash<QString, Response> m_responses;
    QHash<QTcpSocket *, QByteArray> m_buffers;
    QStringList m_requests;
    QList<Request> m_details;
};

void typeText(QWindow *window, const QString &text) {
    for (const QChar ch : text) {
        const Qt::Key key = ch == QLatin1Char(' ') ? Qt::Key_Space : static_cast<Qt::Key>(ch.toUpper().unicode());
        const QString value(ch);
        QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier, value);
        QCoreApplication::sendEvent(window, &press);
        QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier, value);
        QCoreApplication::sendEvent(window, &release);
    }
}

void writeRelayConfig(const QString &directory, const QString &url) {
    QDir().mkpath(directory);
    const QJsonObject object{{QStringLiteral("relays"), QJsonArray{url}}};
    write(directory + "/config.json", QJsonDocument(object).toJson(QJsonDocument::Indented));
}

struct CliResult {
    int exitCode = -1;
    QString out;
    QString err;
};

QProcessEnvironment cliEnvironment(const QString &home, const QString &config, const QString &state) {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove("QT_QPA_PLATFORM");
    env.remove("DISPLAY");
    env.remove("WAYLAND_DISPLAY");
    env.remove("OMARCHY_LOOK_SCREENSHOT");
    env.remove("QTNOSTR_DEMO");
    env.insert("HOME", home);
    env.insert("QTNOSTR_CONFIG_DIR", config);
    env.insert("QTNOSTR_STATE_DIR", state);
    return env;
}

CliResult runCli(const QStringList &arguments, const QString &home, const QString &config, const QString &state,
                 int timeoutMs = 10000) {
    QProcess process;
    process.setProcessEnvironment(cliEnvironment(home, config, state));
    process.start(QCoreApplication::applicationDirPath() + "/qtnostr", arguments);
    if (!process.waitForStarted(5000)) {
        return {-1, {}, QStringLiteral("did not start")};
    }
    if (!process.waitForFinished(timeoutMs)) {
        process.kill();
        process.waitForFinished();
        return {-1, QString::fromUtf8(process.readAllStandardOutput()),
                QString::fromUtf8(process.readAllStandardError()) + QStringLiteral(" (timed out)")};
    }
    return {process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1,
            QString::fromUtf8(process.readAllStandardOutput()),
            QString::fromUtf8(process.readAllStandardError())};
}

QStringList relayUrls(const QJsonArray &relays) {
    QStringList urls;
    for (const QJsonValue &value : relays)
        urls << value.toObject().value(QStringLiteral("url")).toString();
    return urls;
}

} // namespace

class QtnostrTests : public QObject {
    Q_OBJECT

private slots:
    void schnorrMatchesBip340Vectors() {
        using namespace nostr;
        const QString seckeyHex = "0000000000000000000000000000000000000000000000000000000000000003";
        bool ok = false;
        const QByteArray seckey = hexToBytes(seckeyHex, &ok);
        QVERIFY(ok);
        QByteArray pubkey;
        QVERIFY(derivePubkey(seckey, &pubkey));
        QCOMPARE(bytesToHex(pubkey).toUpper(), QString("F9308A019258C31049344F85F89D5229B531C845836F99B08601F113BCE036F9"));

        const QByteArray msg = QByteArray(32, '\0');
        const QByteArray aux(32, '\0');
        QByteArray sig;
        QVERIFY(signSchnorr(msg, seckey, &sig, aux));
        QCOMPARE(bytesToHex(sig).toUpper(),
                 QString("E907831F80848D1069A5371B402410364BDF1C5F8307B0084C55F1CE2DCA8215"
                         "25F66A4A85EA8B71E482A74F382D2CE5EBEEE8FDB2172F477DF4900D310536C0"));
        QVERIFY(verifySchnorr(msg, pubkey, sig));
        QVERIFY(!verifySchnorr(QByteArray(32, '\1'), pubkey, sig));

        // The second official vector, with a non-zero aux and message.
        const QByteArray seckey2 = hexToBytes("B7E151628AED2A6ABF7158809CF4F3C762E7160F38B4DA56A784D9045190CFEF", &ok);
        QVERIFY(ok);
        QByteArray pubkey2;
        QVERIFY(derivePubkey(seckey2, &pubkey2));
        QCOMPARE(bytesToHex(pubkey2).toUpper(), QString("DFF1D77F2A671C5F36183726DB2341BE58FEAE1DA2DECED843240F7B502BA659"));
        QByteArray aux2(32, '\0');
        aux2[31] = 1;
        const QByteArray msg2 = hexToBytes("243F6A8885A308D313198A2E03707344A4093822299F31D0082EFA98EC4E6C89", &ok);
        QByteArray sig2;
        QVERIFY(signSchnorr(msg2, seckey2, &sig2, aux2));
        QCOMPARE(bytesToHex(sig2).toUpper(),
                 QString("6896BD60EEAE296DB48A229FF71DFE071BDE413E6D43F917DC8DCF8C78DE3341"
                         "8906D11AC976ABCCB20B091292BFF4EA897EFCB639EA871CFA95F6DE339E4B0A"));
    }

    void bech32RoundTripsNip19() {
        using namespace nostr;
        bool ok = false;
        const QByteArray pubkey = hexToBytes("3bf0c63fcb93463407af97a5e5ee64fa883d107ef9e558472c4eb9aaaefa459d", &ok);
        QVERIFY(ok);
        const QString npub = encodeNpub(pubkey);
        QCOMPARE(npub, QString("npub180cvv07tjdrrgpa0j7j7tmnyl2yr6yr7l8j4s3evf6u64th6gkwsyjh6w6"));
        const Entity decoded = decodeBech32(npub);
        QVERIFY(decoded.valid);
        QCOMPARE(decoded.hrp, QString("npub"));
        QCOMPARE(decoded.pubkey, pubkey);

        const QByteArray eventId = QCryptographicHash::hash("hello", QCryptographicHash::Sha256);
        const QString nevent = encodeNevent(eventId, {"wss://relay.damus.io"}, pubkey);
        const Entity parsedEvent = parseInput(nevent);
        QVERIFY(parsedEvent.valid);
        QCOMPARE(parsedEvent.eventId, eventId);
        QCOMPARE(parsedEvent.pubkey, pubkey);
        QCOMPARE(parsedEvent.relays, QStringList{"wss://relay.damus.io"});

        const QByteArray seckey = QByteArray(32, '\7');
        const Entity secret = parseInput(encodeNsec(seckey));
        QVERIFY(secret.valid);
        QCOMPARE(secret.hrp, QString("nsec"));
        QCOMPARE(secret.data, seckey);

        // A real NIP-21 note reference from a user's note must decode as an event.
        const Entity reference = parseInput(QStringLiteral(
            "nevent1qvzqqqqqqypzpp3nquac2e76j7k3r8ldm9ckz4929qerfjah62x4zvw65pmarnm6qywhwumn8ghj7um9v9exx6pwvfexz6twwd6x7und9emk7unvvsqzql7epmzhqg3ty5pjy89vy6yd8ah62lau6xnxy8msd5cvldtfkg6ysllaft"));
        QVERIFY(reference.valid);
        QCOMPARE(reference.hrp, QString("nevent"));
        QCOMPARE(reference.eventId.size(), 32);
    }

    void encryptionRoundTripsAndRejectsTampering() {
        using namespace nostr;
        bool ok = false;
        const QByteArray sec1 = hexToBytes(
            "0000000000000000000000000000000000000000000000000000000000000001", &ok);
        QVERIFY(ok);
        const QByteArray sec2 = hexToBytes(
            "0000000000000000000000000000000000000000000000000000000000000002", &ok);
        QVERIFY(ok);
        const QByteArray sec3 = hexToBytes(
            "0000000000000000000000000000000000000000000000000000000000000003", &ok);
        QVERIFY(ok);
        QByteArray pub1, pub2, pub3;
        QVERIFY(derivePubkey(sec1, &pub1));
        QVERIFY(derivePubkey(sec2, &pub2));
        QVERIFY(derivePubkey(sec3, &pub3));

        QByteArray shared12, shared21;
        QVERIFY(ecdhSharedX(sec1, pub2, &shared12));
        QVERIFY(ecdhSharedX(sec2, pub1, &shared21));
        QCOMPARE(shared12.size(), 32);
        QCOMPARE(shared12, shared21);

        // Official NIP-44 v2 example vector.
        const QByteArray nonce = hexToBytes(
            "0000000000000000000000000000000000000000000000000000000000000001", &ok);
        QVERIFY(ok);
        QString payload;
        QVERIFY(nip44Encrypt(QStringLiteral("a"), sec1, pub2, &payload, nonce));
        QCOMPARE(payload, QStringLiteral(
            "AgAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAABee0G5VSK0/9YypIObAtDKfYEAjD35uVkHyB0F4DwrcNaCXlCWZKaArsGrY6M9wnuTMxWfp1RTN9Xga8no+kF5Vsb"));
        QString plain;
        QVERIFY(nip44Decrypt(payload, sec2, pub1, &plain));
        QCOMPARE(plain, QStringLiteral("a"));

        // A different identity and any changed byte must fail.
        QVERIFY(!nip44Decrypt(payload, sec3, pub1, &plain));
        QString tampered = payload;
        const qsizetype middle = tampered.size() / 2;
        tampered[middle] = tampered[middle] == QLatin1Char('A') ? QLatin1Char('B') : QLatin1Char('A');
        QVERIFY(!nip44Decrypt(tampered, sec2, pub1, &plain));
        QVERIFY(!nip44Decrypt(QStringLiteral("#") + payload, sec2, pub1, &plain));
        QVERIFY(!nip44Decrypt(payload.left(payload.size() - 4), sec2, pub1, &plain));
        QVERIFY(!nip44Decrypt(QStringLiteral("not base64"), sec2, pub1, &plain));

        // The extended 6-byte length prefix covers plaintexts over 65535 bytes.
        const QString longText(65536, QLatin1Char('a'));
        QVERIFY(nip44Encrypt(longText, sec1, pub2, &payload, nonce));
        QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(payload.toUtf8(), QCryptographicHash::Sha256).toHex()),
                 QStringLiteral("b7b4edb36ba92e267d322d56d9aebc22e7fa96ff52e3c12adc07f07a43cbc616"));
        QVERIFY(nip44Decrypt(payload, sec2, pub1, &plain));
        QCOMPARE(plain.size(), 65536);
        QVERIFY(plain == longText);

        // Intermediate plaintext sizes must follow NIP-44's chunked padding,
        // not just round-trip against the same padding calculation.
        for (int length : {32, 33, 34, 64, 65, 256, 257, 1700, 65535}) {
            const QString text(length, QLatin1Char('a'));
            QVERIFY(nip44Encrypt(text, sec1, pub2, &payload, nonce));
            QVERIFY(nip44Decrypt(payload, sec2, pub1, &plain));
            QCOMPARE(plain, text);
        }
        const QString referenceMedium(1700, QLatin1Char('a'));
        QVERIFY(nip44Encrypt(referenceMedium, sec1, pub2, &payload, nonce));
        QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(payload.toUtf8(), QCryptographicHash::Sha256).toHex()),
                 QStringLiteral("b5d9da7af826462f04e0b9775a93f457708cbdf75af6f438eaf2244890b71fa4"));

        // NIP-04 uses AES-256-CBC with the raw shared x coordinate as key.
        QString dm;
        QVERIFY(nip04Encrypt(QStringLiteral("meet at noon"), sec1, pub2, &dm));
        QVERIFY(dm.contains(QStringLiteral("?iv=")));
        QVERIFY(nip04Decrypt(dm, sec2, pub1, &plain));
        QCOMPARE(plain, QStringLiteral("meet at noon"));
        QVERIFY(!nip04Decrypt(dm, sec3, pub1, &plain));
        QVERIFY(!nip04Decrypt(QStringLiteral("AAAA?iv=AAAA"), sec2, pub1, &plain));
        QVERIFY(!nip04Decrypt(QStringLiteral("no iv here"), sec2, pub1, &plain));
    }

    void notesExtractSafeLinksAndMedia() {
        using namespace nostr;
        QTemporaryDir dir;
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        const Event note = Event::createSigned(
            1,
            QStringLiteral("Look <script>alert(1)</script> at https://example.com/page).\n"
                           "Image https://example.com/cat.png and clip "
                           "https://example.com/demo.mp4?x=1, plus http://example.org/a.jpg."),
            {{QStringLiteral("imeta"), QStringLiteral("url https://example.com/alt.webp"),
              QStringLiteral("m image/webp"), QStringLiteral("alt A cat")}},
            keyOf('\x21'), 1000);
        backend.ingestEvent(note.toJson());
        QCOMPARE(backend.noteCount(), 1);
        const QVariantMap map = backend.selectedNote();
        QCOMPARE(map.value(QStringLiteral("content")).toString(), note.content);
        const QString rich = map.value(QStringLiteral("richContent")).toString();
        QVERIFY(!rich.contains(QStringLiteral("<script>")));
        QVERIFY(rich.contains(QStringLiteral("&lt;script&gt;alert(1)&lt;/script&gt;")));
        QVERIFY(rich.contains(QStringLiteral("<a href=\"https://example.com/page\">https://example.com/page</a>).")));
        QVERIFY(rich.contains(QStringLiteral("<a href=\"https://example.com/cat.png\">")));
        QVERIFY(rich.contains(QStringLiteral("<a href=\"https://example.com/demo.mp4?x=1\">")));

        const QStringList links = map.value(QStringLiteral("links")).toStringList();
        QVERIFY(links.contains(QStringLiteral("https://example.com/page")));
        QVERIFY(links.contains(QStringLiteral("https://example.com/cat.png")));
        QVERIFY(links.contains(QStringLiteral("https://example.com/demo.mp4?x=1")));
        QVERIFY(links.contains(QStringLiteral("http://example.org/a.jpg")));
        QVERIFY(!links.contains(QStringLiteral("https://example.com/page).")));

        const QVariantList media = map.value(QStringLiteral("media")).toList();
        QCOMPARE(media.size(), 4);
        QHash<QString, QVariantMap> byUrl;
        for (const QVariant &entry : media)
            byUrl.insert(entry.toMap().value(QStringLiteral("url")).toString(), entry.toMap());
        QCOMPARE(byUrl.value(QStringLiteral("https://example.com/cat.png")).value(QStringLiteral("kind")).toString(),
                 QStringLiteral("image"));
        QCOMPARE(byUrl.value(QStringLiteral("https://example.com/demo.mp4?x=1")).value(QStringLiteral("kind")).toString(),
                 QStringLiteral("video"));
        QCOMPARE(byUrl.value(QStringLiteral("http://example.org/a.jpg")).value(QStringLiteral("kind")).toString(),
                 QStringLiteral("image"));
        QCOMPARE(byUrl.value(QStringLiteral("https://example.com/alt.webp")).value(QStringLiteral("alt")).toString(),
                 QStringLiteral("A cat"));
        QCOMPARE(byUrl.value(QStringLiteral("https://example.com/alt.webp")).value(QStringLiteral("mime")).toString(),
                 QStringLiteral("image/webp"));

        // Other schemes are never turned into links or media.
        const Event unsafe = Event::createSigned(
            1, QStringLiteral("javascript:alert(1) ftp://example.com/x.png"), {}, keyOf('\x21'), 2000);
        backend.ingestEvent(unsafe.toJson());
        const QVariantMap unsafeMap = backend.notes().first().toMap();
        QVERIFY(!unsafeMap.value(QStringLiteral("richContent")).toString().contains(QStringLiteral("<a ")));
        QVERIFY(unsafeMap.value(QStringLiteral("media")).toList().isEmpty());
        backend.clearError();
        backend.openUrl(QStringLiteral("javascript:alert(2)"));
        QVERIFY(!backend.error().isEmpty());
    }

    void nostrReferencesRenderAndResolve() {
        using namespace nostr;
        const QByteArray alice = keyOf('\x21'), bob = keyOf('\x32');
        const Event bobNote = Event::createSigned(1, QStringLiteral("A referenced note about relays."),
                                                   {}, bob, 2000);
        const QString nevent = QStringLiteral("nostr:")
                               + encodeNevent(hexToBytes(bobNote.id), {QStringLiteral("wss://relay.example.com")},
                                              hexToBytes(pubkeyOf(bob)));
        const Event aliceNote = Event::createSigned(
            1, QStringLiteral("Read this %1 then reply.").arg(nevent), {}, alice, 2100);

        QTemporaryDir dir;
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        backend.ingestEvent(profileEvent(alice, "Alice", 1000));
        backend.ingestEvent(profileEvent(bob, "Bob", 1100));
        backend.ingestEvent(aliceNote.toJson());
        QCOMPARE(backend.noteCount(), 1);
        QVariantMap note = backend.selectedNote();
        QString rich = note.value(QStringLiteral("richContent")).toString();
        QVERIFY(rich.contains(QStringLiteral("<a href=\"") + nevent + QStringLiteral("\">")));
        QVERIFY(!rich.contains(QStringLiteral(">nostr:")));
        QVERIFY(!note.value(QStringLiteral("preview")).toString().contains(QStringLiteral("nostr:nevent1")));
        QVERIFY(note.value(QStringLiteral("references")).toList().isEmpty());

        // Once the referenced note is available it gets a preview card, and the
        // reference becomes a readable author link instead of a raw URI.
        backend.ingestEvent(bobNote.toJson());
        QCOMPARE(backend.noteCount(), 2);
        backend.selectIndex(0);
        note = backend.selectedNote();
        QCOMPARE(note.value(QStringLiteral("id")).toString(), aliceNote.id);
        const QVariantList references = note.value(QStringLiteral("references")).toList();
        QCOMPARE(references.size(), 1);
        const QVariantMap reference = references.first().toMap();
        QCOMPARE(reference.value(QStringLiteral("id")).toString(), bobNote.id);
        QCOMPARE(reference.value(QStringLiteral("author")).toString(), QStringLiteral("Bob"));
        QCOMPARE(reference.value(QStringLiteral("content")).toString(),
                 QStringLiteral("A referenced note about relays."));
        QCOMPARE(reference.value(QStringLiteral("uri")).toString(), nevent);
        rich = note.value(QStringLiteral("richContent")).toString();
        QVERIFY(rich.contains(QStringLiteral("href=\"") + nevent + QStringLiteral("\">")));
        QVERIFY(rich.contains(QStringLiteral("\u2197 Bob</a>")));

        // Clicking a reference already in the feed selects the referenced note;
        // malformed references report an error instead of opening anything.
        backend.selectIndex(0);
        QCOMPARE(backend.selectedNote().value(QStringLiteral("id")).toString(), aliceNote.id);
        backend.openNostrUri(nevent);
        QCOMPARE(backend.selectedNote().value(QStringLiteral("id")).toString(), bobNote.id);
        backend.clearError();
        backend.openNostrUri(QStringLiteral("nostr:nevent1notvalid"));
        QVERIFY(!backend.error().isEmpty());
    }

    void referencesFetchFromRelays() {
        using namespace nostr;
        FakeRelay relay;
        QVERIFY(relay.listen());
        QTemporaryDir dir;
        writeRelayConfig(dir.path() + "/config", relay.url());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        backend.start();
        QVERIFY(backend.waitForConnected(5000));
        QTRY_VERIFY(relay.sawRequest());

        const QByteArray alice = keyOf('\x21'), bob = keyOf('\x32');
        const Event bobNote = Event::createSigned(1, QStringLiteral("Fetched reference body."), {}, bob, 2000);
        const QString nevent = QStringLiteral("nostr:")
                               + encodeNevent(hexToBytes(bobNote.id), {}, hexToBytes(pubkeyOf(bob)));
        const Event aliceNote = Event::createSigned(
            1, QStringLiteral("See %1").arg(nevent), {}, alice, 2100);
        relay.sendText(QString::fromUtf8(
            QJsonDocument(QJsonArray{"EVENT", "sub", profileEvent(alice, "Alice", 1000)})
                .toJson(QJsonDocument::Compact)));
        relay.sendText(QString::fromUtf8(
            QJsonDocument(QJsonArray{"EVENT", "sub", profileEvent(bob, "Bob", 1100)})
                .toJson(QJsonDocument::Compact)));
        relay.sendText(QString::fromUtf8(
            QJsonDocument(QJsonArray{"EVENT", "sub", aliceNote.toJson()}).toJson(QJsonDocument::Compact)));
        QTRY_COMPARE(backend.noteCount(), 1);

        // The missing referenced note is requested by ID from the relay pool.
        QTRY_VERIFY(relay.sawRequestStartingWith(QStringLiteral("ref-")));
        bool requestedId = false;
        for (const QJsonArray &array : relay.received) {
            if (array.size() >= 3 && array.at(0).toString() == QLatin1String("REQ")
                && array.at(1).toString().startsWith(QStringLiteral("ref-"))) {
                const QJsonObject filter = array.at(2).toObject();
                requestedId = filter.value(QStringLiteral("ids")).toArray().contains(bobNote.id);
            }
        }
        QVERIFY(requestedId);

        relay.sendText(QString::fromUtf8(
            QJsonDocument(QJsonArray{"EVENT", "sub", bobNote.toJson()}).toJson(QJsonDocument::Compact)));
        QTRY_COMPARE(backend.noteCount(), 2);
        backend.selectIndex(0);
        const QVariantMap note = backend.selectedNote();
        QCOMPARE(note.value(QStringLiteral("id")).toString(), aliceNote.id);
        const QVariantList references = note.value(QStringLiteral("references")).toList();
        QCOMPARE(references.size(), 1);
        QCOMPARE(references.first().toMap().value(QStringLiteral("author")).toString(), QStringLiteral("Bob"));
        QCOMPARE(references.first().toMap().value(QStringLiteral("content")).toString(),
                 QStringLiteral("Fetched reference body."));
    }

    void mentionNamesAreFetchedAndRendered() {
        using namespace nostr;
        FakeRelay relay;
        QVERIFY(relay.listen());
        QTemporaryDir dir;
        writeRelayConfig(dir.path() + "/config", relay.url());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        backend.start();
        QVERIFY(backend.waitForConnected(5000));
        QTRY_VERIFY(relay.sawRequest());

        const QByteArray alice = keyOf('\x21'), bob = keyOf('\x32'), carol = keyOf('\x43');
        const QString bobPubkey = pubkeyOf(bob), carolPubkey = pubkeyOf(carol);
        const QString bobNpub = encodeNpub(hexToBytes(bobPubkey));
        const QString carolNpub = encodeNpub(hexToBytes(carolPubkey));
        const Event note = Event::createSigned(
            1, QStringLiteral("Nah @%1, meet %2 and nostr:%1").arg(bobNpub, carolNpub), {}, alice, 2000);
        relay.sendEvent(note.toJson());
        QTRY_COMPARE(backend.noteCount(), 1);

        const auto requestedAuthors = [&relay](const QString &pubkey) {
            for (const QJsonArray &array : relay.received) {
                if (array.size() < 3 || array.at(0).toString() != QLatin1String("REQ"))
                    continue;
                for (const QJsonValue &author : array.at(2).toObject().value(QStringLiteral("authors")).toArray()) {
                    if (author.toString() == pubkey)
                        return true;
                }
            }
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(requestedAuthors(bobPubkey), 5000);
        QVERIFY(requestedAuthors(carolPubkey));

        QString metaSub;
        for (const QJsonArray &array : relay.received) {
            if (array.size() < 3 || array.at(0).toString() != QLatin1String("REQ"))
                continue;
            const QJsonArray authors = array.at(2).toObject().value(QStringLiteral("authors")).toArray();
            if (authors.contains(QJsonValue(bobPubkey)) && authors.contains(QJsonValue(carolPubkey)))
                metaSub = array.at(1).toString();
        }
        QVERIFY(!metaSub.isEmpty());
        relay.sendEvent(profileEvent(bob, "Bob", 1000), metaSub);
        relay.sendEvent(profileEvent(carol, "Carol", 1000), metaSub);

        QTRY_VERIFY_WITH_TIMEOUT(
            backend.selectedNote().value(QStringLiteral("richContent")).toString().contains(QStringLiteral(">@Bob</a>")),
            5000);
        const QString rich = backend.selectedNote().value(QStringLiteral("richContent")).toString();
        QCOMPARE(rich.count(QStringLiteral(">@Bob</a>")), 2);
        QCOMPARE(rich.count(QStringLiteral(">@Carol</a>")), 1);
        QVERIFY(rich.contains(QStringLiteral("<a href=\"nostr:%1\">@Bob</a>").arg(bobNpub)));
        QVERIFY(rich.contains(QStringLiteral("<a href=\"nostr:%1\">@Carol</a>").arg(carolNpub)));
        const QString preview = backend.selectedNote().value(QStringLiteral("preview")).toString();
        QVERIFY(preview.contains(QStringLiteral("@Bob")));
        QVERIFY(preview.contains(QStringLiteral("@Carol")));
        QVERIFY(!preview.contains(QStringLiteral("npub1")));

        // Clicking a profile mention opens that author's timeline in the app.
        backend.openNostrUri(QStringLiteral("nostr:") + bobNpub);
        QCOMPARE(backend.timelinePubkey(), bobPubkey);
        QCOMPARE(backend.timelineAuthor(), QStringLiteral("Bob"));
        QTRY_VERIFY(relay.sawRequestStartingWith(QStringLiteral("user-")));
    }


    void hashtagsRenderAndFilterTheFeed() {
        using namespace nostr;
        FakeRelay relay;
        QVERIFY(relay.listen());
        QTemporaryDir dir;
        writeRelayConfig(dir.path() + "/config", relay.url());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        backend.start();
        QVERIFY(backend.waitForConnected(5000));
        QTRY_VERIFY(relay.sawRequest());

        const QByteArray alice = keyOf('\x21'), bob = keyOf('\x32'), carol = keyOf('\x43');
        const Event tagged = Event::createSigned(
            1,
            QStringLiteral("Hello #Nostr https://example.com/page#frag C#code #rust-lang #caf\u00e9"),
            {}, alice, 4000);
        const Event plain = Event::createSigned(1, QStringLiteral("No hashtags here."), {}, bob, 3000);
        const Event tTagged = Event::createSigned(
            1, QStringLiteral("Plain body with a tag."), {{QStringLiteral("t"), QStringLiteral("nosTr")}},
            carol, 2000);
        relay.sendEvent(tagged.toJson());
        relay.sendEvent(plain.toJson());
        relay.sendEvent(tTagged.toJson());
        QTRY_COMPARE(backend.noteCount(), 3);

        const QString rich = backend.selectedNote().value(QStringLiteral("richContent")).toString();
        QVERIFY(rich.contains(QStringLiteral("<a href=\"hashtag:nostr\">#Nostr</a>")));
        QVERIFY(rich.contains(QStringLiteral("<a href=\"https://example.com/page#frag\">https://example.com/page#frag</a>")));
        QVERIFY(!rich.contains(QStringLiteral("hashtag:frag")));
        QVERIFY(rich.contains(QStringLiteral("C#code")));
        QVERIFY(!rich.contains(QStringLiteral(">#code</a>")));
        QVERIFY(rich.contains(QStringLiteral("<a href=\"hashtag:rust-lang\">#rust-lang</a>")));
        QVERIFY(rich.contains(QStringLiteral(">#caf\u00e9</a>")));

        backend.openHashtag(QStringLiteral("#Nostr"));
        QCOMPARE(backend.hashtagFilter(), QStringLiteral("nostr"));
        QCOMPARE(backend.noteCount(), 2);
        QSet<QString> filteredIds;
        for (const QVariant &note : backend.notes())
            filteredIds.insert(note.toMap().value(QStringLiteral("id")).toString());
        QVERIFY(filteredIds.contains(tagged.id));
        QVERIFY(filteredIds.contains(tTagged.id));
        QVERIFY(!filteredIds.contains(plain.id));

        QTRY_VERIFY(relay.sawRequestStartingWith(QStringLiteral("hashtag-")));
        bool hashtagFilterSent = false;
        for (const QJsonArray &array : relay.received) {
            if (array.size() < 3 || array.at(0).toString() != QLatin1String("REQ")
                || !array.at(1).toString().startsWith(QStringLiteral("hashtag-")))
                continue;
            const QJsonObject filter = array.at(2).toObject();
            if (filter.value(QStringLiteral("#t")).toArray().contains(QJsonValue(QStringLiteral("nostr")))
                && filter.value(QStringLiteral("kinds")).toArray().contains(1))
                hashtagFilterSent = true;
        }
        QVERIFY(hashtagFilterSent);

        // A live note with the hashtag joins the filtered feed; other notes don't.
        const Event fresh = Event::createSigned(1, QStringLiteral("Fresh #NOSTR note"), {}, alice, 5000);
        const Event other = Event::createSigned(1, QStringLiteral("Unrelated note"), {}, bob, 6000);
        relay.sendEvent(fresh.toJson());
        relay.sendEvent(other.toJson());
        QTRY_COMPARE(backend.noteCount(), 3);
        const auto containsNote = [&backend](const QString &id) {
            for (const QVariant &note : backend.notes()) {
                if (note.toMap().value(QStringLiteral("id")).toString() == id)
                    return true;
            }
            return false;
        };
        QVERIFY(containsNote(fresh.id));
        QVERIFY(!containsNote(other.id));

        const auto feedRequestCount = [&relay]() {
            int count = 0;
            for (const QJsonArray &array : relay.received) {
                if (array.size() >= 2 && array.at(0).toString() == QLatin1String("REQ")
                    && array.at(1).toString().startsWith(QStringLiteral("feed-")))
                    ++count;
            }
            return count;
        };
        const int before = feedRequestCount();
        backend.clearHashtag();
        QVERIFY(backend.hashtagFilter().isEmpty());
        QCOMPARE(backend.noteCount(), 5);
        QTRY_VERIFY(feedRequestCount() > before);
    }


    void profileMetadataAppearsInNotesAndProfileCards() {
        using namespace nostr;
        QTemporaryDir dir;
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        const QByteArray alice = keyOf('\x21'), bob = keyOf('\x32');
        const QString alicePubkey = pubkeyOf(alice);
        backend.ingestEvent(profileEvent(alice, "Alice", 1500, {
            {QStringLiteral("nip05"), QStringLiteral("alice@example.test")},
            {QStringLiteral("about"), QStringLiteral("Alice bio")},
            {QStringLiteral("picture"), QStringLiteral("https://example.test/alice.png")},
            {QStringLiteral("website"), QStringLiteral("https://alice.example")}
        }));
        const Event aliceNote = Event::createSigned(1, QStringLiteral("hello"), {}, alice, 2000);
        backend.ingestEvent(aliceNote.toJson());

        const QVariantMap note = backend.selectedNote();
        QCOMPARE(note.value(QStringLiteral("id")).toString(), aliceNote.id);
        QCOMPARE(note.value(QStringLiteral("avatar")).toString(), QStringLiteral("https://example.test/alice.png"));
        QCOMPARE(note.value(QStringLiteral("nip05")).toString(), QStringLiteral("alice@example.test"));
        QCOMPARE(note.value(QStringLiteral("about")).toString(), QStringLiteral("Alice bio"));
        QCOMPARE(note.value(QStringLiteral("website")).toString(), QStringLiteral("https://alice.example"));
        QCOMPARE(note.value(QStringLiteral("profileCreatedAt")).toDouble(), 1500.0);

        QVariantMap profile = backend.profileFor(alicePubkey);
        QCOMPARE(profile.value(QStringLiteral("displayName")).toString(), QStringLiteral("Alice"));
        QCOMPARE(profile.value(QStringLiteral("npub")).toString(), backend.npubFor(alicePubkey));
        QCOMPARE(profile.value(QStringLiteral("avatar")).toString(), QStringLiteral("https://example.test/alice.png"));
        QCOMPARE(profile.value(QStringLiteral("nip05")).toString(), QStringLiteral("alice@example.test"));
        QCOMPARE(profile.value(QStringLiteral("about")).toString(), QStringLiteral("Alice bio"));
        QCOMPARE(profile.value(QStringLiteral("website")).toString(), QStringLiteral("https://alice.example"));
        QCOMPARE(profile.value(QStringLiteral("createdAt")).toDouble(), 1500.0);
        QVERIFY(!profile.value(QStringLiteral("own")).toBool());
        QVERIFY(profile.value(QStringLiteral("hasProfile")).toBool());
        QVERIFY(backend.profileFor(QStringLiteral("not-a-pubkey")).isEmpty());

        // Local or script URLs in metadata stay out of the display.
        backend.ingestEvent(profileEvent(bob, "Bob", 1600, {
            {QStringLiteral("picture"), QStringLiteral("file:///tmp/avatar.png")},
            {QStringLiteral("website"), QStringLiteral("javascript:alert(1)")}
        }));
        const Event bobNote = Event::createSigned(1, QStringLiteral("bob note"), {}, bob, 3000);
        backend.ingestEvent(bobNote.toJson());
        backend.selectIndex(0);
        QCOMPARE(backend.selectedNote().value(QStringLiteral("id")).toString(), bobNote.id);
        QVERIFY(backend.selectedNote().value(QStringLiteral("avatar")).toString().isEmpty());
        QVERIFY(backend.selectedNote().value(QStringLiteral("website")).toString().isEmpty());

        // The earliest profile event time is kept as the join time and survives reload.
        backend.ingestEvent(profileEvent(alice, "Alice", 1400, {
            {QStringLiteral("nip05"), QStringLiteral("alice@example.test")}
        }));
        QCOMPARE(backend.profileFor(alicePubkey).value(QStringLiteral("createdAt")).toDouble(), 1400.0);
        backend.flushState();
        Backend reloaded(dir.path() + "/config", dir.path() + "/state");
        const QVariantMap reloadedProfile = reloaded.profileFor(alicePubkey);
        QCOMPARE(reloadedProfile.value(QStringLiteral("displayName")).toString(), QStringLiteral("Alice"));
        QCOMPARE(reloadedProfile.value(QStringLiteral("about")).toString(), QStringLiteral("Alice bio"));
        QCOMPARE(reloadedProfile.value(QStringLiteral("createdAt")).toDouble(), 1400.0);
    }

    void userTimelineFetchesOnlyThatAuthorsNotes() {
        using namespace nostr;
        FakeRelay relay;
        QVERIFY(relay.listen());
        QTemporaryDir dir;
        writeRelayConfig(dir.path() + "/config", relay.url());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        backend.start();
        QVERIFY(backend.waitForConnected(5000));
        QTRY_VERIFY(relay.sawRequest());

        const QByteArray alice = keyOf('\x21'), bob = keyOf('\x32');
        const QString alicePubkey = pubkeyOf(alice);
        const Event first = Event::createSigned(1, QStringLiteral("Alice first"), {}, alice, 2000);
        const Event bobNote = Event::createSigned(1, QStringLiteral("Bob note"), {}, bob, 3000);
        const Event second = Event::createSigned(
            1, QStringLiteral("Alice reply"), {{QStringLiteral("e"), first.id, QString(), QStringLiteral("root"), alicePubkey}},
            alice, 4000);
        relay.sendEvent(first.toJson());
        relay.sendEvent(bobNote.toJson());
        relay.sendEvent(second.toJson());
        QTRY_COMPARE(backend.noteCount(), 3);

        backend.viewUserTimeline(alicePubkey);
        QCOMPARE(backend.timelinePubkey(), alicePubkey);
        QCOMPARE(backend.noteCount(), 2);
        for (const QVariant &value : backend.notes()) {
            const QVariantMap note = value.toMap();
            QCOMPARE(note.value(QStringLiteral("pubkey")).toString(), alicePubkey);
            QVERIFY(note.value(QStringLiteral("id")).toString() == first.id
                    || note.value(QStringLiteral("id")).toString() == second.id);
        }

        QTRY_VERIFY(relay.sawRequestStartingWith(QStringLiteral("user-")));
        bool userFilterSent = false;
        for (const QJsonArray &array : relay.received) {
            if (array.size() < 3 || array.at(0).toString() != QLatin1String("REQ")
                || !array.at(1).toString().startsWith(QStringLiteral("user-")))
                continue;
            const QJsonObject filter = array.at(2).toObject();
            if (filter.value(QStringLiteral("authors")).toArray().contains(QJsonValue(alicePubkey))
                && filter.value(QStringLiteral("kinds")).toArray().contains(1))
                userFilterSent = true;
        }
        QVERIFY(userFilterSent);

        backend.ingestEvent(profileEvent(alice, "Alice", 1000));
        QCOMPARE(backend.timelineAuthor(), QStringLiteral("Alice"));

        // Live notes from other authors stay out; this author's notes join.
        const Event bobLive = Event::createSigned(1, QStringLiteral("Bob live"), {}, bob, 5000);
        const Event aliceLive = Event::createSigned(1, QStringLiteral("Alice live"), {}, alice, 6000);
        relay.sendEvent(bobLive.toJson());
        relay.sendEvent(aliceLive.toJson());
        QTRY_COMPARE(backend.noteCount(), 3);
        bool hasAliceLive = false;
        for (const QVariant &value : backend.notes()) {
            const QVariantMap note = value.toMap();
            QCOMPARE(note.value(QStringLiteral("pubkey")).toString(), alicePubkey);
            QVERIFY(note.value(QStringLiteral("id")).toString() != bobLive.id);
            hasAliceLive = hasAliceLive || note.value(QStringLiteral("id")).toString() == aliceLive.id;
        }
        QVERIFY(hasAliceLive);

        const auto feedRequestCount = [&relay]() {
            int count = 0;
            for (const QJsonArray &array : relay.received) {
                if (array.size() >= 2 && array.at(0).toString() == QLatin1String("REQ")
                    && array.at(1).toString().startsWith(QStringLiteral("feed-")))
                    ++count;
            }
            return count;
        };
        const int before = feedRequestCount();
        backend.clearUserTimeline();
        QVERIFY(backend.timelinePubkey().isEmpty());
        QVERIFY(backend.timelineAuthor().isEmpty());
        QCOMPARE(backend.noteCount(), 5);
        QTRY_VERIFY(feedRequestCount() > before);
    }

    void repliesPublishNip10Tags() {
        using namespace nostr;
        FakeRelay relay;
        QVERIFY(relay.listen());
        QTemporaryDir dir;
        writeRelayConfig(dir.path() + "/config", relay.url());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        backend.start();
        QVERIFY(backend.waitForConnected(5000));
        QTRY_VERIFY(relay.sawRequest());
        QVERIFY(backend.generateIdentity());
        QTRY_VERIFY(relay.sawRequestStartingWith(QStringLiteral("feed-")));

        const QByteArray alice = keyOf('\x21'), bob = keyOf('\x32');
        const QString alicePubkey = pubkeyOf(alice), bobPubkey = pubkeyOf(bob);
        backend.ingestEvent(profileEvent(alice, "Alice", 1000));
        const Event root = Event::createSigned(1, QStringLiteral("Root note"), {}, alice, 2000);
        backend.ingestEvent(root.toJson());
        QCOMPARE(backend.noteCount(), 1);
        backend.selectIndex(0);

        QVERIFY(backend.startReply());
        QCOMPARE(backend.replyTarget().value(QStringLiteral("id")).toString(), root.id);
        QCOMPARE(backend.replyTarget().value(QStringLiteral("author")).toString(), QStringLiteral("Alice"));
        QVERIFY(backend.replyTarget().value(QStringLiteral("preview")).toString().contains(QStringLiteral("Root note")));
        QSignalSpy publishSpy(&backend, &Backend::publishFinished);
        QVERIFY(backend.publishNote(QStringLiteral("Direct reply")));
        QTRY_COMPARE_WITH_TIMEOUT(publishSpy.count(), 1, 5000);
        QCOMPARE(publishSpy.first().at(0).toBool(), true);
        QVERIFY(backend.replyTarget().isEmpty());

        QJsonObject published = relay.eventOfKind(1);
        QVERIFY(!published.isEmpty());
        bool ok = false;
        Event reply = Event::fromJson(published, &ok);
        QVERIFY(ok);
        QVERIFY(reply.verifySignature());
        QCOMPARE(reply.content, QStringLiteral("Direct reply"));
        bool rootETag = false, replyETag = false, aliceP = false;
        for (const QStringList &tag : reply.tags) {
            if (tag.size() >= 2 && tag.first() == QLatin1String("e")) {
                if (tag.at(1) == root.id && tag.size() >= 4 && tag.at(3) == QLatin1String("root")) {
                    rootETag = true;
                    QCOMPARE(tag.value(4), alicePubkey);
                }
                if (tag.size() >= 4 && tag.at(3) == QLatin1String("reply"))
                    replyETag = true;
            }
            if (tag.size() >= 2 && tag.first() == QLatin1String("p") && tag.at(1) == alicePubkey)
                aliceP = true;
        }
        QVERIFY(rootETag);
        QVERIFY(!replyETag);
        QVERIFY(aliceP);

        // Replying to a reply keeps the thread root and tags the direct parent.
        const Event mid = Event::createSigned(
            1, QStringLiteral("Middle reply"),
            {{QStringLiteral("e"), root.id, QString(), QStringLiteral("root"), alicePubkey},
             {QStringLiteral("p"), alicePubkey}},
            bob, 3000);
        backend.ingestEvent(mid.toJson());
        int midIndex = -1;
        for (int i = 0; i < backend.noteCount(); ++i) {
            if (backend.notes().at(i).toMap().value(QStringLiteral("id")).toString() == mid.id)
                midIndex = i;
        }
        QVERIFY(midIndex >= 0);
        backend.selectIndex(midIndex);
        QCOMPARE(backend.selectedNote().value(QStringLiteral("id")).toString(), mid.id);
        QVERIFY(backend.startReply());
        QSignalSpy publishSpy2(&backend, &Backend::publishFinished);
        QVERIFY(backend.publishNote(QStringLiteral("Nested reply")));
        QTRY_COMPARE_WITH_TIMEOUT(publishSpy2.count(), 1, 5000);
        QCOMPARE(publishSpy2.first().at(0).toBool(), true);
        QVERIFY(backend.replyTarget().isEmpty());
        QCOMPARE(relay.countEventsOfKind(1), 2);

        published = relay.eventOfKind(1);
        reply = Event::fromJson(published, &ok);
        QVERIFY(ok);
        QVERIFY(reply.verifySignature());
        QCOMPARE(reply.content, QStringLiteral("Nested reply"));
        QString rootMarkerId, replyMarkerId, rootMarkerPubkey, replyMarkerPubkey;
        QSet<QString> pTags;
        for (const QStringList &tag : reply.tags) {
            if (tag.size() >= 4 && tag.first() == QLatin1String("e") && tag.at(3) == QLatin1String("root")) {
                rootMarkerId = tag.at(1);
                rootMarkerPubkey = tag.value(4);
            }
            if (tag.size() >= 4 && tag.first() == QLatin1String("e") && tag.at(3) == QLatin1String("reply")) {
                replyMarkerId = tag.at(1);
                replyMarkerPubkey = tag.value(4);
            }
            if (tag.size() >= 2 && tag.first() == QLatin1String("p"))
                pTags.insert(tag.at(1));
        }
        QCOMPARE(rootMarkerId, root.id);
        QCOMPARE(rootMarkerPubkey, alicePubkey);
        QCOMPARE(replyMarkerId, mid.id);
        QCOMPARE(replyMarkerPubkey, bobPubkey);
        QVERIFY(pTags.contains(bobPubkey));
        QVERIFY(pTags.contains(alicePubkey));
    }

    void linkPreviewsUseOpenGraphMetadata() {
        using namespace nostr;
        FakeHttpServer server;
        QVERIFY(server.listen());
        server.addPage("/article",
                       R"HTML(<!doctype html>
<html><head>
<title>Fallback title</title>
<meta content="Example &amp; Co" property='og:site_name'>
<meta property="og:title" content="A &quot;great&quot; note &amp; friends">
<meta name="description" content="Fallback description">
<meta property="og:description" content="Line one &amp; line two">
<meta property="og:image" content="images/card.png">
</head><body>article body</body></html>)HTML");
        server.addRedirect("/go", "/article");

        QTemporaryDir dir;
        QVERIFY(QDir().mkpath(dir.path() + "/config"));
        QVERIFY(write(dir.path() + "/config/config.json", R"({"relays":[]})"));
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        backend.start();
        const Event note = Event::createSigned(
            1, QStringLiteral("Read %1").arg(server.url("/go")), {}, keyOf('\x21'), 1000);
        backend.ingestEvent(note.toJson());
        QTRY_VERIFY(!backend.selectedNote().value(QStringLiteral("linkPreviews")).toList().isEmpty());
        const QVariantList previews = backend.selectedNote().value(QStringLiteral("linkPreviews")).toList();
        QCOMPARE(previews.size(), 1);
        const QVariantMap preview = previews.first().toMap();
        QCOMPARE(preview.value(QStringLiteral("url")).toString(), server.url("/go"));
        QCOMPARE(preview.value(QStringLiteral("title")).toString(),
                 QStringLiteral("A \"great\" note & friends"));
        QCOMPARE(preview.value(QStringLiteral("description")).toString(),
                 QStringLiteral("Line one & line two"));
        QCOMPARE(preview.value(QStringLiteral("image")).toString(), server.url("/images/card.png"));
        QCOMPARE(preview.value(QStringLiteral("siteName")).toString(), QStringLiteral("Example & Co"));
        QVERIFY(server.requests().contains("/go"));
        QVERIFY(server.requests().contains("/article"));

        // The preview is cached to disk and not fetched again after a reload.
        backend.flushState();
        const int requestCount = server.requests().size();
        {
            Backend reloaded(dir.path() + "/config", dir.path() + "/state");
            reloaded.start();
            QCOMPARE(reloaded.selectedNote().value(QStringLiteral("linkPreviews")).toList().size(), 1);
            QTest::qWait(500);
            QCOMPARE(server.requests().size(), requestCount);
        }

        // Large pages such as YouTube put Open Graph tags after hundreds of
        // kilobytes of inline scripts, so previews must not stop at 512 KB.
        const QByteArray largeFiller(900 * 1024, ' ');
        server.addPage("/large",
                       QByteArray("<html><head><!--") + largeFiller
                           + "--><meta property=\"og:site_name\" content=\"YouTube\">"
                             "<meta property=\"og:title\" content=\"A Christmas Story\">"
                             "<meta property=\"og:description\" content=\"A holiday classic.\">"
                             "</head><body></body></html>");
        const Event large = Event::createSigned(
            1, QStringLiteral("Watch %1").arg(server.url("/large")), {}, keyOf('\x21'), 2500);
        backend.ingestEvent(large.toJson());
        backend.selectIndex(0);
        QCOMPARE(backend.selectedNote().value(QStringLiteral("content")).toString(), large.content);
        QTRY_VERIFY(!backend.selectedNote().value(QStringLiteral("linkPreviews")).toList().isEmpty());
        const QVariantMap largePreview =
            backend.selectedNote().value(QStringLiteral("linkPreviews")).toList().first().toMap();
        QCOMPARE(largePreview.value(QStringLiteral("siteName")).toString(), QStringLiteral("YouTube"));
        QCOMPARE(largePreview.value(QStringLiteral("title")).toString(),
                 QStringLiteral("A Christmas Story"));
        backend.selectIndex(1);

        // A page without Open Graph gets no card, and direct media links are
        // shown as media rather than fetched as pages.
        server.addPage("/plain",
                       "<html><head><title>Plain title</title>"
                       "<meta name=\"description\" content=\"Plain description\">"
                       "</head><body></body></html>");
        server.addPage("/direct.png",
                       "<html><head><meta property=\"og:title\" content=\"Nope\"></head></html>");
        const Event second = Event::createSigned(
            1, QStringLiteral("Plain %1 and %2").arg(server.url("/plain"), server.url("/direct.png")),
            {}, keyOf('\x21'), 3000);
        backend.ingestEvent(second.toJson());
        backend.selectIndex(0);
        QCOMPARE(backend.selectedNote().value(QStringLiteral("content")).toString(), second.content);
        QTRY_VERIFY(server.requests().contains("/plain"));
        QTest::qWait(500);
        QVERIFY(backend.selectedNote().value(QStringLiteral("linkPreviews")).toList().isEmpty());
        QVERIFY(!server.requests().contains("/direct.png"));
        backend.selectIndex(1);
        backend.selectIndex(0);
        QTest::qWait(400);
        QCOMPARE(server.requests().count("/plain"), 1);
    }

    void privateNotesDecryptForTheirIdentityOnly() {
        using namespace nostr;
        QTemporaryDir bobDir, aliceDir, carolDir;
        const QByteArray alice = keyOf('\x21'), bob = keyOf('\x32'), carol = keyOf('\x43');
        const QByteArray alicePub = hexToBytes(pubkeyOf(alice));
        const QByteArray bobPub = hexToBytes(pubkeyOf(bob));

        Backend bobBackend(bobDir.path() + "/config", bobDir.path() + "/state");
        QVERIFY(bobBackend.importIdentity(encodeNsec(bob)));
        bobBackend.ingestEvent(profileEvent(alice, "Alice", 1000));

        QString dmCipher;
        QVERIFY(nip04Encrypt(QStringLiteral("meet at noon"), alice, bobPub, &dmCipher));
        const Event dm = Event::createSigned(
            4, dmCipher, {{QStringLiteral("p"), pubkeyOf(bob)}}, alice, 2000);
        bobBackend.ingestEvent(dm.toJson());
        QCOMPARE(bobBackend.noteCount(), 1);
        QVariantMap note = bobBackend.selectedNote();
        QCOMPARE(note.value(QStringLiteral("content")).toString(), QStringLiteral("meet at noon"));
        QCOMPARE(note.value(QStringLiteral("author")).toString(), QStringLiteral("Alice"));
        QCOMPARE(note.value(QStringLiteral("pubkey")).toString(), pubkeyOf(alice));
        QCOMPARE(note.value(QStringLiteral("encrypted")).toBool(), true);
        QCOMPARE(note.value(QStringLiteral("locked")).toBool(), false);

        // A malformed encrypted message is still shown, locked rather than leaking anything.
        const Event malformed = Event::createSigned(
            4, QStringLiteral("not a valid payload"), {{QStringLiteral("p"), pubkeyOf(bob)}}, alice, 3000);
        bobBackend.ingestEvent(malformed.toJson());
        QCOMPARE(bobBackend.noteCount(), 2);
        const QVariantMap lockedNote = bobBackend.notes().first().toMap();
        QVERIFY(lockedNote.value(QStringLiteral("locked")).toBool());
        QVERIFY(lockedNote.value(QStringLiteral("content")).toString()
                != QStringLiteral("meet at noon"));

        // NIP-17 / NIP-59: a rumor inside a signed seal inside a gift wrap.
        QJsonObject rumor;
        rumor.insert(QStringLiteral("pubkey"), pubkeyOf(alice));
        rumor.insert(QStringLiteral("created_at"), 4000);
        rumor.insert(QStringLiteral("kind"), 14);
        rumor.insert(QStringLiteral("tags"), QJsonArray{QJsonArray{QStringLiteral("p"), pubkeyOf(bob)}});
        rumor.insert(QStringLiteral("content"),
                     QStringLiteral("gift wrapped hello https://example.com/pic.png"));
        QString sealCipher;
        QVERIFY(nip44Encrypt(QString::fromUtf8(QJsonDocument(rumor).toJson(QJsonDocument::Compact)),
                             alice, bobPub, &sealCipher));
        const Event seal = Event::createSigned(13, sealCipher, {}, alice, 4100);
        const QByteArray ephemeral = keyOf('\x55');
        QByteArray ephemeralPub;
        QVERIFY(derivePubkey(ephemeral, &ephemeralPub));
        QString wrapCipher;
        QVERIFY(nip44Encrypt(QString::fromUtf8(QJsonDocument(seal.toJson()).toJson(QJsonDocument::Compact)),
                             ephemeral, bobPub, &wrapCipher));
        const Event wrapper = Event::createSigned(
            1059, wrapCipher, {{QStringLiteral("p"), pubkeyOf(bob)}}, ephemeral, 4200);
        bobBackend.ingestEvent(wrapper.toJson());
        QCOMPARE(bobBackend.noteCount(), 3);
        note = bobBackend.notes().first().toMap();
        QCOMPARE(note.value(QStringLiteral("content")).toString(),
                 QStringLiteral("gift wrapped hello https://example.com/pic.png"));
        QCOMPARE(note.value(QStringLiteral("author")).toString(), QStringLiteral("Alice"));
        QCOMPARE(note.value(QStringLiteral("pubkey")).toString(), pubkeyOf(alice));
        QCOMPARE(note.value(QStringLiteral("createdAt")).toLongLong(), 4000);
        QCOMPARE(note.value(QStringLiteral("encrypted")).toBool(), true);
        QCOMPARE(note.value(QStringLiteral("locked")).toBool(), false);
        const QVariantList media = note.value(QStringLiteral("media")).toList();
        QCOMPARE(media.size(), 1);
        QCOMPARE(media.first().toMap().value(QStringLiteral("url")).toString(),
                 QStringLiteral("https://example.com/pic.png"));
        QVERIFY(note.value(QStringLiteral("richContent")).toString().contains(
            QStringLiteral("<a href=\"https://example.com/pic.png\">")));

        // A gift wrap that cannot be decrypted stays locked under a neutral author.
        const Event badWrap = Event::createSigned(
            1059, QStringLiteral("not a nip44 payload"),
            {{QStringLiteral("p"), pubkeyOf(bob)}}, ephemeral, 4300);
        bobBackend.ingestEvent(badWrap.toJson());
        QCOMPARE(bobBackend.noteCount(), 4);
        const QVariantMap lockedWrap = bobBackend.notes().first().toMap();
        QVERIFY(lockedWrap.value(QStringLiteral("locked")).toBool());
        QCOMPARE(lockedWrap.value(QStringLiteral("author")).toString(),
                 QStringLiteral("Encrypted message"));
        QCOMPARE(lockedWrap.value(QStringLiteral("pubkey")).toString(), QString());

        // The ciphertext is what gets cached, never the decrypted words.
        bobBackend.flushState();
        QFile cache(bobDir.path() + "/state/cache.json");
        QVERIFY(cache.open(QIODevice::ReadOnly));
        const QByteArray cached = cache.readAll();
        QVERIFY(!cached.contains("meet at noon"));
        QVERIFY(!cached.contains("gift wrapped hello"));
        QVERIFY(cached.contains(dmCipher.toUtf8()));

        // Reloading the encrypted cache decrypts for presentation again.
        Backend bobReloaded(bobDir.path() + "/config", bobDir.path() + "/state");
        QVERIFY(bobReloaded.hasIdentity());
        QCOMPARE(bobReloaded.noteCount(), 4);
        QVERIFY(bobReloaded.selectedNote().value(QStringLiteral("locked")).toBool());
        QCOMPARE(bobReloaded.notes().at(1).toMap().value(QStringLiteral("content")).toString(),
                 QStringLiteral("gift wrapped hello https://example.com/pic.png"));

        // The sender sees their own sent message, but not the gift wrap addressed to Bob.
        Backend aliceBackend(aliceDir.path() + "/config", aliceDir.path() + "/state");
        QVERIFY(aliceBackend.importIdentity(encodeNsec(alice)));
        aliceBackend.ingestEvent(dm.toJson());
        QCOMPARE(aliceBackend.noteCount(), 1);
        QCOMPARE(aliceBackend.selectedNote().value(QStringLiteral("content")).toString(),
                 QStringLiteral("meet at noon"));
        QCOMPARE(aliceBackend.selectedNote().value(QStringLiteral("own")).toBool(), true);
        aliceBackend.ingestEvent(wrapper.toJson());
        QCOMPARE(aliceBackend.noteCount(), 1);

        // A third identity sees neither.
        Backend carolBackend(carolDir.path() + "/config", carolDir.path() + "/state");
        QVERIFY(carolBackend.importIdentity(encodeNsec(carol)));
        carolBackend.ingestEvent(dm.toJson());
        carolBackend.ingestEvent(wrapper.toJson());
        QCOMPARE(carolBackend.noteCount(), 0);
    }

    void publicTimelineCoalescesEventBursts() {
        using namespace nostr;
        FakeRelay relay;
        QVERIFY(relay.listen());
        QTemporaryDir dir;
        writeRelayConfig(dir.path() + "/config", relay.url());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        QSignalSpy notesSpy(&backend, &Backend::notesChanged);
        backend.start();
        QTRY_VERIFY_WITH_TIMEOUT(relay.sawRequest(), 5000);
        const QString subscriptionId = relay.requestIdStartingWith("feed-");
        QVERIFY(!subscriptionId.isEmpty());

        const QByteArray author = keyOf('\x21');
        QList<QJsonObject> events;
        events.reserve(400);
        for (int i = 0; i < 400; ++i) {
            const Event event =
                Event::createSigned(1, QStringLiteral("burst note %1").arg(i), {}, author, 2000 + i);
            events.append(event.toJson());
        }

        notesSpy.clear();
        QElapsedTimer elapsed;
        elapsed.start();
        for (int i = 0; i < events.size(); ++i) {
            relay.sendEvent(events.at(i), subscriptionId);
            if (i % 20 == 0)
                QTest::qWait(4);
        }
        QTRY_COMPARE_WITH_TIMEOUT(backend.noteCount(), 300, 8000);
        QTRY_COMPARE_WITH_TIMEOUT(backend.notes().first().toMap().value(QStringLiteral("content")).toString(),
                                  QStringLiteral("burst note 399"), 3000);
        qInfo() << "burst ms" << elapsed.elapsed() << "emits" << notesSpy.count();
        QVERIFY2(notesSpy.count() < 80, qPrintable(QString::number(notesSpy.count())));
    }

    void eventsSignAndVerify() {
        using namespace nostr;
        bool ok = false;
        const QByteArray seckey = hexToBytes("67dea2ed018072d675f5415ecfaed7d2597555e202d85b3d3eeea5f40ea0c5d4", &ok);
        QVERIFY(ok);
        const Event event = Event::createSigned(1, QString("hello \"nostr\" \n world"),
                                                {{"t", "test"}}, seckey, 1700000000, &ok);
        QVERIFY(ok);
        QVERIFY(isValidEventId(event.id));
        QVERIFY(event.verifyId());
        QVERIFY(event.verifySignature());
        QCOMPARE(event.serializeForId(),
                 QString("[0,\"%1\",1700000000,1,[[\"t\",\"test\"]],\"hello \\\"nostr\\\" \\n world\"]")
                     .arg(event.pubkey));

        Event parsed = Event::fromJson(event.toJson(), &ok);
        QVERIFY(ok);
        QVERIFY(parsed.verifyId());
        QVERIFY(parsed.verifySignature());

        QJsonObject tampered = event.toJson();
        tampered.insert("content", "tampered");
        Event bad = Event::fromJson(tampered, &ok);
        QVERIFY(ok);
        QVERIFY(!bad.verifyId());
    }

    void nip19NaddrAndNcryptsecRoundTrip() {
        using namespace nostr;
        bool ok = false;
        const QByteArray pubkey = hexToBytes("3bf0c63fcb93463407af97a5e5ee64fa883d107ef9e558472c4eb9aaaefa459d", &ok);
        QVERIFY(ok);
        const QString naddr = encodeNaddr(30023, pubkey, "my-post", {"wss://relay.example.com"});
        QVERIFY(naddr.startsWith("naddr1"));
        const Entity decoded = parseInput(naddr);
        QVERIFY(decoded.valid);
        QCOMPARE(decoded.hrp, QString("naddr"));
        QCOMPARE(decoded.kind, 30023);
        QCOMPARE(decoded.identifier, QString("my-post"));
        QCOMPARE(decoded.pubkey, pubkey);
        QCOMPARE(decoded.relays, QStringList{"wss://relay.example.com"});

        const QByteArray secret = keyOf('\x07');
        const QString token = encryptNcryptsec(secret, QStringLiteral("hunter2"), 10);
        QVERIFY(token.startsWith("ncryptsec1"));
        QByteArray restored;
        QVERIFY(decryptNcryptsec(token, QStringLiteral("hunter2"), &restored));
        QCOMPARE(restored, secret);
        QVERIFY(!decryptNcryptsec(token, QStringLiteral("wrong"), &restored));
    }

    void newNipsIngestAndRenderMetadata() {
        using namespace nostr;
        QTemporaryDir dir;
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        const QByteArray me = keyOf('\x10');
        const QByteArray alice = keyOf('\x21');
        const QString alicePubkey = pubkeyOf(alice);
        QVERIFY(backend.importIdentity(encodeNsec(me)));

        // NIP-14 subject and NIP-36 content warning.
        const Event tagged = Event::createSigned(
            1, "sensitive body",
            {{QStringLiteral("subject"), QStringLiteral("Hello subject")},
             {QStringLiteral("content-warning"), QStringLiteral("spoilers")}},
            alice, 3000);
        backend.ingestEvent(tagged.toJson());
        QCOMPARE(backend.selectedNote().value("subject").toString(), QString("Hello subject"));
        QCOMPARE(backend.selectedNote().value("contentWarning").toString(), QString("spoilers"));

        // NIP-25 reaction.
        const Event reaction = Event::createSigned(
            7, "+",
            {{QStringLiteral("e"), tagged.id}, {QStringLiteral("p"), alicePubkey}}, me, 3100);
        backend.ingestEvent(reaction.toJson());
        const QVariantList reactions = backend.selectedNote().value("reactions").toList();
        QCOMPARE(reactions.size(), 1);
        QCOMPARE(reactions.first().toMap().value("emoji").toString(), QString("+"));

        // NIP-40 expired events stay out of the feed.
        const Event expired = Event::createSigned(
            1, "old news",
            {{QStringLiteral("expiration"), QString::number(QDateTime::currentSecsSinceEpoch() - 10)}},
            alice, 3200);
        backend.ingestEvent(expired.toJson());
        QCOMPARE(backend.selectedNote().value("id").toString(), tagged.id);

        // NIP-23 addressable events replace older versions with the same d tag.
        const Event post1 = Event::createSigned(
            30023, "first version",
            {{QStringLiteral("d"), QStringLiteral("post")}, {QStringLiteral("title"), QStringLiteral("Post")}},
            alice, 3300);
        const Event post2 = Event::createSigned(
            30023, "second version",
            {{QStringLiteral("d"), QStringLiteral("post")}, {QStringLiteral("title"), QStringLiteral("Post")}},
            alice, 3400);
        backend.ingestEvent(post1.toJson());
        backend.ingestEvent(post2.toJson());
        bool foundLong = false;
        for (const QVariant &value : backend.notes()) {
            const QVariantMap note = value.toMap();
            if (note.value("kind").toInt() == 30023) {
                foundLong = true;
                QCOMPARE(note.value("content").toString(), QString("second version"));
            }
        }
        QVERIFY(foundLong);

        // NIP-30 custom emoji render inline.
        const Event emojiNote = Event::createSigned(
            1, "hi :cat:",
            {{QStringLiteral("emoji"), QStringLiteral("cat"), QStringLiteral("https://example.com/cat.png")}},
            alice, 3500);
        backend.ingestEvent(emojiNote.toJson());
        bool foundEmoji = false;
        for (const QVariant &value : backend.notes()) {
            const QVariantMap note = value.toMap();
            if (note.value("content").toString() == QString("hi :cat:")) {
                foundEmoji = note.value("richContent").toString().contains("https://example.com/cat.png");
            }
        }
        QVERIFY(foundEmoji);

        // NIP-09 deletion removes the note for its author only.
        const Event note = Event::createSigned(1, "delete me", {}, alice, 3600);
        backend.ingestEvent(note.toJson());
        const Event deletion = Event::createSigned(
            5, "delete", {{QStringLiteral("e"), note.id}}, alice, 3700);
        backend.ingestEvent(deletion.toJson());
        for (const QVariant &value : backend.notes())
            QVERIFY(value.toMap().value("id").toString() != note.id);

        // NIP-11 relay information parses after fetch is requested; NIP-65 relay list.
        const Event relayList = Event::createSigned(
            10002, QString(),
            {{QStringLiteral("r"), QStringLiteral("wss://relay.example.com")}}, me, 3800);
        backend.ingestEvent(relayList.toJson());
        QVERIFY(backend.relayListPublished());
    }

    void newNipsPublishListsReportsCommentsAndCache() {
        using namespace nostr;
        FakeRelay relay;
        QVERIFY(relay.listen());
        QTemporaryDir dir;
        writeRelayConfig(dir.path() + "/config", relay.url());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        backend.start();
        QVERIFY(backend.waitForConnected(5000));
        QTRY_VERIFY(relay.sawRequest());

        const QByteArray me = keyOf('\x10');
        const QByteArray alice = keyOf('\x21');
        const QByteArray bob = keyOf('\x31');
        const QString alicePubkey = pubkeyOf(alice);
        const QString bobPubkey = pubkeyOf(bob);
        QVERIFY(backend.importIdentity(encodeNsec(me)));
        QTRY_VERIFY(relay.sawRequestStartingWith(QStringLiteral("identity-")));

        auto findNote = [&backend](const QString &id) -> QVariantMap {
            for (const QVariant &value : backend.notes()) {
                const QVariantMap note = value.toMap();
                if (note.value("id").toString() == id)
                    return note;
            }
            return {};
        };
        auto selectId = [&backend](const QString &id) {
            const QVariantList notes = backend.notes();
            for (int i = 0; i < notes.size(); ++i) {
                if (notes.at(i).toMap().value("id").toString() == id) {
                    backend.selectIndex(i);
                    return;
                }
            }
        };

        const Event note = Event::createSigned(1, "hello highlight", {}, alice, 3000);
        const Event aliceStatus = Event::createSigned(
            30315, "At lunch", {{"d", "general"}, {"r", "https://example.com/status"}}, alice, 3050);
        backend.ingestEvent(note.toJson());
        backend.ingestEvent(aliceStatus.toJson());
        QTRY_COMPARE(backend.noteCount(), 1);
        QCOMPARE(backend.profileFor(alicePubkey).value("status").toString(), QString("At lunch"));
        QCOMPARE(backend.profileFor(alicePubkey).value("statusUrl").toString(), QString("https://example.com/status"));

        // NIP-51 bookmarks: publish a kind 10003 list, filter, and clear the filter.
        selectId(note.id);
        QVERIFY(backend.toggleBookmark());
        QTRY_VERIFY(!relay.eventOfKind(10003).isEmpty());
        bool ok = false;
        Event bookmarkEvent = Event::fromJson(relay.eventOfKind(10003), &ok);
        QVERIFY(ok);
        QVERIFY(bookmarkEvent.verifySignature());
        bool bookmarkedTag = false;
        for (const QStringList &tag : bookmarkEvent.tags)
            bookmarkedTag = bookmarkedTag || (tag.size() >= 2 && tag.first() == "e" && tag.at(1) == note.id);
        QVERIFY(bookmarkedTag);
        selectId(note.id);
        QVERIFY(backend.selectedNote().value("bookmarked").toBool());
        backend.showBookmarks();
        QVERIFY(backend.bookmarkMode());
        QCOMPARE(backend.noteCount(), 1);
        QCOMPARE(backend.notes().first().toMap().value("id").toString(), note.id);
        backend.clearBookmarks();
        QVERIFY(!backend.bookmarkMode());

        // NIP-51 mutes: kind 10000 list hides the author's notes from the feed.
        QVERIFY(backend.toggleMutePubkey(alicePubkey));
        QTRY_VERIFY(!relay.eventOfKind(10000).isEmpty());
        Event muteEvent = Event::fromJson(relay.eventOfKind(10000), &ok);
        QVERIFY(ok);
        QVERIFY(muteEvent.verifySignature());
        bool mutedTag = false;
        for (const QStringList &tag : muteEvent.tags)
            mutedTag = mutedTag || (tag.size() >= 2 && tag.first() == "p" && tag.at(1) == alicePubkey);
        QVERIFY(mutedTag);
        QVERIFY(backend.isMuted(alicePubkey));
        QCOMPARE(backend.mutedAuthors().size(), 1);
        QCOMPARE(backend.noteCount(), 0);
        QVERIFY(!backend.toggleMutePubkey(backend.pubkey()));
        QVERIFY(backend.toggleMutePubkey(alicePubkey));
        QTRY_COMPARE(backend.noteCount(), 1);

        // NIP-56 report.
        selectId(note.id);
        QVERIFY(backend.reportSelected("spam", "unsolicited"));
        QTRY_VERIFY(!relay.eventOfKind(1984).isEmpty());
        Event report = Event::fromJson(relay.eventOfKind(1984), &ok);
        QVERIFY(ok);
        QVERIFY(report.verifySignature());
        QCOMPARE(report.content, QString("unsolicited"));
        bool reportTarget = false, reportReason = false, reportAuthor = false;
        for (const QStringList &tag : report.tags) {
            reportTarget = reportTarget || (tag.size() >= 2 && tag.first() == "e" && tag.at(1) == note.id);
            reportReason = reportReason || (tag.size() >= 3 && tag.first() == "e" && tag.at(2) == "spam");
            reportAuthor = reportAuthor || (tag.size() >= 2 && tag.first() == "p" && tag.at(1) == alicePubkey);
        }
        QVERIFY(reportTarget);
        QVERIFY(reportReason);
        QVERIFY(reportAuthor);

        // NIP-84 highlight.
        selectId(note.id);
        QVERIFY(backend.highlightNote());
        QTRY_VERIFY(!relay.eventOfKind(9802).isEmpty());
        Event highlight = Event::fromJson(relay.eventOfKind(9802), &ok);
        QVERIFY(ok);
        QVERIFY(highlight.verifySignature());
        QCOMPARE(highlight.content, QString("hello highlight"));
        bool highlightTarget = false;
        for (const QStringList &tag : highlight.tags)
            highlightTarget = highlightTarget || (tag.size() >= 2 && tag.first() == "e" && tag.at(1) == note.id);
        QVERIFY(highlightTarget);

        // NIP-22 comment with NIP-70 protected tag.
        selectId(note.id);
        QVERIFY(backend.startComment());
        QCOMPARE(backend.commentTarget().value("id").toString(), note.id);
        QSignalSpy commentSpy(&backend, &Backend::publishFinished);
        QVERIFY(backend.publishNote("Great note", "", false, true));
        QTRY_COMPARE_WITH_TIMEOUT(commentSpy.count(), 1, 5000);
        QCOMPARE(commentSpy.first().at(0).toBool(), true);
        QVERIFY(backend.commentTarget().isEmpty());
        Event comment = Event::fromJson(relay.eventOfKind(1111), &ok);
        QVERIFY(ok);
        QVERIFY(comment.verifySignature());
        QCOMPARE(comment.content, QString("Great note"));
        bool upperE = false, upperK = false, upperP = false, lowerE = false, lowerK = false,
             lowerP = false, protectedTag = false;
        for (const QStringList &tag : comment.tags) {
            if (tag.size() >= 2 && tag.first() == "E" && tag.at(1) == note.id)
                upperE = true;
            if (tag.size() >= 2 && tag.first() == "K" && tag.at(1) == "1")
                upperK = true;
            if (tag.size() >= 2 && tag.first() == "P" && tag.at(1) == alicePubkey)
                upperP = true;
            if (tag.size() >= 2 && tag.first() == "e" && tag.at(1) == note.id)
                lowerE = true;
            if (tag.size() >= 2 && tag.first() == "k" && tag.at(1) == "1")
                lowerK = true;
            if (tag.size() >= 2 && tag.first() == "p" && tag.at(1) == alicePubkey)
                lowerP = true;
            if (tag.size() == 1 && tag.first() == "-")
                protectedTag = true;
        }
        QVERIFY(upperE);
        QVERIFY(upperK);
        QVERIFY(upperP);
        QVERIFY(lowerE);
        QVERIFY(lowerK);
        QVERIFY(lowerP);
        QVERIFY(protectedTag);
        QVERIFY(backend.selectedNote().value("protected").toBool());
        QCOMPARE(backend.selectedNote().value("rootId").toString(), note.id);

        // NIP-70 protected publish is allowed for our own key; inbound is dropped.
        QSignalSpy publishSpy(&backend, &Backend::publishFinished);
        QVERIFY(backend.publishNote("protected note", "", false, true));
        QTRY_COMPARE_WITH_TIMEOUT(publishSpy.count(), 1, 5000);
        QCOMPARE(publishSpy.first().at(0).toBool(), true);
        Event published = Event::fromJson(relay.eventOfKind(1), &ok);
        QVERIFY(ok);
        bool ownProtected = false;
        for (const QStringList &tag : published.tags)
            ownProtected = ownProtected || (tag.size() == 1 && tag.first() == "-");
        QVERIFY(ownProtected);
        QVERIFY(backend.selectedNote().value("protected").toBool());
        const int beforeProtected = backend.noteCount();
        const Event inboundProtected = Event::createSigned(1, "inbound protected", {{"-", ""}}, alice, 3999);
        backend.ingestEvent(inboundProtected.toJson());
        QCOMPARE(backend.noteCount(), beforeProtected);
        QVERIFY(findNote(inboundProtected.id).isEmpty());

        // NIP-38 status publish reuses the author's d=general replaceable status.
        QVERIFY(backend.setStatus("Building qtnostr"));
        QTRY_VERIFY(!relay.eventOfKind(30315).isEmpty());
        Event ownStatus = Event::fromJson(relay.eventOfKind(30315), &ok);
        QVERIFY(ok);
        QVERIFY(ownStatus.verifySignature());
        QCOMPARE(ownStatus.content, QString("Building qtnostr"));
        QCOMPARE(backend.identityProfile().value("status").toString(), QString("Building qtnostr"));
        QTest::qWait(50);

        // NIP-58 badge definition, award, and profile badge list.
        const QString badgeAddress = QStringLiteral("30009:") + alicePubkey + QStringLiteral(":bravery");
        const Event badgeDef = Event::createSigned(
            30009, "",
            {{"d", "bravery"}, {"name", "Bravery"}, {"image", "https://example.com/badge.png"}},
            alice, 4100);
        const Event badgeAward = Event::createSigned(
            8, "", {{"a", badgeAddress}, {"p", bobPubkey}}, alice, 4200);
        const Event badgeList = Event::createSigned(
            10008, "", {{"a", badgeAddress}, {"e", badgeAward.id}}, bob, 4300);
        backend.ingestEvent(badgeDef.toJson());
        backend.ingestEvent(badgeAward.toJson());
        backend.ingestEvent(badgeList.toJson());
        const QVariantList badges = backend.profileFor(bobPubkey).value("badges").toList();
        QCOMPARE(badges.size(), 1);
        QCOMPARE(badges.first().toMap().value("name").toString(), QString("Bravery"));
        QCOMPARE(badges.first().toMap().value("image").toString(), QString("https://example.com/badge.png"));

        // NIP-84 highlight source metadata.
        const Event highlightNote = Event::createSigned(
            9802, "quoted line",
            {{"e", note.id}, {"p", alicePubkey}, {"context", "the paragraph"}}, bob, 4400);
        backend.ingestEvent(highlightNote.toJson());
        const QVariantMap highlightSource = findNote(highlightNote.id).value("highlightSource").toMap();
        QCOMPARE(highlightSource.value("type").toString(), QString("e"));
        QCOMPARE(highlightSource.value("value").toString(), note.id);
        QCOMPARE(highlightSource.value("context").toString(), QString("the paragraph"));
        QCOMPARE(highlightSource.value("pubkey").toString(), alicePubkey);
        QCOMPARE(highlightSource.value("uri").toString(), QString("nostr:") + encodeNote(hexToBytes(note.id)));

        // NIP-48 bridge metadata.
        const Event bridged = Event::createSigned(
            1, "from elsewhere", {{"proxy", "https://example.com/status/1", "activitypub"}}, alice, 4500);
        backend.ingestEvent(bridged.toJson());
        const QVariantMap bridge = findNote(bridged.id).value("bridgedFrom").toMap();
        QCOMPARE(bridge.value("protocol").toString(), QString("activitypub"));
        QCOMPARE(bridge.value("url").toString(), QString("https://example.com/status/1"));

        // NIP-94 file metadata and media extraction.
        const Event file = Event::createSigned(
            1063, "",
            {{"url", "https://example.com/file.png"}, {"m", "image/png"}, {"x", "abc123"},
             {"size", "1234"}, {"summary", "A file"}, {"image", "https://example.com/file.png"},
             {"alt", "file alt"}},
            alice, 4600);
        backend.ingestEvent(file.toJson());
        const QVariantMap fileNote = findNote(file.id);
        const QVariantMap fileMeta = fileNote.value("file").toMap();
        QCOMPARE(fileMeta.value("url").toString(), QString("https://example.com/file.png"));
        QCOMPARE(fileMeta.value("mime").toString(), QString("image/png"));
        QCOMPARE(fileMeta.value("hash").toString(), QString("abc123"));
        QCOMPARE(fileMeta.value("size").toString(), QString("1234"));
        QCOMPARE(fileMeta.value("summary").toString(), QString("A file"));
        QCOMPARE(fileMeta.value("image").toString(), QString("https://example.com/file.png"));
        QCOMPARE(fileNote.value("media").toList().size(), 1);
        QCOMPARE(fileNote.value("media").toList().first().toMap().value("kind").toString(), QString("image"));

        // NIP-68 picture and NIP-71 addressable video replace older versions.
        const Event picture = Event::createSigned(
            20, "",
            {{"imeta", "url https://example.com/pic.jpg", "m image/jpeg", "alt Pic"}}, alice, 4700);
        backend.ingestEvent(picture.toJson());
        QCOMPARE(findNote(picture.id).value("media").toList().size(), 1);
        const Event video1 = Event::createSigned(
            34235, "first video",
            {{"d", "clip"}, {"imeta", "url https://example.com/clip.mp4", "m video/mp4"}}, alice, 4800);
        const Event video2 = Event::createSigned(
            34235, "second video",
            {{"d", "clip"}, {"imeta", "url https://example.com/clip2.mp4", "m video/mp4"}}, alice, 4900);
        backend.ingestEvent(video1.toJson());
        backend.ingestEvent(video2.toJson());
        QVERIFY(findNote(video1.id).isEmpty());
        const QVariantMap latestVideo = findNote(video2.id);
        QCOMPARE(latestVideo.value("content").toString(), QString("second video"));
        QCOMPARE(latestVideo.value("media").toList().first().toMap().value("kind").toString(), QString("video"));

        // Restart: cached lists, status, and badge metadata survive.
        QVERIFY(backend.toggleMutePubkey(alicePubkey));
        QTRY_VERIFY(backend.isMuted(alicePubkey));
        QTest::qWait(100);
        backend.flushState();
        {
            Backend restoring(dir.path() + "/config", dir.path() + "/state");
            QCOMPARE(restoring.pubkey(), pubkeyOf(me));
            QVERIFY(restoring.isMuted(alicePubkey));
            QCOMPARE(restoring.identityProfile().value("status").toString(), QString("Building qtnostr"));
            QCOMPARE(restoring.profileFor(bobPubkey).value("badges").toList().size(), 1);
            restoring.showBookmarks();
            bool foundBookmarked = false;
            for (const QVariant &value : restoring.notes()) {
                const QVariantMap restored = value.toMap();
                if (restored.value("id").toString() == note.id) {
                    foundBookmarked = true;
                    QVERIFY(restored.value("bookmarked").toBool());
                    QVERIFY(restored.value("muted").toBool());
                }
            }
            QVERIFY(foundBookmarked);
        }
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#8cb4fa"));
        QCOMPARE(theme.background(), QColor("#15181e"));
        QCOMPARE(theme.foreground(), QColor("#e3e7ee"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeReadsShellTokensAndPopupOverrides() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml",
                      "mode = \"dark\"\nbackground = \"#15181e\"\nforeground = \"#e3e7ee\"\naccent = \"#8cb4fa\"\n"));
        QVERIFY(write(dir.path() + "/theme/shell.toml",
                      "# type scale\n[font] # base and body\nbase-size = '18'\nbody = 16 # pin body\n"
                      "[controls] # chrome\nnormal-fill-alpha = 0.06\n"
                      "[popups] # cards\nbackground = '#101010'\ntext = \"#f0f0f0\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.tokens().value("font.base-size").toString(), QString("18"));
        QCOMPARE(theme.tokens().value("font.body").toString(), QString("16"));
        QCOMPARE(theme.tokens().value("controls.normal-fill-alpha").toString(), QString("0.06"));
        // The design follows task-manager: popup colors override the base pair.
        QCOMPARE(theme.background(), QColor("#101010"));
        QCOMPARE(theme.foreground(), QColor("#f0f0f0"));
        QCOMPARE(theme.accent(), QColor("#8cb4fa"));
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void identityCanBeGeneratedImportedAndPersisted() {
        QTemporaryDir dir;
        const QString config = dir.path() + "/config", state = dir.path() + "/state";
        QString pubkey, npub, nsec;
        {
            Backend backend(config, state);
            QVERIFY(!backend.hasIdentity());
            QVERIFY(backend.generateIdentity());
            QVERIFY(backend.hasIdentity());
            QVERIFY(backend.canPublish());
            QVERIFY(!backend.readOnly());
            pubkey = backend.pubkey();
            npub = backend.npub();
            nsec = backend.nsec();
            QVERIFY(nostr::isValidHex(pubkey, 32));
            QVERIFY(npub.startsWith("npub1"));
            QVERIFY(nsec.startsWith("nsec1"));
            QVERIFY(backend.displayName().startsWith("npub1"));
            QVERIFY(backend.npubFor(pubkey).startsWith("npub1"));
            QVERIFY(backend.noteFor(QString(64, QLatin1Char('a'))).startsWith("note1"));
            QVERIFY(backend.noteFor("not an id").isEmpty());
            backend.flushState();
        }
        const QFileDevice::Permissions identityPermissions = QFile::permissions(state + "/identity.json");
        QVERIFY(identityPermissions.testFlag(QFileDevice::ReadOwner));
        QVERIFY(identityPermissions.testFlag(QFileDevice::WriteOwner));
        QVERIFY(!identityPermissions.testFlag(QFileDevice::ReadGroup));
        QVERIFY(!identityPermissions.testFlag(QFileDevice::ReadOther));
        {
            Backend reloaded(config, state);
            QVERIFY(reloaded.hasIdentity());
            QCOMPARE(reloaded.pubkey(), pubkey);
            QCOMPARE(reloaded.npub(), npub);
            QCOMPARE(reloaded.nsec(), nsec);
            reloaded.logout();
            reloaded.flushState();
            QVERIFY(!reloaded.hasIdentity());
        }
        {
            Backend empty(config, state);
            QVERIFY(!empty.hasIdentity());
        }

        QTemporaryDir other;
        Backend readOnly(other.path() + "/config", other.path() + "/state");
        const QByteArray key = keyOf('\x21');
        QVERIFY(readOnly.importIdentity(nostr::encodeNpub(nostr::hexToBytes(pubkeyOf(key))).toUpper()));
        QVERIFY(readOnly.hasIdentity());
        QVERIFY(readOnly.readOnly());
        QVERIFY(!readOnly.canPublish());
        QVERIFY(readOnly.nsec().isEmpty());
        QCOMPARE(readOnly.pubkey(), pubkeyOf(key));
        QVERIFY(!readOnly.publishNote("hello"));
        QVERIFY(!readOnly.error().isEmpty());
        QVERIFY(!readOnly.importIdentity("not a key"));
        QVERIFY(!readOnly.importIdentity(nostr::encodeNote(key)));
        QVERIFY(readOnly.importIdentity(nostr::encodeNsec(key)));
        QVERIFY(readOnly.canPublish());
        QCOMPARE(readOnly.npub(), nostr::encodeNpub(nostr::hexToBytes(pubkeyOf(key))));
    }

    void identitySaveFailureIsShown() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/state", "not a directory"));
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        QVERIFY(backend.generateIdentity());
        backend.flushState();
        QVERIFY(backend.error().contains("Couldn't save"));
    }

    void relaySaveFailureIsShownAndReverted() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/config", "not a directory"));
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        const int defaults = backend.relayCount();
        QVERIFY(!backend.addRelay("relay.example.com"));
        QVERIFY(backend.error().contains("Couldn't save"));
        QCOMPARE(backend.relayCount(), defaults);
        backend.clearError();
        backend.removeRelay("wss://relay.damus.io");
        QVERIFY(backend.error().contains("Couldn't save"));
        bool kept = false;
        for (const QVariant &entry : backend.relays())
            kept = kept || entry.toMap().value("url").toString() == "wss://relay.damus.io";
        QVERIFY(kept);
    }

    void relaysAreValidatedAndSaved() {
        QTemporaryDir dir;
        const QString config = dir.path() + "/config", state = dir.path() + "/state";
        {
            Backend backend(config, state);
            const int defaults = backend.relayCount();
            QVERIFY(defaults >= 3);
            QVERIFY(backend.addRelay("relay.example.com"));
            QCOMPARE(backend.relayCount(), defaults + 1);
            bool found = false;
            for (const QVariant &entry : backend.relays())
                found = found || entry.toMap().value("url").toString() == "wss://relay.example.com";
            QVERIFY(found);
            QVERIFY(!backend.addRelay("wss://relay.example.com"));
            QVERIFY(backend.error().contains("already"));
            QVERIFY(!backend.addRelay("https://relay.example.com"));
            QVERIFY(!backend.addRelay("wss://"));
            QVERIFY(!backend.addRelay("wss://relay.example.com/path"));
            QVERIFY(!backend.addRelay("  "));
            backend.removeRelay("wss://relay.example.com");
            QCOMPARE(backend.relayCount(), defaults);
            QVERIFY(backend.addRelay("relay.example.com"));
        }
        Backend reloaded(config, state);
        bool found = false;
        for (const QVariant &entry : reloaded.relays())
            found = found || entry.toMap().value("url").toString() == "wss://relay.example.com";
        QVERIFY(found);
    }

    void feedFiltersByFollowsAndProfiles() {
        using namespace nostr;
        QTemporaryDir dir;
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        const QByteArray me = keyOf('\x10'), alice = keyOf('\x21'), bob = keyOf('\x32');
        QVERIFY(backend.importIdentity(nostr::encodeNsec(me)));
        backend.ingestEvent(profileEvent(alice, "Alice", 1000));
        const Event contacts = Event::createSigned(
            3, QString(), {{QStringLiteral("p"), pubkeyOf(alice)}}, me, 2000);
        backend.ingestEvent(contacts.toJson());
        const Event aliceNote = Event::createSigned(1, "from alice", {}, alice, 3000);
        const Event bobNote = Event::createSigned(1, "from bob", {}, bob, 4000);
        backend.ingestEvent(aliceNote.toJson());
        backend.ingestEvent(bobNote.toJson());
        QCOMPARE(backend.noteCount(), 1);
        QCOMPARE(backend.selectedNote().value("content").toString(), QString("from alice"));
        QCOMPARE(backend.selectedNote().value("author").toString(), QString("Alice"));
        QVERIFY(backend.selectedFollowing());

        // A tampered event is rejected.
        QJsonObject tampered = bobNote.toJson();
        tampered.insert("content", "from bob, altered");
        backend.ingestEvent(tampered);
        QCOMPARE(backend.noteCount(), 1);

        backend.browsePublic();
        QCOMPARE(backend.noteCount(), 2);
        QCOMPARE(backend.notes().first().toMap().value("content").toString(), QString("from bob"));
        backend.leavePublic();
        QCOMPARE(backend.noteCount(), 1);

        // A newer contact list from the relays replaces the old one.
        const Event unfollow = Event::createSigned(3, QString(), {}, me, 5000);
        backend.ingestEvent(unfollow.toJson());
        QVERIFY(!backend.selectedFollowing());
        QCOMPARE(backend.noteCount(), 2);
    }

    void followingTimelineSurvivesCacheCap() {
        using namespace nostr;
        QTemporaryDir dir;
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        const QByteArray me = keyOf('\x10'), alice = keyOf('\x21'), bob = keyOf('\x32');
        QVERIFY(backend.importIdentity(nostr::encodeNsec(me)));
        const Event contacts = Event::createSigned(
            3, QString(), {{QStringLiteral("p"), pubkeyOf(alice)}}, me, 2000);
        backend.ingestEvent(contacts.toJson());

        // A busy public cache fills past the cap with events older follows don't select.
        for (int i = 0; i < 2100; ++i)
            backend.ingestEvent(Event::createSigned(1, QStringLiteral("public %1").arg(i), {}, bob,
                                                    10000 + i).toJson());
        // Followed notes can be older than every one of those. They must stay visible.
        constexpr int kOldNotes = 70;
        for (int i = 0; i < kOldNotes; ++i)
            backend.ingestEvent(Event::createSigned(1, QStringLiteral("old note %1").arg(i), {}, alice,
                                                    500 + i).toJson());
        QCOMPARE(backend.noteCount(), kOldNotes);
        QCOMPARE(backend.notes().first().toMap().value("content").toString(),
                 QStringLiteral("old note 69"));
        QCOMPARE(backend.notes().last().toMap().value("content").toString(),
                 QStringLiteral("old note 0"));

        backend.flushState();
        Backend reloaded(dir.path() + "/config", dir.path() + "/state");
        QCOMPARE(reloaded.noteCount(), kOldNotes);
        QCOMPARE(reloaded.notes().last().toMap().value("content").toString(),
                 QStringLiteral("old note 0"));
    }

    void publishesNotesAndFollowsOverARelay() {
        using namespace nostr;
        FakeRelay relay;
        QVERIFY(relay.listen());
        QTemporaryDir dir;
        writeRelayConfig(dir.path() + "/config", relay.url());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        backend.start();
        QVERIFY(backend.waitForConnected(5000));
        QTRY_VERIFY(relay.sawRequest());

        QVERIFY(backend.generateIdentity());
        // The identity subscription (contact list and profile) and the feed
        // subscription must both stay open.
        QTRY_VERIFY(relay.sawRequestStartingWith(QStringLiteral("identity-")));
        QTRY_VERIFY(relay.sawRequestStartingWith(QStringLiteral("feed-")));
        // Only the feed's EOSE ends the loading state; profile metadata EOSE
        // does not.
        QVERIFY(backend.loading());
        relay.sendEose(relay.requestIdStartingWith(QStringLiteral("identity-")));
        QVERIFY(backend.loading());
        relay.sendEose(relay.requestIdStartingWith(QStringLiteral("feed-")));
        QTRY_VERIFY(!backend.loading());
        QSignalSpy publishSpy(&backend, &Backend::publishFinished);
        QVERIFY(backend.publishNote("hello nostr"));
        QVERIFY(backend.publishing());
        QTRY_COMPARE_WITH_TIMEOUT(publishSpy.count(), 1, 5000);
        QCOMPARE(publishSpy.first().at(0).toBool(), true);
        QVERIFY(!backend.publishing());
        QCOMPARE(backend.noteCount(), 1);
        QCOMPARE(backend.selectedNote().value("content").toString(), QString("hello nostr"));

        const QJsonObject published = relay.eventOfKind(1);
        QVERIFY(!published.isEmpty());
        QCOMPARE(published.value("content").toString(), QString("hello nostr"));
        bool ok = false;
        const Event event = Event::fromJson(published, &ok);
        QVERIFY(ok);
        QVERIFY(event.verifyId());
        QVERIFY(event.verifySignature());
        QCOMPARE(event.pubkey, backend.pubkey());

        // An author's profile and note arrive from the relay.
        const QByteArray alice = keyOf('\x21');
        relay.sendText(QString::fromUtf8(QJsonDocument(QJsonArray{"EVENT", "sub", profileEvent(alice, "Alice", 1000)})
                                             .toJson(QJsonDocument::Compact)));
        relay.sendText(QString::fromUtf8(QJsonDocument(QJsonArray{"EVENT", "sub", Event::createSigned(1, "note from alice", {}, alice, 1001).toJson()})
                                             .toJson(QJsonDocument::Compact)));
        QTRY_COMPARE(backend.noteCount(), 2);
        backend.selectIndex(1);
        QCOMPARE(backend.selectedNote().value("author").toString(), QString("Alice"));
        QCOMPARE(backend.selectedNote().value("content").toString(), QString("note from alice"));

        QSignalSpy followSpy(&backend, &Backend::followFinished);
        backend.toggleFollow();
        QTRY_COMPARE_WITH_TIMEOUT(followSpy.count(), 1, 5000);
        QCOMPARE(followSpy.first().at(0).toBool(), true);
        QVERIFY(backend.isFollowing(pubkeyOf(alice)));
        const QJsonObject contactList = relay.eventOfKind(3);
        QVERIFY(!contactList.isEmpty());
        const Event contacts = Event::fromJson(contactList, &ok);
        QVERIFY(ok);
        QVERIFY(contacts.verifySignature());
        bool followsAlice = false;
        for (const QStringList &tag : contacts.tags)
            followsAlice = followsAlice || (tag.size() >= 2 && tag.first() == "p" && tag.at(1) == pubkeyOf(alice));
        QVERIFY(followsAlice);

        backend.toggleFollow();
        QTRY_COMPARE_WITH_TIMEOUT(followSpy.count(), 2, 5000);
        QCOMPARE(followSpy.at(1).at(0).toBool(), true);
        QVERIFY(!backend.isFollowing(pubkeyOf(alice)));
        const Event unfollowed = Event::fromJson(relay.eventOfKind(3), &ok);
        QVERIFY(ok);
        for (const QStringList &tag : unfollowed.tags)
            QVERIFY(!(tag.size() >= 2 && tag.first() == "p" && tag.at(1) == pubkeyOf(alice)));
    }

    void uploadsToBlossomAndPublishesImeta() {
        using namespace nostr;
        FakeRelay relay;
        QVERIFY(relay.listen());
        FakeHttpServer files;
        QVERIFY(files.listen());
        const QByteArray payload = QByteArrayLiteral("hello upload");
        const QByteArray sha =
            QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex();
        const QByteArray response =
            QJsonDocument(QJsonObject{{QStringLiteral("url"), files.url("/upload")},
                                      {QStringLiteral("sha256"), QString::fromLatin1(sha)},
                                      {QStringLiteral("size"), payload.size()},
                                      {QStringLiteral("type"), QStringLiteral("text/plain")}})
                .toJson(QJsonDocument::Compact);
        files.addPage("/upload", response, "application/json");

        QTemporaryDir dir;
        writeRelayConfig(dir.path() + "/config", relay.url());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        backend.start();
        QVERIFY(backend.waitForConnected(5000));
        QVERIFY(backend.generateIdentity());

        const Entity secret = decodeBech32(backend.nsec());
        QVERIFY(secret.valid);
        const Event serverList = Event::createSigned(
            10063, QString(), {{QStringLiteral("server"), files.url("")}}, secret.data, 2000);
        QVERIFY(serverList.verifySignature());
        backend.ingestEvent(serverList.toJson());

        const QString path = dir.path() + "/upload.txt";
        QVERIFY(write(path, payload));
        QSignalSpy uploadSpy(&backend, &Backend::uploadFinished);
        QVERIFY(backend.uploadFile(QUrl::fromLocalFile(path).toString()));
        QVERIFY(backend.uploading());
        QTRY_COMPARE_WITH_TIMEOUT(uploadSpy.count(), 1, 5000);
        QVERIFY(!backend.uploading());
        QCOMPARE(uploadSpy.first().at(1).toString(), QString());
        const QVariantMap attachment = uploadSpy.first().at(0).toMap();
        const QString url = files.url("/upload");
        QCOMPARE(attachment.value(QStringLiteral("url")).toString(), url);
        QCOMPARE(attachment.value(QStringLiteral("sha256")).toString(), QString::fromLatin1(sha));
        QCOMPARE(attachment.value(QStringLiteral("mime")).toString(), QStringLiteral("text/plain"));
        QCOMPARE(attachment.value(QStringLiteral("size")).toLongLong(), payload.size());

        const QList<FakeHttpServer::Request> requests = files.details();
        QCOMPARE(requests.size(), 1);
        const FakeHttpServer::Request request = requests.first();
        QCOMPARE(request.method, QByteArray("PUT"));
        QCOMPARE(request.path, QStringLiteral("/upload"));
        QCOMPARE(request.body, payload);
        QCOMPARE(request.headers.value("x-sha-256"), sha);
        QVERIFY(request.headers.value("content-type").startsWith("text/plain"));
        const QByteArray authorization = request.headers.value("authorization");
        QVERIFY(authorization.startsWith("Nostr "));
        bool ok = false;
        const Event auth = Event::fromJson(
            QJsonDocument::fromJson(QByteArray::fromBase64(authorization.mid(6))).object(), &ok);
        QVERIFY(ok);
        QCOMPARE(auth.kind, 24242);
        QCOMPARE(auth.pubkey, backend.pubkey());
        QVERIFY(auth.verifyId());
        QVERIFY(auth.verifySignature());
        const QString expectedServer = QStringLiteral("127.0.0.1:%1").arg(
            QUrl(files.url("")).port());
        bool hasUpload = false, hasHash = false, hasServer = false, hasExpiration = false;
        for (const QStringList &tag : auth.tags) {
            hasUpload = hasUpload || (tag.size() >= 2 && tag.first() == "t" && tag.at(1) == "upload");
            hasHash = hasHash || (tag.size() >= 2 && tag.first() == "x"
                                  && tag.at(1) == QString::fromLatin1(sha));
            hasServer = hasServer
                        || (tag.size() >= 2 && tag.first() == "server" && tag.at(1) == expectedServer);
            hasExpiration = hasExpiration
                            || (tag.size() >= 2 && tag.first() == "expiration"
                                && tag.at(1).toLongLong() > auth.createdAt);
        }
        QVERIFY(hasUpload);
        QVERIFY(hasHash);
        QVERIFY(hasServer);
        QVERIFY(hasExpiration);

        QSignalSpy publishSpy(&backend, &Backend::publishFinished);
        QVERIFY(backend.publishNote(QStringLiteral("Look ") + url, {}, false, false,
                                    QVariantList{attachment}));
        QTRY_COMPARE_WITH_TIMEOUT(publishSpy.count(), 1, 5000);
        QCOMPARE(publishSpy.first().at(0).toBool(), true);
        const QJsonObject published = relay.eventOfKind(1);
        QVERIFY(!published.isEmpty());
        const Event event = Event::fromJson(published, &ok);
        QVERIFY(ok);
        QCOMPARE(event.content, QStringLiteral("Look ") + url);
        bool hasImeta = false;
        for (const QStringList &tag : event.tags) {
            if (tag.size() >= 2 && tag.first() == "imeta" && tag.at(1) == QStringLiteral("url ") + url) {
                hasImeta = true;
                QVERIFY(tag.contains(QStringLiteral("m text/plain")));
                QVERIFY(tag.contains(QStringLiteral("x ") + QString::fromLatin1(sha)));
                QVERIFY(tag.contains(QStringLiteral("size ") + QString::number(payload.size())));
            }
        }
        QVERIFY(hasImeta);
    }

    void publishRejectionIsShown() {
        FakeRelay relay;
        relay.autoOk = false;
        QVERIFY(relay.listen());
        QTemporaryDir dir;
        writeRelayConfig(dir.path() + "/config", relay.url());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        backend.start();
        QVERIFY(backend.waitForConnected(5000));
        QVERIFY(backend.generateIdentity());
        // The identity subscription (contact list and profile) and the feed
        // subscription must both stay open.
        QTRY_VERIFY(relay.sawRequestStartingWith(QStringLiteral("identity-")));
        QTRY_VERIFY(relay.sawRequestStartingWith(QStringLiteral("feed-")));
        // Only the feed's EOSE ends the loading state; profile metadata EOSE
        // does not.
        QVERIFY(backend.loading());
        relay.sendEose(relay.requestIdStartingWith(QStringLiteral("identity-")));
        QVERIFY(backend.loading());
        relay.sendEose(relay.requestIdStartingWith(QStringLiteral("feed-")));
        QTRY_VERIFY(!backend.loading());
        QSignalSpy publishSpy(&backend, &Backend::publishFinished);
        QVERIFY(backend.publishNote("will be refused"));
        QTRY_VERIFY(!relay.eventOfKind(1).isEmpty());
        const QString id = relay.eventOfKind(1).value("id").toString();
        relay.sendOk(id, false, "blocked: no thanks");
        QTRY_COMPARE_WITH_TIMEOUT(publishSpy.count(), 1, 5000);
        QCOMPARE(publishSpy.first().at(0).toBool(), false);
        QVERIFY(publishSpy.first().at(1).toString().contains("blocked"));
        QVERIFY(backend.error().contains("blocked"));
        QCOMPARE(backend.noteCount(), 0);
    }

    void cliCommandsNeedNoDisplay() {
        using namespace nostr;
        QTemporaryDir dir;
        const QString home = dir.path() + "/home";
        const QString config = dir.path() + "/config";
        const QString state = dir.path() + "/state";
        QVERIFY(QDir().mkpath(home));

        CliResult result = runCli({"--version"}, home, config, state);
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        QVERIFY(result.out.contains("qtnostr 0.1.0"));

        result = runCli({"--help"}, home, config, state);
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        QVERIFY(result.out.contains("identity show"));
        QVERIFY(result.out.contains("post <text>"));

        result = runCli({"identity", "show", "--json"}, home, config, state);
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        QJsonObject identity = QJsonDocument::fromJson(result.out.toUtf8()).object();
        QCOMPARE(identity.value("hasIdentity").toBool(), false);
        QVERIFY(!identity.contains("nsec"));

        result = runCli({"post", "hello", "--json"}, home, config, state);
        QCOMPARE(result.exitCode, 1);
        QVERIFY(result.err.contains("identity"));

        result = runCli({"identity", "generate", "--json"}, home, config, state);
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        identity = QJsonDocument::fromJson(result.out.toUtf8()).object();
        QCOMPARE(identity.value("hasIdentity").toBool(), true);
        QVERIFY(nostr::isValidHex(identity.value("pubkey").toString(), 32));
        QVERIFY(identity.value("npub").toString().startsWith("npub1"));
        QVERIFY(!identity.contains("nsec"));
        const QString firstPubkey = identity.value("pubkey").toString();

        result = runCli({"identity", "generate", "--json"}, home, config, state);
        QCOMPARE(result.exitCode, 1);
        QVERIFY(result.err.contains("--force"));

        result = runCli({"identity", "generate", "--force", "--json", "--secret"}, home, config, state);
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        identity = QJsonDocument::fromJson(result.out.toUtf8()).object();
        QVERIFY(identity.value("pubkey").toString() != firstPubkey);
        QVERIFY(identity.value("nsec").toString().startsWith("nsec1"));

        const QString aliceNpub = nostr::encodeNpub(nostr::hexToBytes(pubkeyOf(keyOf('\x21'))));
        result = runCli({"identity", "import", aliceNpub, "--force", "--json", "--secret"}, home, config, state);
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        identity = QJsonDocument::fromJson(result.out.toUtf8()).object();
        QCOMPARE(identity.value("readOnly").toBool(), true);
        QCOMPARE(identity.value("canPublish").toBool(), false);
        QVERIFY(!identity.contains("nsec"));

        result = runCli({"relays", "list", "--json"}, home, config, state);
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        QStringList urls = relayUrls(QJsonDocument::fromJson(result.out.toUtf8()).array());
        QVERIFY(urls.size() >= 3);

        result = runCli({"relays", "add", "relay.example.com", "--json"}, home, config, state);
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        QVERIFY(relayUrls(QJsonDocument::fromJson(result.out.toUtf8()).object().value("relays").toArray())
                    .contains("wss://relay.example.com"));

        result = runCli({"relays", "remove", "wss://relay.example.com", "--json"}, home, config, state);
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        QVERIFY(!relayUrls(QJsonDocument::fromJson(result.out.toUtf8()).object().value("relays").toArray())
                     .contains("wss://relay.example.com"));

        result = runCli({"relays", "remove", "wss://relay.example.com", "--json"}, home, config, state);
        QCOMPARE(result.exitCode, 1);
        QVERIFY(result.err.contains("not in the list"));

        result = runCli({"identity", "logout"}, home, config, state);
        QCOMPARE(result.exitCode, 1);
        QVERIFY(result.err.contains("--force"));
        result = runCli({"identity", "logout", "--force", "--json"}, home, config, state);
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        QCOMPARE(QJsonDocument::fromJson(result.out.toUtf8()).object().value("hasIdentity").toBool(), false);

        result = runCli({"skill", "install", "--json"}, home, config, state);
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));
        const QString installed = QJsonDocument::fromJson(result.out.toUtf8()).object().value("installed").toString();
        QCOMPARE(installed, home + "/.agents/skills/qtnostr/SKILL.md");
        QFile skill(installed);
        QVERIFY(skill.open(QIODevice::ReadOnly));
        QVERIFY(skill.readAll().contains("qtnostr post"));

        result = runCli({"nonsense"}, home, config, state);
        QCOMPARE(result.exitCode, 1);
        QVERIFY(result.err.contains("Unknown command"));
    }

    void cliPublishesThroughARelay() {
        using namespace nostr;
        FakeRelay relay;
        QVERIFY(relay.listen());
        QTemporaryDir dir;
        const QString home = dir.path() + "/home";
        const QString config = dir.path() + "/config";
        const QString state = dir.path() + "/state";
        QVERIFY(QDir().mkpath(home));
        writeRelayConfig(config, relay.url());
        CliResult result = runCli({"identity", "generate", "--json"}, home, config, state);
        QVERIFY2(result.exitCode == 0, qPrintable(result.err));

        QProcess process;
        process.setProcessEnvironment(cliEnvironment(home, config, state));
        process.start(QCoreApplication::applicationDirPath() + "/qtnostr", {"post", "from the cli", "--json"});
        QVERIFY(process.waitForStarted(5000));
        QTRY_COMPARE_WITH_TIMEOUT(process.state(), QProcess::NotRunning, 12000);
        const QString err = QString::fromUtf8(process.readAllStandardError());
        QVERIFY2(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0, qPrintable(err));
        const QJsonObject posted = QJsonDocument::fromJson(process.readAllStandardOutput()).object();
        QCOMPARE(posted.value("ok").toBool(), true);
        QVERIFY(posted.value("note").toString().startsWith("note1"));
        const QJsonObject published = relay.eventOfKind(1);
        QVERIFY(!published.isEmpty());
        QCOMPARE(published.value("content").toString(), QString("from the cli"));
        QCOMPARE(published.value("id").toString(), posted.value("id").toString());
        bool ok = false;
        const Event event = Event::fromJson(published, &ok);
        QVERIFY(ok);
        QVERIFY(event.verifyId());
        QVERIFY(event.verifySignature());
    }

    void windowRendersSafeLinksMediaAndEncryptedNotes() {
        using namespace nostr;
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("config"));
        QVERIFY(write(dir.path() + "/config/config.json", R"({"relays":[]})"));
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        const QByteArray me = keyOf('\x10'), alice = keyOf('\x21');
        QVERIFY(backend.importIdentity(encodeNsec(me)));
        backend.ingestEvent(profileEvent(alice, "Alice", 1000));
        const Event mediaNote = Event::createSigned(
            1,
            QStringLiteral("Look <b>script</b> https://example.com/page\n"
                           "http://127.0.0.1:9/cat.png\nhttp://127.0.0.1:9/clip.mp4"),
            {}, alice, 2000);
        backend.ingestEvent(mediaNote.toJson());

        QString cipher;
        QVERIFY(nip04Encrypt(QStringLiteral("Meet at noon"), alice, hexToBytes(pubkeyOf(me)), &cipher));
        const Event dm = Event::createSigned(
            4, cipher, {{QStringLiteral("p"), pubkeyOf(me)}}, alice, 3000);
        backend.ingestEvent(dm.toJson());
        QCOMPARE(backend.noteCount(), 2);
        backend.selectIndex(0);
        QCOMPARE(backend.selectedNote().value(QStringLiteral("content")).toString(),
                 QStringLiteral("Meet at noon"));

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("demo", false);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto *body = item(window->contentItem(), "noteBody");
        auto *bodyText = item(window->contentItem(), "noteBodyText");
        QVERIFY(body);
        QVERIFY(bodyText);
        QTRY_COMPARE(bodyText->property("text").toString(), QStringLiteral("Meet at noon"));
        QCOMPARE(window->property("selected").toMap().value(QStringLiteral("encrypted")).toBool(), true);

        backend.selectIndex(1);
        QTRY_VERIFY(bodyText->property("text").toString().contains(
            QStringLiteral("<a href=\"https://example.com/page\">")));
        const QString rich = bodyText->property("text").toString();
        QVERIFY(!rich.contains(QStringLiteral("<b>script</b>")));
        QVERIFY(rich.contains(QStringLiteral("&lt;b&gt;script&lt;/b&gt;")));
        QVERIFY(rich.contains(QStringLiteral("<a href=\"http://127.0.0.1:9/cat.png\">")));

        // Video players stay inactive until a preview is played.
        auto *videoLoader = item(window->contentItem(), "videoLoader");
        auto *playVideo = item(window->contentItem(), "playVideoButton");
        QVERIFY(videoLoader);
        QVERIFY(playVideo);
        QVERIFY(!videoLoader->property("active").toBool());
        QMetaObject::invokeMethod(playVideo, "clicked");
        QTRY_VERIFY(videoLoader->property("active").toBool());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void windowRendersNostrReferenceCard() {
        using namespace nostr;
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("config"));
        QVERIFY(write(dir.path() + "/config/config.json", R"({"relays":[]})"));
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        const QByteArray alice = keyOf('\x21'), bob = keyOf('\x32');
        backend.ingestEvent(profileEvent(alice, "Alice", 1000));
        backend.ingestEvent(profileEvent(bob, "Bob", 1100));
        const Event bobNote = Event::createSigned(1, QStringLiteral("Cards render fetched notes."), {}, bob, 2000);
        const QString nevent = QStringLiteral("nostr:")
                               + encodeNevent(hexToBytes(bobNote.id), {}, hexToBytes(pubkeyOf(bob)));
        const Event aliceNote = Event::createSigned(
            1, QStringLiteral("Look at %1").arg(nevent), {}, alice, 2100);
        backend.ingestEvent(bobNote.toJson());
        backend.ingestEvent(aliceNote.toJson());
        backend.selectIndex(0);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("demo", false);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto *bodyText = item(window->contentItem(), "noteBodyText");
        auto *card = item(window->contentItem(), "referenceCard");
        QVERIFY(bodyText);
        QVERIFY(card);
        QTRY_VERIFY(bodyText->property("text").toString().contains(
            QStringLiteral("<a href=\"") + nevent + QStringLiteral("\">")));
        const QString rich = bodyText->property("text").toString();
        QVERIFY(rich.contains(QStringLiteral("\u2197 Bob</a>")));
        QVERIFY(!rich.contains(QStringLiteral(">nostr:")));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }


    void windowShowsProfileMetadataCosmetics() {
        using namespace nostr;
        FakeHttpServer server;
        QVERIFY(server.listen());
        const QByteArray avatarPng = QByteArray::fromBase64(
            "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=");
        server.addPage(QStringLiteral("/avatar.png"), avatarPng, QByteArrayLiteral("image/png"));
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("config"));
        QVERIFY(write(dir.path() + "/config/config.json", R"({"relays":[]})"));
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        const QByteArray alice = keyOf('\x21');
        const QString picture = server.url(QStringLiteral("/avatar.png"));
        backend.ingestEvent(profileEvent(alice, "Alice", 1500, {
            {QStringLiteral("nip05"), QStringLiteral("alice@example.test")},
            {QStringLiteral("about"), QStringLiteral("Alice profile bio")},
            {QStringLiteral("picture"), picture},
            {QStringLiteral("website"), QStringLiteral("https://alice.example")}
        }));
        backend.ingestEvent(Event::createSigned(1, QStringLiteral("hello metadata"), {}, alice, 2000).toJson());
        const QByteArray bob = keyOf('\x32');
        backend.ingestEvent(profileEvent(bob, "Bob", 1200, {
            {QStringLiteral("nip05"), QStringLiteral("_@bob.example")}
        }));
        backend.ingestEvent(Event::createSigned(1, QStringLiteral("older note"), {}, bob, 1500).toJson());
        QCOMPARE(backend.noteCount(), 2);
        backend.selectIndex(0);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("demo", false);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto *detailNip05 = item(window->contentItem(), "detailNip05");
        QVERIFY(detailNip05);
        QTRY_COMPARE(detailNip05->property("text").toString(), QStringLiteral("alice@example.test"));
        QTRY_VERIFY(detailNip05->isVisible());
        auto *badge = item(window->contentItem(), "detailNip05Badge");
        QVERIFY(badge);
        QTRY_VERIFY(badge->isVisible());
        auto *detailAvatar = item(window->contentItem(), "detailAvatar");
        QVERIFY(detailAvatar);
        QCOMPARE(detailAvatar->property("source").toString(), picture);
        QTRY_VERIFY(detailAvatar->property("imageLoaded").toBool());
        auto *feedAvatar = item(window->contentItem(), "feedAvatar");
        QVERIFY(feedAvatar);
        QCOMPARE(feedAvatar->property("source").toString(), picture);
        auto *feedHandle = item(window->contentItem(), "feedHandle");
        QVERIFY(feedHandle);
        QCOMPARE(feedHandle->property("text").toString(), QStringLiteral("alice@example.test"));

        // P opens the author's profile with the full user metadata.
        auto *profileDialog = window->findChild<QObject *>("profileDialog");
        QVERIFY(profileDialog);
        QTest::keyClick(window, 'P');
        QTRY_VERIFY(profileDialog->property("opened").toBool());
        auto *profileName = item(window->contentItem(), "profileName");
        QVERIFY(profileName);
        QTRY_COMPARE(profileName->property("text").toString(), QStringLiteral("Alice"));
        auto *profileNip05 = item(window->contentItem(), "profileNip05");
        QVERIFY(profileNip05);
        QCOMPARE(profileNip05->property("text").toString(), QStringLiteral("alice@example.test"));
        auto *profileAbout = item(window->contentItem(), "profileAbout");
        QVERIFY(profileAbout);
        QCOMPARE(profileAbout->property("text").toString(), QStringLiteral("Alice profile bio"));
        auto *profileWebsite = item(window->contentItem(), "profileWebsite");
        QVERIFY(profileWebsite);
        QCOMPARE(profileWebsite->property("text").toString(), QStringLiteral("https://alice.example"));
        auto *profileJoined = item(window->contentItem(), "profileJoined");
        QVERIFY(profileJoined);
        QTRY_VERIFY(profileJoined->isVisible());
        QVERIFY(!profileJoined->property("text").toString().isEmpty());
        auto *profileAvatar = item(window->contentItem(), "profileAvatar");
        QVERIFY(profileAvatar);
        QTRY_VERIFY(profileAvatar->property("imageLoaded").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!profileDialog->property("opened").toBool());

        // A root-only NIP-05 name shows the domain, and a missing picture falls back to the initial.
        QTest::keyClick(window, Qt::Key_Down);
        QCOMPARE(backend.selectedIndex(), 1);
        QTRY_COMPARE(detailNip05->property("text").toString(), QStringLiteral("bob.example"));
        QTRY_COMPARE(detailAvatar->property("initial").toString(), QStringLiteral("B"));
        QVERIFY(detailAvatar->property("source").toString().isEmpty());
        QVERIFY(!detailAvatar->property("imageLoaded").toBool());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void windowExposesNewNipActionsAndMetadata() {
        using namespace nostr;
        FakeRelay relay;
        QVERIFY(relay.listen());
        QTemporaryDir dir;
        writeRelayConfig(dir.path() + "/config", relay.url());
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        backend.start();
        QVERIFY(backend.waitForConnected(5000));
        QTRY_VERIFY(relay.sawRequest());
        const QByteArray me = keyOf('\x10');
        const QByteArray alice = keyOf('\x21');
        const QByteArray bob = keyOf('\x32');
        const QString alicePubkey = pubkeyOf(alice);
        const QString bobPubkey = pubkeyOf(bob);
        QVERIFY(backend.importIdentity(encodeNsec(me)));
        QTRY_VERIFY(relay.sawRequestStartingWith(QStringLiteral("identity-")));

        const Event aliceNote = Event::createSigned(1, "hello actions", {}, alice, 3000);
        const Event highlightNote = Event::createSigned(
            9802, "quoted line",
            {{"e", aliceNote.id}, {"p", alicePubkey}, {"context", "the paragraph"}}, bob, 3100);
        const Event bridgedNote = Event::createSigned(
            1, "from elsewhere", {{"proxy", "https://example.com/status/1", "activitypub"}}, alice, 3200);
        const Event fileNote = Event::createSigned(
            1063, "",
            {{"url", "https://example.com/file.txt"}, {"m", "text/plain"}, {"summary", "A file"}},
            alice, 3300);
        backend.ingestEvent(aliceNote.toJson());
        backend.ingestEvent(highlightNote.toJson());
        backend.ingestEvent(bridgedNote.toJson());
        backend.ingestEvent(fileNote.toJson());
        backend.ingestEvent(profileEvent(alice, "Alice", 1000));
        backend.ingestEvent(Event::createSigned(
            30315, "Out today", {{"d", "general"}, {"r", "https://example.com/status"}}, alice, 1200).toJson());
        const QString badgeAddress = QStringLiteral("30009:") + bobPubkey + QStringLiteral(":helper");
        const Event badgeDef = Event::createSigned(
            30009, "", {{"d", "helper"}, {"name", "Helper"}}, bob, 1300);
        const Event badgeAward = Event::createSigned(
            8, "", {{"a", badgeAddress}, {"p", alicePubkey}}, bob, 1400);
        const Event badgeList = Event::createSigned(
            10008, "", {{"a", badgeAddress}, {"e", badgeAward.id}}, alice, 1500);
        backend.ingestEvent(badgeDef.toJson());
        backend.ingestEvent(badgeAward.toJson());
        backend.ingestEvent(badgeList.toJson());
        QTRY_COMPARE(backend.noteCount(), 4);

        auto selectId = [&backend](const QString &id) {
            const QVariantList notes = backend.notes();
            for (int i = 0; i < notes.size(); ++i) {
                if (notes.at(i).toMap().value("id").toString() == id) {
                    backend.selectIndex(i);
                    return true;
                }
            }
            return false;
        };
        QVERIFY(selectId(aliceNote.id));

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("demo", false);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto *bookmarkButton = item(window->contentItem(), "bookmarkButton");
        auto *commentButton = item(window->contentItem(), "commentButton");
        auto *highlightButton = item(window->contentItem(), "highlightButton");
        auto *muteButton = item(window->contentItem(), "muteButton");
        auto *reportButton = item(window->contentItem(), "reportButton");
        QVERIFY(bookmarkButton);
        QVERIFY(commentButton);
        QVERIFY(highlightButton);
        QVERIFY(muteButton);
        QVERIFY(reportButton);
        QTRY_VERIFY(bookmarkButton->isVisible());
        QTRY_VERIFY(commentButton->isVisible());
        QTRY_VERIFY(highlightButton->isVisible());
        QTRY_VERIFY(muteButton->isVisible());
        QTRY_VERIFY(reportButton->isVisible());

        // NIP-56 report dialog sends the selected reason and comment.
        QVERIFY(QMetaObject::invokeMethod(reportButton, "clicked"));
        auto *reportDialog = window->findChild<QObject *>("reportDialog");
        QVERIFY(reportDialog);
        QTRY_VERIFY(reportDialog->property("opened").toBool());
        auto *reasonButton = item(window->contentItem(), "reportReason_spam");
        QVERIFY(reasonButton);
        QVERIFY(QMetaObject::invokeMethod(reasonButton, "clicked"));
        QTRY_COMPARE(reportDialog->property("reason").toString(), QStringLiteral("spam"));
        auto *reportField = item(window->contentItem(), "reportCommentField");
        QVERIFY(reportField);
        reportField->setProperty("text", QStringLiteral("unsolicited"));
        auto *sendReportButton = item(window->contentItem(), "sendReportButton");
        QVERIFY(sendReportButton);
        QVERIFY(QMetaObject::invokeMethod(sendReportButton, "clicked"));
        QTRY_VERIFY(!reportDialog->property("opened").toBool());
        QTRY_VERIFY(!relay.eventOfKind(1984).isEmpty());
        const auto reportEvent = Event::fromJson(relay.eventOfKind(1984));
        QCOMPARE(reportEvent.content, QStringLiteral("unsolicited"));
        QTest::qWait(50);

        // NIP-22 comment opens the composer with a protected toggle.
        QVERIFY(QMetaObject::invokeMethod(commentButton, "clicked"));
        auto *composeDialog = window->findChild<QObject *>("composeDialog");
        QVERIFY(composeDialog);
        QTRY_VERIFY(composeDialog->property("opened").toBool());
        QTRY_VERIFY(composeDialog->property("isComment").toBool());
        QCOMPARE(backend.commentTarget().value("id").toString(), aliceNote.id);
        auto *protectedButton = item(window->contentItem(), "protectedButton");
        QVERIFY(protectedButton);
        QTRY_VERIFY(protectedButton->isVisible());
        QVERIFY(QMetaObject::invokeMethod(protectedButton, "clicked"));
        QTRY_VERIFY(composeDialog->property("protectedEvent").toBool());
        QVERIFY(protectedButton->property("highlighted").toBool());
        auto *cancelComposeButton = item(window->contentItem(), "cancelComposeButton");
        QVERIFY(cancelComposeButton);
        QVERIFY(QMetaObject::invokeMethod(cancelComposeButton, "clicked"));
        QTRY_VERIFY(!composeDialog->property("opened").toBool());
        QTRY_VERIFY(backend.commentTarget().isEmpty());

        // NIP-84 highlight and NIP-51 bookmark action buttons publish.
        QVERIFY(QMetaObject::invokeMethod(highlightButton, "clicked"));
        QTRY_VERIFY(!relay.eventOfKind(9802).isEmpty());
        QTest::qWait(50);
        QVERIFY(QMetaObject::invokeMethod(bookmarkButton, "clicked"));
        QTRY_VERIFY(!relay.eventOfKind(10003).isEmpty());
        QTRY_COMPARE(bookmarkButton->property("text").toString(), QStringLiteral("Bookmarked"));
        QTest::qWait(50);

        // The profile dialog shows NIP-38 status and NIP-58 badges.
        auto *profileDialog = window->findChild<QObject *>("profileDialog");
        QVERIFY(profileDialog);
        QTest::keyClick(window, 'P');
        QTRY_VERIFY(profileDialog->property("opened").toBool());
        auto *profileStatus = item(window->contentItem(), "profileStatus");
        QVERIFY(profileStatus);
        QTRY_VERIFY(profileStatus->isVisible());
        QCOMPARE(profileStatus->property("text").toString(), QStringLiteral("Status: Out today"));
        auto *profileBadges = item(window->contentItem(), "profileBadges");
        QVERIFY(profileBadges);
        QTRY_VERIFY(profileBadges->isVisible());
        auto *badgeName = item(window->contentItem(), "badgeName");
        QVERIFY(badgeName);
        QCOMPARE(badgeName->property("text").toString(), QStringLiteral("Helper"));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!profileDialog->property("opened").toBool());

        // NoteBody renders highlight source, bridge, and file cards.
        QVERIFY(selectId(highlightNote.id));
        auto *highlightCard = item(window->contentItem(), "highlightSourceCard");
        QVERIFY(highlightCard);
        QTRY_VERIFY(highlightCard->isVisible());
        QVERIFY(selectId(bridgedNote.id));
        auto *bridgedFrom = item(window->contentItem(), "bridgedFrom");
        QVERIFY(bridgedFrom);
        QTRY_VERIFY(bridgedFrom->isVisible());
        QCOMPARE(bridgedFrom->property("text").toString(), QStringLiteral("Bridged from activitypub"));
        QVERIFY(selectId(fileNote.id));
        auto *fileCard = item(window->contentItem(), "fileCard");
        QVERIFY(fileCard);
        QTRY_VERIFY(fileCard->isVisible());

        // NIP-51 mute action publishes and hides the author's notes.
        QVERIFY(selectId(aliceNote.id));
        auto *muteButtonAgain = item(window->contentItem(), "muteButton");
        QVERIFY(muteButtonAgain);
        QTRY_VERIFY(muteButtonAgain->isVisible());
        QVERIFY(QMetaObject::invokeMethod(muteButtonAgain, "clicked"));
        QTRY_VERIFY(!relay.eventOfKind(10000).isEmpty());
        QTRY_VERIFY(backend.isMuted(alicePubkey));
        QTRY_COMPARE(backend.noteCount(), 2);
        bool foundBobHighlight = false;
        for (const QVariant &value : backend.notes()) {
            const QVariantMap note = value.toMap();
            QVERIFY(note.value("pubkey").toString() != alicePubkey);
            foundBobHighlight = foundBobHighlight || note.value("id").toString() == highlightNote.id;
        }
        QVERIFY(foundBobHighlight);

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void windowRendersAndOpensHashtags() {
        using namespace nostr;
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("config"));
        QVERIFY(write(dir.path() + "/config/config.json", R"({"relays":[]})"));
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        const QByteArray alice = keyOf('\x21'), bob = keyOf('\x32');
        const Event aliceNote = Event::createSigned(1, QStringLiteral("Hello #Nostr"), {}, alice, 2000);
        const Event bobNote = Event::createSigned(1, QStringLiteral("Other #rust"), {}, bob, 1000);
        const Event aliceNote2 = Event::createSigned(1, QStringLiteral("Again #NOSTR"), {}, alice, 1500);
        backend.ingestEvent(aliceNote.toJson());
        backend.ingestEvent(aliceNote2.toJson());
        backend.ingestEvent(bobNote.toJson());
        backend.selectIndex(0);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("demo", false);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto *bodyText = item(window->contentItem(), "noteBodyText");
        QVERIFY(bodyText);
        QTRY_VERIFY(bodyText->property("text").toString().contains(
            QStringLiteral("<a href=\"hashtag:nostr\">#Nostr</a>")));
        QVERIFY(QMetaObject::invokeMethod(bodyText, "linkActivated",
                                          Q_ARG(QString, QStringLiteral("hashtag:nostr"))));
        QTRY_COMPARE(backend.hashtagFilter(), QStringLiteral("nostr"));
        QTRY_COMPARE(backend.noteCount(), 2);
        QVERIFY(QMetaObject::invokeMethod(bodyText, "linkActivated",
                                          Q_ARG(QString, QStringLiteral("hashtag:rust"))));
        QTRY_COMPARE(backend.hashtagFilter(), QStringLiteral("rust"));
        QTRY_COMPARE(backend.noteCount(), 1);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }


    void windowShowsUserTimelineAndReplies() {
        using namespace nostr;
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("config"));
        QVERIFY(write(dir.path() + "/config/config.json", R"({"relays":[]})"));
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        const QByteArray me = keyOf('\x10'), alice = keyOf('\x21'), bob = keyOf('\x32');
        QVERIFY(backend.importIdentity(encodeNsec(me)));
        backend.ingestEvent(profileEvent(alice, "Alice", 1000));
        const Event aliceNote = Event::createSigned(1, QStringLiteral("Alice note one"), {}, alice, 4000);
        const Event bobNote = Event::createSigned(1, QStringLiteral("Bob note"), {}, bob, 3000);
        const Event aliceNote2 = Event::createSigned(1, QStringLiteral("Alice note two"), {}, alice, 2000);
        backend.ingestEvent(aliceNote.toJson());
        backend.ingestEvent(bobNote.toJson());
        backend.ingestEvent(aliceNote2.toJson());
        QCOMPARE(backend.noteCount(), 3);
        backend.selectIndex(0);
        QCOMPARE(backend.selectedNote().value(QStringLiteral("id")).toString(), aliceNote.id);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("demo", false);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto *timelineButton = item(window->contentItem(), "userTimelineButton");
        QVERIFY(timelineButton);
        QTRY_VERIFY(timelineButton->isVisible());
        QVERIFY(QMetaObject::invokeMethod(timelineButton, "clicked"));
        QTRY_COMPARE(backend.timelinePubkey(), pubkeyOf(alice));
        QTRY_COMPARE(backend.timelineAuthor(), QStringLiteral("Alice"));
        QTRY_COMPARE(backend.noteCount(), 2);
        for (const QVariant &value : backend.notes())
            QCOMPARE(value.toMap().value(QStringLiteral("pubkey")).toString(), pubkeyOf(alice));

        auto *replyButton = item(window->contentItem(), "replyButton");
        QVERIFY(replyButton);
        QTRY_VERIFY(replyButton->isVisible());
        QVERIFY(QMetaObject::invokeMethod(replyButton, "clicked"));
        auto *composeDialog = window->findChild<QObject *>("composeDialog");
        QVERIFY(composeDialog);
        QTRY_VERIFY(composeDialog->property("opened").toBool());
        QTRY_COMPARE(backend.replyTarget().value(QStringLiteral("id")).toString(), aliceNote.id);
        QCOMPARE(backend.replyTarget().value(QStringLiteral("author")).toString(), QStringLiteral("Alice"));

        auto *cancelButton = item(window->contentItem(), "cancelComposeButton");
        QVERIFY(cancelButton);
        QVERIFY(QMetaObject::invokeMethod(cancelButton, "clicked"));
        QTRY_VERIFY(!composeDialog->property("opened").toBool());
        QTRY_VERIFY(backend.replyTarget().isEmpty());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }


    void windowResizesComposeBox() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("config"));
        QVERIFY(write(dir.path() + "/config/config.json", R"({"relays":[]})"));
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        QVERIFY(backend.generateIdentity());

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("demo", false);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QTest::keyClick(window, Qt::Key_N);
        auto *composeDialog = window->findChild<QObject *>("composeDialog");
        QVERIFY(composeDialog);
        QTRY_VERIFY(composeDialog->property("opened").toBool());
        auto *composeField = item(window->contentItem(), "composeField");
        auto *grip = item(window->contentItem(), "composeResizeGrip");
        QVERIFY(composeField);
        QVERIFY(grip);
        QTRY_VERIFY(composeField->width() > 0 && composeField->height() > 0);
        const qreal startWidth = composeField->width();
        const qreal startHeight = composeField->height();
        QCOMPARE(qRound(startWidth), qRound(composeDialog->property("editorWidth").toReal()));
        QCOMPARE(qRound(startHeight), qRound(composeDialog->property("editorHeight").toReal()));

        const auto gripPoint = [&](const QPointF &offset) {
            return grip->mapToItem(window->contentItem(),
                                   QPointF(grip->width() / 2, grip->height() / 2) + offset).toPoint();
        };
        const QPoint start = gripPoint(QPointF(0, 0));
        const QPoint grown = start + QPoint(120, 140);
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(window, grown, 20);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, grown);

        QTRY_VERIFY(composeField->width() > startWidth + 100);
        QTRY_VERIFY(composeField->height() > startHeight + 120);
        QVERIFY(composeDialog->property("editorWidth").toReal() < window->width());
        QVERIFY(composeDialog->property("editorHeight").toReal() < window->height());

        const QPoint shrinkStart = gripPoint(QPointF(0, 0));
        const QPoint shrunk = shrinkStart - QPoint(900, 900);
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, shrinkStart);
        QTest::mouseMove(window, shrunk, 20);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, shrunk);
        QTRY_COMPARE(qRound(composeField->height()),
                     qRound(composeDialog->property("minimumEditorHeight").toReal()));
        QTRY_COMPARE(qRound(composeField->width()),
                     qRound(composeDialog->property("minimumEditorWidth").toReal()));

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void windowRendersOpenGraphLinkPreview() {
        using namespace nostr;
        FakeHttpServer server;
        QVERIFY(server.listen());
        const QByteArray png = QByteArray::fromBase64(
            "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=");
        server.addPage("/og.png", png, "image/png");
        server.addPage("/article",
                       "<html><head>"
                       "<meta property=\"og:site_name\" content=\"Noscat\">"
                       "<meta property=\"og:title\" content=\"Noscat: like netcat\">"
                       "<meta property=\"og:description\" content=\"Devices in one private mesh.\">"
                       "<meta property=\"og:image\" content=\"/og.png\">"
                       "</head></html>");

        QTemporaryDir dir;
        QVERIFY(QDir().mkpath(dir.path() + "/config"));
        QVERIFY(write(dir.path() + "/config/config.json", R"({"relays":[]})"));
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        backend.start();
        const Event note = Event::createSigned(
            1, QStringLiteral("Read %1").arg(server.url("/article")), {}, keyOf('\x21'), 1000);
        backend.ingestEvent(note.toJson());

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("demo", false);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));

        QTRY_VERIFY(item(window->contentItem(), "linkPreviewCard") != nullptr);
        auto *card = item(window->contentItem(), "linkPreviewCard");
        QVERIFY(card);
        QCOMPARE(card->property("preview").toMap().value(QStringLiteral("title")).toString(),
                 QStringLiteral("Noscat: like netcat"));
        auto *title = item(window->contentItem(), "linkPreviewTitle");
        auto *description = item(window->contentItem(), "linkPreviewDescription");
        auto *image = item(window->contentItem(), "linkPreviewImage");
        QVERIFY(title);
        QVERIFY(description);
        QVERIFY(image);
        QTRY_COMPARE(title->property("text").toString(), QStringLiteral("Noscat: like netcat"));
        QCOMPARE(description->property("text").toString(), QStringLiteral("Devices in one private mesh."));
        QTRY_COMPARE_WITH_TIMEOUT(image->property("status").toInt(), 1, 5000);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }

    void windowUsesDerivedPaletteAndThemeTextScale() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        // Only the three base colors: surfaces and secondary text must still
        // come from the target's derived monochrome palette.
        QVERIFY(write(dir.path() + "/theme/colors.toml",
                      "mode = \"dark\"\nbackground = \"#15181e\"\nforeground = \"#e3e7ee\"\naccent = \"#8cb4fa\"\n"));
        QVERIFY(write(dir.path() + "/theme/shell.toml", "[font]\nbase-size = 20\n"));
        Theme theme(dir.path());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        QVERIFY(backend.generateIdentity());

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("demo", false);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));

        QCOMPARE(window->property("bg").value<QColor>().name(), QString("#15181e"));
        QCOMPARE(window->property("panel").value<QColor>().name(), QString("#1e2127"));
        QCOMPARE(window->property("line").value<QColor>().name(), QString("#32353b"));
        QVERIFY(qAbs(window->property("layoutScale").toReal() - 20.0 / 12.0) < 0.001);

        auto *status = item(window->contentItem(), "statusText");
        QVERIFY(status);
        QCOMPARE(status->property("font").value<QFont>().pixelSize(), 20);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join("\n")));
    }

    void windowScrollsFocusedFieldsAndErrorsIntoView() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml",
                      "mode = \"dark\"\nbackground = \"#15181e\"\nforeground = \"#e3e7ee\"\naccent = \"#8cb4fa\"\n"));
        // Large enough that dialogs overflow the minimum window.
        QVERIFY(write(dir.path() + "/theme/shell.toml", "[font]\nbase-size = 28\n"));
        Theme theme(dir.path());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        QVERIFY(backend.generateIdentity());

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("demo", false);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->resize(760, 540);
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        QTRY_COMPARE(window->height(), 540);
        QTRY_COMPARE(window->width(), 760);

        QTest::keyClick(window, Qt::Key_I);
        auto *identityDialog = window->findChild<QObject *>("identityDialog");
        QVERIFY(identityDialog);
        QTRY_VERIFY(identityDialog->property("opened").toBool());
        auto *importField = item(window->contentItem(), "importField");
        QVERIFY(importField);
        QTRY_VERIFY(fullyVisibleInFlickable(importField));

        backend.importIdentity(QStringLiteral("not a key"));
        auto *identityError = item(window->contentItem(), "identityError");
        QVERIFY(identityError);
        QTRY_VERIFY(identityError->isVisible());
        auto *flick = flickableAncestor(identityError);
        QVERIFY(flick);
        auto *content = flick->property("contentItem").value<QQuickItem *>();
        QVERIFY(content);
        const qreal importY = importField->mapToItem(content, QPointF(0, 0)).y();
        // Wait for the label to be laid out below the field, then check that it
        // is scrolled fully into the viewport rather than clipped below it.
        QTRY_VERIFY(identityError->mapToItem(content, QPointF(0, 0)).y() > importY);
        QTRY_VERIFY(fullyVisibleInFlickable(identityError));
        QVERIFY(window->property("feedWidth").toReal() <= 760 * 0.45 + 1);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!identityDialog->property("visible").toBool());

        // The shortcuts popup has no focusable controls, so it must take focus
        // itself and scroll from the keyboard when its rows overflow.
        QTest::keyClick(window, '?');
        auto *help = window->findChild<QObject *>("help");
        QVERIFY(help);
        QTRY_VERIFY(help->property("opened").toBool());
        auto *helpFlick = item(window->contentItem(), "helpFlick");
        QVERIFY(helpFlick);
        QTRY_VERIFY(helpFlick->property("contentHeight").toReal() > helpFlick->height());
        QCOMPARE(helpFlick->property("contentY").toReal(), 0.0);
        QTest::keyClick(window, Qt::Key_PageDown);
        QTRY_VERIFY(helpFlick->property("contentY").toReal() > 0);
        QTest::keyClick(window, Qt::Key_End);
        QTRY_VERIFY(helpFlick->property("contentY").toReal() + helpFlick->height()
                    >= helpFlick->property("contentHeight").toReal() - 0.5);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        // A compose editor taller than the viewport must keep its top and
        // caret visible when it takes focus, not scroll to its bottom.
        QTest::keyClick(window, Qt::Key_N);
        auto *composeDialog = window->findChild<QObject *>("composeDialog");
        QVERIFY(composeDialog);
        QTRY_VERIFY(composeDialog->property("opened").toBool());
        auto *composeField = item(window->contentItem(), "composeField");
        QVERIFY(composeField);
        auto *composeFlick = flickableAncestor(composeField);
        QVERIFY(composeFlick);
        auto *composeContent = composeFlick->property("contentItem").value<QQuickItem *>();
        QVERIFY(composeContent);
        QTRY_VERIFY(composeField->height() > composeFlick->height());
        QTRY_VERIFY(composeField->mapToItem(composeContent, QPointF(0, 0)).y()
                    >= composeFlick->property("contentY").toReal() - 0.5);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!composeDialog->property("visible").toBool());
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join("\n")));
    }

    void windowReadsWritesAndAsksBeforeDiscarding() {
        using namespace nostr;
        QTemporaryDir dir;
        // No relays, so the window test never touches the network.
        QVERIFY(QDir(dir.path()).mkpath("config"));
        QVERIFY(write(dir.path() + "/config/config.json", R"({"relays":[]})"));

        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(dir.path() + "/config", dir.path() + "/state");
        const QByteArray alice = keyOf('\x21'), bob = keyOf('\x32');
        backend.ingestEvent(profileEvent(alice, "Alice", 1000));
        backend.ingestEvent(Event::createSigned(1, "first note", {}, alice, 2000).toJson());
        backend.ingestEvent(profileEvent(bob, "Bob", 1000));
        backend.ingestEvent(Event::createSigned(1, "second note", {}, bob, 3000).toJson());
        QCOMPARE(backend.noteCount(), 2);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("demo", false);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        // The list shows the notes, newest first, and the keys move through it.
        auto *list = window->findChild<QQuickItem *>("noteList");
        QVERIFY(list);
        QCOMPARE(list->property("count").toInt(), 2);
        QTest::keyClick(window, Qt::Key_Home);
        QCOMPARE(backend.selectedIndex(), 0);
        QTest::keyClick(window, Qt::Key_Down);
        QCOMPARE(backend.selectedIndex(), 1);
        QTest::keyClick(window, Qt::Key_Up);
        QCOMPARE(backend.selectedIndex(), 0);

        // Return reads full screen; Escape comes back.
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(window->property("mode").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Escape);
        QCOMPARE(window->property("mode").toInt(), 0);

        // Help opens and closes on Escape.
        auto *help = window->findChild<QObject *>("help");
        QVERIFY(help);
        QTest::keyClick(window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        // Without an identity, Space goes to the identity dialog.
        auto *identityDialog = window->findChild<QObject *>("identityDialog");
        QVERIFY(identityDialog);
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(identityDialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!identityDialog->property("visible").toBool());

        // With an identity, Space opens the editor and the field takes the keys.
        QVERIFY(backend.generateIdentity());
        auto *composeDialog = window->findChild<QObject *>("composeDialog");
        auto *discardDialog = window->findChild<QObject *>("discardDialog");
        auto *composeField = window->findChild<QQuickItem *>("composeField");
        QVERIFY(composeDialog);
        QVERIFY(discardDialog);
        QVERIFY(composeField);
        QTest::keyClick(window, Qt::Key_Space);
        QTRY_VERIFY(composeDialog->property("opened").toBool());
        QTRY_VERIFY(composeField->hasActiveFocus());
        auto *uploadButton = window->findChild<QObject *>("uploadButton");
        QVERIFY(uploadButton);
        QTRY_VERIFY(uploadButton->property("visible").toBool());
        QVERIFY(uploadButton->property("enabled").toBool());
        QVERIFY(window->findChild<QObject *>("uploadFileDialog"));
        typeText(window, QStringLiteral("Draft note"));
        QTRY_COMPARE(composeField->property("text").toString(), QString("Draft note"));

        // Closing the window asks before throwing the draft away too.
        window->close();
        QTRY_VERIFY(discardDialog->property("opened").toBool());
        QTRY_VERIFY(!composeDialog->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(composeDialog->property("opened").toBool());
        QCOMPARE(composeField->property("text").toString(), QString("Draft note"));

        // Escape asks before throwing the draft away; dismissing keeps it.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(discardDialog->property("opened").toBool());
        QVERIFY(!composeDialog->property("opened").toBool());
        QTRY_VERIFY(!composeDialog->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(composeDialog->property("opened").toBool());
        QCOMPARE(composeField->property("text").toString(), QString("Draft note"));

        // Cancel asks again, and Discard clears it and closes the editor.
        auto *cancel = window->findChild<QObject *>("cancelComposeButton");
        QVERIFY(cancel);
        QMetaObject::invokeMethod(cancel, "clicked");
        QTRY_VERIFY(discardDialog->property("opened").toBool());
        QTRY_VERIFY(!composeDialog->property("visible").toBool());
        auto *discard = window->findChild<QObject *>("discardButton");
        QVERIFY(discard);
        QMetaObject::invokeMethod(discard, "clicked");
        QTRY_VERIFY(!discardDialog->property("visible").toBool());
        QVERIFY(!composeDialog->property("opened").toBool());
        QTRY_COMPARE(composeField->property("text").toString(), QString());

        // Relays dialog opens on R and closes on Escape.
        auto *relaysDialog = window->findChild<QObject *>("relaysDialog");
        QVERIFY(relaysDialog);
        QTest::keyClick(window, 'R');
        QTRY_VERIFY(relaysDialog->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!relaysDialog->property("visible").toBool());

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
};

QTEST_MAIN(QtnostrTests)
#include "qtnostr_tests.moc"
