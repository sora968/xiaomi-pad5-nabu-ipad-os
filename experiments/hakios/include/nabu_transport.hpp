// SPDX-License-Identifier: MIT
#pragma once
#include "NativeAdrenoABI.h"
#include "hakios-metal/gpu.hpp"
#include <map>
#include <unordered_map>

namespace hackios {
class NativeApi {
public:
    struct Surface {
        uintptr_t owner=0;
        void* pixels=nullptr;
        uint64_t bytes=0;
        uint32_t rowBytes=0,width=0,height=0,format=0,planes=0;
    };
    virtual ~NativeApi() = default;
    virtual int call(uint32_t method, const void* input, size_t inputBytes,
                     void* output, size_t outputBytes) = 0;
    virtual int64_t nowNs() = 0;
    virtual int surface(uint32_t,Surface*) { return ENOTSUP; }
    virtual void releaseSurface(uintptr_t) {}
};

// A640 native transport. Scheduler completion IDs differ from hardware fences.
class NabuTransport final : public hakios::metal::Transport {
public:
    explicit NabuTransport(std::unique_ptr<NativeApi> api);
    int initialize(std::string* why);
    int call(uint32_t request, void* data, size_t size) override;
    void* map(uint32_t handle, uint64_t size) override;
    void unmap(uint32_t handle, void* address) override;
    int64_t nowNs() override { return api_->nowNs(); }
    const NativeAdrenoAbiDeviceInfo& info() const { return info_; }
private:
    struct Buffer {
        uint64_t native, bytes, iova, mapId = 0, lastFence = 0;
        void* cpu = nullptr;
        uintptr_t surfaceOwner=0;
        uint32_t surfaceId=0,surfaceOffset=0;
    };
    std::unique_ptr<NativeApi> api_;
    NativeAdrenoAbiParams params_{};
    NativeAdrenoAbiDeviceInfo info_{};
    NativeAdrenoAbiSubmitCaps caps_{};
    NativeAdrenoAbiAsyncCaps async_{};
    std::mutex submitMutex_; // Admission order; completion waits never hold this.
    std::mutex mutex_;
    std::map<uint64_t,uint64_t> free_;
    std::unordered_map<uint32_t,Buffer> buffers_;
    std::unordered_map<uint32_t,uint64_t> queues_, fences_;
    uint32_t nextBuffer_ = 1, nextQueue_ = 1, nextFence_ = 1;
    bool ready_ = false;
    uint64_t reserve(uint64_t bytes);
    void release(uint64_t iova, uint64_t bytes);
    int submit(hakios::metal::MsmGemSubmit& request, std::unique_lock<std::mutex>& stateLock);
    int wait(uint64_t nativeFence, const hakios::metal::MsmTimespec& deadline);
    int cpStream(const Buffer& command, uint64_t offset, uint64_t bytes,
                 const std::vector<NativeAdrenoAbiSubmitResourceV2>& resources) const;
};
std::unique_ptr<NativeApi> openNativeApi(std::string* why);
}
