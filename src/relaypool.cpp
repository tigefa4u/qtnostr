#include "relaypool.h"

#include "websocketclient.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTimer>
#include <QUrl>

namespace {
constexpr int kMaxRetryDelayMs = 30000;
}

QString RelayPool::normalizeRelayUrl(const QString &input, QUrl *normalized) {
    QString text = input.trimmed();
    if (text.isEmpty())
        return QStringLiteral("Enter a relay address");
    if (!text.contains(QLatin1String("://")))
        text.prepend(QStringLiteral("wss://"));
    QUrl url(text);
    if (!url.isValid())
        return QStringLiteral("Not a valid relay address");
    if (url.scheme() != QLatin1String("ws") && url.scheme() != QLatin1String("wss"))
        return QStringLiteral("A relay address must start with ws:// or wss://");
    if (url.host().isEmpty())
        return QStringLiteral("The relay address needs a host name");
    if (url.hasFragment() || url.hasQuery())
        return QStringLiteral("A relay address can't have a query or fragment");
    if (!url.path().isEmpty() && url.path() != QLatin1String("/"))
        return QStringLiteral("A relay address can't have a path");
    url.setPath(QString());
    if (normalized)
        *normalized = url;
    return {};
}

RelayPool::RelayPool(QObject *parent) : QObject(parent) {}

RelayPool::~RelayPool() {
    for (Connection *connection : m_connections) {
        connection->stopped = true;
        if (connection->retry)
            connection->retry->stop();
        if (connection->socket) {
            connection->socket->disconnect(this);
            delete connection->socket;
        }
        delete connection->retry;
        delete connection;
    }
    m_connections.clear();
}

QStringList RelayPool::relays() const {
    QStringList urls;
    for (const Connection *connection : m_connections)
        urls << connection->url;
    return urls;
}

RelayPool::Connection *RelayPool::connectionFor(const QString &url) const {
    for (Connection *connection : m_connections)
        if (connection->url == url)
            return connection;
    return nullptr;
}

bool RelayPool::hasRelay(const QString &url) const { return connectionFor(url) != nullptr; }

void RelayPool::setRelays(const QStringList &urls) {
    const QStringList current = relays();
    for (const QString &url : current) {
        if (!urls.contains(url))
            removeRelay(url);
    }
    for (const QString &url : urls) {
        if (!hasRelay(url))
            addRelay(url);
    }
}

void RelayPool::addRelay(const QString &url) {
    if (url.isEmpty() || hasRelay(url))
        return;
    auto *connection = new Connection;
    connection->url = url;
    connection->retry = new QTimer(this);
    connection->retry->setSingleShot(true);
    connect(connection->retry, &QTimer::timeout, this, [this, connection] {
        if (!connection->stopped && m_started)
            connectNow(connection);
    });
    m_connections.append(connection);
    if (m_started)
        connectNow(connection);
    emit statesChanged();
}

void RelayPool::removeRelay(const QString &url) {
    for (int i = 0; i < m_connections.size(); ++i) {
        Connection *connection = m_connections.at(i);
        if (connection->url != url)
            continue;
        connection->stopped = true;
        if (connection->retry)
            connection->retry->stop();
        if (connection->socket) {
            connection->socket->disconnect(this);
            connection->socket->close();
            connection->socket->deleteLater();
        }
        connection->retry->deleteLater();
        m_connections.removeAt(i);
        delete connection;
        emit statesChanged();
        return;
    }
}

void RelayPool::start() {
    if (m_started)
        return;
    m_started = true;
    for (Connection *connection : m_connections) {
        connection->stopped = false;
        if (!connection->socket)
            connectNow(connection);
    }
}

void RelayPool::stop() {
    m_started = false;
    for (Connection *connection : m_connections) {
        connection->stopped = true;
        if (connection->retry)
            connection->retry->stop();
        if (connection->socket) {
            connection->socket->disconnect(this);
            connection->socket->close();
            connection->socket->deleteLater();
            connection->socket = nullptr;
        }
        connection->open = false;
    }
    emit statesChanged();
}

void RelayPool::connectNow(Connection *connection) {
    if (!connection || connection->stopped)
        return;
    if (connection->socket) {
        connection->socket->disconnect(this);
        connection->socket->abort();
        connection->socket->deleteLater();
        connection->socket = nullptr;
    }
    connection->open = false;
    const QUrl url(connection->url);
    auto *socket = new WebSocketClient(url, this);
    connection->socket = socket;
    connect(socket, &WebSocketClient::opened, this, [this, connection, socket] {
        if (connection->socket != socket)
            return;
        connection->open = true;
        connection->attempts = 0;
        emit statesChanged();
        sendSubscriptions(connection);
    });
    connect(socket, &WebSocketClient::textReceived, this,
            [this, connection, socket](const QString &text) {
                if (connection->socket == socket)
                    handleMessage(connection, text);
            });
    connect(socket, &WebSocketClient::closed, this,
            [this, connection, socket](const QString &reason) {
                if (connection->socket != socket)
                    return;
                handleClosed(connection, reason);
            });
    emit statesChanged();
    socket->open();
}

void RelayPool::sendSubscriptions(Connection *connection) {
    if (!connection || !connection->open)
        return;
    for (auto it = m_subscriptions.begin(); it != m_subscriptions.end(); ++it)
        sendArray(connection, QJsonArray{QStringLiteral("REQ"), it.key(), it.value()});
}

void RelayPool::handleClosed(Connection *connection, const QString &) {
    if (connection->stopped)
        return;
    connection->open = false;
    if (connection->socket) {
        connection->socket->disconnect(this);
        connection->socket->deleteLater();
        connection->socket = nullptr;
    }
    scheduleRetry(connection);
    emit statesChanged();
}

