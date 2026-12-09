#pragma once
#include "cabbird/plugin_support/native_runtime.hpp"
#include "cabbird/sdk/cpp.hpp"
#include "cabbird/sdk/services/unity_method_hook.h"
#include <atomic>

namespace route_capture {
class ToastFilter final {
    using Original = void(CABBIRD_CALL*)(CabbirdIl2CppObjectV1*, bool, CabbirdIl2CppObjectV1*, float, const CabbirdMethodInfoV1*);
public:
    void Bind(const CabbirdUnityMethodHookServiceV1* service) noexcept { service_ = service; }
    void Set(cabbird::plugins::native::Runtime& r, bool mute) {
        if (!mute) { muted_.store(false); return; }
        cabbird::plugins::native::Require(service_ && service_->create && service_->refresh && service_->release &&
            service_->begin_callback && service_->end_callback, "Native toast filtering service is unavailable");
        if (!info_.handle.id) {
            using namespace cabbird::sdk;
            constexpr std::string_view type = "Lens.Gameplay.Modules.Azur.WorldAdapter";
            method_ = r.Method(type, "ShowFlyMsg", "System.Void", {"System.String", "System.Boolean", "System.String", "System.Single"}, true);
            const CabbirdStringViewV1 params[]{StringView("System.String"),StringView("System.Boolean"),StringView("System.String"),StringView("System.Single")};
            CabbirdUnityMethodHookRequestV1 request{sizeof(request)};
            request.method = {sizeof(request.method),CABBIRD_UNITY_METHOD_V1_STATIC,StringView("GameAssembly.dll"),
                StringView(type),StringView("ShowFlyMsg"),StringView("System.Void"),params,std::size(params)};
            request.detour = reinterpret_cast<void*>(Detour); request.passthrough = &passthrough_;
            request.label = StringView("sakuya.route-capture.toast");
            // The host publishes this member info and passthrough before Enable.
            // An immediate callback inside create can therefore acquire its lease.
            active_.store(this,std::memory_order_release);
            const auto status=service_->create(service_->user,&request,&info_);
            if(!Succeeded(status)){
                muted_.store(false,std::memory_order_release);
                if(!info_.handle.id)active_.store(nullptr,std::memory_order_release);
                throw std::runtime_error("Native toast method is unavailable");
            }
        } else cabbird::plugins::native::Require(cabbird::sdk::Succeeded(service_->refresh(service_->user,info_.handle)),"Native toast hook changed");
        muted_.store(true,std::memory_order_release);
    }
    bool Stop() noexcept {
        muted_.store(false,std::memory_order_release);
        if(!info_.handle.id)return true;
        try{
            const auto status=service_->release(service_->user,info_.handle);
            if(!cabbird::sdk::Succeeded(status)&&status.code!=CABBIRD_STATUS_V1_NOT_FOUND)return false;
            info_={sizeof(info_)};active_.store(nullptr,std::memory_order_release);return true;
        }catch(...){return false;}
    }
    bool Owned()const noexcept{return info_.handle.id!=0;}
private:
    static void CABBIRD_CALL Detour(CabbirdIl2CppObjectV1* text,bool ignore,CabbirdIl2CppObjectV1* id,float duration,const CabbirdMethodInfoV1* method)noexcept{
        try {
        auto* owner=active_.load(std::memory_order_acquire);
        const auto original=reinterpret_cast<Original>(passthrough_);
        if(!owner){if(original)original(text,ignore,id,duration,method);return;}
        CabbirdGenerationHandleV1 lease{};
        if(!cabbird::sdk::Succeeded(owner->service_->begin_callback(owner->service_->user,owner->info_.handle,&lease))){
            if(original)original(text,ignore,id,duration,method);return;
        }
        struct End{const CabbirdUnityMethodHookServiceV1* service;CabbirdGenerationHandleV1 lease;
            ~End(){try{static_cast<void>(service->end_callback(service->user,lease));}catch(...){}}} end{owner->service_,lease};
            if(owner->muted_.load(std::memory_order_acquire)&&
                (!(owner->info_.flags&CABBIRD_UNITY_METHOD_HOOK_V1_INTERPRETED)||method==owner->method_))return;
            if(original)original(text,ignore,id,duration,method);
        }catch(...){}
    }
    inline static std::atomic<ToastFilter*> active_{};
    inline static std::uintptr_t passthrough_{};
    const CabbirdUnityMethodHookServiceV1* service_{};
    CabbirdUnityMethodHookInfoV1 info_{sizeof(info_)};
    const CabbirdMethodInfoV1* method_{};
    std::atomic<bool> muted_{};
};
}
