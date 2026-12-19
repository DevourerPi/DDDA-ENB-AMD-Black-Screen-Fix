#include "dx11_bridge/gpu_sync.h"
#include "bridge/logger.h"

#include <intrin.h>

namespace bridge {

HRESULT GpuSync::Initialize(IDirect3DDevice9Ex* device, uint32_t slotCount) {
    Reset();
    if (!device || slotCount == 0 || slotCount > kMaxSyncSlots) {
        return E_INVALIDARG;
    }

    QueryPerformanceFrequency(&qpcFreq_);
    for (uint32_t i = 0; i < slotCount; ++i) {
        const HRESULT hr = device->CreateQuery(D3DQUERYTYPE_EVENT, &queries_[i]);
        if (FAILED(hr)) {
            HR_LOG(hr, "IDirect3DDevice9Ex::CreateQuery(D3DQUERYTYPE_EVENT)");
            Reset();
            return hr;
        }
        slotIssued_[i] = false;
    }
    slotCount_ = slotCount;
    return S_OK;
}

void GpuSync::Reset() noexcept {
    for (uint32_t i = 0; i < kMaxSyncSlots; ++i) {
        queries_[i].Reset();
        slotIssued_[i] = false;
    }
    slotCount_ = 0;
}

bool GpuSync::WaitSlot(uint32_t slot, uint32_t maxWaitMicroseconds) noexcept {
    if (slot >= slotCount_ || !queries_[slot] || !slotIssued_[slot]) {
        return true;
    }

    HRESULT hr = queries_[slot]->GetData(nullptr, 0, 0);
    if (hr != S_FALSE) {
        slotIssued_[slot] = false;
        return SUCCEEDED(hr);
    }

    LARGE_INTEGER start{};
    QueryPerformanceCounter(&start);
    const LONGLONG maxTicks = (qpcFreq_.QuadPart > 0)
                                  ? (qpcFreq_.QuadPart * static_cast<LONGLONG>(maxWaitMicroseconds)) / 1000000LL
                                  : 0;
    const LONGLONG spinTicks = (qpcFreq_.QuadPart > 0)
                                   ? (qpcFreq_.QuadPart * 200LL) / 1000000LL
                                   : 0;
    const LONGLONG sleepTicks = (qpcFreq_.QuadPart > 0)
                                    ? (qpcFreq_.QuadPart * 16000LL) / 1000000LL
                                    : 0;

    while (hr == S_FALSE) {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const LONGLONG elapsed = now.QuadPart - start.QuadPart;
        if (maxTicks > 0 && elapsed >= maxTicks) {
            slotIssued_[slot] = false;
            return false;
        }
        if (elapsed < spinTicks) {
            for (int p = 0; p < 16; ++p) {
                _mm_pause();
            }
        } else if (sleepTicks == 0 || elapsed < sleepTicks) {
            SwitchToThread();
        } else {
            Sleep(1);
        }
        hr = queries_[slot]->GetData(nullptr, 0, 0);
    }

    slotIssued_[slot] = false;
    return SUCCEEDED(hr);
}

bool GpuSync::IssueAndFlushSlot(uint32_t slot) noexcept {
    if (slot >= slotCount_ || !queries_[slot]) {
        return true;
    }
    if (FAILED(queries_[slot]->Issue(D3DISSUE_END))) {
        slotIssued_[slot] = false;
        return false;
    }
    const HRESULT hr = queries_[slot]->GetData(nullptr, 0, D3DGETDATA_FLUSH);
    slotIssued_[slot] = (hr == S_FALSE);
    return SUCCEEDED(hr);
}

bool GpuSync::SyncSlot(uint32_t slot, SyncMode mode, uint32_t maxWaitMicroseconds) noexcept {
    if (!IssueAndFlushSlot(slot)) {
        return false;
    }
    if (mode == SyncMode::EventWait) {
        return WaitSlot(slot, maxWaitMicroseconds);
    }
    return true;
}

} // namespace bridge
