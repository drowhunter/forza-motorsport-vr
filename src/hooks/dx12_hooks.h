#pragma once

namespace fmvr::hooks12 {

// Diagnostic-only DX12 hook layer for GRID Legends (Phase 0/1 of
// plan-legends.md). Goals, in order:
//
//  1. Confirm the game reaches our proxy at all (forzavr.log gets written).
//  2. Confirm which swapchain entry point the game actually calls
//     (IDXGIFactory::CreateSwapChain vs IDXGIFactory2::CreateSwapChainForHwnd)
//     and grab the DIRECT command queue straight from CreateSwapChain's
//     pDevice argument.
//  3. Locate the game's per-frame "scene" constant buffer by hooking
//     ID3D12Resource::Map (to learn which upload-heap CPU pointers correspond
//     to which GPU virtual addresses) and
//     ID3D12GraphicsCommandList::SetGraphicsRootConstantBufferView (to learn
//     which GVAs are actually bound as constant buffers, and at which root
//     parameter index), then dump the first chunk of each candidate buffer's
//     contents to forzavr.log so the view/projection matrix can be picked out
//     by eye.
//  4. Session 1 found no camera cbuffer via #3 -- leading hypothesis is a
//     bindless structured buffer instead. SetGraphicsRoot32BitConstant(s)
//     (and compute counterparts) are hooked to log the raw index values the
//     game passes per-draw, and CreateShaderResourceView is hooked/tracked
//     the same way CreateConstantBufferView already is, so a buffer SRV
//     reached through a descriptor table gets the same TryDumpGva treatment
//     a CBV does. See plan-legends.md "Session 1 progress" / "Next session".
//
// This is deliberately not the final camera-reading code from Phase 6 -- it
// exists to answer the open questions in plan-legends.md (root parameter
// index, buffer layout) without depending on a capture tool.
bool InstallDx12Hooks();
void RemoveDx12Hooks();

}  // namespace fmvr::hooks12
