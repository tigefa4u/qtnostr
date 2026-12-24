#include "websocketclient.h"

#include <QCryptographicHash>
#include <QHostAddress>
#include <QRandomGenerator>
#include <QSslSocket>

namespace {

QString randomKey() {
    QByteArray bytes(16, '\0');
    for (int i = 0; i < 4; ++i) {
        const quint32 value = QRandomGenerator::system()->generate();
        for (int j = 0; j < 4; ++j)
            bytes[i * 4 + j] = static_cast<char>((value >> (8 * j)) & 0xFF);
    }
    return QString::fromLatin1(bytes.toBase64());
}

QByteArray masked(const QByteArray &payload, const QByteArray &key) {
    QByteArray out = payload;
    for (int i = 0; i < out.size(); ++i)
        out[i] = static_cast<char>(out[i] ^ key[i % 4]);
    return out;
}

} // namespace

WebSocketClient::WebSocketClient(const QUrl &url, QObject *parent) : QObject(parent), m_url(url) {
    m_tls = url.scheme() == QLatin1String("wss");
    m_socket = new QSslSocket(this);
    connect(m_socket, &QSslSocket::readyRead, this, &WebSocketClient::onReadyRead);
    connect(m_socket, &QSslSocket::disconnected, this, [this] {
        handleClosed(m_closeReason.isEmpty() ? QStringLiteral("Relay closed the connection") : m_closeReason);
    });
    connect(m_socket, &QSslSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        handleClosed(m_socket->errorString());
    });
    if (m_tls) {
        connect(m_socket, &QSslSocket::encrypted, this, &WebSocketClient::sendHandshake);
    } else {
        connect(m_socket, &QSslSocket::connected, this, &WebSocketClient::sendHandshake);
    }
}

WebSocketClient::~WebSocketClient() {
    if (m_socket) {
        m_socket->disconnect(this);
        m_socket->abort();
    }
}

void WebSocketClient::open() {
    if (m_state != State::Disconnected)
        return;
    m_state = State::Connecting;
    m_emittedClosed = false;
    m_closeReason.clear();
    m_buffer.clear();
    m_fragment.clear();
    if (m_url.scheme() != QLatin1String("ws") && m_url.scheme() != QLatin1String("wss")) {
        const QString reason = QStringLiteral("Unsupported relay address: %1").arg(m_url.toString());
        QMetaObject::invokeMethod(this, [this, reason] { handleClosed(reason); }, Qt::QueuedConnection);
        return;
    }
    if (m_tls && !QSslSocket::supportsSsl()) {
        const QString reason = QStringLiteral("TLS is not available on this system");
        QMetaObject::invokeMethod(this, [this, reason] { handleClosed(reason); }, Qt::QueuedConnection);
        return;
    }
    const QString host = m_url.host();
    const int port = m_url.port(m_tls ? 443 : 80);
    if (host.isEmpty()) {
        const QString reason = QStringLiteral("Unsupported relay address: %1").arg(m_url.toString());
        QMetaObject::invokeMethod(this, [this, reason] { handleClosed(reason); }, Qt::QueuedConnection);
        return;
    }
    if (m_tls)
        m_socket->connectToHostEncrypted(host, static_cast<quint16>(port));
    else
        m_socket->connectToHost(host, static_cast<quint16>(port));
}

void WebSocketClient::sendHandshake() {
    if (m_state != State::Connecting && m_state != State::Handshaking)
        return;
    m_state = State::Handshaking;
    const QString key = randomKey();
    const QString guid = QStringLiteral("258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    m_acceptKey = QString::fromLatin1(
        QCryptographicHash::hash((key + guid).toLatin1(), QCryptographicHash::Sha1).toBase64());

    QString target = m_url.path();
    if (target.isEmpty())
        target = QStringLiteral("/");
    if (m_url.hasQuery())
        target += QLatin1Char('?') + m_url.query(QUrl::FullyEncoded);

    QString hostHeader = m_url.host();
    if (hostHeader.contains(QLatin1Char(':')))
        hostHeader = QLatin1Char('[') + hostHeader + QLatin1Char(']');
    const int defaultPort = m_tls ? 443 : 80;
    if (m_url.port(defaultPort) != defaultPort)
        hostHeader += QLatin1Char(':') + QString::number(m_url.port(defaultPort));

    QByteArray request;
    request += "GET " + target.toUtf8() + " HTTP/1.1\r\n";
    request += "Host: " + hostHeader.toUtf8() + "\r\n";
    request += "Upgrade: websocket\r\n";
    request += "Connection: Upgrade\r\n";
    request += "Sec-WebSocket-Key: " + key.toLatin1() + "\r\n";
    request += "Sec-WebSocket-Version: 13\r\n";
    request += "\r\n";
    m_socket->write(request);
    m_socket->flush();
}

void WebSocketClient::onReadyRead() {
    m_buffer += m_socket->readAll();
    if (m_state == State::Handshaking)
        processHandshake();
    if (m_state == State::Open)
        processFrames();
}

