#pragma once

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include "nostr_crypto.h"
#include "nostr_event.h"
#include "relaypool.h"

class QNetworkReply;
struct NostrMention;

// The window's state and work: one Nostr identity, its follows, the notes
// fetched from relays, profiles, and publishing notes or contact lists.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool hasIdentity READ hasIdentity NOTIFY identityChanged)
    Q_PROPERTY(bool readOnly READ readOnly NOTIFY identityChanged)
    Q_PROPERTY(bool canPublish READ canPublish NOTIFY identityChanged)
    Q_PROPERTY(QString pubkey READ pubkey NOTIFY identityChanged)
    Q_PROPERTY(QString npub READ npub NOTIFY identityChanged)
    Q_PROPERTY(QString nsec READ nsec NOTIFY identityChanged)
    Q_PROPERTY(QString displayName READ displayName NOTIFY identityChanged)
    Q_PROPERTY(QVariantMap identityProfile READ identityProfile NOTIFY identityChanged)
    Q_PROPERTY(QVariantList notes READ notes NOTIFY notesChanged)
    Q_PROPERTY(int noteCount READ noteCount NOTIFY notesChanged)
    Q_PROPERTY(int selectedIndex READ selectedIndex NOTIFY selectionChanged)
    Q_PROPERTY(QVariantMap selectedNote READ selectedNote NOTIFY selectionChanged)
    Q_PROPERTY(bool selectedFollowing READ selectedFollowing NOTIFY selectionChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusChanged)
    Q_PROPERTY(QVariantList relays READ relays NOTIFY relaysChanged)
    Q_PROPERTY(int relayCount READ relayCount NOTIFY relaysChanged)
    Q_PROPERTY(int connectedRelays READ connectedRelays NOTIFY relaysChanged)
    Q_PROPERTY(bool publishing READ publishing NOTIFY publishingChanged)
    Q_PROPERTY(bool publicMode READ publicMode NOTIFY modeChanged)
    Q_PROPERTY(QString hashtagFilter READ hashtagFilter NOTIFY hashtagChanged)
    Q_PROPERTY(QString timelinePubkey READ timelinePubkey NOTIFY timelineChanged)
    Q_PROPERTY(QString timelineAuthor READ timelineAuthor NOTIFY timelineChanged)
    Q_PROPERTY(QVariantMap replyTarget READ replyTarget NOTIFY replyTargetChanged)

