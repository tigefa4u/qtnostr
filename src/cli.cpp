#include "cli.h"

#include "backend.h"
#include "relaypool.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QTextStream>
#include <QUrl>
#include <QVariantMap>

namespace {

struct Options {
    bool json = false;
    bool force = false;
    bool secret = false;
    QStringList positional;
};

bool parseOptions(const QStringList &arguments, Options *options, QString *error) {
    bool afterSeparator = false;
    for (const QString &argument : arguments) {
        if (afterSeparator) {
            options->positional << argument;
        } else if (argument == QLatin1String("--")) {
            afterSeparator = true;
        } else if (argument == QLatin1String("--json")) {
            options->json = true;
        } else if (argument == QLatin1String("--force")) {
            options->force = true;
        } else if (argument == QLatin1String("--secret")) {
            options->secret = true;
        } else if (argument.startsWith(QLatin1Char('-'))) {
            *error = QStringLiteral("Unknown option: %1").arg(argument);
            return false;
        } else {
            options->positional << argument;
        }
    }
    return true;
}

int fail(const QString &message) {
    QTextStream(stderr) << "qtnostr: " << message << '\n';
    return 1;
}

void printJson(const QJsonObject &object) {
    QTextStream(stdout) << QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)) << '\n';
}

void printJson(const QJsonArray &array) {
    QTextStream(stdout) << QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)) << '\n';
}

Backend *makeBackend() {
    return new Backend(qEnvironmentVariable("QTNOSTR_CONFIG_DIR"), qEnvironmentVariable("QTNOSTR_STATE_DIR"));
}

QJsonArray relaysJson(const Backend &backend) {
    QJsonArray array;
    for (const QVariant &value : backend.relays()) {
        const QVariantMap entry = value.toMap();
        array.append(QJsonObject{{QStringLiteral("url"), entry.value(QStringLiteral("url")).toString()},
                                 {QStringLiteral("connected"), entry.value(QStringLiteral("connected")).toBool()},
                                 {QStringLiteral("state"), entry.value(QStringLiteral("state")).toString()}});
    }
    return array;
}

QJsonObject identityJson(const Backend &backend, bool includeSecret) {
    QJsonObject object;
    object.insert(QStringLiteral("hasIdentity"), backend.hasIdentity());
    if (!backend.hasIdentity())
        return object;
    object.insert(QStringLiteral("pubkey"), backend.pubkey());
    object.insert(QStringLiteral("npub"), backend.npub());
    object.insert(QStringLiteral("displayName"), backend.displayName());
    object.insert(QStringLiteral("readOnly"), backend.readOnly());
    object.insert(QStringLiteral("canPublish"), backend.canPublish());
    if (includeSecret && backend.canPublish())
        object.insert(QStringLiteral("nsec"), backend.nsec());
    return object;
}

int printIdentity(const Backend &backend, const Options &options) {
    if (options.json) {
        printJson(identityJson(backend, options.secret));
        return 0;
    }
    if (!backend.hasIdentity()) {
        QTextStream(stdout) << "No identity.\n";
        return 0;
    }
    QTextStream out(stdout);
    out << "npub: " << backend.npub() << '\n';
    out << "pubkey: " << backend.pubkey() << '\n';
    out << "name: " << backend.displayName() << '\n';
    out << "read-only: " << (backend.readOnly() ? "yes" : "no") << '\n';
    if (options.secret && backend.canPublish())
        out << "nsec: " << backend.nsec() << '\n';
    return 0;
}

