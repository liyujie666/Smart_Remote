#include "updater.h"
#include "session.h"
#include "updatekey.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QVersionNumber>
#include <utility>
#include <windows.h>
#include <bcrypt.h>

namespace {
const QString Releases = QStringLiteral("https://github.com/liyujie666/Smart_Remote/releases/");
const QString Setup = QStringLiteral("SmartRemote-Setup-x64.exe");
const QString Patch = QStringLiteral("SmartRemote-Update-x64.exe");
constexpr qint64 ManifestLimit = 32 * 1024;
constexpr qint64 InstallerLimit = 256 * 1024 * 1024;

QString updateSettings()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/updates.ini";
}

QString updateCache()
{
    return QDir::tempPath() + "/SmartRemote-Updates";
}

bool validVersion(const QString &version)
{
    static const QRegularExpression pattern(R"(\A(?:0|[1-9][0-9]{0,4})(?:\.(?:0|[1-9][0-9]{0,4})){2}\z)");
    return pattern.match(version).hasMatch();
}

QByteArray digest(const QString &text)
{
    static const QRegularExpression hex(R"(\A[0-9a-f]{64}\z)");
    return hex.match(text).hasMatch() ? QByteArray::fromHex(text.toLatin1()) : QByteArray{};
}

QByteArray installedRuntime()
{
    // A portable copy must never patch a different installation on this PC.
    const QSettings uninstall(
        "HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\SmartRemote",
        QSettings::NativeFormat);
    const auto root = uninstall.value("InstallLocation").toString();
    const QDir dir(QCoreApplication::applicationDirPath());
    if (root.isEmpty() || dir != QDir(QDir(root).filePath("app"))) return {};
    QFile file(dir.filePath("runtime.id"));
    if (!file.open(QIODevice::ReadOnly) || file.size() > 68) return {};
    return digest(QString::fromLatin1(file.readAll().trimmed()));
}

bool authentic(const QByteArray &payload, QByteArray signature)
{
    if (payload.isEmpty() || signature.size() != 384) return false;
    auto blob = QByteArray::fromBase64(UpdatePublicKey);
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_RSA_ALGORITHM, nullptr, 0) < 0) return false;
    BCRYPT_KEY_HANDLE key = nullptr;
    bool ok = false;
    if (BCryptImportKeyPair(algorithm, nullptr, BCRYPT_RSAPUBLIC_BLOB, &key,
                            reinterpret_cast<PUCHAR>(blob.data()), ULONG(blob.size()), 0) >= 0) {
        BCRYPT_PKCS1_PADDING_INFO padding{BCRYPT_SHA256_ALGORITHM};
        auto hash = QCryptographicHash::hash(payload, QCryptographicHash::Sha256);
        ok = BCryptVerifySignature(key, &padding, reinterpret_cast<PUCHAR>(hash.data()), ULONG(hash.size()),
                                   reinterpret_cast<PUCHAR>(signature.data()), ULONG(signature.size()),
                                   BCRYPT_PAD_PKCS1) >= 0;
        BCryptDestroyKey(key);
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok;
}
}

bool updates::trustedUrl(const QUrl &url)
{
    if (!url.isValid() || url.scheme() != "https" || url.port(443) != 443 || !url.userInfo().isEmpty())
        return false;
    return (url.host() == "github.com" && url.path().startsWith("/liyujie666/Smart_Remote/releases/"))
        || url.host() == "release-assets.githubusercontent.com" || url.host() == "objects.githubusercontent.com";
}

bool updates::newer(const QString &candidate, const QString &current)
{
    return validVersion(candidate) && validVersion(current)
        && QVersionNumber::fromString(candidate) > QVersionNumber::fromString(current);
}

