#include "account.h"
#include "callroute.h"
#include "session.h"
#include "relayprotocol.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QRegularExpression>
#include <QSettings>
#include <QSslConfiguration>
#include <QSysInfo>
#include <algorithm>
#include <utility>

namespace {
QString hex(const QByteArray &bytes) { return QString::fromLatin1(bytes.toHex()); }
constexpr int LineLimit = 65536;
bool validName(const QString &name)
{
    static const QRegularExpression unsafe(R"([\p{Cc}\p{Cf}\p{Zl}\p{Zp}<>&])");
    return !name.isEmpty() && name.size() <= 48 && name == name.trimmed()
        && name.isValidUtf16() && !unsafe.match(name).hasMatch();
}
const QVariantMap &windowsInfo()
{
    static const auto info = [] {
        QVariantMap fields{{"platform", "windows"}, {"deviceType", "computer"}, {"canHost", true}};
        const QSettings bios(R"(HKEY_LOCAL_MACHINE\HARDWARE\DESCRIPTION\System\BIOS)", QSettings::NativeFormat);
        const auto add = [&](const QString &key, QString value) {
            static const QRegularExpression placeholder(
                R"(\A(?:system (?:manufacturer|product name)|to be filled by o\.e\.m\.?|default string|none|unknown|n/a|o\.e\.m\.)\z)",
                QRegularExpression::CaseInsensitiveOption);
            value = value.simplified().left(48).trimmed();
            if (validName(value) && !placeholder.match(value).hasMatch()) fields.insert(key, value);
        };
        add("brand", bios.value("SystemManufacturer").toString());
        add("model", bios.value("SystemProductName").toString());
        add("system", QSysInfo::prettyProductName());
        return fields;
    }();
    return info;
}
bool validNumber(const QString &value)
{
    static const QRegularExpression digits(R"(\A[1-9][0-9]{8}\z)");
    return digits.match(value).hasMatch();
}
bool validCode(const QString &value)
{
    static const QRegularExpression digits(R"(\A[0-9]{6}\z)");
    return digits.match(value).hasMatch();
}
QString grouped(const QString &number)
{
    return number.left(3) + ' ' + number.mid(3, 3) + ' ' + number.right(3);
}
QJsonObject serverSettings(const QString &server, const QString &pin,
                           const QString &user, const QString &name)
{
    return {{"server", server}, {"pin", pin}, {"user", user}, {"name", name},
            {"serverRevision", 1}};
}
QString normalizeServer(QString &address, QString &pin)
{
    address = address.trimmed();
    const auto endpoint = relay::parse(address.contains(':') ? address : address + ":45875");
    if (!endpoint) return Account::tr("请输入正确的账号服务器地址。");
    pin = pin.trimmed().remove(':').remove(' ').toLower();
    if (pin.size() != 64 || hex(QByteArray::fromHex(pin.toLatin1())) != pin)
        return Account::tr("请粘贴服务器窗口显示的 64 位 SHA-256 指纹。");
    address = endpoint->display();
    return {};
}
}

Account::Account(Session &session, const QString &profile) : m_session(session), m_profiles(profile)
{
    const auto settings = m_profiles.settings();
    m_server = settings["server"].toString(defaultServer());
    m_pin = settings["pin"].toString(defaultPin());
#ifdef SMART_REMOTE_PREVIOUS_SERVER
    // Never substitute a pinned identity. Only the stock hub moved. Persist the
    // address on a verified login or explicit save so a rollback stays possible.
    if (!settings.contains("serverRevision") &&
        settings["server"].toString() == QString::fromLatin1(SMART_REMOTE_PREVIOUS_SERVER) &&
        settings["pin"].toString() == defaultPin())
        m_server = defaultServer();
#endif
    connect(&m_session, &Session::stateChanged, this, &Account::syncAvailability);
    connect(&m_wallpapers, &Wallpapers::send, this, &Account::send);
    connect(&m_wallpapers, &Wallpapers::warning, &session, &Session::inform);
    connect(&m_countdown, &QTimer::timeout, this, [this] {
        if (m_codeDeadline.hasExpired()) resetCode();
        else emit countdownChanged();
    });
    m_name = settings["name"].toString(session.machine());
    m_user = settings["user"].toString();
    connect(&m_pulse, &QTimer::timeout, this, [this] {
        if (m_timeout.hasExpired()) return close(tr("账号服务响应超时，请重新登录。"));
        if (online()) send({{"op", "ping"}});
    });
}

Account::~Account()
{
    if (m_socket) m_socket->disconnect(this);
    if (m_route) m_route->cancel();
}