int identityCommand(QStringList arguments) {
    QString subcommand = QStringLiteral("show");
    if (!arguments.isEmpty() && !arguments.first().startsWith(QLatin1Char('-')))
        subcommand = arguments.takeFirst();
    Options options;
    QString error;
    if (!parseOptions(arguments, &options, &error))
        return fail(error);
    if (subcommand != QLatin1String("show") && subcommand != QLatin1String("generate")
        && subcommand != QLatin1String("import") && subcommand != QLatin1String("logout"))
        return fail(QStringLiteral("Unknown identity command: %1").arg(subcommand));

    Backend *backend = makeBackend();
    struct Cleanup {
        Backend *backend;
        ~Cleanup() { delete backend; }
    } cleanup{backend};

    if (subcommand == QLatin1String("show")) {
        if (!options.positional.isEmpty())
            return fail(QStringLiteral("identity show takes no arguments."));
        return printIdentity(*backend, options);
    }
    if (subcommand == QLatin1String("generate")) {
        if (!options.positional.isEmpty())
            return fail(QStringLiteral("identity generate takes no arguments."));
        if (backend->hasIdentity() && !options.force)
            return fail(QStringLiteral("An identity already exists. Pass --force to replace it."));
        if (!backend->generateIdentity())
            return fail(QStringLiteral("Couldn't create an identity."));
        backend->flushState();
        if (!backend->error().isEmpty())
            return fail(backend->error());
        return printIdentity(*backend, options);
    }
    if (subcommand == QLatin1String("import")) {
        if (options.positional.size() != 1)
            return fail(QStringLiteral("Usage: qtnostr identity import <nsec|npub|hex> [--force] [--json] [--secret]"));
        if (backend->hasIdentity() && !options.force)
            return fail(QStringLiteral("An identity already exists. Pass --force to replace it."));
        if (!backend->importIdentity(options.positional.first()))
            return fail(backend->error());
        backend->flushState();
        if (!backend->error().isEmpty())
            return fail(backend->error());
        return printIdentity(*backend, options);
    }
    // logout
    if (!options.positional.isEmpty())
        return fail(QStringLiteral("identity logout takes no arguments."));
    if (!backend->hasIdentity())
        return printIdentity(*backend, options);
    if (!options.force)
        return fail(QStringLiteral("Logging out removes the identity from this computer. Pass --force to confirm."));
    backend->logout();
    backend->flushState();
    if (!backend->error().isEmpty())
        return fail(backend->error());
    return printIdentity(*backend, options);
}

int relaysCommand(QStringList arguments) {
    QString subcommand = QStringLiteral("list");
    if (!arguments.isEmpty() && !arguments.first().startsWith(QLatin1Char('-')))
        subcommand = arguments.takeFirst();
    Options options;
    QString error;
    if (!parseOptions(arguments, &options, &error))
        return fail(error);
    if (subcommand != QLatin1String("list") && subcommand != QLatin1String("add")
        && subcommand != QLatin1String("remove"))
        return fail(QStringLiteral("Unknown relays command: %1").arg(subcommand));

    Backend *backend = makeBackend();
    struct Cleanup {
        Backend *backend;
        ~Cleanup() { delete backend; }
    } cleanup{backend};

    if (subcommand == QLatin1String("list")) {
        if (!options.positional.isEmpty())
            return fail(QStringLiteral("relays list takes no arguments."));
        if (options.json) {
            printJson(relaysJson(*backend));
            return 0;
        }
        QTextStream out(stdout);
        for (const QVariant &value : backend->relays()) {
            const QVariantMap entry = value.toMap();
            out << entry.value(QStringLiteral("url")).toString() << " (" << entry.value(QStringLiteral("state")).toString()
                << ")\n";
        }
        return 0;
    }
    if (options.positional.size() != 1)
        return fail(QStringLiteral("Usage: qtnostr relays %1 <url> [--json]").arg(subcommand));
    QUrl normalized;
    const QString normalizedError = RelayPool::normalizeRelayUrl(options.positional.first(), &normalized);
    if (!normalizedError.isEmpty())
        return fail(normalizedError);
    const QString url = normalized.toString();
    if (subcommand == QLatin1String("add")) {
        if (!backend->addRelay(url))
            return fail(backend->error());
        if (options.json) {
            printJson(QJsonObject{{QStringLiteral("added"), url}, {QStringLiteral("relays"), relaysJson(*backend)}});
        } else {
            QTextStream(stdout) << "Added " << url << '\n';
        }
        return 0;
    }
    bool present = false;
    for (const QVariant &value : backend->relays())
        present = present || value.toMap().value(QStringLiteral("url")).toString() == url;
    if (!present)
        return fail(QStringLiteral("That relay is not in the list: %1").arg(url));
    backend->removeRelay(url);
    if (!backend->error().isEmpty())
        return fail(backend->error());
    if (options.json) {
        printJson(QJsonObject{{QStringLiteral("removed"), url}, {QStringLiteral("relays"), relaysJson(*backend)}});
    } else {
        QTextStream(stdout) << "Removed " << url << '\n';
    }
    return 0;
}

