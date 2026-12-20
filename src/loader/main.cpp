// MOCHA loader.
//
// A standalone launcher that sits next to mocha.exe, lets the user pick user mode or
// kernel mode, and starts the overlay with that choice. It touches nothing in the game: the mode
// is a command-line flag, and the overlay refuses kernel mode when the driver is not answering.

#include "ui.hpp"

#include "../kernel_proto.hpp"

#include <d3d11.h>
#include <dwmapi.h>
#include <windows.h>

#include <string>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wparam,
                                                             LPARAM lparam);

namespace {

constexpr wchar_t kWindowClass[] = L"MochaLoaderWindow";
constexpr wchar_t kWindowTitle[] = L"MOCHA";
constexpr int kWidth = 660;
constexpr int kHeight = 480;

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
IDXGISwapChain* g_swapChain = nullptr;
ID3D11RenderTargetView* g_target = nullptr;
bool g_close = false;

void CreateRenderTarget() {
    ID3D11Texture2D* backBuffer = nullptr;
    if (g_swapChain == nullptr) return;
    if (SUCCEEDED(g_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) && backBuffer != nullptr) {
        g_device->CreateRenderTargetView(backBuffer, nullptr, &g_target);
        backBuffer->Release();
    }
}

void DestroyRenderTarget() {
    if (g_target != nullptr) {
        g_target->Release();
        g_target = nullptr;
    }
}

bool CreateDevice(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferCount = 2;
    desc.BufferDesc.Width = kWidth;
    desc.BufferDesc.Height = kHeight;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferDesc.RefreshRate.Numerator = 60;
    desc.BufferDesc.RefreshRate.Denominator = 1;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow = hwnd;
    desc.SampleDesc.Count = 1;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL obtained{};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &desc,
        &g_swapChain, &g_device, &obtained, &g_context);
    if (SUCCEEDED(hr)) {
        CreateRenderTarget();
        return true;
    }
    return false;
}

void DestroyDevice() {
    DestroyRenderTarget();
    if (g_swapChain != nullptr) {
        g_swapChain->Release();
        g_swapChain = nullptr;
    }
    if (g_context != nullptr) {
        g_context->Release();
        g_context = nullptr;
    }
    if (g_device != nullptr) {
        g_device->Release();
        g_device = nullptr;
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam)) return true;
    switch (msg) {
        case WM_KEYDOWN:
            if (wparam == VK_ESCAPE) {
                g_close = true;
                return 0;
            }
            break;
        case WM_SIZE:
            if (g_device != nullptr && wparam != SIZE_MINIMIZED) {
                DestroyRenderTarget();
                g_swapChain->ResizeBuffers(0, LOWORD(lparam), HIWORD(lparam), DXGI_FORMAT_UNKNOWN, 0);
                CreateRenderTarget();
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    if (SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) == FALSE) {
        SetProcessDPIAware();
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    // Resource 1 is the Mocha icon compiled in from assets/mocha.ico.
    wc.hIcon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                            GetSystemMetrics(SM_CXICON),
                                            GetSystemMetrics(SM_CYICON), 0));
    wc.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                              GetSystemMetrics(SM_CXSMICON),
                                              GetSystemMetrics(SM_CYSMICON), 0));
    wc.lpszClassName = kWindowClass;
    if (RegisterClassExW(&wc) == 0) return 1;

    // Fixed-size window: the layout is a single page and resizing it gains nothing.
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rect{0, 0, kWidth, kHeight};
    AdjustWindowRect(&rect, style, FALSE);
    const int windowWidth = rect.right - rect.left;
    const int windowHeight = rect.bottom - rect.top;

    HWND hwnd = CreateWindowExW(0, kWindowClass, kWindowTitle, style,
                                (GetSystemMetrics(SM_CXSCREEN) - windowWidth) / 2,
                                (GetSystemMetrics(SM_CYSCREEN) - windowHeight) / 2, windowWidth,
                                windowHeight, nullptr, nullptr, instance, nullptr);
    if (hwnd == nullptr) return 1;

    // Windows 11 draws the caption in its dark variant; older builds refuse the attribute, which
    // is harmless because the title bar is the only light surface either way.
    const BOOL darkTitle = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &darkTitle,
                          sizeof(darkTitle));

    if (!CreateDevice(hwnd)) {
        DestroyWindow(hwnd);
        MessageBoxW(nullptr,
                    L"Direct3D 11 could not be initialised. The loader needs a GPU with D3D11; "
                    L"the software rasteriser is not used here.",
                    kWindowTitle, MB_OK | MB_ICONERROR);
        UnregisterClassW(kWindowClass, instance);
        return 1;
    }

    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImFontConfig fontConfig;
    fontConfig.OversampleH = 2;
    fontConfig.OversampleV = 1;
    fontConfig.PixelSnapH = true;
    if (io.Fonts->AddFontFromFileTTF("C:/Windows/Fonts/segoeui.ttf", 16.0f, &fontConfig) == nullptr) {
        io.Fonts->AddFontDefault();
    }
    LoaderUi::ApplyTheme();

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);

    LoaderUi::State state;
    LoaderUi::Init(state);

    while (!g_close) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) g_close = true;
        }
        if (g_close) break;

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        if (LoaderUi::Draw(state)) g_close = true;

        ImGui::Render();
        const float clear[4] = {0x18 / 255.0f, 0x17 / 255.0f, 0x1D / 255.0f, 1.0f};
        g_context->OMSetRenderTargets(1, &g_target, nullptr);
        g_context->ClearRenderTargetView(g_target, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swapChain->Present(1, 0);
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    DestroyDevice();
    DestroyWindow(hwnd);
    UnregisterClassW(kWindowClass, instance);
    return 0;
}