int Account::peerControllers() const
{
    if (m_host || m_assist || !active()) return 0;
    for (const auto &entry : m_devices) {
        const auto row = entry.toMap();
        if (row["id"] == m_peerId) return row["controllers"].toInt();
    }
    return 0;
}

QVariantList Account::devices() const
{
    QVariantList list;
    for (const auto &value : m_devices) {
        auto device = value.toMap();
        const auto id = device["id"].toString();
        if (id == m_id) {
            // The local details also work with hubs predating device metadata.
            device.insert(windowsInfo());
            if (!m_number.isEmpty()) device["number"] = m_number;
        }
        device["trusted"] = m_profiles.trusted(id);
        device["administrator"] = m_profiles.trusted(id, {}, true);
        device["pinned"] = m_profiles.devicePinned(id);
        list.append(device);
    }
    const auto rank = [this](const QVariantMap &d) {
        if (d["id"].toString() == m_id) return 3;
        return !d["online"].toBool() ? 2 : d["busy"].toBool() ? 1 : 0;
    };
    std::sort(list.begin(), list.end(), [rank](const QVariant &a, const QVariant &b) {
        const auto left = a.toMap(), right = b.toMap();
        if (rank(left) != rank(right)) return rank(left) < rank(right);
        if (left["pinned"] != right["pinned"]) return left["pinned"].toBool();
        if (left["name"] != right["name"])
            return left["name"].toString().localeAwareCompare(right["name"].toString()) < 0;
        return left["id"].toString() < right["id"].toString();
    });
    return list;
}

void Account::setAllowSameAccountControl(bool enabled)
{
    const bool saved = m_profiles.setAllowSameAccountControl(enabled);
    if (!enabled && m_session.elevated()) {
        for (auto *other : QList(m_session.m_others))
            if (other->autoGranted()) other->finish(tr("已关闭同账号免确认并结束本次管理员控制。"));
    }
    if (!enabled && m_session.elevated() && m_autoGranted) {
        if (!saved)
            return close(tr("无法保存关闭设置，已断开管理员控制并退出登录。请重试关闭免确认。"));
        m_session.finish(tr("已关闭同账号免确认并结束本次管理员控制。"));
    }
    if (!saved) m_session.inform(tr("无法保存同账号免确认设置，请检查本机数据目录后重试。"));
    emit changed();
}

void Account::setDevicePinned(const QString &id, bool pinned)
{
    if (!online() || id == m_id) return;
    for (const auto &value : m_devices) {
        if (value.toMap()["id"] != id) continue;
        if (!m_profiles.setDevicePinned(id, pinned)) m_session.inform(tr("无法保存设备置顶设置。"));
        emit changed();
        return;
    }
}

QVariantList Account::trustedDevices() const
{
    auto grants = m_profiles.grants(!online());
    if (!online()) return grants;
    for (auto &v : grants) {
        auto grant = v.toMap();
        for (const auto &item : m_devices) {
            const auto row = item.toMap();
            if (row["id"] == grant["id"]) {
                grant["name"] = row["name"];
                grant["deviceType"] = row["deviceType"];
                grant["platform"] = row["platform"];
                v = grant;
                break;
            }
        }
    }
    return grants;
}

void Account::renameDevice(const QString &id, QString name)
{
    name = name.trimmed();
    if (!m_deviceCards || !online())
        return emit renameFinished(id, tr("请先升级账号服务器至 v0.9.0。"));
    if (!validName(name))
        return emit renameFinished(id, tr("请输入 1–48 位名称，不能含 < > & 或控制字符。"));
    send({{"op", "renameDevice"}, {"id", id}, {"name", name}});
}

void Account::problem(const QString &reason)
{
    m_error = reason;
    emit changed();
}

QString Account::savedTicket() const
{
    const auto settings = m_profiles.settings();
    if (settings["pin"] != m_pin || settings["server"] != m_server || settings["user"] != m_user)
        return {};
    return settings["loginTicket"].toString();
}

bool Account::saveProfile(const QString &ticket)
{
    auto settings = serverSettings(m_server, m_pin, m_user, m_name);
    if (!ticket.isEmpty()) settings["loginTicket"] = ticket;
    return m_profiles.remember(settings);
}

