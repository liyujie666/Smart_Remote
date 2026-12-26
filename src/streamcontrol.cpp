#include "streamcontrol.h"

namespace {
codec::VideoSettings withDisplay(sr::session::VideoSettings s, QSize limit)
{
    return {s.height, s.fps, s.bitrateKbps, s.hardware, s.jpegOnly, limit};
}
}

void StreamControl::reset(codec::VideoSettings s, bool adaptive)
{
    m_displayLimit = s.displayLimit;
    sr::session::StreamControl::reset({s.height, s.fps, s.bitrateKbps, s.hardware, s.jpegOnly}, adaptive);
}

codec::VideoSettings StreamControl::target() const
{
    return withDisplay(sr::session::StreamControl::target(), m_displayLimit);
}

codec::VideoSettings StreamControl::current() const
{
    return withDisplay(sr::session::StreamControl::current(), m_displayLimit);
}
