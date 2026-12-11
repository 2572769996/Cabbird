#pragma once
#include "cabbird/plugin_support/native_runtime.hpp"
#include <nlohmann/json.hpp>
#include <map>
#include <set>
#include <string>
#include <vector>
namespace special_dorm {
using cabbird::plugins::native::Object;
using cabbird::plugins::native::Require;
using Json=nlohmann::json;
// The invocation table is borrowed for this callback only. Persistent roots
// retain the generation-owned service, whose release_handles is valid at stop.
class Runtime : public cabbird::plugins::native::Runtime {
    const CabbirdIl2CppServiceV2* service_;
public:
    Runtime(const CabbirdIl2CppApiV2& api, cabbird::plugins::native::Cache* cache,
            const CabbirdIl2CppServiceV2* service)
        : cabbird::plugins::native::Runtime(api, cache), service_(service) {
        Require(service && service->release_handles, "GC release service unavailable");
    }
    const CabbirdIl2CppServiceV2* Service() const { return service_; }
};
class ManagedRef {
    const CabbirdIl2CppServiceV2* service_{};
    void Reset() noexcept {
        if (h) static_cast<void>(service_->release_handles(service_->user, &h, 1));
        h=nullptr;
    }
public:
    CabbirdIl2CppGCHandleV1 h{};
    ManagedRef()=default;
    ManagedRef(Runtime& r,Object* object):service_(r.Service()) {
        Require(object!=nullptr,"Cannot retain a null display object");
        h=r.Api().v1.il2cpp_gchandle_new(object,false);
        Require(h!=nullptr,"Display object handle unavailable");
    }
    ManagedRef(const ManagedRef&)=delete;
    ManagedRef& operator=(const ManagedRef&)=delete;
    ManagedRef(ManagedRef&& other) noexcept
        :service_(other.service_),h(std::exchange(other.h,nullptr)) {}
    ManagedRef& operator=(ManagedRef&& other) noexcept {
        if(this!=&other){Reset();service_=other.service_;h=std::exchange(other.h,nullptr);}
        return *this;
    }
    ~ManagedRef(){Reset();}
    Object* Get(Runtime& r) const { return h?r.Keep(r.Api().v1.il2cpp_gchandle_get_target(h)):nullptr; }
    explicit operator bool() const { return h!=nullptr; }
};
inline Object* Invoke(Runtime& r,Object* object,const char* name,const char* result,
    std::initializer_list<std::string_view> parameters={},std::initializer_list<void*> args={}) {
    Require(object!=nullptr,std::string(name)+" receiver is unavailable");
    return r.Invoke(r.Method(r.Api().v1.il2cpp_object_get_class(object),name,result,parameters),object,args);
}
inline bool Alive(Runtime& r,Object* object) {
    return object&&r.Value<bool>(r.Invoke(r.Method("UnityEngine.Object","op_Implicit","System.Boolean",{"UnityEngine.Object"},true),nullptr,{object}));
}
struct Vec3{float x{},y{},z{};};
struct Quat{float x{},y{},z{},w{1};};
}