void Account::autoLogin()
{
    if (m_socket || m_session.state() != Session::Idle || m_session.m_disconnectedSession || !canResume()) return;
    auto server = m_server, pin = m_pin;
    if (!normalizeServer(server, pin).isEmpty() || !lan::initTls() || !m_profiles.select(m_pin, m_user)) {
        problem(tr("无法读取本机登录信息，请重试或输入密码。"));
        return emit loginRequired();
    }
    const auto ticket = savedTicket();
    if (ticket.size() != 64 || hex(QByteArray::fromHex(ticket.toLatin1())) != ticket || !validName(m_name)) {
        m_profiles.forgetLogin(ticket);
        problem(tr("本机登录信息已失效，请输入密码。"));
        return emit loginRequired();
    }
    connectService({{"op", "resumeLogin"}, {"loginTicket", ticket}, {"create", false}});
}

void Account::login(QString address, QString pin, QString user, QString password, QString name, bool create,
                    bool rememberLogin)
{
    if (m_socket || m_session.state() != Session::Idle) return;
    const auto error = normalizeServer(address, pin);
    if (!error.isEmpty()) return problem(error);
    user = user.trimmed().toLower();
    name = name.trimmed();
    static const QRegularExpression validUser(R"(\A[a-z0-9_.-]{3,32}\z)");
    if (!validUser.match(user).hasMatch()) return problem(tr("账号为 3–32 位英文字母、数字或 _ . -"));
    if (password.size() < 10 || password.size() > 128 || password.trimmed().isEmpty())
        return problem(tr("密码长度为 10–128 位，不能全为空格。"));
    if (!validName(name))
        return problem(tr("请填写 1–48 位设备名称，不能含 < > & 或控制字符。"));
    if (!lan::initTls()) return problem(tr("OpenSSL 加密组件不可用。"));
    if (!m_profiles.select(pin, user) || m_profiles.publicKey().size() != 32)
        return problem(tr("无法读取或保存本机设备凭据，请检查 Windows 用户和数据目录。"));
    m_server = address;
    m_pin = pin;
    m_user = user;
    m_name = name;
    connectService({{"op", "login"}, {"password", password}, {"create", create}, {"rememberLogin", rememberLogin}});
}

void Account::connectService(QJsonObject credentials)
{
    const auto endpoint = relay::parse(m_server);
    if (!endpoint) return problem(tr("请检查账号服务器地址。"));
    m_loginMode = credentials["op"] == "resumeUpdate" ? LoginMode::Update :
                  credentials["op"] == "resumeLogin" ? LoginMode::Resume :
                  credentials["rememberLogin"].toBool() ? LoginMode::Remember : LoginMode::Password;
    m_login = std::move(credentials);
    m_login["user"] = m_user;
    m_login["name"] = m_name;
    for (const auto &[key, value] : windowsInfo().asKeyValueRange())
        m_login[key] = QJsonValue::fromVariant(value);
    const auto deviceKey = m_profiles.deviceKey();
    if (!deviceKey.isEmpty()) m_login["deviceKey"] = deviceKey;
    m_login["deviceCards"] = true;
    m_login["multiHost"] = true;
    m_login["keepName"] = m_name == m_profiles.settings()["name"].toString(m_session.machine());
    m_login["installation"] = hex(m_profiles.installationToken());
    m_login["token"] = hex(m_profiles.token());
    m_login["pub"] = hex(m_profiles.publicKey());
    auto *socket = m_socket = new QSslSocket(this);
    socket->setProxy(QNetworkProxy::NoProxy);
    socket->setReadBufferSize(2 * LineLimit);
    auto tls = QSslConfiguration::defaultConfiguration();
    tls.setProtocol(QSsl::TlsV1_3);
    tls.setPeerVerifyMode(QSslSocket::VerifyNone); // Authenticate by exact certificate pin below.
    tls.setSslOption(QSsl::SslOptionDisableSessionSharing, true);
    tls.setSslOption(QSsl::SslOptionDisableSessionPersistence, true);
    socket->setSslConfiguration(tls);
    connect(socket, &QSslSocket::encrypted, this, [this, socket] {
        const auto cert = socket->peerCertificate();
        const auto now = QDateTime::currentDateTimeUtc();
        if (cert.isNull() || cert.effectiveDate() > now || cert.expiryDate() <= now ||
            hex(cert.digest(QCryptographicHash::Sha256)) != m_pin)
            return close(tr("服务器证书已过期或指纹不符，未发送登录信息。"));
        send(std::exchange(m_login, {}));
    });
    connect(socket, &QSslSocket::readyRead, this, &Account::read);
    connect(socket, &QSslSocket::disconnected, this, [this] { close(tr("账号连接已断开，请重新登录。")); });
    connect(socket, &QSslSocket::errorOccurred, this, [this] {
        close(online() ? tr("账号连接已中断，请重新登录。") : tr("无法连接账号服务，请检查地址、端口和网络。"));
    });
    m_timeout = QDeadlineTimer(15000);
    m_pulse.start(1000);
    problem({});
    socket->connectToHostEncrypted(endpoint->host, endpoint->port, QIODevice::ReadWrite, QAbstractSocket::IPv4Protocol);
}

