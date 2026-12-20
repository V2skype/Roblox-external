#include "overlay.hpp"

#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <cwchar>

// Declared in imgui_impl_win32.h only inside an '#if 0' block on purpose; the backend asks
// applications to forward declare it themselves so <windows.h> does not leak into the header.
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

namespace {
constexpr wchar_t kOverlayClass[] = L"MochaOverlay";
}

bool Overlay::Init(HINSTANCE instance) {
    m_instance = instance;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProcThunk;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kOverlayClass;

    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        Fail(L"RegisterClassExW", HRESULT_FROM_WIN32(GetLastError()));
        return false;
    }

    m_hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
        kOverlayClass, L"", WS_POPUP, 0, 0, 320, 240, nullptr, nullptr, instance, this);
    if (m_hwnd == nullptr) {
        Fail(L"CreateWindowExW", HRESULT_FROM_WIN32(GetLastError()));
        return false;
    }
    ShowWindow(m_hwnd, SW_SHOWNOACTIVATE);

    if (!CreateDevice()) return false;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 8.0f;
    style.FrameRounding = 5.0f;
    style.GrabRounding = 5.0f;
    style.PopupRounding = 5.0f;
    style.WindowBorderSize = 1.0f;
    style.WindowPadding = ImVec2(14.0f, 12.0f);
    style.ItemSpacing = ImVec2(9.0f, 8.0f);
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.075f, 0.082f, 0.094f, 0.97f);
    style.Colors[ImGuiCol_TitleBg] = ImVec4(0.11f, 0.12f, 0.14f, 1.0f);
    style.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.14f, 0.16f, 0.19f, 1.0f);
    style.Colors[ImGuiCol_Border] = ImVec4(1.0f, 1.0f, 1.0f, 0.07f);
    style.Colors[ImGuiCol_Header] = ImVec4(0.26f, 0.52f, 0.90f, 0.55f);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.26f, 0.52f, 0.90f, 0.80f);
    style.Colors[ImGuiCol_Button] = ImVec4(0.20f, 0.23f, 0.28f, 1.0f);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.26f, 0.52f, 0.90f, 0.85f);
    style.Colors[ImGuiCol_CheckMark] = ImVec4(0.38f, 0.72f, 1.0f, 1.0f);
    style.Colors[ImGuiCol_SliderGrab] = ImVec4(0.38f, 0.72f, 1.0f, 1.0f);
    style.Colors[ImGuiCol_SliderGrabActive] = ImVec4(0.55f, 0.82f, 1.0f, 1.0f);
    m_baseStyle = style;

    ImFontConfig fontConfig;
    fontConfig.OversampleH = 2;
    fontConfig.OversampleV = 1;
    fontConfig.PixelSnapH = true;
    if (io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/segoeui.ttf", 16.0f, &fontConfig) == nullptr) {
        io.Fonts->AddFontDefault();
    }

    if (!ImGui_ImplWin32_Init(m_hwnd)) {
        m_lastError = L"ImGui_ImplWin32_Init failed";
        return false;
    }
    if (!ImGui_ImplDX11_Init(m_device, m_context)) {
        m_lastError = L"ImGui_ImplDX11_Init failed";
        return false;
    }
    m_imguiReady = true;
    return true;
}

bool Overlay::CreateDevice() {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};

    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                   levels, 1, D3D11_SDK_VERSION, &m_device, nullptr, &m_context);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                               levels, 1, D3D11_SDK_VERSION, &m_device, nullptr, &m_context);
    }
    if (FAILED(hr)) {
        Fail(L"D3D11CreateDevice", hr);
        return false;
    }
    return true;
}

LRESULT CALLBACK Overlay::WndProcThunk(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    Overlay* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = reinterpret_cast<Overlay*>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->m_hwnd = hwnd;
    } else {
        self = reinterpret_cast<Overlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self != nullptr) return self->WndProc(hwnd, msg, wparam, lparam);
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT Overlay::WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (ImGui::GetCurrentContext() != nullptr &&
        ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam)) {
        return 1;
    }

    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_DESTROY:
        PostQuitMessage(0);
        m_quitting = true;
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

