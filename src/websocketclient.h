#pragma once

#include <QObject>
#include <QUrl>

class QSslSocket;

// One TLS (or plain) WebSocket connection, enough for Nostr relays: client
// handshake, masked text frames, ping/pong, close, and fragmented messages.
class WebSocketClient : public QObject {
    Q_OBJECT

public:
    explicit WebSocketClient(const QUrl &url, QObject *parent = nullptr);
    ~WebSocketClient() override;

    QUrl url() const { return m_url; }
    bool isOpen() const { return m_state == State::Open; }

    void open();
    void sendText(const QString &text);
    void close();
    void abort();

signals:
    void opened();
    void textReceived(const QString &text);
    void closed(const QString &reason);

private:
    enum class State { Disconnected, Connecting, Handshaking, Open };

    void sendHandshake();
    void onReadyRead();
    void processHandshake();
    void processFrames();
    void sendFrame(unsigned char opcode, const QByteArray &payload);
    void handleClosed(const QString &reason);

    QUrl m_url;
    QSslSocket *m_socket = nullptr;
    State m_state = State::Disconnected;
    QByteArray m_buffer;
    QByteArray m_fragment;
    QString m_acceptKey;
    QString m_closeReason;
    bool m_emittedClosed = false;
    bool m_tls = false;
};