void Account::requestLogout()
{
    // Detach the authenticated socket from the UI but allow the hub to
    // acknowledge revocation before closing TLS. Never run a nested event loop.
    auto *socket = std::exchange(m_socket, nullptr);
    socket->disconnect(this);
    connect(socket, &QSslSocket::disconnected, this, [this, socket] {
        bool revoked = false;
        while (socket->canReadLine()) {
            const auto reply = QJsonDocument::fromJson(socket->readLine(LineLimit + 2)).object();
            if (reply["op"] == "loggedOut") revoked = reply["revoked"].toBool();
        }
        if (!revoked) m_session.inform(tr("未收到服务器撤销自动登录的确认。"));
        socket->deleteLater();
    });
    QTimer::singleShot(3000, socket, &QSslSocket::abort);
    socket->write("{\"op\":\"logout\"}\n");
    socket->flush();
}

void Account::logout()
{
    if (!m_profiles.forgetLogin(savedTicket()))
        m_session.inform(tr("清除本机自动登录信息失败，请检查数据目录。"));
    if (online() && m_supportsLogout) requestLogout();
    close({});
}

void Account::disconnectForRestart() { close({}); }

void Account::close(const QString &reason)
{
    m_pulse.stop();
    m_login = {};
    if (auto *socket = std::exchange(m_socket, nullptr)) {
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
    }
    m_devices.clear();
    m_deviceCards = false;
    m_supportsLogout = false;
    m_wallpapers.stop();
    m_id.clear();
    m_number.clear();
    m_updatePort = 0;
    m_updateLogin = false;
    m_multiHost = false;
    m_updateRequest.clear();
    m_manualBusy = m_accepting = false;
    resetCode();
    for (auto *other : QList(m_session.m_others)) other->stop();
    if (active()) m_session.finish(reason.isEmpty() ? tr("已退出登录") : reason);
    problem(reason);
}

void Account::send(QJsonObject msg)
{
    if (m_directory) return m_directory->send(msg);
    if (!m_socket || !m_socket->isEncrypted()) return;
    const auto data = QJsonDocument(msg).toJson(QJsonDocument::Compact) + '\n';
    if (m_socket->bytesToWrite() + m_socket->encryptedBytesToWrite() > 2 * LineLimit ||
        m_socket->write(data) != data.size()) close(tr("账号服务发送失败，请重新登录。"));
}

void Account::read()
{
    auto *s = m_socket;
    if (!s || !s->isEncrypted()) return;
    while (s == m_socket && s->canReadLine()) {
        const auto line = s->readLine(LineLimit + 2);
        const auto msg = QJsonDocument::fromJson(line).object();
        if (!line.endsWith('\n') || msg.isEmpty()) return close(tr("账号服务消息无效。"));
        handle(msg);
    }
    if (s == m_socket && s->bytesAvailable() >= LineLimit) close(tr("账号服务消息超长。"));
}