bool Overlay::BeginFrame() {
    if (m_hwnd == nullptr) return false;

    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) return false;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (m_device == nullptr || !m_imguiReady) return false;

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();

    // The Win32 backend sizes the display from the window's client rect, but UpdateLayeredWindow
    // resizes that window to the box blitted last frame (the dirty-rect present optimisation).
    // ImGui would then clip every window to the previous frame's dirty box, which is what cut the
    // right edge off the menu. The surface is the real drawing space; the mouse arrives in window
    // client coordinates, whose origin is that box, so it is shifted back into surface space.
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(m_width), static_cast<float>(m_height));
    if (io.MousePos.x > -FLT_MAX && io.MousePos.y > -FLT_MAX) {
        io.MousePos.x += static_cast<float>(m_presentX);
        io.MousePos.y += static_cast<float>(m_presentY);
    }
    io.FontGlobalScale = m_uiScale;
    ImGui::NewFrame();
    return true;
}

void Overlay::EndFrame() {
    ImGui::Render();

    if (m_frame == nullptr || m_rtv == nullptr) return;

    const ImDrawData* data = ImGui::GetDrawData();

    // Geometry bounds, in surface pixels. Every vertex ImGui emits is already clipped to its
    // window's clip rect, so the union of them is exactly what this frame draws.
    float minX = static_cast<float>(m_width);
    float minY = static_cast<float>(m_height);
    float maxX = 0.0f;
    float maxY = 0.0f;
    bool any = false;
    if (data != nullptr) {
        for (int list = 0; list < data->CmdListsCount; ++list) {
            const ImDrawList* commands = data->CmdLists[list];
            for (const ImDrawVert& vertex : commands->VtxBuffer) {
                minX = std::min(minX, vertex.pos.x);
                minY = std::min(minY, vertex.pos.y);
                maxX = std::max(maxX, vertex.pos.x);
                maxY = std::max(maxY, vertex.pos.y);
                any = true;
            }
        }
    }

    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
    if (any) {
        // One pixel of margin: a triangle's coverage can reach slightly past its vertices.
        x0 = static_cast<int>(std::floor(minX)) - 1;
        y0 = static_cast<int>(std::floor(minY)) - 1;
        x1 = static_cast<int>(std::ceil(maxX)) + 1;
        y1 = static_cast<int>(std::ceil(maxY)) + 1;
        x0 = std::clamp(x0, 0, m_width);
        y0 = std::clamp(y0, 0, m_height);
        x1 = std::clamp(x1, 0, m_width);
        y1 = std::clamp(y1, 0, m_height);
        if (x1 <= x0 || y1 <= y0) any = false;
    }

    // Hidden overlay: nothing is on screen, so there is nothing to copy or blit. The next shown
    // frame presents the whole surface once, which clears whatever was left from before hiding.
    if (!m_visible) return;

    // Nothing drawn now and nothing drawn last frame: the window already shows what it should, so
    // skip the GPU copy and the blit entirely. This is the idle case (menu closed, nobody on
    // screen) and it costs nothing.
    if (!any && m_presentWidth == 0) return;

    // Present the union so last frame's content is cleared, not left behind.
    const int unionX = any ? std::min(x0, m_presentX) : 0;
    const int unionY = any ? std::min(y0, m_presentY) : 0;
    const int unionRight = any ? std::max(x1, m_presentX + m_presentWidth) : 0;
    const int unionBottom = any ? std::max(y1, m_presentY + m_presentHeight) : 0;
    int presentX = any ? unionX : m_presentX;
    int presentY = any ? unionY : m_presentY;
    int presentRight = any ? unionRight : m_presentX + m_presentWidth;
    int presentBottom = any ? unionBottom : m_presentY + m_presentHeight;
    if (m_forceFullPresent) {
        presentX = 0;
        presentY = 0;
        presentRight = m_width;
        presentBottom = m_height;
    }

    const float clear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    m_context->OMSetRenderTargets(1, &m_rtv, nullptr);
    m_context->ClearRenderTargetView(m_rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    const bool ok = Present(presentX, presentY, presentRight - presentX, presentBottom - presentY,
                            any ? x0 : -1, any ? y0 : -1, any ? x1 - x0 : 0, any ? y1 - y0 : 0);

    if (ok) {
        m_forceFullPresent = false;
        m_presentX = presentX;
        m_presentY = presentY;
        m_presentWidth = presentRight - presentX;
        m_presentHeight = presentBottom - presentY;
        if (!any) {
            // Cleared, so there is nothing left to remember.
            m_presentWidth = 0;
            m_presentHeight = 0;
        }
    }
}

bool Overlay::ResizeTarget(const RECT& screenRect) {
    const int width = screenRect.right - screenRect.left;
    const int height = screenRect.bottom - screenRect.top;
    if (width <= 0 || height <= 0) return false;

    if (width != m_width || height != m_height) {
        if (!EnsureBuffers(width, height)) return false;
        m_width = width;
        m_height = height;
    }
    m_targetRect = screenRect;
    return true;
}

bool Overlay::EnsureBuffers(int width, int height) {
    DestroyBuffers();
    // A recreated surface has no previous content to clear.
    m_presentX = 0;
    m_presentY = 0;
    m_presentWidth = 0;
    m_presentHeight = 0;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;

    HRESULT hr = m_device->CreateTexture2D(&desc, nullptr, &m_frame);
    if (FAILED(hr)) {
        Fail(L"CreateTexture2D(frame)", hr);
        return false;
    }
    hr = m_device->CreateRenderTargetView(m_frame, nullptr, &m_rtv);
    if (FAILED(hr)) {
        Fail(L"CreateRenderTargetView", hr);
        return false;
    }

    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = m_device->CreateTexture2D(&desc, nullptr, &m_readback);
    if (FAILED(hr)) {
        Fail(L"CreateTexture2D(readback)", hr);
        return false;
    }

    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = width;
    bitmap.bmiHeader.biHeight = -height;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    bitmap.bmiHeader.biCompression = BI_RGB;

    HDC screen = m_screenDc != nullptr ? m_screenDc : GetDC(nullptr);
    m_memoryDc = CreateCompatibleDC(screen);
    m_dib = CreateDIBSection(m_memoryDc, &bitmap, DIB_RGB_COLORS, &m_dibBits, nullptr, 0);
    if (m_memoryDc == nullptr || m_dib == nullptr || m_dibBits == nullptr) {
        if (m_screenDc == nullptr) ReleaseDC(nullptr, screen);
        Fail(L"CreateDIBSection", HRESULT_FROM_WIN32(GetLastError()));
        return false;
    }
    SelectObject(m_memoryDc, m_dib);
    if (m_screenDc == nullptr) ReleaseDC(nullptr, screen);
    return true;
}

bool Overlay::Present(int x, int y, int width, int height, int dirtyX, int dirtyY, int dirtyWidth,
                      int dirtyHeight) {
    if (width <= 0 || height <= 0) return true;

    // Copy only the presented box into a staging texture of exactly that size, so the GPU readback
    // maps a few hundred rows instead of the whole client-sized surface every frame.
    if (m_stage == nullptr || m_stageWidth != width || m_stageHeight != height) {
        if (m_stage != nullptr) {
            m_stage->Release();
            m_stage = nullptr;
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(width);
        desc.Height = static_cast<UINT>(height);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_stage))) {
            m_stage = nullptr;
            return false;
        }
        m_stageWidth = width;
        m_stageHeight = height;
    }
    D3D11_BOX box{static_cast<UINT>(x), static_cast<UINT>(y), 0, static_cast<UINT>(x + width),
                  static_cast<UINT>(y + height), 1};
    m_context->CopySubresourceRegion(m_stage, 0, 0, 0, 0, m_frame, 0, &box);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_context->Map(m_stage, 0, D3D11_MAP_READ, 0, &mapped))) {
        return false;
    }

    const auto* source = static_cast<const unsigned char*>(mapped.pData);
    auto* destination = static_cast<unsigned char*>(m_dibBits);
    const std::size_t dibPitch = static_cast<std::size_t>(m_width) * 4;

    // The box is cleared first so geometry that was drawn last frame but not this one becomes
    // transparent again instead of being blitted back.
    for (int row = 0; row < height; ++row) {
        std::memset(destination + static_cast<std::size_t>(y + row) * dibPitch +
                        static_cast<std::size_t>(x) * 4,
                    0, static_cast<std::size_t>(width) * 4);
    }
    if (dirtyWidth > 0 && dirtyHeight > 0) {
        const int localX = dirtyX - x;
        const int localY = dirtyY - y;
        if (localX >= 0 && localY >= 0 && localX + dirtyWidth <= width &&
            localY + dirtyHeight <= height) {
            const std::size_t copyBytes = static_cast<std::size_t>(dirtyWidth) * 4;
            for (int row = 0; row < dirtyHeight; ++row) {
                std::memcpy(destination + static_cast<std::size_t>(dirtyY + row) * dibPitch +
                                static_cast<std::size_t>(dirtyX) * 4,
                            source + static_cast<std::size_t>(localY + row) * mapped.RowPitch +
                                static_cast<std::size_t>(localX) * 4,
                            copyBytes);
            }
        }
    }
    m_context->Unmap(m_stage, 0);

    if (m_screenDc == nullptr) m_screenDc = GetDC(nullptr);
    HDC screen = m_screenDc != nullptr ? m_screenDc : GetDC(nullptr);
    POINT destinationPoint{m_targetRect.left + x, m_targetRect.top + y};
    SIZE size{width, height};
    POINT sourcePoint{x, y};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    const BOOL ok = UpdateLayeredWindow(m_hwnd, screen, &destinationPoint, &size,
                                        m_memoryDc, &sourcePoint, 0, &blend, ULW_ALPHA);
    if (m_screenDc == nullptr) ReleaseDC(nullptr, screen);
    return ok != FALSE;
}

