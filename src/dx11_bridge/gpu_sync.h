#pragma once

#include "bridge/common.h"
#include "bridge/config.h"

#include <d3d9.h>

namespace bridge {

class GpuSync {
public:
    static constexpr uint32_t kMaxSyncSlots = 3;

    GpuSync() = default;
    ~GpuSync() = default;

    HRESULT Initialize(IDirect3DDevice9Ex* device, uint32_t slotCount = kMaxSyncSlots);
    void Reset() noexcept;
    bool WaitSlot(uint32_t slot, uint32_t maxWaitMicroseconds) noexcept;
    bool IssueAndFlushSlot(uint32_t slot) noexcept;
    bool SyncSlot(uint32_t slot, SyncMode mode, uint32_t maxWaitMicroseconds) noexcept;

private:
    ComPtr<IDirect3DQuery9> queries_[kMaxSyncSlots];
    bool slotIssued_[kMaxSyncSlots]{};
    uint32_t slotCount_ = 0;
    LARGE_INTEGER qpcFreq_{};
};

} // namespace bridge
