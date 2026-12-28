#pragma once

#include <QImage>
#include <memory>

namespace sr::console {

// Local capture is a single outstanding request on the media worker. No
// credentials, keyboard events or network data are accepted by the child.
struct Binding {
    quint64 instance = 0;
    quint64 boundary = 0;
    quint32 session = 0;
    bool valid() const { return instance && boundary && session && session != 0xffffffffu; }
    bool operator==(const Binding &) const = default;
    bool interruptedBy(const Binding &next) const
    {
        return (valid() || next.valid()) && *this != next;
    }
    bool canDeliverTo(const Binding &current, quint32 activeConsole) const
    {
        return !interruptedBy(current) && (!valid() || session == activeConsole);
    }
};

class DesktopAgent final {
public:
    enum class Result { Image, Unchanged, Paused, Detached, Failed };
    struct Frame {
        Result result = Result::Failed;
        // Non-owning until the next grab or the destruction of this agent.
        QImage image;
        QString backend;
    };
    explicit DesktopAgent(Binding binding);
    ~DesktopAgent();
    Frame grab(bool includePointer, bool refresh);
    // Runs the real executable on an artificial pattern, never a real desktop.
    static bool testPattern();

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
} // namespace sr::console
