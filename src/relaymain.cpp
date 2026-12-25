#include "relayserver.h"
#include "relayprotocol.h"
#include "directory.h"
#include "identity.h"
#include "punch.h"
#include <QCoreApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationVersion(SMART_REMOTE_VERSION);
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
    parser.addOption({"data", "Private server data directory (default: current user's app data)", "directory"});
    parser.addOption({"check", "Test the hub with temporary data, close listeners and exit"});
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
    const bool hub = parser.isSet("hub") || parser.isSet("check");
    if (((!hub || !text.isEmpty()) && (key.size() != 32 || key.toHex() != text))
        || !port || address.protocol() != QAbstractSocket::IPv4Protocol) {
        err << "Invalid IPv4, port or SMART_REMOTE_RELAY_KEY. Use --help." << Qt::endl;
        return 2;
    }
    RelayServer server(key);
    if (!server.listen(address, port)) {
        err << server.errorString() << Qt::endl;
        return 1;
    }
    out << "Smart Remote relay listening at " << address.toString() << ":" << port << Qt::endl;
    if (!hub) return app.exec();

    if ((QSslSocket::activeBackend() != "openssl" && !QSslSocket::setActiveBackend("openssl"))
        || !QSslSocket::supportsSsl()) {
        err << "Qt OpenSSL backend unavailable." << Qt::endl;
        return 1;
    }
    std::unique_ptr<QTemporaryDir> scratch;
    QString path = parser.value("data");
    if (parser.isSet("check")) {
        scratch = std::make_unique<QTemporaryDir>();
        if (!scratch->isValid()) return 1;
        path = scratch->path();
    } else if (path.isEmpty()) {
        path = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/hub";
    }
    const QDir data(path);
    const quint16 signalPort = parser.value("signal-port").toUShort();
    Identity identity;
    PunchServer punch;
    Directory directory(server, punch);
    directory.registrationLocalOnly = parser.isSet("register-local");
    directory.registrationOpen = parser.isSet("allow-register") || directory.registrationLocalOnly;
    const bool missingIdentity = (data.exists("accounts.json") || data.exists("accounts.sqlite3"))
        && !data.exists("identity.pem");
    if (!signalPort || missingIdentity || !data.mkpath(".") || !identity.open(data.filePath("identity.pem"))) {
        err << "Check --signal-port and private server identity in " << data.absolutePath() << Qt::endl;
        return 1;
    }
    if (!directory.setup(data.filePath("accounts.json"), identity.certificate, identity.key) ||
        !directory.listen(address, signalPort) || !punch.bind(address, signalPort)) {
        err << "Cannot start hub. Check account database, lock and TCP/UDP ports. "
            << directory.errorString() << Qt::endl;
        return 1;
    }
    out << "Account hub TCP+UDP " << address.toString() << ":" << signalPort << Qt::endl;
    if (parser.isSet("check")) {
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