void RelayPool::scheduleRetry(Connection *connection) {
    if (!m_started || connection->stopped || !connection->retry)
        return;
    if (connection->retry->isActive())
        return;
    const int shift = qMin(connection->attempts, 5);
    const int delay = qMin(kMaxRetryDelayMs, 1000 * (1 << shift));
    ++connection->attempts;
    connection->retry->start(delay);
}

void RelayPool::subscribe(const QString &id, const QJsonObject &filter) {
    m_subscriptions.insert(id, filter);
    for (Connection *connection : m_connections) {
        if (connection->open)
            sendArray(connection, QJsonArray{QStringLiteral("REQ"), id, filter});
    }
}

void RelayPool::unsubscribe(const QString &id) {
    if (!m_subscriptions.contains(id))
        return;
    m_subscriptions.remove(id);
    for (Connection *connection : m_connections) {
        if (connection->open)
            sendArray(connection, QJsonArray{QStringLiteral("CLOSE"), id});
    }
}

void RelayPool::unsubscribeAll() {
    for (auto it = m_subscriptions.begin(); it != m_subscriptions.end(); ++it) {
        for (Connection *connection : m_connections) {
            if (connection->open)
                sendArray(connection, QJsonArray{QStringLiteral("CLOSE"), it.key()});
        }
    }
    m_subscriptions.clear();
}

void RelayPool::publish(const QJsonObject &event) {
    const QJsonArray array{QStringLiteral("EVENT"), event};
    broadcastArray(array);
}

void RelayPool::publishTo(const QStringList &urls, const QJsonObject &event) {
    const QJsonArray array{QStringLiteral("EVENT"), event};
    for (Connection *connection : m_connections) {
        if (urls.contains(connection->url))
            sendArray(connection, array);
    }
}

void RelayPool::sendAuth(const QString &url, const QJsonObject &event) {
    Connection *connection = connectionFor(url);
    if (!connection || !connection->open || !connection->socket)
        return;
    connection->pendingAuth.insert(event.value(QStringLiteral("id")).toString());
    sendArray(connection, QJsonArray{QStringLiteral("AUTH"), event});
}

bool RelayPool::isAuthenticated(const QString &url) const {
    const Connection *connection = connectionFor(url);
    return connection && connection->authenticated;
}

QVariantList RelayPool::relayStates() const {
    QVariantList states;
    for (const Connection *connection : m_connections) {
        QVariantMap entry;
        entry.insert(QStringLiteral("url"), connection->url);
        entry.insert(QStringLiteral("connected"), connection->open);
        entry.insert(QStringLiteral("state"),
                     connection->open ? QStringLiteral("connected")
                                      : (connection->retry && connection->retry->isActive()
                                             ? QStringLiteral("offline")
                                             : QStringLiteral("connecting")));
        states.append(entry);
    }
    return states;
}

int RelayPool::relayCount() const { return m_connections.size(); }

int RelayPool::connectedCount() const {
    int count = 0;
    for (const Connection *connection : m_connections) {
        if (connection->open)
            ++count;
    }
    return count;
}

void RelayPool::sendArray(Connection *connection, const QJsonArray &array) {
    if (!connection || !connection->socket || !connection->open)
        return;
    connection->socket->sendText(QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

void RelayPool::broadcastArray(const QJsonArray &array) {
    const QString text = QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
    for (Connection *connection : m_connections) {
        if (connection->open && connection->socket)
            connection->socket->sendText(text);
    }
}

void RelayPool::handleMessage(Connection *connection, const QString &text) {
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
    if (!document.isArray())
        return;
    const QJsonArray array = document.array();
    if (array.isEmpty() || !array.first().isString())
        return;
    const QString type = array.first().toString();
    if (type == QLatin1String("EVENT") && array.size() >= 3 && array.at(2).isObject()) {
        emit eventReceived(array.at(2).toObject());
    } else if (type == QLatin1String("EOSE") && array.size() >= 2 && array.at(1).isString()) {
        emit eoseReceived(array.at(1).toString());
    } else if (type == QLatin1String("OK") && array.size() >= 3 && array.at(1).isString()) {
        const bool accepted = array.at(2).toBool();
        const QString message = array.size() >= 4 ? array.at(3).toString() : QString();
        const QString eventId = array.at(1).toString();
        if (connection->pendingAuth.contains(eventId)) {
            connection->pendingAuth.remove(eventId);
            connection->authenticated = accepted;
            if (accepted)
                sendSubscriptions(connection);
        } else if (!accepted && message.startsWith(QLatin1String("auth-required:"))
                   && !connection->challenge.isEmpty()) {
            // NIP-42: the write was rejected for lack of authentication; replay
            // the challenge so the caller can answer it and retry.
            emit authRequested(connection->url, connection->challenge);
        }
        emit okReceived(eventId, accepted, message);
    } else if (type == QLatin1String("NOTICE") && array.size() >= 2) {
        emit noticeReceived(connection->url, array.at(1).toString());
    } else if (type == QLatin1String("CLOSED") && array.size() >= 3) {
        const QString message = array.at(2).toString();
        if (message.startsWith(QLatin1String("auth-required:")) && !connection->challenge.isEmpty()) {
            // The subscription needs authentication; re-offer the challenge.
            connection->authenticated = false;
            emit authRequested(connection->url, connection->challenge);
        }
        emit noticeReceived(connection->url, message);
    } else if (type == QLatin1String("AUTH") && array.size() >= 2 && array.at(1).isString()) {
        // NIP-42: store the challenge and let the caller sign the reply.
        connection->challenge = array.at(1).toString();
        emit authRequested(connection->url, connection->challenge);
    }
}