void Account::handle(const QJsonObject &msg)
{
    const auto op = msg["op"].toString();
    if (op == "fatal") {
        if (!online() && m_loginMode == LoginMode::Resume && msg["code"] != "loginRetry") {
            const bool invalid = msg["code"] == "loginInvalid";
            if (invalid) m_profiles.forgetLogin(savedTicket());
            close(invalid ? tr("自动登录已过期或失效，请输入密码。") : tr("此服务器无法恢复登录，请输入密码。"));
            return emit loginRequired();
        }
        return close(msg["message"].toString());
    }
    if (!online()) {
        if (op != "welcome" || msg["user"] != m_user || msg["id"] != m_profiles.id())
            return close(tr("服务器返回的设备身份不符。"));
        m_number = msg["number"].toString();
        if (!m_number.isEmpty() && !validNumber(m_number)) return close(tr("服务器返回的设备号无效。"));
        m_supportsLogout = msg["savedLogin"].toBool();
        QString ticket;
        if (m_loginMode == LoginMode::Update) {
            // Update handoff is independent and must never mint or extend a saved login.
            ticket = savedTicket();
        } else if (m_loginMode == LoginMode::Remember || m_loginMode == LoginMode::Resume) {
            if (m_supportsLogout && !m_number.isEmpty()) ticket = msg["loginTicket"].toString();
            if (ticket.size() != 64 || hex(QByteArray::fromHex(ticket.toLatin1())) != ticket) {
                if (m_loginMode == LoginMode::Resume) {
                    close(tr("自动登录响应无效，请输入密码。"));
                    return emit loginRequired();
                }
                ticket.clear();
                m_session.inform(tr("当前服务器未启用自动登录，下次启动需输入密码。"));
            }
        }
        m_id = msg["id"].toString();
        const auto updatePort = msg["updatePort"].toInt();
        m_updatePort = updatePort > 0 && updatePort <= 65535 ? quint16(updatePort) : 0;
        m_updateLogin = msg["updateLogin"].toBool();
        m_deviceCards = msg["deviceCards"].toBool();
        m_multiHost = msg["multiHost"].toBool();
        if (m_deviceCards && validName(msg["name"].toString())) m_name = msg["name"].toString();
        m_pulse.start(10000);
        m_timeout = QDeadlineTimer(31000);
        if (!saveProfile(ticket))
            return close(tr("无法保存设备信息，已退出登录。"));
        m_wallpapers.start(m_id, m_deviceCards);
        syncAvailability();
        emit changed();
    } else if (op == "prepareUpdate") {
        if (m_updateRequest.isEmpty() || msg["request"] != m_updateRequest || msg["sid"] != m_sid)
            return;
        m_updateRequest.clear();
        const auto ticket = msg["ticket"].toString();
        if (!msg["accepted"].toBool() || ticket.size() != 64 ||
            hex(QByteArray::fromHex(ticket.toLatin1())) != ticket)
            return emit updatePrepared({});
        emit updatePrepared({{"server", m_server}, {"pin", m_pin}, {"user", m_user},
                             {"id", m_id}, {"ticket", ticket}});
    } else if (op == "offerDenied") {
        m_accepting = false;
        resetCode();
        problem(msg["message"].toString());
    } else if (op == "code") {
        if (!canInteractLocally() || !m_accepting || m_manualBusy || m_route) return;
        const auto code = msg["code"].toString();
        const int retry = msg["retry"].toInt(), ttl = msg["ttl"].toInt();
        if (retry < 0 || retry > 300000 || (!retry && (ttl < 1 || ttl > 300000 ||
            !validCode(code) || msg["offer"].toString().size() != 64)))
            return close(tr("无效的协助验证码。"));
        m_cooling = retry > 0;
        m_offer = retry ? QString() : msg["offer"].toString();
        m_code = retry ? QString() : code;
        m_codeDeadline = QDeadlineTimer(retry ? retry : ttl);
        m_countdown.start(1000);
        emit assistanceChanged();
        emit countdownChanged();
    } else if (op == "pong") {
        m_timeout = QDeadlineTimer(31000);
    } else if (op == "devices") {
        m_devices = msg["list"].toArray().toVariantList();
        for (const auto &value : std::as_const(m_devices)) {
            const auto row = value.toMap();
            const auto name = row["name"].toString();
            if (row["id"] != m_id || m_name == name || !validName(name)) continue;
            m_name = name;
            if (!saveProfile(savedTicket()))
                m_session.inform(tr("名称已同步，本机保存失败。"));
        }
        m_wallpapers.observe(m_devices);
        emit changed();
    } else if (op == "renamed" && m_deviceCards) {
        emit renameFinished(msg["id"].toString(), msg["error"].toString());
    } else if (op == "cover" && m_deviceCards) {
        m_wallpapers.receive(msg["id"].toString(),
            QByteArray::fromBase64(msg["jpeg"].toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors));
    } else if (op == "coverSaved" && m_deviceCards) {
        m_wallpapers.uploadSaved();
    } else if (op == "coverError" && m_deviceCards) {
        m_wallpapers.uploadFailed();
    } else if (op == "error") {
        if (active() && !m_route) m_session.finish(msg["message"].toString());
        problem(msg["message"].toString());
    } else if (op == "begin") {
        if (msg["host"].toBool() && m_session.state() == Session::Sharing) {
            if (!m_multiHost || !m_session.addController(msg))
                send({{"op", "end"}, {"sid", msg["sid"]}});
        } else begin(msg);
    } else if (m_route && msg["sid"] == m_sid) {
        if (op == "end") {
            m_sid.clear();
            if (!m_session.m_peerUpdate.recover()) m_session.finish(msg["message"].toString());
        } else m_route->message(msg);
    } else if (!m_directory && msg["sid"].isString()) {
        for (auto *other : std::as_const(m_session.m_others)) {
            auto &stream = other->m_account;
            if (stream.m_route && msg["sid"] == stream.m_sid)
                return stream.handle(msg);
        }
    }
}

