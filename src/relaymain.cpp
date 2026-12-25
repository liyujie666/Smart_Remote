#include "relayserver.h"
#include "relayprotocol.h"
#include "directory.h"
#include "hubstore.h"
#include "identity.h"
#include "punch.h"
#include <QCoreApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>
#ifdef Q_OS_UNIX
#include <QTimer>
#include <csignal>
#include <sys/stat.h>

namespace {
volatile std::sig_atomic_t stopping = 0;
void requestStop(int) { stopping = 1; }
}
#endif

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationVersion(SMART_REMOTE_VERSION);
#ifdef Q_OS_UNIX
    // Never leave the SQLite files or journal readable to other users.
    umask(0077);
    std::signal(SIGTERM, requestStop);
    std::signal(SIGINT, requestStop);
    QTimer shutdown;
    QObject::connect(&shutdown, &QTimer::timeout, &app, [] {
        if (stopping) QCoreApplication::quit();
    });
    shutdown.start(250);
#endif
    QCommandLineParser parser;
    parser.setApplicationDescription("Smart Remote account hub and TCP relay. "
        "Set SMART_REMOTE_RELAY_KEY for manual relay invitations.");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({"bind", "Listen IPv4 address", "address", "127.0.0.1"});
    parser.addOption({"port", "Listen TCP port", "port", QString::number(relay::Port)});
    parser.addOption({"generate-key", "Print a random access key and exit"});
    parser.addOption({"hub", "Run the TLS account directory and UDP rendezvous alongside the relay"});
    parser.addOption({"allow-register", "Allow new accounts while this hub runs"});
    parser.addOption({"register-local", "Accept new registrations only from the server's own IP"});
    parser.addOption({"signal-port", "Hub TCP and UDP port", "number", "45875"});
    parser.addOption({"login-days", "Saved login lifetime in days (0 disables automatic login, maximum 365)", "days", "7"});
    parser.addOption({"data", "Private server data directory (default: current user's app data)", "directory"});
    parser.addOption({"check", "Test the hub with temporary data, close listeners and exit"});
    parser.addOption({"verify-data", "Check an existing nonempty hub database and identity without listening"});
    parser.addOption({"require-pin", "Require an existing nonempty --data directory with this certificate SHA-256", "hex"});
    parser.process(app);
    QTextStream out(stdout), err(stderr);
    if (parser.isSet("generate-key")) {
        out << relay::nonce().toHex() << Qt::endl;
        return 0;
    }
    const auto text = qgetenv("SMART_REMOTE_RELAY_KEY").trimmed().toLower();
    const auto key = QByteArray::fromHex(text);
    const QHostAddress address(parser.value("bind"));
    const quint16 port = parser.value("port").toUShort();
    const bool verify = parser.isSet("verify-data");
    const bool checking = parser.isSet("check");
    const bool existing = verify || parser.isSet("require-pin");
    const auto expectedPin = parser.value("require-pin").toLower();
    const bool hub = parser.isSet("hub") || checking || verify;
    if ((existing && (!hub || checking || parser.value("data").isEmpty())) ||
        (parser.isSet("require-pin") && (expectedPin.size() != 64 ||
            QByteArray::fromHex(expectedPin.toLatin1()).toHex() != expectedPin.toLatin1()))) {
        err << "Use --verify-data or --hub with --data and a valid --require-pin (64 hex digits)."
            << Qt::endl;
        return 2;
    }
    if (((!hub || !text.isEmpty()) && (key.size() != 32 || key.toHex() != text))
        || !port || address.protocol() != QAbstractSocket::IPv4Protocol) {
        err << "Invalid IPv4, port or SMART_REMOTE_RELAY_KEY. Use --help." << Qt::endl;
        return 2;
    }
    RelayServer server(key);
    const auto listenRelay = [&] {
        if (!server.listen(address, port)) {
            err << server.errorString() << Qt::endl;
            return false;
        }
        out << "Smart Remote relay listening at " << address.toString() << ":" << port << Qt::endl;
        return true;
    };
    if (!hub) return listenRelay() ? app.exec() : 1;

    if ((QSslSocket::activeBackend() != "openssl" && !QSslSocket::setActiveBackend("openssl"))
        || !QSslSocket::supportsSsl()) {
        err << "Qt OpenSSL backend unavailable." << Qt::endl;
        return 1;
    }
    std::unique_ptr<QTemporaryDir> scratch;
    QString path = parser.value("data");
    if (checking) {
        scratch = std::make_unique<QTemporaryDir>();
        if (!scratch->isValid()) return 1;
        path = scratch->path();
    } else if (path.isEmpty()) {
        path = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/hub";
    }
    const QDir data(path);
    const quint16 signalPort = parser.value("signal-port").toUShort();
    Identity identity;
    const bool missingIdentity = (data.exists("accounts.json") || data.exists("accounts.sqlite3"))
        && !data.exists("identity.pem");
    if (!signalPort || missingIdentity || (!existing && !data.mkpath(".")) ||
        !identity.open(data.filePath("identity.pem"), !existing)) {
        err << "Check --signal-port and private server identity in " << data.absolutePath() << Qt::endl;
        return 1;
    }
    if (existing && ((!expectedPin.isEmpty() && expectedPin != identity.pin()) ||
                     !data.exists("accounts.sqlite3"))) {
        err << "Hub certificate fingerprint mismatch or accounts.sqlite3 missing. No data initialized." << Qt::endl;
        return 1;
    }
    const auto dbPath = data.filePath("accounts.json");
    if (verify) {
        HubStore db;
        if (!db.open(dbPath, HubStore::OpenMode::Verify)) {
            err << "Cannot verify hub. Check database integrity, account count and lock." << Qt::endl;
            return 1;
        }
        qsizetype bindings = 0;
        for (const auto &account : db.accounts()) bindings += account.devices.size();
        out << "Verified hub: accounts=" << db.accounts().size() << " bindings=" << bindings
            << Qt::endl << identity.pin() << Qt::endl;
        return 0;
    }
    PunchServer punch;
    Directory directory(server, punch);
    bool daysOk = false;
    const auto days = parser.value("login-days").toInt(&daysOk);
    if (!daysOk || days < 0 || days > 365) {
        err << "Use --login-days with an integer from 0 to 365." << Qt::endl;
        return 2;
    }
    directory.loginLifetimeMs = days * Directory::DayMs;
    directory.registrationLocalOnly = parser.isSet("register-local");
    directory.registrationOpen = parser.isSet("allow-register") || directory.registrationLocalOnly;
    if (!directory.setup(dbPath, identity.certificate, identity.key, existing) ||
        !listenRelay() || !directory.listen(address, signalPort) || !punch.bind(address, signalPort)) {
        err << "Cannot start hub. Check account database, lock and TCP/UDP ports. "
            << directory.errorString() << Qt::endl;
        return 1;
    }
    out << "Account hub TCP+UDP " << address.toString() << ":" << signalPort << Qt::endl;
    if (checking) {
        out << "Temporary hub check passed." << Qt::endl;
        return 0;
    }
    out << "Data: " << data.absolutePath() << Qt::endl
        << "Database: accounts.sqlite3 (keep identity.pem and the legacy accounts.json backup)" << Qt::endl
        << "Registration: " << (directory.registrationLocalOnly ? "server PC only" :
                                 directory.registrationOpen ? "OPEN" : "closed") << Qt::endl
        << "Server SHA-256 fingerprint (copy to both clients):" << Qt::endl
        << identity.pin() << Qt::endl;
    return app.exec();
}
