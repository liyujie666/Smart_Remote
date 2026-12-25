#pragma once

#include <QImage>
#include <QThread>
#include <atomic>
#include <functional>
#include <windows.h>
#include <shellapi.h>

class Session;
class QQuickWindow;

// The native menu runs its own modal message loop. Keep it off the thread
// responsible for network I/O, frame acknowledgements and remote input.
class SystemTray final : public QThread {
    Q_OBJECT
public:
    using Notify = std::function<bool(DWORD, NOTIFYICONDATAW *)>;
    SystemTray(Session &session, QQuickWindow &window, Notify notify = Shell_NotifyIconW);
    ~SystemTray() override;
signals:
    void availabilityChanged(bool available);
    void showRequested();
    void hideRequested();
    void exitRequested();
private:
    void run() override;
    bool eventFilter(QObject *object, QEvent *event) override;
    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM w, LPARAM l);
    void refresh(HWND window);
    void menu(HWND window, POINT position);
    const wchar_t *status() const;

    Session &m_session;
    QQuickWindow &m_window;
    Notify m_notify;
    QImage m_image;
    enum Status { Ready, Authorizing, Controlled, Shared, Viewing };
    std::atomic<Status> m_status{Ready};
    std::atomic<HWND> m_handle{nullptr};
    // Accessed only by the tray thread.
    NOTIFYICONDATAW m_data{};
    HICON m_icon = nullptr, m_sharingIcon = nullptr;
    UINT m_taskbarCreated = 0;
    bool m_registered = false, m_version4 = false;
};