QString Account::defaultServer() const { return QString::fromLatin1(SMART_REMOTE_SERVER); }
QString Account::defaultPin() const { return QString::fromLatin1(SMART_REMOTE_PIN).toLower(); }

bool Account::setServer(QString address, QString pin)
{
    if (m_socket || m_session.state() != Session::Idle) return false;
    const auto error = normalizeServer(address, pin);
    if (!error.isEmpty()) {
        problem(error);
        return false;
    }
    if (!m_profiles.select(pin, m_user) ||
        !m_profiles.remember(serverSettings(address, pin, m_user, m_name))) {
        problem(tr("无法保存服务器设置。"));
        return false;
    }
    m_server = address;
    m_pin = pin;
    problem({});
    return true;
}

bool Account::canInteractLocally() const
{
    return !m_session.m_locked && !m_session.m_disconnectedSession;
}

void Account::syncAvailability()
{
    if (m_directory || m_number.isEmpty()) return; // secondary stream or old hub
    // A lock leaves previously authorized same-account calls available. Withdraw
    // the assistance offer separately so the hub cannot reissue its code.
    if (!canInteractLocally() && m_accepting) {
        m_accepting = false;
        resetCode();
        send({{"op", "offer"}, {"enabled", false}});
        if (!online()) return;
    }
    const bool busy = m_session.m_disconnectedSession || (!active() && m_session.m_state != Session::Idle);
    if (m_manualBusy == busy) return;
    m_manualBusy = busy;
    if (busy) resetCode();
    send({{"op", "manual"}, {"busy", busy}});
}

void Account::resetCode()
{
    m_countdown.stop();
    m_offer.clear();
    m_code.clear();
    m_cooling = false;
    m_codeDeadline = QDeadlineTimer(0);
    emit assistanceChanged();
    emit countdownChanged();
}

void Account::setAssistance(bool enabled)
{
    if (!canInteractLocally() || !online() || m_number.isEmpty() || m_session.state() != Session::Idle) return;
    m_accepting = enabled;
    resetCode();
    problem({});
    send({{"op", "offer"}, {"enabled", enabled}});
}

void Account::refreshCode()
{
    if (m_accepting && !m_cooling) setAssistance(true);
}

void Account::copyInvitation()
{
    const auto code = verificationCode();
    if (!m_accepting || code.isEmpty() || m_session.state() != Session::Idle) return;
    m_session.copy(tr("Smart Remote 远程协助\n设备 ID  %1\n临时验证码  %2").arg(grouped(m_number), code));
}

void Account::assist(QString number, QString code)
{
    if (!canInteractLocally() || !online() || m_number.isEmpty() || m_session.state() != Session::Idle || active()) return;
    number = number.trimmed().remove(' ').remove('-');
    code = code.trimmed();
    if (!validNumber(number) || number == m_number) return problem(tr("请输入其他设备的 9 位设备 ID。"));
    if (!validCode(code)) return problem(tr("请输入 6 位临时验证码。"));
    m_assist = true;
    m_target = number;
    m_peerId = number; // pending before the hub introduces the peer's scoped identity
    m_session.m_peer = grouped(number);
    m_session.clearNotice();
    problem({});
    emit assistanceChanged();
    m_session.transition(Session::Connecting);
    send({{"op", "assist"}, {"number", number}, {"code", code}});
}

void Account::call(const QString &id)
{
    if (!canInteractLocally() || !online() || m_session.state() != Session::Idle || active()) return;
    for (const auto &value : std::as_const(m_devices)) {
        const auto item = value.toMap();
        if (item["id"].toString() != id || id == m_id || !item["online"].toBool()) continue;
        if (!item.value("canHost", true).toBool()) return problem(tr("该设备仅支持发起远控。"));
        m_peerId = id;
        m_session.m_peer = item["name"].toString();
        m_session.clearNotice();
        problem({});
        m_session.transition(Session::Connecting);
        send({{"op", "call"}, {"id", id}});
        return;
    }
    problem(tr("请选择其他在线设备。"));
}

bool Account::reloadPeerAuthorization()
{
    // A pinned key must still match even if the local grant changed while
    // negotiating the route. Ordinary trust cannot become administrator trust.
    return m_profiles.reload() && (!m_host || m_assist || !m_profiles.trusted(m_peerId)
                                  || m_profiles.trusted(m_peerId, m_peerKey));
}

