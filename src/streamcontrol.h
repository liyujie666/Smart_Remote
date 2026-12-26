#pragma once
#include "video.h"
#include <sr/stream_control.h>

// The encoder consumes QSize. Frame accounting and adaptation stay in the SDK.
class StreamControl : public sr::session::StreamControl {
public:
    void reset(codec::VideoSettings settings, bool adaptive);
    codec::VideoSettings target() const;
    codec::VideoSettings current() const;

private:
    QSize m_displayLimit;
};
