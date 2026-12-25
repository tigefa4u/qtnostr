// qtnostr — read and write Nostr notes from the keyboard.

#include <QDateTime>
#include <QGuiApplication>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>

#include "backend.h"
#include "cli.h"
#include "nostr_crypto.h"
#include "nostr_event.h"
#include "theme.h"
#include "translator.h"

namespace {

QString hexKey(const char *pair) {
    return QString::fromLatin1(QByteArray(64, pair[0]));
}

void seedDemo(Backend &backend) {
    using namespace nostr;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QByteArray me = hexToBytes(hexKey("10"));
    const QByteArray nora = hexToBytes(hexKey("21"));
    const QByteArray tomas = hexToBytes(hexKey("32"));
    const QByteArray mira = hexToBytes(hexKey("43"));

    auto pubkeyOf = [](const QByteArray &seckey) {
        QByteArray pubkey;
        derivePubkey(seckey, &pubkey);
        return bytesToHex(pubkey);
    };
    auto addProfile = [&](const QByteArray &seckey, const QString &name, const QString &displayName,
                          const QString &about, const QString &nip05) {
        QJsonObject meta;
        meta.insert(QStringLiteral("name"), name);
        meta.insert(QStringLiteral("display_name"), displayName);
        meta.insert(QStringLiteral("about"), about);
        meta.insert(QStringLiteral("nip05"), nip05);
        const Event event = Event::createSigned(
            0, QString::fromUtf8(QJsonDocument(meta).toJson(QJsonDocument::Compact)), {}, seckey,
            now - 3 * 86400);
        backend.ingestEvent(event.toJson());
    };
    auto addNote = [&](const QByteArray &seckey, const QString &content, qint64 agoSeconds) {
        const Event event = Event::createSigned(1, content, {}, seckey, now - agoSeconds);
        backend.ingestEvent(event.toJson());
    };

    backend.importIdentity(encodeNsec(me));
    addProfile(me, QStringLiteral("alex"), QStringLiteral("Alex Rowe"),
               QStringLiteral("Making small, calm tools for the desktop."),
               QStringLiteral("alex@example.com"));
    addProfile(nora, QStringLiteral("nora"), QStringLiteral("Nora Lind"),
               QStringLiteral("Typography and small tools. Building calm software."),
               QStringLiteral("nora@example.com"));
    addProfile(tomas, QStringLiteral("tomas"), QStringLiteral("Tomas Rivera"),
               QStringLiteral("Self-hosting, relays, and long walks."),
               QStringLiteral("tomas@example.com"));
    addProfile(mira, QStringLiteral("mira"), QStringLiteral("Mira Okafor"),
               QStringLiteral("Security notes for people who would rather not think about keys."),
               QStringLiteral("mira@example.com"));

    addNote(nora,
            QStringLiteral("Reading the timeline from the keyboard is a different habit: no infinite scroll, no unread badges. Just notes, one at a time.\n\nWhat are you all building this week?"),
            120);
    addNote(tomas,
            QStringLiteral("Spent the morning moving my small tools to Omarchy. The theme follows the desktop, the language follows the region, and every window opens at the same speed. It feels like the machine got out of the way."),
            900);
    addNote(mira,
            QStringLiteral("A reminder for anyone new to Nostr: your key is your account. Back up the nsec somewhere safe, and never paste it into a website that asks for it."),
            4200);
    addNote(me,
            QStringLiteral("Trying out my own client today. The whole protocol fits in a few hundred lines once the crypto is out of the way: send an EVENT, wait for OK, read the REQ stream back."),
            8000);
    addNote(nora,
            QStringLiteral("Typography tip: set one measure, one line-height, and resist the urge to center everything. The same goes for a timeline."),
            14400);
    addNote(tomas,
            QStringLiteral("Relays are cheap to run and easy to replace. Follow people, not servers."),
            36000);
    addNote(tomas,
            QStringLiteral("A note with a link and media: https://nostr.com\n\n"
                           "https://placehold.co/640x360.png\n"
                           "https://example.com/clip.mp4"),
            30);

    // A NIP-21 reference to another demo note, so the reference card shows
    // without a relay connection.
    const Event referenced = Event::createSigned(
        1, QStringLiteral("Relays are cheap to run and easy to replace. Follow people, not servers."),
        {}, tomas, now - 36000);
    backend.ingestEvent(referenced.toJson());
    const QString nevent = QStringLiteral("nostr:")
                           + encodeNevent(hexToBytes(referenced.id), {}, hexToBytes(pubkeyOf(tomas)));
    addNote(nora, QStringLiteral("A note worth reading again: %1").arg(nevent), 60);

    QString dmCipher;
    if (nip04Encrypt(QStringLiteral("Are we still on for the walk at 5?"), nora,
                     nostr::hexToBytes(pubkeyOf(me)), &dmCipher)) {
        const Event dm = Event::createSigned(
            4, dmCipher, {{QStringLiteral("p"), pubkeyOf(me)}}, nora, now - 45);
        backend.ingestEvent(dm.toJson());
    }

    const Event contacts = Event::createSigned(
        3, QString(), {{QStringLiteral("p"), pubkeyOf(nora)}, {QStringLiteral("p"), pubkeyOf(tomas)}}, me,
        now - 86400);
    backend.ingestEvent(contacts.toJson());
    backend.clearStatus();
}

} // namespace

