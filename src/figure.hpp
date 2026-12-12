#pragma once

#include <windows.h>

#include <d3d11.h>

#include "imgui.h"

#include <string>

// Bottom-right character figure. A backgroundless PNG drawn straight onto the overlay's draw list:
// no card, no border, no controls. The image is decoded with WIC (no third-party dependency) and
// uploaded once as a B8G8R8A8 shader resource view, then only referenced per frame.
class Figure {
public:
    ~Figure();

    // Loads the image for `device` if the device, the path or `keyWhite` changed. A missing or
    // unreadable file is remembered instead of retried every frame, so a wrong path does not hammer
    // the disk; Reload() forces one more attempt (Browse and Reload use it).
    //
    // keyWhite: the common source for these figures is artwork on a plain white background, which
    // would draw as a white rectangle. With this on, white connected to the image border is made
    // transparent by a flood fill, so a white garment inside the silhouette stays opaque.
    bool EnsureLoaded(ID3D11Device* device, const std::wstring& path, bool keyWhite);
    bool Reload(ID3D11Device* device, const std::wstring& path, bool keyWhite);

    // Same decode path, but the image is turned into a white-on-transparent stamp: the paper is
    // dropped and the ink decides the alpha. The engraved seal artwork arrives on white, which on
    // the dark menu would draw as a white block; this keeps the engraving and loses the paper, so
    // the mark can be tinted like the rest of the UI.
    bool EnsureLoadedInk(ID3D11Device* device, const std::wstring& path);

    void Release();

    ImTextureID Texture() const {
        return m_view == nullptr ? 0
                                 : static_cast<ImTextureID>(reinterpret_cast<ImU64>(m_view));
    }
    int Width() const { return m_width; }
    int Height() const { return m_height; }
    const std::wstring& Path() const { return m_path; }
    const std::string& Error() const { return m_error; }

    // Figure file next to the overlay exe: <exe dir>\assets\figure_girl.png, falling back to the
    // other usual names in the same folder.
    static std::wstring DefaultPath();
    // Engraved seal shipped with the overlay: <exe dir>\assets\emblem_mark.png, then emblem.png and
    // logo.png. Empty when none of them exist.
    static std::wstring SealPath();
    // A figure path from the ini may be relative; it is resolved against the exe folder first and
    // then left as it is. Returns an empty string when the file does not exist.
    static std::wstring ResolvePath(const std::wstring& path);

private:
    // 0 = as decoded, 1 = cut a plain white background out, 2 = ink-to-alpha stamp.
    enum class Mode { Keep = 0, CutWhite = 1, Ink = 2 };
    bool EnsureLoadedInkOrCut(ID3D11Device* device, const std::wstring& path, Mode mode);
    bool Load(ID3D11Device* device, const std::wstring& path, Mode mode);

    ID3D11Device* m_device = nullptr;
    ID3D11ShaderResourceView* m_view = nullptr;
    int m_width = 0;
    int m_height = 0;
    std::wstring m_path;
    std::wstring m_attemptedPath;
    ID3D11Device* m_attemptedDevice = nullptr;
    Mode m_attemptedMode = Mode::CutWhite;
    bool m_attempted = false;
    std::string m_error;
};
