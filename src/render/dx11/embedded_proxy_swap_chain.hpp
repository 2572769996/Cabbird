#pragma once

namespace cabbird::embedded {

// The vtable of the swap chain OptiScaler hands a D3D11 game while its
// DX11-to-DX12 frame generation bridge is active, or null when OptiScaler is
// not loaded.
//
// In that mode the native DXGI Present only ever sees a D3D12 chain and a
// hidden window, so the game-facing proxy is the one place where a D3D11
// overlay can still draw. The table is looked up, never created: building a
// second chain through OptiScaler replaces the game's own frame generation
// chain.
[[nodiscard]] void* const* FindOptiScalerBridgeVtable() noexcept;

}  // namespace cabbird::embedded
