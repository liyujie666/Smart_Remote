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
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QVersionNumber>
#include <utility>
#include <windows.h>
#include <bcrypt.h>

namespace {
const QUrl Primary(QStringLiteral("https://47.93.200.196/smartremote/releases/"));
const QUrl Backup(QStringLiteral("https://github.com/liyujie666/Smart_Remote/releases/"));
const QString Manifest = QStringLiteral("SmartRemote-Windows-x64.json");
const QString Setup = QStringLiteral("SmartRemote-Setup-x64.exe");
const QString Patch = QStringLiteral("SmartRemote-Update-x64.exe");
constexpr qint64 ManifestLimit = 32 * 1024;
constexpr qint64 InstallerLimit = 256 * 1024 * 1024;

// Match the installer, including its isolated staging environment.
const wchar_t *clientMarker()
{
    return QStandardPaths::isTestModeEnabled() ? L"Local\\SmartRemote.StageClient.69D57CD1"
                                               : L"Local\\SmartRemote.Client.69D57CD1";
}

QString updateSettings()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/updates.ini";
}

QString updateCache()
{
    return QDir::tempPath() + "/SmartRemote-Updates";
}

QString handoffPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/session-update.dat";
}

QJsonObject pendingUpdate()
{
    QFile file(handoffPath());
    if (!file.open(QIODevice::ReadOnly) || file.size() > 65536) return {};
    const auto data = QJsonDocument::fromJson(protectUserData(file.readAll(), false)).object();
    const auto left = data["expires"].toInteger() - QDateTime::currentMSecsSinceEpoch();
    if (left <= 0 || left > 120000 || data["format"] != "SmartRemote/session/1") return {};
    return data;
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

bool updates::validVersion(const QString &version)
{
    static const QRegularExpression pattern(R"(\A(?:0|[1-9][0-9]{0,4})(?:\.(?:0|[1-9][0-9]{0,4})){2}\z)");
    return pattern.match(version).hasMatch();
}

bool updates::trustedUrl(const QUrl &url)
{
    if (!url.isValid() || url.scheme() != "https" || url.port(443) != 443 ||
        url.authority().contains('@') || url.hasFragment())
        return false;
    if (url.host() == "release-assets.githubusercontent.com" || url.host() == "objects.githubusercontent.com")
        return true;
    const auto path = url.path(QUrl::FullyEncoded);
    if (path.contains('%') || path.contains("..")) return false;
    return (url.host() == Primary.host() && path.startsWith(Primary.path()) && !url.hasQuery())
        || (url.host() == Backup.host() && path.startsWith(Backup.path()));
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
    m_allowPeerUpdates = QSettings(updateSettings(), QSettings::IniFormat).value("allowPeerUpdates", true).toBool();
    session.peerUpdate()->setUpdater(this);
    connect(&session, &Session::stateChanged, this, [this] {
        if (m_session.state() != Session::Idle) cancel();
    });
}

Updater::~Updater()
{
    m_session.peerUpdate()->setUpdater(nullptr);
    abandonPeerUpdate();
    resetTransfer();
    if (m_running) CloseHandle(m_running);
}

void Updater::markRunning()
{
    // Self-tests and the idle launcher never own an installed-client marker.
    if (installed() && !m_running) m_running = CreateMutexW(nullptr, FALSE, clientMarker());
}

bool Updater::canReplaceRuntime()
{
    if (m_patch) return true;
    // Full setup swaps the whole directory. Exclude concurrent installers
    // while checking whether any *other* instance still holds our marker.
    const auto setup = CreateMutexW(nullptr, FALSE, QStandardPaths::isTestModeEnabled()
        ? L"Local\\SmartRemote.StageSetup.69D57CD1" : L"Local\\SmartRemote.Setup.69D57CD1");
    if (!setup) return false;
    bool available = GetLastError() != ERROR_ALREADY_EXISTS;
    if (available) {
        if (m_running) CloseHandle(m_running);
        m_running = CreateMutexW(nullptr, FALSE, clientMarker());
        available = m_running && GetLastError() != ERROR_ALREADY_EXISTS;
    }
    CloseHandle(setup);
    return available;
}

void Updater::setAllowPeerUpdates(bool enabled)
{
    if (m_session.state() != Session::Idle || enabled == m_allowPeerUpdates) return;
    QSettings settings(updateSettings(), QSettings::IniFormat);
    settings.setValue("allowPeerUpdates", enabled);
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        m_session.inform(tr("无法保存更新偏好，请检查本机写入权限。"));
        emit automaticChanged();
        return;
    }
    m_allowPeerUpdates = enabled;
    emit automaticChanged();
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
    QLockFile lock(handoffPath() + ".lock");
    if (!m_session.elevated() && lock.tryLock(0) && pendingUpdate().isEmpty())
        QFile::remove(handoffPath());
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
    if (!m_peerTarget.isEmpty()) return;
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
    m_usingBackup = false;
    m_phase = Checking;
    fetch();
}