void Account::rejectLocked()
{
    // Send just one end, before tearing down the route. Only same-account
    // callers should learn that the machine is waiting for a local unlock.
    const auto sid = std::exchange(m_sid, {});
    QJsonObject message{{"op", "end"}, {"sid", sid}};
    if (!m_assist) message["reason"] = "locked";
    send(message);
    if (active()) m_session.finish(tr("本机已锁屏，未授权本次控制，请解锁后重试。"));
}

void Account::begin(const QJsonObject &msg)
{
    const auto sid = msg["sid"].toString();
    const auto peer = msg["id"].toString();
    const bool host = msg["host"].toBool();
    const bool assistance = msg["assist"].toBool();
    const auto number = msg["number"].toString();
    const bool validOffer = !assistance || (validNumber(number) && number != m_number &&
        (!host || (m_accepting && !verificationCode().isEmpty() && msg["offer"] == m_offer)));
    const bool expected = m_assist == assistance && (assistance ? m_target == number : peer == m_peerId);
    if (!validOffer || m_route || peer == m_id || m_session.m_disconnectedSession ||
        (m_session.m_locked && (!host || assistance)) ||
        (host ? m_session.state() != Session::Idle || m_session.m_adminPending :
                m_session.state() != Session::Connecting || !expected))
        return send({{"op", "end"}, {"sid", sid}});
    m_assist = assistance;
    resetCode();
    m_peerId = peer;
    m_peerName = msg["name"].toString();
    m_peerKey = QByteArray::fromHex(msg["pub"].toString().toLatin1());
    m_sid = sid;
    m_host = host;
    const auto key = m_profiles.sessionKey(m_peerKey, QByteArray::fromHex(msg["secret"].toString().toLatin1()),
                                           m_sid, m_peerId, host);
    if (key.isEmpty() || !reloadPeerAuthorization())
        return m_session.finish(tr("设备身份验证失败。"));
    if (m_session.m_locked && !canAutoGrant() && !trusted()) return rejectLocked();
    m_session.clearNotice();
    m_session.m_peer = m_peerName + "  ·  " + (m_assist ? grouped(number) : peer.right(12));
    if (m_session.m_detectInterfaces) {
        m_session.m_endpoints = lan::interfaces();
        emit m_session.addressesChanged();
    }
    const auto *directory = m_directory ? m_directory->m_socket : m_socket;
    if (!directory) return m_session.finish(tr("账号连接已断开。"));
    m_route = new CallRoute(this, m_session.m_endpoints, m_session.m_port, directory->peerAddress(),
                            directory->peerPort(), key, host, QHostAddress(msg["observed"].toString()),
                            m_session.offerHevc(host));
    connect(m_route, &CallRoute::signalPeer, this, [this](QJsonObject event) {
        event["sid"] = m_sid;
        send(event);
    });
    connect(m_route, &CallRoute::stageChanged, &m_session, &Session::routeChanged);
    connect(m_route, &CallRoute::failed, this, [this] {
        m_session.finish(tr("设备连接失败，请检查网络及服务器中继。"));
    });
    connect(m_route, &CallRoute::established, this, [this](QSslSocket *s) {
        s->setParent(&m_session);
        m_session.attach(s);
        if (m_host) {
            if (m_session.m_disconnectedSession || !reloadPeerAuthorization())
                return m_session.finish(tr("本机暂时无法接收控制请求。"));
            m_autoGranted = canAutoGrant();
            const bool authorized = m_autoGranted || trusted();
            if (m_session.m_locked && !authorized) return rejectLocked();
            m_session.hostConnected(authorized);
        } else m_session.transition(Session::Waiting);
        // Grant can arrive on the desktop socket before the signal-channel commit.
        if (m_session.m_socket == s && s->bytesAvailable()) m_session.receive();
    });
    m_session.transition(Session::Connecting);
    if (m_route) m_route->start();
}

QString Account::stage() const { return m_route ? m_route->stage() : QString(); }

QString Account::updateRelay() const
{
    if (!m_socket || !m_updatePort) return {};
    return m_socket->peerAddress().toString() + ':' + QString::number(m_updatePort);
}

bool Account::prepareUpdate(const QByteArray &room, const QByteArray &key)
{
    if (!canInteractLocally() || !online() || !m_updateLogin || (active() && (!m_host || !m_route))) return false;
    QJsonObject msg{{"op", "prepareUpdate"}, {"sid", m_sid}};
    if (!room.isEmpty()) {
        if (!m_host || updateRelay().isEmpty() || room.size() != 32 || key.size() != 32) return false;
        msg["room"] = hex(room);
        msg["key"] = hex(key);
    }
    m_updateRequest = hex(relay::nonce());
    msg["request"] = m_updateRequest;
    send(msg);
    return online();
}