std::optional<updates::Release> updates::parseManifest(const QByteArray &signedData)
{
    if (signedData.size() > ManifestLimit) return {};
    const auto envelope = QJsonDocument::fromJson(signedData).object();
    const auto decode = [&](const char *field) {
        return QByteArray::fromBase64(envelope[field].toString().toLatin1(),
                                      QByteArray::AbortOnBase64DecodingErrors);
    };
    const auto payload = decode("payload");
    if (!authentic(payload, decode("signature"))) return {};
    const auto data = QJsonDocument::fromJson(payload).object();
    if (data["format"].toString() != "SmartRemote/windows-x64/1") return {};
    Release result;
    result.version = data["version"].toString();
    result.notes = data["notes"].toString();
    result.runtime = digest(data["runtime"].toString());
    if (!validVersion(result.version) || result.notes.size() > 2048 || result.runtime.isEmpty()) return {};
    const auto readAsset = [&](const char *field, Asset &out) {
        const auto value = data[field].toObject();
        out.size = value["size"].toInteger();
        out.sha256 = digest(value["sha256"].toString());
        return out.size > 0 && out.size <= InstallerLimit && !out.sha256.isEmpty();
    };
    if (!readAsset("setup", result.setup) || !readAsset("patch", result.patch)) return {};
    return result;
}

Updater::Updater(Session &session, QNetworkAccessManager *network)
    : m_session(session), m_network(network ? network : new QNetworkAccessManager(this)),
      m_runtime(installedRuntime())
{
    m_automatic = QSettings(updateSettings(), QSettings::IniFormat).value("automatic", true).toBool();
    connect(&session, &Session::stateChanged, this, [this] {
        if (m_session.state() != Session::Idle) cancel();
    });
}

Updater::~Updater()
{
    resetTransfer();
}

void Updater::setAutomatic(bool enabled)
{
    if (enabled == m_automatic) return;
    m_automatic = enabled;
    QSettings(updateSettings(), QSettings::IniFormat).setValue("automatic", enabled);
    emit automaticChanged();
}

void Updater::startAutomaticChecks()
{
    // A launched installer is locked until its wizard exits. Only clean our own old downloads.
    const QDir cache(updateCache());
    const auto cutoff = QDateTime::currentDateTimeUtc().addDays(-1);
    for (const auto &entry : cache.entryInfoList({"package-??????"}, QDir::Dirs | QDir::NoSymLinks)) {
        if (entry.lastModified() >= cutoff) continue;
        QDir dir(entry.filePath());
        dir.remove(Setup);
        dir.remove(Patch);
        cache.rmdir(entry.fileName());
    }
    auto *timer = new QTimer(this);
    const auto poll = [this] {
        if (m_automatic && (m_phase == Idle || m_phase == Current || m_phase == Failed))
            check();
    };
    QTimer::singleShot(3000, this, poll);
    connect(timer, &QTimer::timeout, this, poll);
    timer->start(6 * 60 * 60 * 1000);
}

void Updater::setPhase(Phase phase)
{
    m_phase = phase;
    emit changed();
}

void Updater::resetTransfer()
{
    if (auto *reply = std::exchange(m_reply, nullptr)) {
        reply->disconnect(this);
        if (reply->isRunning()) reply->abort();
        reply->deleteLater();
    }
    m_manifest.clear();
    m_received = 0;
    m_file.close();
    m_dir.reset();
}

void Updater::cancel()
{
    if (m_phase != Checking && m_phase != Downloading && m_phase != Ready) return;
    resetTransfer();
    setPhase(m_phase == Checking ? Idle : Available);
}

void Updater::fail(const QString &message)
{
    resetTransfer();
    m_error = message;
    setPhase(Failed);
}

void Updater::check()
{
    if (m_session.state() != Session::Idle || m_reply || m_phase == Ready) return;
    m_error.clear();
    m_release = {};
    m_patch = false;
    m_phase = Checking;
    fetch(QUrl(Releases + "latest/download/SmartRemote-Windows-x64.json"));
}

void Updater::returnForUpdate()
{
    if (m_launcher && m_session.elevated() && m_phase == Available
        && m_session.state() == Session::Idle && !m_session.account()->busy())
        QCoreApplication::exit(ReturnForUpdate);
}

