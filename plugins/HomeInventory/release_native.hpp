#pragma once

#include "inventory_native.hpp"
#include "cabbird/plugin_support/native_reply.hpp"
#include <unordered_set>

namespace homeinventory::native {
// One selection, one outstanding group and a managed reply destination per
// group. The game owns each late delegate; no callback points into this DLL
class Release final {
public:
    void Begin(Runtime& r, std::uint32_t scannedOwner, const std::vector<std::uint64_t>& selection, std::uint64_t now) {
        Reset(r);
        Require(scannedOwner && Owner(r) == scannedOwner, "Account changed; read the warehouse again");
        Require(!selection.empty(), "No pets were selected");
        owner_ = scannedOwner; selected_ = selection;
        const auto pets = Present(r);
        for (const auto id : selected_) {
            auto found = pets.find(id);
            Require(found != pets.end(), "A selected pet is no longer in the warehouse");
            Require(!Protected(r, found->second), "A selected pet is protected by the game");
        }
        Send(r, now);
    }
    void Tick(Runtime& r, std::uint64_t now) {
        if (done_ || selected_.empty()) return;
        if (Owner(r) != owner_) { Finish(r, -3); return; }
        if (inbox_.Active()) {
            if (const auto reply = inbox_.Poll(r)) {
                if (reply->code == 0) {
                    const auto present = Present(r);
                    bool remaining{};
                    for (const auto id : flight_) {
                        if (present.contains(id)) remaining = true;
                        else if (seen_.insert(id).second) confirmed_.push_back(id);
                    }
                    if (!remaining) { next_ += flight_.size(); inbox_.Reset(r); flight_.clear(); }
                } else {
                    if (reply->code == 10557 && group_ > 1) group_ = std::max<std::size_t>(1, group_ / 2);
                    else { code_ = reply->code; next_ += flight_.size(); }
                    inbox_.Reset(r); flight_.clear();
                }
            }
            if (inbox_.Active() && now >= started_ + 12000) { Finish(r, -1); return; }
        }
        if (!inbox_.Active()) {
            if (next_ >= selected_.size()) { Finish(r, code_); return; }
            Send(r, now);
        }
    }
    std::string Receipt() const {
        std::string result = std::string(done_ ? "true|" : "false|") + std::to_string(code_) + "|" +
            std::to_string(confirmed_.size()) + "|" + std::to_string(selected_.size()) + "||";
        bool first = true;
        for (const auto id : confirmed_) { if (!first) result += ','; first = false; result += std::to_string(id); }
        return result;
    }
    void Reset(Runtime& r) noexcept {
        inbox_.Reset(r);
        owner_ = 0; next_ = 0; group_ = 10; code_ = 0; started_ = 0; done_ = false;
        selected_.clear(); flight_.clear(); confirmed_.clear(); seen_.clear();
    }
    bool ReleaseHandles(const CabbirdIl2CppServiceV2* service) noexcept { return inbox_.Release(service); }
    bool Active() const noexcept { return inbox_.Active(); }
private:
    std::unordered_map<std::uint64_t, Object*> Present(Runtime& r) {
        std::unordered_map<std::uint64_t, Object*> result;
        for (auto* pet : r.Items(OwnPets(r, Store(r)))) {
            if (pet) result.emplace(r.Read<std::uint64_t>(pet, "guid", "System.UInt64"), pet);
        }
        return result;
    }
    void Finish(Runtime& r, std::int32_t code) noexcept {
        inbox_.Reset(r); flight_.clear(); done_ = true; code_ = code;
    }
    void Send(Runtime& r, std::uint64_t now) {
        try {
            if (Owner(r) != owner_) { Finish(r, -3); return; }
            const auto pets = Present(r);
            flight_.clear();
            for (auto index = next_; index < std::min(selected_.size(), next_ + group_); ++index) {
                const auto id = selected_[index];
                auto found = pets.find(id);
                if (found == pets.end()) { Finish(r, 10811); return; }
                if (Protected(r, found->second)) { Finish(r, 10979); return; }
                flight_.push_back(id);
            }
            cabbird::plugins::xlua::Values values(r);
            auto* group = values.NewTable();
            for (std::size_t index{}; index < flight_.size(); ++index)
                values.Set(group, values.Box(static_cast<std::int32_t>(index + 1)), values.Box(flight_[index]));
            inbox_.Create(r);
            started_ = now;
            // Install the inbox and flight before invoking: the game may answer
            // synchronously. UInt64 values never pass through a floating point ID
            Call(r, Manager(r), "ReqRemovePet", "System.Void", {"XLua.LuaTable", "Azur.Gameplay.Core.Net.OnNetMsgCallback"},
                {group, inbox_.Callback(r)});
        } catch (...) { Finish(r, 10846); throw; }
    }
    cabbird::plugins::native::ReplyInbox inbox_;
    std::uint32_t owner_{};
    std::vector<std::uint64_t> selected_, flight_, confirmed_;
    std::unordered_set<std::uint64_t> seen_;
    std::size_t next_{}, group_{10};
    std::int32_t code_{};
    std::uint64_t started_{};
    bool done_{};
};
} // namespace homeinventory::native