void Account::resumeUpdate(const QJsonObject &data, const QString &source)
{
    if (m_socket || m_user.isEmpty() || !canInteractLocally()) return;
    const auto login = data["login"].toObject();
    QString ticket;
    if (!login.isEmpty()) {
        if (login["user"] != m_user || login["server"] != m_server || login["pin"] != m_pin) return;
        ticket = login["ticket"].toString();
    } else if (!data.contains("login") && (source == "0.8.0" || source == "0.8.1")) {
        // Legacy account P2P/relay updates already reserved a room on the
        // authenticated hub. Only that hub can have a corresponding ticket.
        const auto server = relay::parse(m_server);
        const auto route = relay::parse(data["relay"].toString());
        if (!server || !route || server->host != route->host) return;
        const auto key = lan::normalizeCode(data["key"].toString());
        const auto registration = QByteArray::fromHex(data["registration"].toString().toLatin1());
        if (key.isEmpty()) return;
        ticket = hex(relay::legacyUpdateLogin(relay::room(key), registration));
    }
    if (ticket.size() != 64 || !lan::initTls() || !m_profiles.select(m_pin, m_user) ||
        (!login.isEmpty() && login["id"] != m_profiles.id())) return;
    // Desktop recovery has its own authorization and deadline. A failed
    // login must not tear down a restored desktop or create a new grant.
    connectService({{"op", "resumeUpdate"}, {"ticket", ticket}, {"create", false}});
}

void Account::end()
{
    const auto sid = std::exchange(m_sid, {});
    if (auto *route = std::exchange(m_route, nullptr)) route->cancel();
    m_host = m_assist = m_autoGranted = false;
    m_target.clear();
    m_peerId.clear();
    emit assistanceChanged();
    m_peerName.clear();
    m_peerKey.clear();
    if (!sid.isEmpty()) send({{"op", "end"}, {"sid", sid}});
}

bool Account::canAutoGrant() const
{
    // A normal call is scoped to the signed-in user's device list by the hub.
    // Never let the default override a revoked grant or a pinned public key.
    if (!m_host || m_assist || !online() || !allowSameAccountControl()
        || m_peerKey.size() != 32 || m_peerId == m_id || m_profiles.trusted(m_peerId)
        || m_profiles.requiresConfirmation(m_peerId)) return false;
    const auto &devices = m_directory ? m_directory->m_devices : m_devices;
    return std::any_of(devices.cbegin(), devices.cend(), [this](const QVariant &value) {
        const auto device = value.toMap();
        if (device["id"].typeId() != QMetaType::QString || device["id"].toString() != m_peerId
            || device["online"].typeId() != QMetaType::Bool || !device["online"].toBool()) return false;
        if (!m_session.elevated()) return true;
        // Platform is self-reported at login. Only use the current account's
        // live directory entry for classification, never the call or display name.
        // Older hubs without explicit Android viewer metadata require consent.
        return device["platform"].typeId() == QMetaType::QString && device["platform"].toString() == "android"
            && device["canHost"].typeId() == QMetaType::Bool && !device["canHost"].toBool();
    });
}

bool Account::trusted() const
{
    return m_host && !m_assist && m_peerKey.size() == 32 && !m_profiles.requiresConfirmation(m_peerId)
        && m_profiles.trusted(m_peerId, m_peerKey, m_session.elevated());
}

bool Account::grant()
{
    if (!canInteractLocally() || !m_host || m_assist ||
        !m_profiles.grant(m_peerId, m_peerName, m_peerKey, m_session.elevated())) return false;
    emit changed();
    return true;
}

void Account::revoke(QString id)
{
    if (id.isEmpty()) return;
    const bool saved = m_profiles.revoke(id, !online());
    for (auto *other : QList(m_session.m_others))
        if (id == other->m_account.m_peerId) other->finish(tr("已结束被控会话"));
    if (m_host && id == m_peerId) m_session.finish(tr("已结束被控会话"));
    if (!saved) return close(tr("无法保存撤销操作，已退出登录。请在重新登录前重试撤销。"));
    problem({});
    m_session.inform(tr("已撤销此设备对本机的免确认控制权限"));
}

void Account::remove(const QString &id)
{
    if (!online() || id == m_id) return;
    for (const auto &value : std::as_const(m_devices)) {
        const auto device = value.toMap();
        if (device["id"] != id || device["online"].toBool()) continue;
        revoke(id);
        if (online()) send({{"op", "remove"}, {"id", id}});
        return;
    }
}