int main(int argc, char *argv[]) {
    QStringList rawArguments;
    for (int i = 1; i < argc; ++i)
        rawArguments << QString::fromLocal8Bit(argv[i]);
    // Headless commands still use QGuiApplication for the backend, so give
    // them the offscreen platform before Qt connects to a display.
    const bool gui = Cli::wantsGui(rawArguments) || qEnvironmentVariableIsSet("OMARCHY_LOOK_SCREENSHOT");
    if (!gui)
        qputenv("QT_QPA_PLATFORM", "offscreen");

    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("qtnostr"));
    app.setApplicationDisplayName(QStringLiteral("Qtnostr"));
    app.setApplicationVersion(QStringLiteral("0.1.0"));

    if (!gui)
        return Cli::run(rawArguments);

    // Matches the window to qtnostr.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon. The compiled-in copy covers
    // a run from build/, and needs qt6-svg's icon engine.
    app.setDesktopFileName(QStringLiteral("qtnostr"));
    app.setWindowIcon(QIcon::fromTheme(QStringLiteral("qtnostr"), QIcon(QStringLiteral(":/qtnostr.svg"))));

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    Theme theme;

    // QTNOSTR_DEMO shows sample notes without touching the user's identity or
    // the network, for screenshots and for trying the window offline.
    const bool demo = qEnvironmentVariableIsSet("QTNOSTR_DEMO");
    QTemporaryDir demoDirectory;
    Backend backend(demo ? demoDirectory.path() + QStringLiteral("/config") : QString(),
                    demo ? demoDirectory.path() + QStringLiteral("/state") : QString());
    if (demo) {
        seedDemo(backend);
    } else {
        backend.start();
    }

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    QObject::connect(&translator, &Translator::changed, &backend, &Backend::retranslate);
    engine.rootContext()->setContextProperty(QStringLiteral("translator"), &translator);
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
    engine.rootContext()->setContextProperty(QStringLiteral("demo"), demo);
    engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
    if (engine.rootObjects().isEmpty()) {
        fprintf(stderr, "qtnostr could not open its window.\n");
        return 1;
    }

    // `omarchy agent look app` runs the app offscreen with these set, to see
    // the window without a display: size it to OMARCHY_LOOK_SIZE when given,
    // press the keys in OMARCHY_LOOK_KEYS through the window's Shortcuts,
    // save it once it has settled, and quit.
    if (const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT"); !shot.isEmpty()) {
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
            window && size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [&engine, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : engine.rootObjects().constFirst()->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") == 0
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        break;
                    }
                }
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS")
                              ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS")
                              : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [&engine, shot] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()))
                window->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }

    return app.exec();
}