void Overlay::SetClickThrough(bool enabled) {
    if (enabled == m_clickThrough) return;
    m_clickThrough = enabled;

    LONG_PTR style = GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE);
    if (enabled) {
        style |= WS_EX_TRANSPARENT;
    } else {
        style &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT);
    }
    SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE, style);
}

void Overlay::SetVisible(bool visible) {
    if (visible == m_visible) return;
    m_visible = visible;
    // Remember nothing about the hidden period: the first shown frame repaints the whole surface,
    // so no stale ESP or menu pixels survive the gap.
    if (visible) m_forceFullPresent = true;
    m_presentWidth = 0;
    m_presentHeight = 0;
    ShowWindow(m_hwnd, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
}

void Overlay::SetUiScale(float scale) {
    scale = std::clamp(scale, 0.5f, 3.0f);
    if (std::abs(scale - m_uiScale) < 0.001f) return;
    m_uiScale = scale;

    if (ImGui::GetCurrentContext() != nullptr) {
        ImGuiStyle style = m_baseStyle;
        style.ScaleAllSizes(scale);
        ImGui::GetStyle() = style;
        ImGui::GetIO().FontGlobalScale = scale;
    }
}

void Overlay::DestroyBuffers() {
    if (m_dib != nullptr) {
        DeleteObject(m_dib);
        m_dib = nullptr;
    }
    if (m_memoryDc != nullptr) {
        DeleteDC(m_memoryDc);
        m_memoryDc = nullptr;
    }
    m_dibBits = nullptr;
    if (m_stage != nullptr) {
        m_stage->Release();
        m_stage = nullptr;
        m_stageWidth = 0;
        m_stageHeight = 0;
    }
    if (m_readback != nullptr) {
        m_readback->Release();
        m_readback = nullptr;
    }
    if (m_rtv != nullptr) {
        m_rtv->Release();
        m_rtv = nullptr;
    }
    if (m_frame != nullptr) {
        m_frame->Release();
        m_frame = nullptr;
    }
}

void Overlay::Fail(const wchar_t* step, HRESULT hr) {
    wchar_t buffer[512]{};
    std::swprintf(buffer, 512, L"%ls failed (0x%08lX)", step, static_cast<unsigned long>(hr));
    m_lastError = buffer;
}

void Overlay::Shutdown() {
    if (m_imguiReady) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        m_imguiReady = false;
    }
    DestroyBuffers();
    if (m_screenDc != nullptr) {
        ReleaseDC(nullptr, m_screenDc);
        m_screenDc = nullptr;
    }

    if (m_context != nullptr) {
        m_context->Release();
        m_context = nullptr;
    }
    if (m_device != nullptr) {
        m_device->Release();
        m_device = nullptr;
    }
    if (m_hwnd != nullptr) {
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
    UnregisterClassW(kOverlayClass, m_instance);
}
