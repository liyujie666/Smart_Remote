#pragma once
#include <QLockFile>
#include <QJsonObject>
#include <QMap>
#include <QSqlDatabase>
#include <memory>

struct AccountRecord {
    QByteArray salt, digest;
    QMap<QString, QString> devices; // account-scoped identity -> display name
};

// The locator is account-scoped and never part of a directory response.
// It cannot authenticate a session or resume an old installation's login.
struct DeviceInfo {
    QString locator;
    QJsonObject details;
};

class HubStore {
public:
    static constexpr int UserLimit = 512, DeviceLimit = 64, Iterations = 600000;
    static bool validUser(const QString &user);
    static bool validName(const QString &name);
    ~HubStore();
    enum class OpenMode { CreateOrImport, Existing, Verify };
    bool open(const QString &legacyFile, OpenMode mode = OpenMode::CreateOrImport);
    const QMap<QString, AccountRecord> &accounts() const { return users; }
    bool enroll(const QString &user, const AccountRecord &record, const QString &id,
                const QString &installation, QString &number,
                const QByteArray &loginDigest = {}, qint64 lifetimeMs = 0,
                const DeviceInfo &info = {}, const QString &replaces = {});
    QString previousIdentity(const QString &user, const QString &locator) const;
    QMap<QString, QJsonObject> deviceDetails(const QString &user) const;
    bool saveDetails(const QString &user, const QString &id, const DeviceInfo &info);
    enum class LoginResult { Accepted, Invalid, Unavailable };
    LoginResult rotateLogin(const QString &user, const QString &id, const QString &installation,
                            const QByteArray &digest, const QByteArray &replacement, qint64 lifetimeMs,
                            QString &number);
    bool revokeLogin(const QString &user, const QString &id);
    bool purgeLogins(qint64 lifetimeMs);
    bool remove(const QString &user, const QString &id);
    bool renameDevice(const QString &user, const QString &id, const QString &name);
    enum class FeedbackResult { Saved, Conflict, DailyLimit, Full, Unavailable };
    FeedbackResult saveFeedback(const QString &user, const QString &device, const QString &requestId,
                                const QString &kind, const QString &text);
    QMap<QString, QString> coverTags(const QString &user) const;
    QByteArray cover(const QString &user, const QString &id) const;
    bool setCover(const QString &user, const QString &id, const QByteArray &jpeg);
    void log(bool security, const QString &event, const QString &actor, const QString &target = {});
private:
    bool import(const QString &file);
    bool initialize();
    bool load();
    bool insertUser(const QString &user, const AccountRecord &record);
    QString allocate(const QString &installation);
    std::unique_ptr<QLockFile> lock;
    QSqlDatabase db;
    QMap<QString, AccountRecord> users;
};
