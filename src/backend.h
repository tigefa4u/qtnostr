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
    Q_PROPERTY(bool uploading READ uploading NOTIFY uploadingChanged)
    Q_PROPERTY(qreal uploadProgress READ uploadProgress NOTIFY uploadProgressChanged)
    Q_PROPERTY(bool publicMode READ publicMode NOTIFY modeChanged)
    Q_PROPERTY(QString hashtagFilter READ hashtagFilter NOTIFY hashtagChanged)
    Q_PROPERTY(QString timelinePubkey READ timelinePubkey NOTIFY timelineChanged)
    Q_PROPERTY(QString timelineAuthor READ timelineAuthor NOTIFY timelineChanged)
    Q_PROPERTY(QVariantMap replyTarget READ replyTarget NOTIFY replyTargetChanged)
    Q_PROPERTY(QString searchQuery READ searchQuery NOTIFY searchChanged)
    Q_PROPERTY(QVariantList relayInfo READ relayInfo NOTIFY relayInfoChanged)
    Q_PROPERTY(bool identityVerified READ identityVerified NOTIFY identityChanged)
    Q_PROPERTY(bool relayListPublished READ relayListPublished NOTIFY relayListChanged)
    Q_PROPERTY(bool bookmarkMode READ bookmarkMode NOTIFY bookmarkModeChanged)
    Q_PROPERTY(QVariantMap commentTarget READ commentTarget NOTIFY commentTargetChanged)
    Q_PROPERTY(QVariantList mutedAuthors READ mutedAuthors NOTIFY mutedChanged)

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
    bool uploading() const { return m_uploading; }
    qreal uploadProgress() const { return m_uploadProgress; }
    bool publicMode() const { return m_publicMode; }
    QString hashtagFilter() const { return m_hashtagFilter; }
    QString timelinePubkey() const { return m_timelinePubkey; }
    QString timelineAuthor() const;
    QVariantMap replyTarget() const;
    QString searchQuery() const { return m_searchQuery; }
    QVariantList relayInfo() const;
    bool identityVerified() const;
    bool relayListPublished() const { return !m_relayList.isEmpty(); }
    bool bookmarkMode() const { return m_bookmarkMode; }
    QVariantMap commentTarget() const;
    QVariantList mutedAuthors() const;

    Q_INVOKABLE bool generateIdentity();
    Q_INVOKABLE bool importIdentity(const QString &text);
    Q_INVOKABLE void logout();
    Q_INVOKABLE void browsePublic();
    Q_INVOKABLE void leavePublic();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE bool publishNote(const QString &content, const QString &subject = {},
                                 bool sensitive = false, bool protectedEvent = false,
                                 const QVariantList &attachments = {});
    Q_INVOKABLE bool uploadFile(const QString &fileUrl);
    Q_INVOKABLE bool sendMessage(const QString &pubkey, const QString &text,
                                 const QString &subject = {}, const QString &replyToId = {});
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
    Q_INVOKABLE bool react(const QString &emoji = QStringLiteral("+"));
    Q_INVOKABLE bool deleteNote();
    Q_INVOKABLE bool repostNote();
    Q_INVOKABLE bool reactTo(const QString &noteId, const QString &emoji = QStringLiteral("+"));
    Q_INVOKABLE bool deleteNoteById(const QString &noteId);
    Q_INVOKABLE bool repostNoteById(const QString &noteId);
    Q_INVOKABLE QVariantMap customEmoji() const;
    Q_INVOKABLE void search(const QString &query);
    Q_INVOKABLE void clearSearch();
    Q_INVOKABLE QString exportNcryptsec(const QString &password) const;
    Q_INVOKABLE bool importNcryptsec(const QString &token, const QString &password);
    Q_INVOKABLE bool verifyNip05(const QString &pubkey);
    Q_INVOKABLE bool publishRelayList();
    Q_INVOKABLE void requestRelayInfo();
    Q_INVOKABLE bool toggleBookmark();
    Q_INVOKABLE void showBookmarks();
    Q_INVOKABLE void clearBookmarks();
    Q_INVOKABLE bool toggleMute();
    Q_INVOKABLE bool toggleMutePubkey(const QString &pubkey);
    Q_INVOKABLE bool isMuted(const QString &pubkey) const;
    Q_INVOKABLE bool reportSelected(const QString &reason, const QString &comment = {});
    Q_INVOKABLE bool reportNoteById(const QString &noteId, const QString &reason,
                                    const QString &comment = {});
    Q_INVOKABLE bool highlightNote();
    Q_INVOKABLE bool startComment();
    Q_INVOKABLE void cancelComment();
    Q_INVOKABLE void requestProfileDetails(const QString &pubkey);
    Q_INVOKABLE bool setStatus(const QString &text);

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
    void uploadingChanged();
    void uploadProgressChanged();
    void modeChanged();
    void hashtagChanged();
    void timelineChanged();
    void replyTargetChanged();
    void searchChanged();
    void relayInfoChanged();
    void relayListChanged();
    void bookmarkModeChanged();
    void commentTargetChanged();
    void mutedChanged();
    void profileUpdated(const QString &pubkey);
    void publishFinished(bool ok, const QString &error);
    void uploadFinished(const QVariantMap &attachment, const QString &error);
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
        QString banner;
        bool bot = false;
        QString nip05;
        QString website;
    };
    struct ContactState {
        qint64 createdAt = 0;
        QString content;
        QList<QStringList> tags;
    };
    struct Reaction {
        qint64 createdAt = 0;
        QString pubkey;
        QString content;
    };
    struct BadgeDefinition {
        qint64 createdAt = 0;
        QString issuer;
        QString identifier;
        QString name;
        QString image;
        QString thumb;
        QString description;
    };
    struct BadgeAward {
        qint64 createdAt = 0;
        QString definition;
        QStringList pubkeys;
    };
    struct AuthorStatus {
        QString content;
        QString type;
        QString url;
        qint64 createdAt = 0;
    };
    struct RelayInfo {
        QString url;
        QString name;
        QString description;
        QString contact;
        QString software;
        QString version;
        QString icon;
        QString pubkey;
        QVariantList supportedNips;
        bool authRequired = false;
        bool paymentRequired = false;
        bool restrictedWrites = false;
        bool loaded = false;
        QString error;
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
    QString richContentFor(const nostr::Event &event) const;
    QString richContentFor(const QString &content) const;
    QString longFormHtmlFor(const QString &markdown) const;
    QHash<QString, QString> emojiMapFor(const nostr::Event &event) const;
    void scheduleEmojiRequest();
    void requestEmojiSets();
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
    void ingestReaction(const nostr::Event &event);
    void ingestDeletion(const nostr::Event &event);
    void ingestRepost(const nostr::Event &event);
    void ingestLongForm(const nostr::Event &event);
    void ingestRelayList(const nostr::Event &event);
    void ingestDmInbox(const nostr::Event &event);
    void ingestList(const nostr::Event &event);
    void ingestBadgeDefinition(const nostr::Event &event);
    void ingestBadgeAward(const nostr::Event &event);
    void ingestProfileBadges(const nostr::Event &event);
    void ingestStatus(const nostr::Event &event);
    void reindexLoadedEvents();
    bool isBookmarkedEvent(const nostr::Event &event) const;
    bool isProtectedEvent(const nostr::Event &event) const;
    QVariantMap highlightSourceFor(const nostr::Event &event) const;
    QVariantMap bridgedFromFor(const nostr::Event &event) const;
    QVariantMap fileMetaFor(const nostr::Event &event) const;
    bool publishListEvent(int kind, const QList<QStringList> &publicTags,
                          const QList<QStringList> &privateTags = {});
    void scheduleBadgeRequest();
    void requestBadgeAssets();
    void scheduleStatusRequest();
    void requestStatuses();
    void clearIdentityLists();
    void subscribeBookmarks();
    void indexEventMeta(const nostr::Event &event);
    bool isDeleted(const QString &id) const;
    bool isExpired(const nostr::Event &event) const;
    void applyDeletion(const QString &targetId, const QString &author);
    QVariantList reactionSummary(const QString &noteId) const;
    void scheduleVerification();
    void runVerification();
    void fetchRelayInfo(const QString &url);
    bool publishEventWithTags(nostr::Event *event, QList<QStringList> tags, int kind,
                              const QString &content = {});
    void registerPendingEvent(const nostr::Event &event);
    void finishExtraEvent(bool ok, const QString &message);
    QString repostTargetId(const nostr::Event &event) const;
    QString quotedNoteId(const QString &content) const;
    PrivateNote decryptPrivateNote(const nostr::Event &event) const;
    void applyContactState(const QList<QStringList> &tags, const QString &content, qint64 createdAt);
    void rebuildFeed();
    bool includeInFeed(const nostr::Event &event) const;
    QVariantMap noteToMap(const nostr::Event &event) const;
    void pruneEvents(const QString &keepId = QString());

    // NIP-01 addressable events: one version per kind, pubkey, and d tag.
    bool shouldReplaceAddressable(const nostr::Event &event) const;
    void removeAddressableVersions(const nostr::Event &event);
    void deleteAddressable(const QStringList &tag, const QString &author, qint64 deletedAt);
    QString addressOfEvent(const nostr::Event &event) const;

    // Compose helpers: NIP-27 mentions and quotes, NIP-30 emoji, NIP-14/36.
    void addComposeTags(const QString &content, QList<QStringList> *tags) const;
    void addAttachmentTags(const QString &content, const QVariantList &attachments,
                           QList<QStringList> *tags) const;
    void ingestBlossomServers(const nostr::Event &event);
    void applyBlossomList(const nostr::Event &event);
    void cancelUpload();
    QString firstRelayHint() const;
    void sendRelayAuth(const QString &url, const QString &challenge);
    bool publishDmInbox();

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
    QStringList m_blossomServers;
    qint64 m_blossomAt = 0;
    QNetworkReply *m_uploadReply = nullptr;
    bool m_uploading = false;
    qreal m_uploadProgress = 0;

    QHash<QString, nostr::Event> m_events;
    QHash<QString, Profile> m_profiles;
    QHash<QString, ContactState> m_contacts;
    QHash<QString, LinkPreview> m_linkPreviews;
    QHash<QString, QList<Reaction>> m_reactions;
    QHash<QString, qint64> m_repostedAt;
    QSet<QString> m_deleted;
    QHash<QString, QString> m_deletedBy;
    QSet<QString> m_ownDeletions;
    QHash<QString, RelayInfo> m_relayInfo;
    QHash<QString, QNetworkReply *> m_relayInfoReplies;
    QStringList m_relayList;
    QList<QStringList> m_relayListTags;
    qint64 m_relayListAt = 0;
    QSet<QString> m_pendingReactions;
    QString m_pendingExtraId;
    nostr::Event m_pendingExtra;
    int m_pendingExtraRejects = 0;
    QString m_pendingExtraError;
    QHash<QString, QString> m_customEmoji;
    QHash<QString, QString> m_verifiedNip05;
    QSet<QString> m_rejectedNip05;
    QSet<QString> m_verifyingNip05;
    QHash<QString, QNetworkReply *> m_verifyReplies;
    QString m_searchQuery;
    QString m_feedSubIdBeforeSearch;
    QHash<QString, QNetworkReply *> m_linkReplies;
    QSet<QString> m_linkAttempted;
    mutable QHash<QString, QString> m_shortNpubCache;
    QHash<QString, QStringList> m_dmInbox;
    QSet<QString> m_deletedAddresses;
    QHash<QString, QString> m_lastAuthChallenge;
    QString m_dmSubId;
    QString m_emojiSubId;
    QString m_lastEmojiSignature;

    // NIP-51 lists, NIP-58 badges, NIP-38 statuses, NIP-22 comments.
    QSet<QString> m_muted;
    QList<QStringList> m_muteTags;
    QList<QStringList> m_mutePrivateTags;
    qint64 m_muteAt = 0;
    QList<QStringList> m_bookmarkItems;
    QList<QStringList> m_bookmarkPrivateItems;
    qint64 m_bookmarkAt = 0;
    bool m_bookmarkMode = false;
    QHash<QString, BadgeDefinition> m_badges;
    QHash<QString, BadgeAward> m_badgeAwards;
    QHash<QString, QList<QPair<QString, QString>>> m_profileBadges;
    QHash<QString, qint64> m_profileBadgesAt;
    QHash<QString, AuthorStatus> m_statuses;
    QString m_badgeSubId;
    QString m_badgeDefSubId;
    QString m_badgeAwardSubId;
    QString m_lastBadgeSignature;
    QString m_statusSubId;
    QString m_lastStatusSignature;
    QString m_profilePubkey;
    QString m_commentTargetId;
    QString m_commentTargetPubkey;
    QList<QStringList> m_commentTags;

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
    int m_replyKind = 1;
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
    QSet<QString> m_pendingEventIds;
    QSet<QString> m_feedEventIds;
    QSet<QString> m_pendingFeedIds;
    QTimer m_loadingTimer;
    QTimer m_metaTimer;
    QTimer m_refTimer;
    QTimer m_emojiTimer;
    QTimer m_linkTimer;
    QTimer m_flashTimer;
    QTimer m_publishTimer;
    QTimer m_contactTimer;
    QTimer m_verifyTimer;
    QTimer m_badgeTimer;
    QTimer m_statusTimer;
    QNetworkAccessManager m_network;
};

