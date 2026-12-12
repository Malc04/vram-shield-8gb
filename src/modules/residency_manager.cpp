#include "modules/residency_manager.hpp"

#include <d3dcommon.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <string>

namespace vram_shield {

namespace {

// Private GUID attached to tracked ID3D12Heap objects so D3D12 notifies us on exact heap destruction.
// {8D49E6A3-7C91-4B3C-9F60-3070A8861201}
constexpr GUID kHeapDestructionNotifierGuid = {
    0x8d49e6a3, 0x7c91, 0x4b3c, {0x9f, 0x60, 0x30, 0x70, 0xa8, 0x86, 0x12, 0x01}
};

class HeapDestructionNotifier final : public IUnknown {
public:
    HeapDestructionNotifier(
        ID3D12Heap* heap,
        ResidencyManager* manager,
        std::shared_ptr<std::atomic<bool>> alive_flag)
        : heap_(heap), manager_(manager), alive_flag_(std::move(alive_flag)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown)) {
            *ppvObject = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(ref_count_.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const long next = ref_count_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (next == 0) {
            if (alive_flag_ && alive_flag_->load(std::memory_order_acquire) && manager_ != nullptr) {
                manager_->on_heap_destroyed_callback(heap_);
            }
            delete this;
            return 0;
        }
        return static_cast<ULONG>(next);
    }

private:
    std::atomic<long> ref_count_{1};
    ID3D12Heap* heap_ = nullptr;
    ResidencyManager* manager_ = nullptr;
    std::shared_ptr<std::atomic<bool>> alive_flag_;
};

std::string read_d3d12_debug_name(ID3D12Object* obj) {
    if (obj == nullptr) {
        return {};
    }

    // Try wide debug name first (ID3D12Object::SetName sets WKPDID_D3DDebugObjectNameW)
    UINT size = 0;
    if (SUCCEEDED(obj->GetPrivateData(WKPDID_D3DDebugObjectNameW, &size, nullptr)) && size >= sizeof(wchar_t) && size <= 1024u) {
        std::wstring wbuf(size / sizeof(wchar_t), L'\0');
        if (SUCCEEDED(obj->GetPrivateData(WKPDID_D3DDebugObjectNameW, &size, wbuf.data()))) {
            while (!wbuf.empty() && wbuf.back() == L'\0') {
                wbuf.pop_back();
            }
            if (!wbuf.empty()) {
                const int needed = WideCharToMultiByte(CP_UTF8, 0, wbuf.c_str(), static_cast<int>(wbuf.size()), nullptr, 0, nullptr, nullptr);
                if (needed > 0) {
                    std::string out(static_cast<size_t>(needed), '\0');
                    WideCharToMultiByte(CP_UTF8, 0, wbuf.c_str(), static_cast<int>(wbuf.size()), out.data(), needed, nullptr, nullptr);
                    return out;
                }
            }
        }
    }

    // Fallback to ASCII WKPDID_D3DDebugObjectName
    size = 0;
    if (SUCCEEDED(obj->GetPrivateData(WKPDID_D3DDebugObjectName, &size, nullptr)) && size > 0u && size <= 512u) {
        std::string abuf(size, '\0');
        if (SUCCEEDED(obj->GetPrivateData(WKPDID_D3DDebugObjectName, &size, abuf.data()))) {
            while (!abuf.empty() && abuf.back() == '\0') {
                abuf.pop_back();
            }
            return abuf;
        }
    }

    return {};
}

bool contains_icase(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty() || haystack.size() < needle.size()) {
        return false;
    }
    const size_t limit = haystack.size() - needle.size();
    for (size_t i = 0; i <= limit; ++i) {
        bool match = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            const unsigned char a = static_cast<unsigned char>(haystack[i + j]);
            const unsigned char b = static_cast<unsigned char>(needle[j]);
            if (std::tolower(a) != std::tolower(b)) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

uint64_t estimate_resource_bytes(const reshade::api::resource_desc& desc) noexcept {
    if (desc.type == reshade::api::resource_type::buffer) {
        return desc.buffer.size;
    }
    const DXGI_FORMAT fmt = reshade_to_dxgi_format(desc.texture.format);
    if (desc.type == reshade::api::resource_type::texture_2d) {
        return compute_texture2d_mip_chain_bytes(
            fmt,
            desc.texture.width,
            desc.texture.height,
            desc.texture.levels,
            desc.texture.depth_or_layers);
    }
    if (desc.type == reshade::api::resource_type::texture_3d) {
        const auto bi = get_dxgi_format_block_info(fmt);
        return static_cast<uint64_t>(desc.texture.width) *
               static_cast<uint64_t>(desc.texture.height) *
               static_cast<uint64_t>(desc.texture.depth_or_layers) *
               bi.bytes_per_unit;
    }
    return 0;
}

D3D12_RESIDENCY_PRIORITY class_to_priority(ResidencyClass cls) noexcept {
    switch (cls) {
    case ResidencyClass::CriticalMax:     return D3D12_RESIDENCY_PRIORITY_MAXIMUM;
    case ResidencyClass::SecondaryLow:    return D3D12_RESIDENCY_PRIORITY_LOW;
    case ResidencyClass::ProtectedNormal:
    case ResidencyClass::NeutralSmall:
    case ResidencyClass::IgnoreCpu:
    default:                              return D3D12_RESIDENCY_PRIORITY_NORMAL;
    }
}

bool is_safe_pageable_heap(const D3D12_HEAP_PROPERTIES& props, D3D12_HEAP_FLAGS flags) noexcept {
    if (props.Type != D3D12_HEAP_TYPE_DEFAULT) {
        return false;
    }
    constexpr D3D12_HEAP_FLAGS kForbiddenFlags =
        D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER | D3D12_HEAP_FLAG_ALLOW_DISPLAY;
    return (flags & kForbiddenFlags) == 0;
}

} // namespace

bool is_dlss_fg_debug_name(std::string_view name) noexcept {
    if (name.empty()) {
        return false;
    }
    static constexpr std::array<std::string_view, 12> kTokens = {
        "dlss",
        "ngx",
        "sl.",
        "streamline",
        "fsr",
        "opticalflow",
        "optical_flow",
        "motionvector",
        "motion_vector",
        "velocity",
        "hudless",
        "framegen",
    };
    for (const auto& tok : kTokens) {
        if (contains_icase(name, tok)) {
            return true;
        }
    }
    return contains_icase(name, "interpolation");
}

ResidencyClass classify_resource_for_residency(const ResidencyClassifyInput& in) noexcept {
    if (in.heap != reshade::api::memory_heap::default_) {
        return ResidencyClass::IgnoreCpu;
    }

    using reshade::api::resource_usage;

    const bool is_rt = (in.usage & resource_usage::render_target) != resource_usage::undefined;
    const bool is_ds = (in.usage & resource_usage::depth_stencil) != resource_usage::undefined;
    const bool is_uav = (in.usage & resource_usage::unordered_access) != resource_usage::undefined;
    const bool is_srv = (in.usage & resource_usage::shader_resource) != resource_usage::undefined;
    const bool is_as =
        (in.usage & resource_usage::acceleration_structure) != resource_usage::undefined ||
        in.initial_state == resource_usage::acceleration_structure;

    if (is_rt || is_ds) {
        return ResidencyClass::CriticalMax;
    }

    if (in.protect_dlss_fg && is_dlss_fg_debug_name(in.debug_name)) {
        return ResidencyClass::CriticalMax;
    }

    if (is_uav) {
        if (in.type == reshade::api::resource_type::texture_2d) {
            if (in.width >= 640u && in.height >= 360u) {
                return ResidencyClass::CriticalMax;
            }
            if (in.protect_dlss_fg && is_srv && is_dlss_fg_candidate_dxgi_format(in.dxgi_format) &&
                in.width >= 320u && in.height >= 180u) {
                return ResidencyClass::CriticalMax;
            }
        } else if (in.type == reshade::api::resource_type::texture_3d) {
            return ResidencyClass::CriticalMax;
        } else if (in.type == reshade::api::resource_type::buffer && in.estimated_bytes >= (256ull * 1024ull)) {
            return ResidencyClass::CriticalMax;
        }
    }

    if (is_as) {
        return ResidencyClass::ProtectedNormal;
    }

    if (in.demote_secondary && in.estimated_bytes >= in.low_priority_threshold_bytes) {
        return ResidencyClass::SecondaryLow;
    }

    return ResidencyClass::NeutralSmall;
}

ResidencyManager::~ResidencyManager() {
    shutdown();
}

bool ResidencyManager::initialize(ID3D12Device* native_device, ModConfig* config) {
    shutdown();
    if (native_device == nullptr || config == nullptr) {
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D12Device1> dev1;
    if (FAILED(native_device->QueryInterface(IID_PPV_ARGS(&dev1))) || !dev1) {
        return false;
    }

    device1_ = std::move(dev1);
    config_ = config;
    alive_flag_ = std::make_shared<std::atomic<bool>>(true);
    return true;
}

void ResidencyManager::shutdown() {
    if (alive_flag_) {
        alive_flag_->store(false, std::memory_order_release);
    }

    std::unique_lock<std::shared_mutex> lock(mutex_);
    // Detach our COM private data interface from any still-live ID3D12Heap objects before DLL unload
    for (auto& [heap_ptr, rec] : heaps_) {
        if (heap_ptr != nullptr) {
            heap_ptr->SetPrivateData(kHeapDestructionNotifierGuid, 0, nullptr);
        }
    }
    heaps_.clear();
    placed_to_heap_.clear();
    committed_default_pageables_.clear();
    resources_.clear();
    device1_.Reset();
    config_ = nullptr;
    tracked_staging_bytes_.store(0u, std::memory_order_relaxed);
    dlss_fg_protected_count_.store(0u, std::memory_order_relaxed);
    dynamic_view_promotions_.store(0u, std::memory_order_relaxed);
}

ResidencyApplyResult ResidencyManager::apply_priority_with_fallback(
    ID3D12Pageable* pageable,
    D3D12_RESIDENCY_PRIORITY desired)
{
    ResidencyApplyResult result{};
    if (!device1_ || pageable == nullptr) {
        return result;
    }

    ID3D12Pageable* objs[1] = {pageable};
    D3D12_RESIDENCY_PRIORITY prios[1] = {desired};
    HRESULT hr = device1_->SetResidencyPriority(1u, objs, prios);

    if (SUCCEEDED(hr)) {
        result.succeeded = true;
        result.applied_priority = desired;
        return result;
    }

    // On Windows 10/11 WDDM without SeIncreaseBasePriorityPrivilege,
    // D3D12_RESIDENCY_PRIORITY_MAXIMUM (0xC8000000) can fail with E_ACCESSDENIED / E_INVALIDARG.
    // Retry immediately with D3D12_RESIDENCY_PRIORITY_HIGH (0xA0010000).
    if (desired == D3D12_RESIDENCY_PRIORITY_MAXIMUM) {
        prios[0] = D3D12_RESIDENCY_PRIORITY_HIGH;
        const HRESULT hr_high = device1_->SetResidencyPriority(1u, objs, prios);
        if (SUCCEEDED(hr_high)) {
            wddm_maximum_supported_.store(false, std::memory_order_relaxed);
            result.succeeded = true;
            result.applied_priority = D3D12_RESIDENCY_PRIORITY_HIGH;
            return result;
        }
        if (hr_high == E_INVALIDARG) {
            result.invalid_pageable_placed = true;
        }
        return result;
    }

    if (hr == E_INVALIDARG) {
        result.invalid_pageable_placed = true;
    }
    return result;
}

void ResidencyManager::promote_heap_locked(HeapRecord& rec, ResidencyClass new_class) {
    rec.state.observe(new_class);
    if (config_ == nullptr || !config_->residency_enabled.load(std::memory_order_relaxed)) {
        return;
    }

    const D3D12_RESIDENCY_PRIORITY target = rec.state.desired_priority();
    if (!rec.applied_once || target != rec.applied_priority) {
        // Never downgrade a heap once it was already promoted to HIGH/MAXIMUM
        if (rec.applied_once &&
            (rec.applied_priority == D3D12_RESIDENCY_PRIORITY_MAXIMUM ||
             rec.applied_priority == D3D12_RESIDENCY_PRIORITY_HIGH) &&
            target < D3D12_RESIDENCY_PRIORITY_HIGH)
        {
            return;
        }

        const auto applied = apply_priority_with_fallback(rec.heap, target);
        if (applied.succeeded) {
            rec.applied_priority = applied.applied_priority;
            rec.applied_once = true;
        }
    }
}

void ResidencyManager::on_native_committed_resource_created(
    ID3D12Resource* resource,
    const D3D12_HEAP_PROPERTIES* heap_props,
    D3D12_HEAP_FLAGS heap_flags)
{
    if (resource == nullptr || heap_props == nullptr) {
        return;
    }
    std::unique_lock<std::shared_mutex> lock(mutex_);
    placed_to_heap_.erase(resource);
    if (is_safe_pageable_heap(*heap_props, heap_flags)) {
        committed_default_pageables_.insert(resource);
    } else {
        committed_default_pageables_.erase(resource);
    }
}

void ResidencyManager::on_native_heap_created(ID3D12Heap* heap, const D3D12_HEAP_DESC* desc) {
    if (heap == nullptr || desc == nullptr || !device1_) {
        return;
    }
    if (!is_safe_pageable_heap(desc->Properties, desc->Flags)) {
        return;
    }

    std::unique_lock<std::shared_mutex> lock(mutex_);
    if (heaps_.find(heap) != heaps_.end()) {
        return;
    }

    HeapRecord rec{};
    rec.heap = heap;
    rec.size_bytes = desc->SizeInBytes;
    rec.flags = desc->Flags;

    // Attach COM destruction notifier so D3D12 cleans up the heap record automatically on Release()==0
    if (alive_flag_) {
        auto* notifier = new HeapDestructionNotifier(heap, this, alive_flag_);
        heap->SetPrivateDataInterface(kHeapDestructionNotifierGuid, notifier);
        notifier->Release(); // Heap now holds the sole reference
    }

    // Dedicated RT/DS heaps are immediately protected monotonically at CriticalMax
    if ((desc->Flags & D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES) == D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES) {
        promote_heap_locked(rec, ResidencyClass::CriticalMax);
    }

    heaps_.emplace(heap, rec);
}

void ResidencyManager::on_native_placed_resource_created(ID3D12Heap* heap, ID3D12Resource* resource) {
    if (heap == nullptr || resource == nullptr) {
        return;
    }
    std::unique_lock<std::shared_mutex> lock(mutex_);
    committed_default_pageables_.erase(resource);
    placed_to_heap_[resource] = heap;

    // Only register/promote ID3D12Heap* when optional Placed Heap Hooks are enabled.
    if (config_ == nullptr || !config_->placed_heap_hooks_enabled.load(std::memory_order_relaxed)) {
        return;
    }

    // If the heap existed before the user toggled Placed Heap Hooks ON mid-session, register it lazily now.
    if (heaps_.find(heap) == heaps_.end()) {
        const D3D12_HEAP_DESC hdesc = heap->GetDesc();
        if (is_safe_pageable_heap(hdesc.Properties, hdesc.Flags)) {
            HeapRecord rec{};
            rec.heap = heap;
            rec.size_bytes = hdesc.SizeInBytes;
            rec.flags = hdesc.Flags;
            if (alive_flag_) {
                auto* notifier = new HeapDestructionNotifier(heap, this, alive_flag_);
                heap->SetPrivateDataInterface(kHeapDestructionNotifierGuid, notifier);
                notifier->Release();
            }
            if ((hdesc.Flags & D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES) == D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES) {
                promote_heap_locked(rec, ResidencyClass::CriticalMax);
            }
            heaps_.emplace(heap, rec);
        }
    }
}

void ResidencyManager::on_heap_destroyed_callback(ID3D12Heap* heap) {
    if (heap == nullptr) {
        return;
    }
    std::unique_lock<std::shared_mutex> lock(mutex_);
    heaps_.erase(heap);
}

void ResidencyManager::on_init_resource(
    ID3D12Resource* resource,
    const reshade::api::resource_desc& desc,
    reshade::api::resource_usage initial_state)
{
    if (resource == nullptr || config_ == nullptr) {
        return;
    }

    const uint64_t est_bytes = estimate_resource_bytes(desc);

    // Track UPLOAD / READBACK staging bytes for Phase 1 spillover formula
    if (desc.heap == reshade::api::memory_heap::upload ||
        desc.heap == reshade::api::memory_heap::readback)
    {
        tracked_staging_bytes_.fetch_add(est_bytes, std::memory_order_relaxed);
        std::unique_lock<std::shared_mutex> lock(mutex_);
        CommittedRecord rec{};
        rec.resource = resource;
        rec.res_class = ResidencyClass::IgnoreCpu;
        rec.estimated_bytes = est_bytes;
        rec.is_staging = true;
        resources_[resource] = rec;
        return;
    }

    if (desc.heap != reshade::api::memory_heap::default_) {
        return;
    }

    const std::string dbg_name = read_d3d12_debug_name(resource);
    const bool protect_fg = config_->protect_dlss_fg_buffers.load(std::memory_order_relaxed);
    const bool is_fg_named = protect_fg && is_dlss_fg_debug_name(dbg_name);

    ResidencyClassifyInput input{};
    input.type = desc.type;
    input.heap = desc.heap;
    input.usage = desc.usage;
    input.initial_state = initial_state;
    input.dxgi_format = (desc.type == reshade::api::resource_type::buffer)
        ? DXGI_FORMAT_UNKNOWN
        : reshade_to_dxgi_format(desc.texture.format);
    input.width = (desc.type != reshade::api::resource_type::buffer) ? desc.texture.width : 0u;
    input.height = (desc.type != reshade::api::resource_type::buffer) ? desc.texture.height : 0u;
    input.estimated_bytes = est_bytes;
    input.debug_name = dbg_name;
    input.protect_dlss_fg = protect_fg;
    input.demote_secondary = config_->demote_secondary_textures.load(std::memory_order_relaxed);
    input.low_priority_threshold_bytes =
        static_cast<uint64_t>(config_->low_priority_threshold_mb.load(std::memory_order_relaxed)) * 1024ull * 1024ull;

    const ResidencyClass cls = classify_resource_for_residency(input);
    if (is_fg_named) {
        dlss_fg_protected_count_.fetch_add(1u, std::memory_order_relaxed);
    }

    std::unique_lock<std::shared_mutex> lock(mutex_);

    // Case 1: Placed resource known via passive CreatePlacedResource* vtable hook
    auto placed_it = placed_to_heap_.find(resource);
    if (placed_it != placed_to_heap_.end()) {
        ID3D12Heap* parent_heap = placed_it->second;
        if (config_->placed_heap_hooks_enabled.load(std::memory_order_relaxed)) {
            auto heap_it = heaps_.find(parent_heap);
            if (heap_it != heaps_.end()) {
                promote_heap_locked(heap_it->second, cls);
            }
        }
        CommittedRecord rec{};
        rec.resource = resource;
        rec.res_class = cls;
        rec.estimated_bytes = est_bytes;
        rec.is_dlss_fg = is_fg_named;
        rec.is_placed = true;
        resources_[resource] = rec;
        return;
    }

    // Case 2: Strict positive allowlist check!
    // NEVER call SetResidencyPriority on any resource not positively observed in CreateCommittedResource*
    // (D3D12Core.dll calls CDevice::RemoveDevice(DXGI_ERROR_INVALID_CALL) if SetResidencyPriority is
    // invoked on Placed, Reserved, OpenSharedHandle, or SwapChain backbuffer resources!).
    const bool is_shared_resource = (desc.flags & reshade::api::resource_flags::shared) != reshade::api::resource_flags::none;
    if (is_shared_resource || committed_default_pageables_.find(resource) == committed_default_pageables_.end()) {
        return;
    }

    CommittedRecord rec{};
    rec.resource = resource;
    rec.res_class = cls;
    rec.estimated_bytes = est_bytes;
    rec.is_dlss_fg = is_fg_named;

    if (config_->residency_enabled.load(std::memory_order_relaxed)) {
        const D3D12_RESIDENCY_PRIORITY desired = class_to_priority(cls);
        const auto applied = apply_priority_with_fallback(resource, desired);
        if (applied.succeeded) {
            rec.applied_priority = applied.applied_priority;
        }
    }

    resources_[resource] = rec;
}

void ResidencyManager::on_init_resource_view(
    ID3D12Resource* resource,
    reshade::api::resource_usage usage_type)
{
    if (resource == nullptr || config_ == nullptr) {
        return;
    }

    using reshade::api::resource_usage;
    const bool promotes =
        (usage_type & resource_usage::render_target) != resource_usage::undefined ||
        (usage_type & resource_usage::depth_stencil) != resource_usage::undefined ||
        (usage_type & resource_usage::unordered_access) != resource_usage::undefined;

    if (!promotes) {
        return;
    }

    std::unique_lock<std::shared_mutex> lock(mutex_);
    auto it = resources_.find(resource);
    if (it == resources_.end()) {
        return;
    }

    auto& rec = it->second;
    if (rec.is_staging || rec.res_class == ResidencyClass::CriticalMax) {
        return;
    }

    rec.res_class = ResidencyClass::CriticalMax;
    dynamic_view_promotions_.fetch_add(1u, std::memory_order_relaxed);

    if (rec.is_placed) {
        if (config_->placed_heap_hooks_enabled.load(std::memory_order_relaxed)) {
            auto pit = placed_to_heap_.find(resource);
            if (pit != placed_to_heap_.end()) {
                auto hit = heaps_.find(pit->second);
                if (hit != heaps_.end()) {
                    promote_heap_locked(hit->second, ResidencyClass::CriticalMax);
                }
            }
        }
        return;
    }

    if (config_->residency_enabled.load(std::memory_order_relaxed)) {
        const auto applied = apply_priority_with_fallback(resource, D3D12_RESIDENCY_PRIORITY_MAXIMUM);
        if (applied.succeeded) {
            rec.applied_priority = applied.applied_priority;
        }
    }
}

void ResidencyManager::on_destroy_resource(ID3D12Resource* resource) {
    if (resource == nullptr) {
        return;
    }
    std::unique_lock<std::shared_mutex> lock(mutex_);
    auto it = resources_.find(resource);
    if (it != resources_.end()) {
        if (it->second.is_staging) {
            const uint64_t bytes = it->second.estimated_bytes;
            uint64_t cur = tracked_staging_bytes_.load(std::memory_order_relaxed);
            while (true) {
                const uint64_t next = (cur > bytes) ? (cur - bytes) : 0ull;
                if (tracked_staging_bytes_.compare_exchange_weak(cur, next, std::memory_order_relaxed)) {
                    break;
                }
            }
        }
        resources_.erase(it);
    }
    placed_to_heap_.erase(resource);
    committed_default_pageables_.erase(resource);
}

bool ResidencyManager::is_known_placed_resource(ID3D12Resource* resource) const {
    if (resource == nullptr) {
        return false;
    }
    std::shared_lock<std::shared_mutex> lock(mutex_);
    if (placed_to_heap_.find(resource) != placed_to_heap_.end()) {
        return true;
    }
    auto it = resources_.find(resource);
    return (it != resources_.end() && it->second.is_placed);
}

ID3D12Heap* ResidencyManager::lookup_parent_heap(ID3D12Resource* resource) const {
    if (resource == nullptr) {
        return nullptr;
    }
    std::shared_lock<std::shared_mutex> lock(mutex_);
    auto it = placed_to_heap_.find(resource);
    return (it != placed_to_heap_.end()) ? it->second : nullptr;
}

void ResidencyManager::reapply_all_priorities() {
    if (!device1_ || config_ == nullptr) {
        return;
    }
    const bool demote = config_->demote_secondary_textures.load(std::memory_order_relaxed);
    const uint64_t threshold_bytes =
        static_cast<uint64_t>(config_->low_priority_threshold_mb.load(std::memory_order_relaxed)) * 1024ull * 1024ull;

    std::unique_lock<std::shared_mutex> lock(mutex_);

    for (auto& [res_ptr, rec] : resources_) {
        if (rec.is_staging || rec.is_placed || res_ptr == nullptr) {
            continue;
        }
        if (committed_default_pageables_.find(res_ptr) == committed_default_pageables_.end()) {
            continue;
        }
        ResidencyClass effective = rec.res_class;
        if (effective == ResidencyClass::SecondaryLow && (!demote || rec.estimated_bytes < threshold_bytes)) {
            effective = ResidencyClass::NeutralSmall;
        } else if (effective == ResidencyClass::NeutralSmall && demote && rec.estimated_bytes >= threshold_bytes) {
            effective = ResidencyClass::SecondaryLow;
        }
        const auto applied = apply_priority_with_fallback(res_ptr, class_to_priority(effective));
        if (applied.succeeded) {
            rec.applied_priority = applied.applied_priority;
        }
    }

    if (config_->placed_heap_hooks_enabled.load(std::memory_order_relaxed)) {
        // Lazily register any heaps referenced by placed_to_heap_ that were created while the toggle was OFF
        for (const auto& [res_ptr, heap_ptr] : placed_to_heap_) {
            if (heap_ptr == nullptr) {
                continue;
            }
            auto hit = heaps_.find(heap_ptr);
            if (hit == heaps_.end()) {
                const D3D12_HEAP_DESC hdesc = heap_ptr->GetDesc();
                if (is_safe_pageable_heap(hdesc.Properties, hdesc.Flags)) {
                    HeapRecord hrec{};
                    hrec.heap = heap_ptr;
                    hrec.size_bytes = hdesc.SizeInBytes;
                    hrec.flags = hdesc.Flags;
                    if (alive_flag_) {
                        auto* notifier = new HeapDestructionNotifier(heap_ptr, this, alive_flag_);
                        heap_ptr->SetPrivateDataInterface(kHeapDestructionNotifierGuid, notifier);
                        notifier->Release();
                    }
                    if ((hdesc.Flags & D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES) == D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES) {
                        hrec.state.observe(ResidencyClass::CriticalMax);
                    }
                    hit = heaps_.emplace(heap_ptr, hrec).first;
                }
            }
            if (hit != heaps_.end()) {
                auto rit = resources_.find(res_ptr);
                if (rit != resources_.end()) {
                    hit->second.state.observe(rit->second.res_class);
                }
            }
        }

        for (auto& [heap_ptr, hrec] : heaps_) {
            if (heap_ptr == nullptr) {
                continue;
            }
            const D3D12_RESIDENCY_PRIORITY desired = hrec.state.desired_priority();
            const auto applied = apply_priority_with_fallback(heap_ptr, desired);
            if (applied.succeeded) {
                hrec.applied_priority = applied.applied_priority;
                hrec.applied_once = true;
            }
        }
    }
}

void ResidencyManager::restore_all_to_normal() {
    if (!device1_) {
        return;
    }
    std::unique_lock<std::shared_mutex> lock(mutex_);
    for (auto& [res_ptr, rec] : resources_) {
        if (rec.is_staging || rec.is_placed || res_ptr == nullptr) {
            continue;
        }
        const auto applied = apply_priority_with_fallback(res_ptr, D3D12_RESIDENCY_PRIORITY_NORMAL);
        if (applied.succeeded) {
            rec.applied_priority = D3D12_RESIDENCY_PRIORITY_NORMAL;
        }
    }
    for (auto& [heap_ptr, hrec] : heaps_) {
        if (heap_ptr == nullptr || !hrec.applied_once) {
            continue;
        }
        const auto applied = apply_priority_with_fallback(heap_ptr, D3D12_RESIDENCY_PRIORITY_NORMAL);
        if (applied.succeeded) {
            hrec.applied_priority = D3D12_RESIDENCY_PRIORITY_NORMAL;
        }
    }
}

ResidencyStats ResidencyManager::get_stats() const {
    ResidencyStats s{};
    s.tracked_staging_bytes = tracked_staging_bytes_.load(std::memory_order_relaxed);
    s.dlss_fg_protected_count = dlss_fg_protected_count_.load(std::memory_order_relaxed);
    s.dynamic_view_promotions = dynamic_view_promotions_.load(std::memory_order_relaxed);
    s.wddm_maximum_supported = wddm_maximum_supported_.load(std::memory_order_relaxed);

    std::shared_lock<std::shared_mutex> lock(mutex_);
    for (const auto& [ptr, rec] : resources_) {
        if (rec.is_staging) {
            continue;
        }
        if (rec.is_placed) {
            auto pit = placed_to_heap_.find(ptr);
            if (pit == placed_to_heap_.end() || heaps_.find(pit->second) == heaps_.end()) {
                ++s.placed_unmanaged_count;
            }
            continue;
        }
        if (rec.applied_priority == D3D12_RESIDENCY_PRIORITY_MAXIMUM) {
            ++s.committed_critical_max_granted;
            s.critical_bytes += rec.estimated_bytes;
        } else if (rec.applied_priority == D3D12_RESIDENCY_PRIORITY_HIGH) {
            ++s.committed_critical_high_fallback;
            s.critical_bytes += rec.estimated_bytes;
        } else if (rec.applied_priority == D3D12_RESIDENCY_PRIORITY_LOW) {
            ++s.committed_low;
            s.low_bytes += rec.estimated_bytes;
        } else {
            ++s.committed_normal;
        }
    }

    s.heaps_tracked = static_cast<uint32_t>(heaps_.size());
    for (const auto& [hptr, hrec] : heaps_) {
        if (hrec.applied_priority == D3D12_RESIDENCY_PRIORITY_MAXIMUM) {
            ++s.heaps_critical_max_granted;
            s.critical_bytes += hrec.size_bytes;
        } else if (hrec.applied_priority == D3D12_RESIDENCY_PRIORITY_HIGH) {
            ++s.heaps_critical_high_fallback;
            s.critical_bytes += hrec.size_bytes;
        } else if (hrec.applied_priority == D3D12_RESIDENCY_PRIORITY_LOW) {
            ++s.heaps_low;
            s.low_bytes += hrec.size_bytes;
        } else {
            ++s.heaps_normal;
        }
    }

    return s;
}

} // namespace vram_shield
