#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>

struct CameraSnapshot
{
    uint64_t seq = 0;
    float    view[16] = {};
    float    proj[16] = {};
    float    playerPos[3] = {};
    int64_t  mouseX = 0, mouseY = 0;
    bool     valid = false;
};

class SnapshotChannel
{
public:
    CameraSnapshot& BeginWrite() { return m_buf[m_write]; }

    void EndWrite()
    {
        int prev = m_ready.exchange(m_write | kDirty, std::memory_order_acq_rel);
        m_write = prev & ~kDirty;
    }

    bool Read(CameraSnapshot& out)
    {
        if (!(m_ready.load(std::memory_order_acquire) & kDirty)) return false;
        int prev = m_ready.exchange(m_read, std::memory_order_acq_rel);
        m_read = prev & ~kDirty;
        out = m_buf[m_read];
        return true;
    }

private:
    static constexpr int kDirty = 4;
    CameraSnapshot    m_buf[3];
    int               m_write = 0;
    int               m_read = 1;
    std::atomic<int>  m_ready{ 2 };
};

extern SnapshotChannel g_cameraChannel;