void Updater::download()
{
    if (m_session.elevated()) return fail(tr("请切换到普通模式下载和安装更新。"));
    if (m_session.state() != Session::Idle || m_phase != Available) return;
    if (!QDir().mkpath(updateCache())) return fail(tr("无法创建更新缓存目录。"));
    m_dir = std::make_unique<QTemporaryDir>(updateCache() + "/package-XXXXXX");
    m_file.setFileName(m_dir->filePath(m_patch ? Patch : Setup));
    if (!m_dir->isValid() || !m_file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return fail(tr("无法创建临时文件，请检查磁盘空间和写入权限。"));
    m_phase = Downloading;
    // Pin the version the user saw even if a newer release appears mid-download.
    fetch(QUrl(Releases + "download/v" + m_release.version + "/" + (m_patch ? Patch : Setup)));
}

void Updater::fetch(const QUrl &url)
{
    QNetworkRequest request(url);
    request.setRawHeader("User-Agent", "SmartRemote-Updater/1");
    request.setRawHeader("Accept-Encoding", "identity");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setMaximumRedirectsAllowed(5);
    request.setTransferTimeout(m_phase == Checking ? 12000 : 30000);
    m_reply = m_network->get(request);
    m_reply->setReadBufferSize(256 * 1024);
    connect(m_reply, &QNetworkReply::redirected, this, [this](const QUrl &target) {
        if (!updates::trustedUrl(target)) return fail(tr("更新地址未通过验证。"));
        m_reply->redirectAllowed();
    });
    connect(m_reply, &QNetworkReply::readyRead, this, &Updater::readData);
    connect(m_reply, &QNetworkReply::finished, this, &Updater::finish);
    emit changed();
}

void Updater::readData()
{
    if (m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
        m_reply->readAll();
        return;
    }
    const qint64 limit = m_phase == Checking ? ManifestLimit : size();
    while (m_reply->bytesAvailable()) {
        const auto chunk = m_reply->read(64 * 1024);
        if (chunk.isEmpty()) return fail(tr("读取更新数据失败。"));
        m_received += chunk.size();
        if (m_received > limit) return fail(tr("更新数据超过预期大小，已停止下载。"));
        if (m_phase == Checking) m_manifest.append(chunk);
        else if (m_file.write(chunk) != chunk.size()) return fail(tr("无法写入更新包，请检查磁盘空间。"));
    }
    if (m_phase == Downloading) emit changed();
}

bool Updater::verifiedFile() const
{
    QFile file(m_file.fileName());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return file.open(QIODevice::ReadOnly) && file.size() == size()
        && hash.addData(&file) && hash.result() == asset().sha256;
}

void Updater::finish()
{
    const int status = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status == 404 && m_phase == Checking)
        return fail(tr("GitHub 最新版本尚未提供更新清单，请稍后再试。"));
    if (m_reply->error() != QNetworkReply::NoError || status != 200 || !updates::trustedUrl(m_reply->url()))
        return fail(tr("无法从 GitHub 获取更新，请检查网络后重试。"));
    if (m_reply->bytesAvailable()) readData();
    if (!m_reply) return;
    m_reply->deleteLater();
    m_reply = nullptr;
    if (m_phase == Checking) {
        const auto release = updates::parseManifest(m_manifest);
        m_manifest.clear();
        m_received = 0;
        if (!release) return fail(tr("更新清单格式或签名无效，已拒绝更新。"));
        if (!updates::newer(release->version, QCoreApplication::applicationVersion()))
            return setPhase(Current);
        m_release = *release;
        m_patch = installed() && m_runtime == m_release.runtime;
        return setPhase(Available);
    }
    m_file.close();
    if (m_received != size() || !verifiedFile()) return fail(tr("文件不完整或 SHA-256 校验失败，已丢弃更新包。"));
    setPhase(Ready);
}

void Updater::install()
{
    if (m_session.elevated()) return fail(tr("请切换到普通模式安装更新。"));
    if (m_phase != Ready || m_session.state() != Session::Idle) return;
    // Block replacement between the final on-disk check and process creation.
    const auto path = QDir::toNativeSeparators(m_file.fileName()).toStdWString();
    HANDLE lock = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (lock == INVALID_HANDLE_VALUE) return fail(tr("更新包已失效，请重新下载。"));
    const bool started = verifiedFile() && QProcess::startDetached(m_file.fileName(), {}, m_dir->path());
    CloseHandle(lock);
    if (!started) return fail(tr("校验或启动安装程序失败，当前版本可继续使用。"));
    m_dir->setAutoRemove(false);
    QCoreApplication::quit();
}
