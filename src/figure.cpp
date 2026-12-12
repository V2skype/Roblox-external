#include "figure.hpp"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

std::wstring ExeDirectory() {
    wchar_t buffer[MAX_PATH * 4]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0) return std::wstring();
    std::wstring path(buffer, length);
    const std::size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return std::wstring();
    return path.substr(0, slash + 1);
}

bool FileExists(const std::wstring& path) {
    if (path.empty()) return false;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

// COM is initialised once for the process and never uninitialised: the API expects a matching
// CoUninitialize, but keeping the apartment alive is cheaper and safe for a UI-thread loader.
void EnsureCom() {
    static bool done = false;
    if (done) return;
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE) done = true;
}

// Alpha from a WIC converter is straight (not premultiplied), which is what ImGui's DX11 blend
// state expects (SrcAlpha / InvSrcAlpha), so the bytes go to the GPU unchanged.
bool DecodePng(const std::wstring& path, std::vector<unsigned char>& pixels, int& width, int& height,
               std::string& error) {
    EnsureCom();
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        error = "WIC factory unavailable";
        return false;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnLoad, &decoder);
    if (FAILED(hr)) {
        error = "cannot open image file";
        return false;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, &frame);
    if (FAILED(hr)) {
        error = "cannot read first frame";
        return false;
    }

    UINT w = 0;
    UINT h = 0;
    hr = frame->GetSize(&w, &h);
    if (FAILED(hr) || w == 0 || h == 0) {
        error = "image has no size";
        return false;
    }
    if (w > 8192 || h > 8192) {
        error = "image too large (max 8192 px)";
        return false;
    }

    ComPtr<IWICFormatConverter> converter;
    hr = factory->CreateFormatConverter(&converter);
    if (FAILED(hr)) {
        error = "WIC converter unavailable";
        return false;
    }
    hr = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                               nullptr, 0.0, WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        error = "cannot convert to BGRA";
        return false;
    }

    const UINT stride = w * 4u;
    pixels.assign(static_cast<std::size_t>(stride) * h, 0);
    hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(pixels.size()), pixels.data());
    if (FAILED(hr)) {
        error = "cannot copy pixels";
        return false;
    }

    width = static_cast<int>(w);
    height = static_cast<int>(h);
    return true;
}

// Clears white that is connected to the image border, which is how these figures are cut out. The
// fill starts only from border pixels, so a white dress enclosed by the body is left alone.
void KeyWhiteBackground(std::vector<unsigned char>& pixels, int width, int height) {
    if (width <= 0 || height <= 0) return;
    const auto index = [width](int x, int y) { return static_cast<std::size_t>(y) * width + x; };
    const auto nearWhite = [&pixels, &index](int x, int y) {
        const std::size_t i = index(x, y) * 4;
        const int b = pixels[i + 0];
        const int g = pixels[i + 1];
        const int r = pixels[i + 2];
        return std::min({255 - r, 255 - g, 255 - b}) <= 20;
    };

    std::vector<int> stack;
    stack.reserve(static_cast<std::size_t>(width) * 2);
    const auto push = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= width || y >= height) return;
        const std::size_t i = index(x, y) * 4 + 3;  // alpha byte
        if (pixels[i] != 255) return;                // already cleared or already transparent
        if (!nearWhite(x, y)) return;
        pixels[i] = 0;
        stack.push_back(y * width + x);
    };

    for (int x = 0; x < width; ++x) {
        push(x, 0);
        push(x, height - 1);
    }
    for (int y = 0; y < height; ++y) {
        push(0, y);
        push(width - 1, y);
    }

    while (!stack.empty()) {
        const int packed = stack.back();
        stack.pop_back();
        const int x = packed % width;
        const int y = packed / width;
        push(x + 1, y);
        push(x - 1, y);
        push(x, y + 1);
        push(x, y - 1);
    }

    // The original cut-out has a soft anti-aliased edge. Left at full alpha it reads as a light
    // halo, so pixels touching a cleared one fade in proportion to how close to white they are.
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t i = index(x, y) * 4;
            if (pixels[i + 3] == 0) continue;
            bool touchesClear = false;
            for (int dy = -1; dy <= 1 && !touchesClear; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const int nx = x + dx;
                    const int ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= width || ny >= height) continue;
                    if (pixels[index(nx, ny) * 4 + 3] == 0) {
                        touchesClear = true;
                        break;
                    }
                }
            }
            if (!touchesClear) continue;
            const int closest = std::min({255 - pixels[i + 2], 255 - pixels[i + 1], 255 - pixels[i]});
            const int alpha = std::clamp(closest * 6, 0, 255);
            pixels[i + 3] = static_cast<unsigned char>(alpha);
        }
    }
}

// Engraved artwork arrives in one of two forms and both have to work, because the shipped seal
// was exported as white ink with an alpha channel:
//
//   * white ink on transparency - the alpha channel already is the shape. Keep it and force the
//     colour to white, so a tint multiplies cleanly.
//   * black ink on white paper - there is no usable alpha, so it is taken from luminance (the
//     darker the pixel, the more opaque) and the colour is forced to white.
//
// The form is decided once per image: an image where a noticeable share of pixels is already
// transparent cannot be ink-on-paper, because paper is opaque everywhere. Deciding per pixel would
// erase the first form completely, which is exactly what a white-on-transparent seal looks like.
void InkToAlpha(std::vector<unsigned char>& pixels, int width, int height) {
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    if (count == 0) return;

    std::size_t transparent = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (pixels[i * 4 + 3] < 128) ++transparent;
    }
    const bool alreadyStamp = transparent * 20 >= count;  // 5 % or more is not paper

    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t p = i * 4;
        int alpha = pixels[p + 3];
        if (!alreadyStamp) {
            const int b = pixels[p + 0];
            const int g = pixels[p + 1];
            const int r = pixels[p + 2];
            const int luminance = (r * 299 + g * 587 + b * 114) / 1000;
            alpha = std::clamp((255 - luminance) * 255 / 200, 0, 255);
        }
        pixels[p + 0] = 255;
        pixels[p + 1] = 255;
        pixels[p + 2] = 255;
        pixels[p + 3] = static_cast<unsigned char>(std::clamp(alpha, 0, 255));
    }
}

