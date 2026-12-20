#pragma once

#include <windows.h>
#include <d3d11.h>

#include "imgui.h"

#include <string>

class Overlay {
public:
    bool Init(HINSTANCE instance);
    void Shutdown();

    bool BeginFrame();
    void EndFrame();

    bool ResizeTarget(const RECT& screenRect);
    void SetClickThrough(bool enabled);
    void SetUiScale(float scale);
    float UiScale() const { return m_uiScale; }
    void SetVisible(bool visible);

    HWND Window() const { return m_hwnd; }
    // Used by the bottom-right figure to upload its texture once, outside the per-frame path.
    ID3D11Device* Device() const { return m_device; }
    const std::wstring& LastError() const { return m_lastError; }

private:
    static LRESULT CALLBACK WndProcThunk(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

    bool CreateDevice();
    bool EnsureBuffers(int width, int height);
    void DestroyBuffers();
    // Copies and blits only the (x, y, width, height) box of the surface, zero-filling it and then
    // overlaying the (dirtyX, dirtyY, dirtyWidth, dirtyHeight) geometry drawn this frame. The box
    // must cover last frame's geometry too, so what is no longer drawn is actually cleared.
    bool Present(int x, int y, int width, int height, int dirtyX, int dirtyY, int dirtyWidth,
                 int dirtyHeight);
    void Fail(const wchar_t* step, HRESULT hr);

    HWND m_hwnd = nullptr;
    HINSTANCE m_instance = nullptr;

    ID3D11Device* m_device = nullptr;
    ID3D11DeviceContext* m_context = nullptr;
    ID3D11Texture2D* m_frame = nullptr;
    ID3D11RenderTargetView* m_rtv = nullptr;
    ID3D11Texture2D* m_readback = nullptr;
    // Small staging texture sized to the presented box: only the dirty rectangle is read back
    // instead of mapping the whole client-sized surface every frame.
    ID3D11Texture2D* m_stage = nullptr;
    int m_stageWidth = 0;
    int m_stageHeight = 0;

    HDC m_memoryDc = nullptr;
    // Screen DC kept for the lifetime of the overlay: Present() used to call GetDC/ReleaseDC on
    // the desktop every frame, which is a kernel round trip per present.
    HDC m_screenDc = nullptr;
    HBITMAP m_dib = nullptr;
    void* m_dibBits = nullptr;

    int m_width = 0;
    int m_height = 0;
    RECT m_targetRect{};
    float m_uiScale = 1.0f;
    bool m_clickThrough = true;
    bool m_visible = true;
    bool m_imguiReady = false;
    bool m_quitting = false;

    // Last blitted rectangle. Kept so the next frame clears whatever it drew before, which is what
    // makes a partial-surface UpdateLayeredWindow correct instead of leaving stale pixels behind.
    int m_presentX = 0;
    int m_presentY = 0;
    int m_presentWidth = 0;
    int m_presentHeight = 0;
    bool m_forceFullPresent = false;
    ImGuiStyle m_baseStyle{};
    std::wstring m_lastError;
};