void Updater::returnForUpdate()
{
    if (m_launcher && m_session.elevated() && m_phase == Available
        && m_session.state() == Session::Idle && !m_session.account()->busy())
        QCoreApplication::exit(ReturnForUpdate);
}

void Updater::download()
{
    if (m_peerTarget.isEmpty()) {
        if (m_session.elevated()) return fail(tr("请切换到普通模式下载和安装更新。"));
        if (m_session.state() != Session::Idle) return;
    } else if (m_session.state() != Session::Sharing || !m_session.controlAllowed()
               || (m_session.elevated() && !m_launcher) || !installed() || !m_allowPeerUpdates) return;
    if (m_phase != Available) return;
    if (!QDir().mkpath(updateCache())) return fail(tr("无法创建更新缓存目录。"));
    m_dir = std::make_unique<QTemporaryDir>(updateCache() + "/package-XXXXXX");
    m_file.setFileName(m_dir->filePath(m_patch ? Patch : Setup));
    if (!m_dir->isValid() || !m_file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return fail(tr("无法创建临时文件，请检查磁盘空间和写入权限。"));
    m_phase = Downloading;
    fetch();
}

void Updater::fetch()
{
    // Both origins use the same immutable tag paths. Never refresh latest
    // when retrying a package or resolving a peer's exact version.
    const auto version = m_phase == Checking ? m_peerTarget : m_release.version;
    const auto dir = version.isEmpty() ? QStringLiteral("latest/download/") : "download/v" + version + "/";
    const auto name = m_phase == Checking ? Manifest : (m_patch ? Patch : Setup);
    const auto url = (m_usingBackup ? Backup : Primary).resolved(QUrl(dir + name));
    if (!updates::trustedUrl(url)) return fail(tr("更新地址未通过验证。"));
    QNetworkRequest request(url);
    request.setRawHeader("User-Agent", "SmartRemote-Updater/1");
    request.setRawHeader("Accept-Encoding", "identity");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setMaximumRedirectsAllowed(5);
    request.setTransferTimeout(m_phase == Checking ? (m_usingBackup ? 12000 : 6000)
                                                   : (m_usingBackup ? 30000 : 10000));
    m_reply = m_network->get(request);
    m_reply->setReadBufferSize(256 * 1024);
    connect(m_reply, &QNetworkReply::redirected, this, [this](const QUrl &target) {
        // The static primary never redirects. Only GitHub can redirect to
        // its release CDN, and cannot redirect back to the primary.
        if (!m_usingBackup || target.host() == Primary.host() || !updates::trustedUrl(target))
            return fail(tr("更新地址未通过验证。"));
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
    const auto url = m_reply->url();
    if (!updates::trustedUrl(url) || (m_usingBackup ? url.host() == Primary.host() : url != m_reply->request().url()))
        return fail(tr("更新地址未通过验证。"));
    if (m_reply->error() != QNetworkReply::NoError || status != 200) {
        if (m_usingBackup) {
            if (status == 404 && m_phase == Checking)
                return fail(tr("GitHub 备用源未找到对应版本的更新清单，请稍后再试。"));
            return fail(tr("无法从阿里云和 GitHub 获取更新，请检查网络后重试。"));
        }
        // Retry transport/HTTP errors only. Discard partial bytes, keeping
        // the verified manifest for the peer's restart handoff.
        m_reply->disconnect(this);
        m_reply->deleteLater();
        m_reply = nullptr;
        m_received = 0;
        if (m_phase == Checking) m_manifest.clear();
        else if (!m_file.resize(0) || !m_file.seek(0))
            return fail(tr("无法重置临时文件，请检查磁盘空间和写入权限。"));
        m_usingBackup = true;
        return fetch();
    }
    auto *reply = m_reply;
    if (m_reply->bytesAvailable()) readData();
    if (m_reply != reply) return;
    m_reply->deleteLater();
    m_reply = nullptr;
    if (m_phase == Checking) {
        const auto release = updates::parseManifest(m_manifest);
        if (m_peerTarget.isEmpty()) m_manifest.clear();
        m_received = 0;
        if (!release) return fail(tr("更新清单格式或签名无效，已拒绝更新。"));
        if (!m_peerTarget.isEmpty() && release->version != m_peerTarget)
            return fail(tr("签名版本与请求的版本不一致。"));
        if (!updates::newer(release->version, m_peerTarget.isEmpty() ? QCoreApplication::applicationVersion()
                                                                    : m_session.peerUpdate()->localVersion()))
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
    if (!m_peerTarget.isEmpty()) return;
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

void Updater::checkPeerVersion(const QString &target)
{
    if (!installed() || !m_allowPeerUpdates || (m_session.elevated() && !m_launcher)
        || m_session.state() != Session::Sharing || !m_session.controlAllowed()
        || m_reply || !m_peerTarget.isEmpty()
        || !updates::newer(target, m_session.peerUpdate()->localVersion())) return;
    m_peerTarget = target;
    m_phase = Checking;
    m_error.clear();
    m_patch = false;
    m_release = {};
    m_usingBackup = false;
    fetch();
}

void Updater::abandonPeerUpdate()
{
    if (m_peerTarget.isEmpty()) return;
    if (m_prepared) QFile::remove(handoffPath());
    m_prepared = false;
    m_peerTarget.clear();
    resetTransfer();
    m_release = {};
    setPhase(Idle);
}

bool Updater::prepareRestart(const QJsonObject &resume)
{
    if (m_phase != Ready || !m_dir || m_peerTarget.isEmpty() || m_prepared ||
        m_session.state() != Session::Sharing || !m_session.controlAllowed()) return false;
    if (!QDir().mkpath(QFileInfo(handoffPath()).absolutePath())) return false;
    QLockFile lock(handoffPath() + ".lock");
    if (!lock.tryLock(0) || !pendingUpdate().isEmpty()) return false;
    // The installer receives only a fixed switch. No account passwords,
    // invitation codes or file paths from the viewer enter a command line.
    const QJsonObject job{{"format", "SmartRemote/session/1"}, {"resume", resume},
        {"pid", QCoreApplication::applicationPid()}, {"target", m_peerTarget},
        {"source", m_session.peerUpdate()->localVersion()},
        {"expires", QDateTime::currentMSecsSinceEpoch() + 120000},
        {"manifest", QString::fromLatin1(m_manifest.toBase64())},
        {"package", QDir(m_dir->path()).dirName()}};
    const auto bytes = protectUserData(QJsonDocument(job).toJson(QJsonDocument::Compact), true);
    QSaveFile file(handoffPath());
    m_prepared = !bytes.isEmpty() && file.open(QIODevice::WriteOnly)
        && file.write(bytes) == bytes.size() && file.commit();
    return m_prepared;
}

bool Updater::launchPrepared(qint64 sourcePid)
{
    // Reopen and verify the package in the unelevated process even when a
    // privileged window did the download. Never run a peer-supplied path.
    TOKEN_ELEVATION token{};
    DWORD returned = 0;
    if (!GetTokenInformation(GetCurrentProcessToken(), TokenElevation, &token, sizeof(token), &returned)
        || token.TokenIsElevated) return false;
    const auto job = pendingUpdate();
    const auto runtime = installedRuntime();
    const auto package = job["package"].toString();
    static const QRegularExpression pattern(R"(\Apackage-[A-Za-z0-9]{6}\z)");
    if (runtime.isEmpty() || sourcePid <= 0 || job["pid"].toInteger() != sourcePid ||
        !pattern.match(package).hasMatch()) return false;
    const auto release = updates::parseManifest(QByteArray::fromBase64(job["manifest"].toString().toLatin1()));
    if (!release || release->version != job["target"].toString() ||
        !updates::newer(release->version, QCoreApplication::applicationVersion())) return false;
    const bool patch = runtime == release->runtime;
    const auto &asset = patch ? release->patch : release->setup;
    const QDir dir(updateCache() + '/' + package);
    const auto fileName = dir.filePath(patch ? Patch : Setup);
    const auto path = QDir::toNativeSeparators(fileName).toStdWString();
    HANDLE lock = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (lock == INVALID_HANDLE_VALUE) return false;
    QFile file(fileName);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const bool started = file.open(QIODevice::ReadOnly) && file.size() == asset.size &&
        hash.addData(&file) && hash.result() == asset.sha256 &&
        QProcess::startDetached(fileName, {"/S", "/RESUME"}, dir.path());
    CloseHandle(lock);
    return started;
}

bool Updater::commitRestart()
{
    if (!m_prepared || !m_dir || m_session.state() != Session::Sharing ||
        !m_session.controlAllowed() || (m_session.elevated() && !m_launcher)) return false;
    if (!m_session.elevated() && !launchPrepared(QCoreApplication::applicationPid())) return false;
    m_dir->setAutoRemove(false);
    m_prepared = false;
    m_peerTarget.clear();
    // This exit is already authorized by the update action. Do not open
    // the tray's interactive confirmation while the installer waits.
    QCoreApplication::exit(m_session.elevated() ? ReturnForPeerUpdate : 0);
    return true;
}

void Updater::resumeAfterUpdate()
{
    QLockFile lock(handoffPath() + ".lock");
    if (m_session.elevated() || !installed() || !lock.tryLock(100)) return;
    const auto job = pendingUpdate();
    const auto version = m_session.peerUpdate()->localVersion();
    const auto release = updates::parseManifest(QByteArray::fromBase64(job["manifest"].toString().toLatin1()));
    if (!QFile::remove(handoffPath()) || !m_allowPeerUpdates || !release ||
        job["target"] != release->version || !updates::newer(release->version, job["source"].toString()) ||
        (version != release->version && version != job["source"].toString())) {
        m_session.inform(tr("更新重连已失效，请重新发起连接。"));
        return;
    }
    const auto desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (desktop) CloseDesktop(desktop);
    const auto resume = job["resume"].toObject();
    if (!desktop || !m_session.peerUpdate()->restore(resume, job["expires"].toInteger()))
        m_session.inform(tr("暂时无法恢复更新前的连接，请重新发起连接。"));
    if (desktop) m_session.account()->resumeUpdate(resume, job["source"].toString());
}