public:
    explicit Backend(const QString &configDirectory = {}, const QString &stateDirectory = {},
                     QObject *parent = nullptr);
    ~Backend() override;

    void start();
    void flushState();
    void retranslate();

    bool hasIdentity() const { return !m_pubkey.isEmpty(); }
    bool readOnly() const { return hasIdentity() && m_secret.isEmpty(); }
    bool canPublish() const { return !m_secret.isEmpty() && !m_pubkey.isEmpty(); }
    QString pubkey() const { return m_pubkey; }
    QString npub() const;
    QString nsec() const;
    QString displayName() const;
    QVariantMap identityProfile() const;
    QVariantList notes() const { return m_notes; }
    int noteCount() const { return m_notes.size(); }
    int selectedIndex() const { return m_selected; }
    QVariantMap selectedNote() const;
    bool selectedFollowing() const;
    bool loading() const { return m_loading; }
    QString error() const { return m_error; }
    QString statusText() const;
    QVariantList relays() const;
    int relayCount() const;
    int connectedRelays() const;
    bool publishing() const { return m_publishing; }
    bool publicMode() const { return m_publicMode; }
    QString hashtagFilter() const { return m_hashtagFilter; }
    QString timelinePubkey() const { return m_timelinePubkey; }
    QString timelineAuthor() const;
    QVariantMap replyTarget() const;

    Q_INVOKABLE bool generateIdentity();
    Q_INVOKABLE bool importIdentity(const QString &text);
    Q_INVOKABLE void logout();
    Q_INVOKABLE void browsePublic();
    Q_INVOKABLE void leavePublic();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE bool publishNote(const QString &content);
    Q_INVOKABLE void toggleFollow();
    Q_INVOKABLE void selectIndex(int index);
    Q_INVOKABLE void selectRelative(int delta);
    Q_INVOKABLE bool addRelay(const QString &url);
    Q_INVOKABLE void removeRelay(const QString &url);
    Q_INVOKABLE void copyText(const QString &text);
    Q_INVOKABLE void openUrl(const QString &url);
    Q_INVOKABLE void openNostrUri(const QString &uri);
    Q_INVOKABLE void openHashtag(const QString &tag);
    Q_INVOKABLE void clearHashtag();
    Q_INVOKABLE void viewUserTimeline(const QString &pubkey);
    Q_INVOKABLE void clearUserTimeline();
    Q_INVOKABLE bool startReply();
    Q_INVOKABLE void cancelReply();
    Q_INVOKABLE void clearError();
    Q_INVOKABLE void clearStatus();
    Q_INVOKABLE bool isFollowing(const QString &pubkey) const;
    Q_INVOKABLE QString shortKey(const QString &text) const;
    Q_INVOKABLE QString npubFor(const QString &pubkey) const;
    Q_INVOKABLE QString noteFor(const QString &id) const;
    Q_INVOKABLE QVariantMap profileFor(const QString &pubkey) const;

    // Feed events straight in, for tests and the headless commands.
    void ingestEvent(const QJsonObject &object);
    bool waitForPublish(int timeoutMs);
    bool waitForConnected(int timeoutMs);

signals:
    void identityChanged();
    void notesChanged();
    void selectionChanged();
    void loadingChanged();
    void errorChanged();
    void statusChanged();
    void relaysChanged();
    void publishingChanged();
    void modeChanged();
    void hashtagChanged();
    void timelineChanged();
    void replyTargetChanged();
    void publishFinished(bool ok, const QString &error);
    void followFinished(bool ok, const QString &error);

