#pragma once

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantList>

class QTimer;
class WebSocketClient;

// A set of Nostr relays over WebSockets: keeps the configured relays
// connected, remembers active subscriptions, broadcasts events, and answers
// relay authentication challenges (NIP-42) with events the caller signs.
class RelayPool : public QObject {
    Q_OBJECT

public:
    explicit RelayPool(QObject *parent = nullptr);
    ~RelayPool() override;

    void setRelays(const QStringList &urls);
    QStringList relays() const;
    void addRelay(const QString &url);
    void removeRelay(const QString &url);
    bool hasRelay(const QString &url) const;

    void start();
    void stop();
    bool started() const { return m_started; }

    void subscribe(const QString &id, const QJsonObject &filter);
    void unsubscribe(const QString &id);
    void unsubscribeAll();
    void publish(const QJsonObject &event);
    // Publish to the given relays only; relays not in the pool are ignored.
    void publishTo(const QStringList &urls, const QJsonObject &event);
    // Send a signed kind-22242 authentication event to one relay (NIP-42).
    void sendAuth(const QString &url, const QJsonObject &event);
    bool isAuthenticated(const QString &url) const;

    QVariantList relayStates() const;
    int relayCount() const;
    int connectedCount() const;
    bool hasConnected() const { return connectedCount() > 0; }

    // Empty when the URL is usable, otherwise why it is not.
    static QString normalizeRelayUrl(const QString &input, QUrl *normalized = nullptr);

signals:
    void eventReceived(const QJsonObject &event);
    void eoseReceived(const QString &subscriptionId);
    void okReceived(const QString &eventId, bool accepted, const QString &message);
    void noticeReceived(const QString &relay, const QString &message);
    // A relay sent ["AUTH", challenge]; the receiver signs kind 22242 and
    // calls sendAuth() with it.
    void authRequested(const QString &relay, const QString &challenge);
    void statesChanged();

private:
    struct Connection {
        QString url;
        WebSocketClient *socket = nullptr;
        QTimer *retry = nullptr;
        int attempts = 0;
        bool open = false;
        bool stopped = false;
        bool authenticated = false;
        QString challenge;
        QSet<QString> pendingAuth;
    };

    Connection *connectionFor(const QString &url) const;
    void connectNow(Connection *connection);
    void sendSubscriptions(Connection *connection);
    void scheduleRetry(Connection *connection);
    void handleClosed(Connection *connection, const QString &reason);
    void handleMessage(Connection *connection, const QString &text);
    void sendArray(Connection *connection, const QJsonArray &array);
    void broadcastArray(const QJsonArray &array);

    QList<Connection *> m_connections;
    QHash<QString, QJsonObject> m_subscriptions;
    bool m_started = false;
};