bool CreateTexture(ID3D11Device* device, const std::vector<unsigned char>& pixels, int width,
                   int height, ID3D11ShaderResourceView** view, std::string& error) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA initial{};
    initial.pSysMem = pixels.data();
    initial.SysMemPitch = static_cast<UINT>(width) * 4u;

    ComPtr<ID3D11Texture2D> texture;
    HRESULT hr = device->CreateTexture2D(&desc, &initial, &texture);
    if (FAILED(hr)) {
        error = "CreateTexture2D failed";
        return false;
    }
    hr = device->CreateShaderResourceView(texture.Get(), nullptr, view);
    if (FAILED(hr)) {
        error = "CreateShaderResourceView failed";
        return false;
    }
    return true;
}

}  // namespace

Figure::~Figure() { Release(); }

void Figure::Release() {
    if (m_view != nullptr) {
        m_view->Release();
        m_view = nullptr;
    }
    m_width = 0;
    m_height = 0;
    m_attempted = false;
    m_attemptedPath.clear();
    m_attemptedDevice = nullptr;
}

std::wstring Figure::DefaultPath() {
    const std::wstring directory = ExeDirectory();
    const wchar_t* const candidates[] = {L"assets\\figure_girl.png", L"assets\\figure.png",
                                         L"figure_girl.png", L"figure.png"};
    for (const wchar_t* candidate : candidates) {
        const std::wstring path = directory + candidate;
        if (FileExists(path)) return path;
    }
    return directory + L"assets\\figure_girl.png";
}

std::wstring Figure::SealPath() {
    const std::wstring directory = ExeDirectory();
    const wchar_t* const candidates[] = {L"assets\\emblem_mark.png", L"assets\\emblem.png",
                                         L"assets\\logo.png", L"emblem_mark.png"};
    for (const wchar_t* candidate : candidates) {
        const std::wstring path = directory + candidate;
        if (FileExists(path)) return path;
    }
    return std::wstring();
}

std::wstring Figure::ResolvePath(const std::wstring& path) {
    if (path.empty()) return DefaultPath();
    if (FileExists(path)) return path;
    const std::filesystem::path given(path);
    if (given.is_absolute()) return std::wstring();
    const std::wstring joined = ExeDirectory() + path;
    if (FileExists(joined)) return joined;
    return std::wstring();
}

bool Figure::EnsureLoaded(ID3D11Device* device, const std::wstring& path, bool keyWhite) {
    return EnsureLoadedInkOrCut(device, path, keyWhite ? Mode::CutWhite : Mode::Keep);
}

bool Figure::EnsureLoadedInk(ID3D11Device* device, const std::wstring& path) {
    return EnsureLoadedInkOrCut(device, path, Mode::Ink);
}

bool Figure::EnsureLoadedInkOrCut(ID3D11Device* device, const std::wstring& path, Mode mode) {
    if (device == nullptr) return false;
    const bool sameTarget = m_attempted && m_attemptedDevice == device &&
                            m_attemptedPath == path && m_attemptedMode == mode;
    if (sameTarget) return m_view != nullptr;
    return Load(device, path, mode);
}

bool Figure::Reload(ID3D11Device* device, const std::wstring& path, bool keyWhite) {
    if (m_view != nullptr) {
        m_view->Release();
        m_view = nullptr;
    }
    m_width = 0;
    m_height = 0;
    m_attempted = false;
    return Load(device, path, keyWhite ? Mode::CutWhite : Mode::Keep);
}

bool Figure::Load(ID3D11Device* device, const std::wstring& path, Mode mode) {
    m_attempted = true;
    m_attemptedDevice = device;
    m_attemptedPath = path;
    m_attemptedMode = mode;
    m_error.clear();
    m_path = path;
    m_width = 0;
    m_height = 0;

    if (device == nullptr) {
        m_error = "no D3D device";
        return false;
    }
    // A configured path (usually an absolute one from the file dialog) can go away — the user
    // deletes or moves the image, or a downloaded copy is cleaned out. Falling back to the bundled
    // figure keeps the menu from silently losing its character instead of drawing nothing.
    std::wstring resolved = ResolvePath(path);
    if (resolved.empty()) {
        const std::wstring fallback = DefaultPath();
        if (fallback != path) resolved = ResolvePath(fallback);
    }
    if (resolved.empty()) {
        m_error = "figure image not found";
        return false;
    }

    std::vector<unsigned char> pixels;
    int width = 0;
    int height = 0;
    if (!DecodePng(resolved, pixels, width, height, m_error)) {
        const std::wstring fallback = DefaultPath();
        if (fallback != resolved && FileExists(fallback) &&
            DecodePng(fallback, pixels, width, height, m_error)) {
            resolved = fallback;
        } else {
            return false;
        }
    }
    if (mode == Mode::CutWhite) KeyWhiteBackground(pixels, width, height);
    if (mode == Mode::Ink) InkToAlpha(pixels, width, height);

    ID3D11ShaderResourceView* view = nullptr;
    if (!CreateTexture(device, pixels, width, height, &view, m_error)) return false;

    m_view = view;
    m_width = width;
    m_height = height;
    m_path = resolved;
    m_device = device;
    return true;
}