private:
    struct PrivateNote {
        bool involved = false;
        bool locked = false;
        QString content;
        QString sender;
        int kind = 0;
        qint64 createdAt = 0;
        QList<QStringList> tags;
    };
    struct Profile {
        qint64 createdAt = 0;
        qint64 updatedAt = 0;
        QString name;
        QString displayName;
        QString about;
        QString picture;
        QString nip05;
        QString website;
    };
    struct ContactState {
        qint64 createdAt = 0;
        QString content;
        QList<QStringList> tags;
    };
    struct LinkPreview {
        QString url;
        QString title;
        QString description;
        QString image;
        QString siteName;
    };
    enum class Flash { None, Published, Following, Unfollowed, IdentityCreated, IdentityImported, ReadOnlyImported, LoggedOut, Copied };

    void loadConfig();
    bool saveConfig();
    void loadState();
    void saveStateNow();
    void scheduleStateSave();
    void loadContactsFor(const QString &pubkey);
    void storeContactsFor(const QString &pubkey, const ContactState &state);

    void subscribeIdentity();
    void subscribePublic();
    void subscribeHashtag();
    void subscribeUserTimeline();
    void replaceSubscription(QString &slot, const QString &id, const QJsonObject &filter);
    void scheduleMetadataRequest();
    void requestUnknownProfiles();
    void scheduleReferenceRequest();
    void requestReferencedEvents();
    bool isReferencedEvent(const QString &id) const;
    QVariantList noteReferences(const QString &content) const;
    QString richContentFor(const QString &content) const;
    void scheduleLinkPreviewRequest();
    void requestLinkPreviews();
    void fetchLinkPreview(const QString &url);
    void clearLinkPreviewRequests();
    QVariantList noteLinkPreviews(const QString &content, const QVariantList &media) const;

    void inflatePublishedNote();
    void cancelPendingOperations();
    void flushPendingEvents();
    void handleEventObject(const QJsonObject &object);
    void ingestProfile(const nostr::Event &event);
    void ingestContactList(const nostr::Event &event);
    void ingestNote(const nostr::Event &event);
    void ingestPrivateEvent(const nostr::Event &event);
    PrivateNote decryptPrivateNote(const nostr::Event &event) const;
    void applyContactState(const QList<QStringList> &tags, const QString &content, qint64 createdAt);
    void rebuildFeed();
    bool includeInFeed(const nostr::Event &event) const;
    QVariantMap noteToMap(const nostr::Event &event) const;
    void pruneEvents();
    void setLoading(bool loading);
    void setError(const QString &message);
    void clearErrorInternal();
    void setFlash(Flash flash, const QString &argument = {});
    void selectNoteId(const QString &id);

    void handleOk(const QString &eventId, bool accepted, const QString &message);
    void finishPublish(bool ok, const QString &message);
    void handlePublishTimeout();
    void finishContactPublish(bool ok, const QString &message);
    void handleContactTimeout();
    QString profileName(const QString &pubkey) const;
    QVariantMap profileMap(const QString &pubkey) const;
    QString mentionLabel(const NostrMention &mention) const;
    QString shortNpubFor(const QString &pubkey) const;
    static QString initialFor(const QString &name);
    QString relayErrorText(const QString &input, QUrl *normalized) const;

    QString m_configDirectory;
    QString m_stateDirectory;
    QString m_pubkey;
    QByteArray m_secret;
    RelayPool m_pool;

    QHash<QString, nostr::Event> m_events;
    QHash<QString, Profile> m_profiles;
    QHash<QString, ContactState> m_contacts;
    QHash<QString, LinkPreview> m_linkPreviews;
    QHash<QString, QNetworkReply *> m_linkReplies;
    QSet<QString> m_linkAttempted;
    mutable QHash<QString, QString> m_shortNpubCache;

    QList<QStringList> m_contactTags;
    QString m_contactContent;
    qint64 m_contactCreatedAt = 0;
    QSet<QString> m_follows;

    QVariantList m_notes;
    int m_selected = -1;
    bool m_loading = false;
    bool m_publicMode = false;
    QString m_hashtagFilter;
    QString m_timelinePubkey;
    QString m_replyToId;
    QString m_replyToPubkey;
    QString m_replyToPreview;
    QList<QStringList> m_replyTags;
    bool m_started = false;
    bool m_stateDirty = false;
    bool m_batchingEvents = false;
    bool m_feedRebuildPending = false;
    bool m_publishing = false;
    QString m_error;
    QString m_feedSubId;
    QString m_identitySubId;
    QString m_privateSubId;
    QString m_sentDmSubId;
    QString m_metaSubId;
    QString m_refSubId;
    int m_subSerial = 0;
    QString m_lastMetaSignature;
    QString m_lastRefSignature;

    Flash m_flash = Flash::None;
    QString m_flashArgument;

    // A note waiting for relay confirmations.
    QString m_pendingNoteId;
    nostr::Event m_pendingNote;
    int m_pendingNoteRejects = 0;
    QString m_pendingNoteRejectError;
    bool m_lastPublishOk = false;

    // A contact list waiting for relay confirmations.
    bool m_pendingContact = false;
    QString m_pendingContactId;
    nostr::Event m_pendingContactEvent;
    QList<QStringList> m_pendingContactTags;
    QString m_pendingContactContent;
    QString m_pendingFollowTarget;
    bool m_pendingFollowAdding = false;
    int m_pendingContactRejects = 0;
    QString m_pendingContactRejectError;

    QTimer m_stateSaveTimer;
    QTimer m_eventTimer;
    QList<QJsonObject> m_pendingEvents;
    QTimer m_loadingTimer;
    QTimer m_metaTimer;
    QTimer m_refTimer;
    QTimer m_linkTimer;
    QTimer m_flashTimer;
    QTimer m_publishTimer;
    QTimer m_contactTimer;
    QNetworkAccessManager m_network;
};