void WebSocketClient::processHandshake() {
    const int end = m_buffer.indexOf("\r\n\r\n");
    if (end < 0) {
        if (m_buffer.size() > 64 * 1024)
            handleClosed(QStringLiteral("Relay sent an oversized handshake"));
        return;
    }
    const QByteArray head = m_buffer.left(end);
    m_buffer.remove(0, end + 4);
    const QList<QByteArray> lines = head.split('\n');
    if (lines.isEmpty() || !lines.first().contains(" 101 ")) {
        handleClosed(QStringLiteral("Relay refused the WebSocket upgrade"));
        return;
    }
    QHash<QByteArray, QByteArray> headers;
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray line = lines.at(i).trimmed();
        const int colon = line.indexOf(':');
        if (colon > 0)
            headers.insert(line.left(colon).trimmed().toLower(), line.mid(colon + 1).trimmed());
    }
    const QByteArray accept = headers.value("sec-websocket-accept");
    if (accept != m_acceptKey.toLatin1()) {
        handleClosed(QStringLiteral("Relay sent an invalid WebSocket handshake"));
        return;
    }
    m_state = State::Open;
    emit opened();
}

void WebSocketClient::processFrames() {
    while (m_state == State::Open) {
        if (m_buffer.size() < 2)
            return;
        const auto *data = reinterpret_cast<const unsigned char *>(m_buffer.constData());
        const bool fin = data[0] & 0x80;
        const int opcode = data[0] & 0x0f;
        const bool isMasked = data[1] & 0x80;
        quint64 length = data[1] & 0x7f;
        int offset = 2;
        if (length == 126) {
            if (m_buffer.size() < 4)
                return;
            length = (static_cast<quint64>(data[2]) << 8) | data[3];
            offset = 4;
        } else if (length == 127) {
            if (m_buffer.size() < 10)
                return;
            length = 0;
            for (int i = 0; i < 8; ++i)
                length = (length << 8) | data[2 + i];
            offset = 10;
        }
        if (length > 8 * 1024 * 1024) {
            m_closeReason = QStringLiteral("Relay sent an oversized message");
            close();
            return;
        }
        QByteArray maskKey;
        if (isMasked) {
            if (m_buffer.size() < offset + 4)
                return;
            maskKey = m_buffer.mid(offset, 4);
            offset += 4;
        }
        if (static_cast<quint64>(m_buffer.size()) < static_cast<quint64>(offset) + length)
            return;
        QByteArray payload = m_buffer.mid(offset, static_cast<int>(length));
        m_buffer.remove(0, offset + static_cast<int>(length));
        if (isMasked)
            payload = masked(payload, maskKey);

        switch (opcode) {
        case 0x1: // text
            if (fin) {
                emit textReceived(QString::fromUtf8(payload));
            } else {
                m_fragment = payload;
            }
            break;
        case 0x0: // continuation
            m_fragment += payload;
            if (m_fragment.size() > 8 * 1024 * 1024) {
                m_closeReason = QStringLiteral("Relay sent an oversized message");
                close();
                return;
            }
            if (fin) {
                emit textReceived(QString::fromUtf8(m_fragment));
                m_fragment.clear();
            }
            break;
        case 0x9: // ping
            sendFrame(0xA, payload);
            break;
        case 0xA: // pong
            break;
        case 0x8: // close
            sendFrame(0x8, payload);
            m_closeReason = QStringLiteral("Relay closed the connection");
            m_socket->disconnectFromHost();
            break;
        default:
            break;
        }
    }
}

void WebSocketClient::sendFrame(unsigned char opcode, const QByteArray &payload) {
    if (!m_socket || m_socket->state() != QAbstractSocket::ConnectedState)
        return;
    QByteArray frame;
    frame += static_cast<char>(0x80 | (opcode & 0x0f));
    const int length = payload.size();
    if (length < 126) {
        frame += static_cast<char>(0x80 | length);
    } else if (length <= 0xFFFF) {
        frame += static_cast<char>(0x80 | 126);
        frame += static_cast<char>((length >> 8) & 0xFF);
        frame += static_cast<char>(length & 0xFF);
    } else {
        frame += static_cast<char>(0x80 | 127);
        const quint64 len = static_cast<quint64>(length);
        for (int i = 7; i >= 0; --i)
            frame += static_cast<char>((len >> (8 * i)) & 0xFF);
    }
    QByteArray key(4, '\0');
    const quint32 rnd = QRandomGenerator::system()->generate();
    for (int i = 0; i < 4; ++i)
        key[i] = static_cast<char>((rnd >> (8 * i)) & 0xFF);
    frame += key;
    frame += masked(payload, key);
    m_socket->write(frame);
    m_socket->flush();
}

void WebSocketClient::sendText(const QString &text) {
    if (m_state != State::Open)
        return;
    sendFrame(0x1, text.toUtf8());
}

void WebSocketClient::abort() {
    m_closeReason = QStringLiteral("Closed");
    if (m_socket)
        m_socket->abort();
    handleClosed(QStringLiteral("Closed"));
}

void WebSocketClient::close() {
    if (m_state == State::Open) {
        sendFrame(0x8, {});
        m_socket->disconnectFromHost();
    } else if (m_socket) {
        m_socket->abort();
        handleClosed(QStringLiteral("Closed"));
    }
}

void WebSocketClient::handleClosed(const QString &reason) {
    if (m_emittedClosed)
        return;
    m_emittedClosed = true;
    const bool wasConnected = m_state != State::Disconnected;
    m_state = State::Disconnected;
    if (m_socket && m_socket->state() != QAbstractSocket::UnconnectedState)
        m_socket->abort();
    if (wasConnected)
        emit closed(reason);
}
