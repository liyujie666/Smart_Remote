#include "relayserver.h"
#include "relayprotocol.h"
#include <QCoreApplication>
#include <QCommandLineParser>
#include <QTextStream>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCommandLineParser parser;
    parser.setApplicationDescription("Smart Remote TCP relay. Set SMART_REMOTE_RELAY_KEY to a 64-digit hex secret.");
    parser.addHelpOption();
    parser.addOption({"bind", "Listen IPv4 address", "address", "127.0.0.1"});
    parser.addOption({"port", "Listen TCP port", "port", QString::number(relay::Port)});
    parser.addOption({"generate-key", "Print a random access key and exit"});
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
    if (key.size() != 32 || key.toHex() != text || !port || address.protocol() != QAbstractSocket::IPv4Protocol) {
        err << "Invalid IPv4, port or SMART_REMOTE_RELAY_KEY. Use --help." << Qt::endl;
        return 2;
    }
    RelayServer server(key);
    if (!server.listen(address, port)) {
        err << server.errorString() << Qt::endl;
        return 1;
    }
    out << "Smart Remote relay listening at " << address.toString() << ":" << port << Qt::endl;
    return app.exec();
}
