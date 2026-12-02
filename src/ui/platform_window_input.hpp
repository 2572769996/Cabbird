#pragma once

#include "cabbird/host_ui_service.hpp"
#include "cabbird/plugin_manager.hpp"

#include <Windows.h>
#include <imgui.h>

namespace cabbird {

// Standalone overlays do not pass through the embedded renderer's input pump.
// Poll only while this host or its attached target owns the foreground.
class PlatformWindowInput final {
public:
    static InputUiCaptureState Capture(HWND window) noexcept {
        InputUiCaptureState capture;
        if (GetForegroundWindow() != window || !HostUiMenusCaptureMouse() ||
            ImGui::GetCurrentContext() == nullptr) return capture;
        const auto& io = ImGui::GetIO();
        if (io.WantCaptureMouse) capture.flags |= ToFlags(InputCaptureFlag::Mouse);
        if (io.WantCaptureKeyboard) capture.flags |= ToFlags(InputCaptureFlag::Keyboard);
        if (io.WantTextInput || io.WantCaptureKeyboard) capture.flags |= ToFlags(InputCaptureFlag::Text);
        capture.item_hovered = ImGui::IsAnyItemHovered();
        capture.window_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_AnyWindow);
        capture.item_active = ImGui::IsAnyItemActive();
        return capture;
    }

    void Publish(PluginManager& plugins, HWND window, HWND target, bool visible) {
        const HWND foreground = GetForegroundWindow();
        const bool focused = visible && !IsIconic(window) &&
            (target == nullptr || !IsIconic(target)) &&
            (foreground == window || (target != nullptr && foreground == target));
        if (!focused) {
            if (active_) Reset(plugins);
            return;
        }
        InputFrameState frame;
        frame.timestamp_milliseconds = GetTickCount64();
        for (std::size_t key = 1; key < frame.keys.size(); ++key) {
            frame.keys[key] = (GetAsyncKeyState(static_cast<int>(key)) & 0x8000) != 0;
        }
        constexpr int mouse_keys[]{VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
        for (std::size_t index = 0; index < std::size(mouse_keys); ++index) {
            frame.mouse_buttons[index] = frame.keys[mouse_keys[index]];
        }
        if (frame.keys[VK_SHIFT]) frame.modifiers |= ToMask(InputModifier::Shift);
        if (frame.keys[VK_CONTROL]) frame.modifiers |= ToMask(InputModifier::Control);
        if (frame.keys[VK_MENU]) frame.modifiers |= ToMask(InputModifier::Alt);
        if (frame.keys[VK_LWIN] || frame.keys[VK_RWIN]) frame.modifiers |= ToMask(InputModifier::Super);
        POINT cursor{};
        if (GetCursorPos(&cursor) && ScreenToClient(target != nullptr ? target : window, &cursor)) {
            frame.mouse_x = static_cast<float>(cursor.x);
            frame.mouse_y = static_cast<float>(cursor.y);
            if (position_valid_) {
                frame.mouse_delta_x = frame.mouse_x - mouse_x_;
                frame.mouse_delta_y = frame.mouse_y - mouse_y_;
            }
            mouse_x_ = frame.mouse_x;
            mouse_y_ = frame.mouse_y;
            position_valid_ = true;
        } else {
            position_valid_ = false;
        }
        active_ = true;
        plugins.PublishInputFrame(frame, Capture(window));
    }

    void Reset(PluginManager& plugins) noexcept {
        active_ = false;
        position_valid_ = false;
        plugins.ResetInput(InputResetReason::FocusLost);
    }

private:
    bool active_{};
    bool position_valid_{};
    float mouse_x_{}, mouse_y_{};
};

} // namespace cabbird