int postCommand(const QStringList &arguments) {
    Options options;
    QString error;
    if (!parseOptions(arguments, &options, &error))
        return fail(error);
    if (options.positional.size() != 1)
        return fail(QStringLiteral("Usage: qtnostr post <text> [--json]"));

    Backend *backend = makeBackend();
    struct Cleanup {
        Backend *backend;
        ~Cleanup() { delete backend; }
    } cleanup{backend};
    if (!backend->canPublish()) {
        return fail(backend->readOnly() ? QStringLiteral("This is a read-only identity. Import an nsec key to publish.")
                                        : QStringLiteral("Create or import an identity first."));
    }
    const QString text = options.positional.first().trimmed();
    if (text.isEmpty())
        return fail(QStringLiteral("Nothing to publish yet."));

    backend->start();
    if (!backend->waitForConnected(8000))
        return fail(QStringLiteral("No relays are connected. Check your connection and try again."));
    if (!backend->publishNote(text))
        return fail(backend->error());
    const bool ok = backend->waitForPublish(15000);
    backend->flushState();
    if (!ok)
        return fail(backend->error().isEmpty() ? QStringLiteral("Publishing failed.") : backend->error());
    const QString id = backend->selectedNote().value(QStringLiteral("id")).toString();
    if (options.json) {
        printJson(QJsonObject{{QStringLiteral("ok"), true},
                              {QStringLiteral("id"), id},
                              {QStringLiteral("note"), backend->noteFor(id)},
                              {QStringLiteral("content"), text}});
    } else {
        QTextStream out(stdout);
        out << "Published " << backend->noteFor(id) << "\n";
        out << "id: " << id << '\n';
    }
    return 0;
}

int skillCommand(const QStringList &arguments) {
    Options options;
    QString error;
    if (!parseOptions(arguments, &options, &error))
        return fail(error);
    if (options.positional.size() != 1 || options.positional.first() != QLatin1String("install"))
        return fail(QStringLiteral("Usage: qtnostr skill install [--json]"));

    QFile bundled(QStringLiteral(":/skill/SKILL.md"));
    if (!bundled.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("The bundled agent skill is missing."));
    const QByteArray contents = bundled.readAll();

    const QString directory = QDir::homePath() + QStringLiteral("/.agents/skills/qtnostr");
    const QString path = directory + QStringLiteral("/SKILL.md");
    if (!QDir().mkpath(directory))
        return fail(QStringLiteral("Couldn't create %1.").arg(directory));
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(contents) < 0 || !file.commit())
        return fail(QStringLiteral("Couldn't write %1.").arg(path));
    if (options.json)
        printJson(QJsonObject{{QStringLiteral("installed"), path}});
    else
        QTextStream(stdout) << "Installed " << path << '\n';
    return 0;
}

void printHelp() {
    QTextStream out(stdout);
    out << "qtnostr — read and write Nostr notes from the keyboard\n\n"
           "Usage:\n"
           "  qtnostr [open]                       Open the window\n"
           "  qtnostr identity show [--json] [--secret]\n"
           "  qtnostr identity generate [--force] [--json] [--secret]\n"
           "  qtnostr identity import <key> [--force] [--json] [--secret]\n"
           "  qtnostr identity logout --force [--json]\n"
           "  qtnostr relays list [--json]\n"
           "  qtnostr relays add <url> [--json]\n"
           "  qtnostr relays remove <url> [--json]\n"
           "  qtnostr post <text> [--json]\n"
           "  qtnostr skill install [--json]\n"
           "  qtnostr --help\n"
           "  qtnostr --version\n\n"
           "Environment:\n"
           "  QTNOSTR_CONFIG_DIR  Where relays are saved\n"
           "  QTNOSTR_STATE_DIR   Where the identity, contacts, and cache are saved\n";
}

} // namespace

bool Cli::wantsGui(const QStringList &arguments) {
    return arguments.isEmpty() || arguments.first() == QLatin1String("open");
}

int Cli::run(const QStringList &arguments) {
    if (arguments.isEmpty())
        return 0;
    const QString first = arguments.first();
    if (first == QLatin1String("--help") || first == QLatin1String("-h")) {
        printHelp();
        return 0;
    }
    if (first == QLatin1String("--version")) {
        QTextStream(stdout) << "qtnostr " << QCoreApplication::applicationVersion() << '\n';
        return 0;
    }
    if (first == QLatin1String("identity"))
        return identityCommand(arguments.mid(1));
    if (first == QLatin1String("relays"))
        return relaysCommand(arguments.mid(1));
    if (first == QLatin1String("post"))
        return postCommand(arguments.mid(1));
    if (first == QLatin1String("skill"))
        return skillCommand(arguments.mid(1));
    return fail(QStringLiteral("Unknown command: %1. Run qtnostr --help.").arg(first));
}
