#include "session.h"
#include <algorithm>
#include <utility>

QList<Session *> Session::participants()
{
    auto streams = m_others;
    if (m_state == Sharing) streams.prepend(this);
    return streams;
}

int Session::controllerCount() const
{
    int count = m_state == Sharing && m_host.control();
    for (const auto *other : m_others)
        count += other->m_state == Sharing && other->m_host.control();
    return count;
}

bool Session::pendingController() const
{
    return std::any_of(m_others.cbegin(), m_others.cend(),
        [](const Session *s) { return s->m_state == Authorizing; });
}

QVariantList Session::controllers()
{
    QVariantList rows;
    for (auto *s : participants()) {
        rows.append(QVariantMap{{"id", s->m_controllerId}, {"name", s->peer()},
            {"controlling", s->m_state == Sharing && s->m_host.control()},
            {"pending", s->m_state == Authorizing}, {"connecting", s->m_state == Connecting},
            {"canRevoke", s->autoGranted() || s->trustedPeer()}});
    }
    return rows;
}

void Session::disconnectController(const QString &id, bool revoke)
{
    if (m_locked || id.isEmpty()) return;
    for (auto *s : participants()) {
        if (id != s->m_controllerId) continue;
        if (revoke && (s->autoGranted() || s->trustedPeer()))
            return m_account.revoke(s->m_account.m_peerId);
        if (s->m_state == Authorizing) return s->reject();
        return s->finish(tr("已断开指定设备。"));
    }
}

void Session::approveController(const QString &id)
{
    if (m_locked || id.isEmpty() || m_exitRemaining) return;
    for (auto *s : std::as_const(m_others))
        if (id == s->m_controllerId && s->m_state == Authorizing)
            return s->approve(true);
}

bool Session::addController(const QJsonObject &msg)
{
    if (m_primary || !m_account.online() || m_disconnectedSession || m_peerUpdate.busy() ||
        m_exitRemaining || m_transfer.busy() || m_transfer.inputBlocked() || m_transfer.pickerOpen() ||
        msg["assist"].toBool() || !msg["host"].toBool() || msg["sid"].toString().isEmpty() ||
        msg["id"].toString().isEmpty() || msg["id"] == m_account.m_id) return false;
    const auto existing = participants();
    if (existing.isEmpty() || existing.size() >= 4) return false;
    for (auto *s : existing) {
        const auto &a = s->m_account;
        if (!a.m_host || a.m_assist || s->m_state != Sharing || !s->m_host.control() ||
            a.m_sid == msg["sid"] || a.m_peerId == msg["id"]) return false;
    }
    if (m_modeTimer.isActive()) {
        m_modeTimer.stop();
        reportDesktopMode(m_desktopRequest, {}, false);
        if (m_state != Sharing) return false;
    }

    // Each peer keeps its own authenticated route, codec references, ACK
    // window, control epoch and timers. Only directory signalling is shared.
    auto *s = new Session(m_endpoints, m_port);
    s->setParent(this);
    s->m_primary = this;
    s->m_controllerId = QString::number(++m_nextController);
    s->m_elevated = m_elevated;
    s->m_locked = m_locked;
    s->m_detectInterfaces = m_detectInterfaces;
    s->configureVideo(targetHeight(), targetFps(), targetMbps(), codecMode(), adaptive());
    auto &account = s->m_account;
    account.m_directory = &m_account;
    account.m_multiHost = true;
    account.m_profiles = m_account.m_profiles;
    account.m_id = m_account.m_id;
    m_others.append(s);
    s->m_clipboardEnabled = m_clipboardEnabled;
    connect(this, &Session::clipboardEnabledChanged, s, [this, s] {
        s->m_clipboardEnabled = m_clipboardEnabled;
        s->updateClipboard();
    });
    connect(s, &Session::stateChanged, this, [this, s] {
        if (s->m_state == Idle) {
            m_others.removeOne(s);
            s->releaseOwner();
            s->deleteLater();
            if (m_state == Idle && m_others.isEmpty()) transition(Idle);
        } else if (s->m_state == Authorizing) {
            freezeControllers();
        }
        // If the first connection left while another was waiting for
        // consent, re-evaluate the tray state and physical mouse observer.
        if (m_state == Idle && !m_others.isEmpty() &&
            (s->m_state == Sharing || s->m_state == Idle)) emit stateChanged();
        refreshControllers();
        if (s->m_state == Authorizing || s->m_state == Sharing) emit controllerAttention();
    });
    emit controllerAdded(s);
    account.begin(msg);
    return true;
}

void Session::refreshControllers()
{
    if (state() != Sharing) m_managing = false;
    const bool paused = m_managing || pendingController() || participants().size() > 1;
    setClipboardPaused(paused);
    for (auto *s : QList(m_others)) s->setClipboardPaused(paused);
    emit controllersChanged();
}

void Session::setManagingControllers(bool managing)
{
    if (m_managing == managing || (managing && state() != Sharing)) return;
    m_managing = managing;
    if (managing) freezeControllers();
    refreshControllers();
}

void Session::freezeControllers()
{
    for (auto *s : participants()) emit s->releaseRequested();
}

void Session::releaseOwner()
{
    auto *root = group();
    if (root->m_owner == this) root->m_owner = nullptr;
    m_held.clear();
    m_suppressed.clear();
}

bool Session::acceptInput(const wire::Input *input)
{
    using I = wire::Input;
    auto *root = group();
    const bool down = input && (input->action == I::Down || input->action == I::KeyDown);
    const bool up = input && (input->action == I::Up || input->action == I::KeyUp);
    const int key = (down || up) ? input->code +
        ((input->action == I::Down || input->action == I::Up) ? 512 : 256 * input->value) : 0;
    if (up && m_suppressed.remove(key)) return false;
    // A refused Ctrl or mouse down must never turn into a partial chord or
    // an unpaired drag after a handoff. Drop its repeats until the real up.
    // Consent always freezes every controller. A manually opened roster
    // routes pointer/key events through the guarded panel path instead.
    const bool blocked = root->pendingController() || (root->m_managing && !input) ||
        (m_primary && (root->m_exitRemaining || root->m_transfer.inputBlocked()));
    const auto *owner = root->m_owner;
    if (blocked || !m_suppressed.isEmpty() ||
        (owner != this && (up || (owner && (!owner->m_held.isEmpty() || !root->m_turn.hasExpired()))))) {
        if (down) m_suppressed.insert(key);
        return false;
    }
    if (down) m_held.insert(key);
    if (up) m_held.remove(key);
    root->m_owner = this;
    // Mouse hover has a shorter turn than typing, clicking or scrolling.
    root->m_turn = QDeadlineTimer(input && input->action == I::Move ? 200 : 700, Qt::PreciseTimer);
    return true;
}
