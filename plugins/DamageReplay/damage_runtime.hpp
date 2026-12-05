#pragma once

#include "cabbird/sdk/il2cpp.hpp"

#include <cstdint>

namespace cabbird::damage_replay {

struct RuntimeMethods {
    const CabbirdMethodInfoV1* set_remote{};
    const CabbirdMethodInfoV1* create_related_verify_info{};
    const CabbirdMethodInfoV1* set_element_verify_info{};
};

inline void* SafeUnbox(const CabbirdIl2CppApiV1* api, CabbirdIl2CppObjectV1* boxed) noexcept {
    if (!api || !api->il2cpp_object_unbox || !boxed) return nullptr;
    __try {
        return api->il2cpp_object_unbox(boxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

inline bool Invoke(const CabbirdIl2CppApiV1* api, const CabbirdMethodInfoV1* method,
                   CabbirdIl2CppObjectV1* instance, void** args,
                   CabbirdIl2CppObjectV1** result = nullptr) noexcept {
    if (result) *result = nullptr;
    if (!api || !api->il2cpp_runtime_invoke || !method || !instance) return false;
    CabbirdIl2CppObjectV1* returned{};
    CabbirdIl2CppObjectV1* exception{};
    const cabbird::sdk::il2cpp::Context runtime(*api);
    if (!runtime.Invoke(method, instance, args, &returned, &exception) || exception) return false;
    if (result) *result = returned;
    return true;
}

// Match the shipped replay order: make the pending copy local, then refresh its
// related verification value immediately before the repeat is submitted.
inline bool ApplyRepeatFixups(const CabbirdIl2CppApiV1* api, const RuntimeMethods& methods,
                              CabbirdIl2CppObjectV1* element, bool attach_related_verify_info) noexcept {
    std::uint8_t remote{};
    void* remote_args[]{&remote};
    if (!Invoke(api, methods.set_remote, element, remote_args)) return false;
    if (!attach_related_verify_info) return true;
    if (!methods.create_related_verify_info || !methods.set_element_verify_info ||
        !api || !api->il2cpp_object_unbox) return false;

    std::uint8_t create_related{1};
    void* create_args[]{&create_related};
    CabbirdIl2CppObjectV1* boxed{};
    if (!Invoke(api, methods.create_related_verify_info, element, create_args, &boxed) || !boxed) return false;
    auto* value = SafeUnbox(api, boxed);
    if (!value) return false;
    void* set_args[]{value};
    return Invoke(api, methods.set_element_verify_info, element, set_args);
}

} // namespace cabbird::damage_replay
