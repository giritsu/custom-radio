#pragma once
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <array>
#include <filesystem>
#include <map>
#include <memory>

namespace fm::menu {
inline constexpr wchar_t stock_theme_dir[] = L"radio-menu-theme";
inline constexpr wchar_t art_file[] = L"background.png";
// From the game's Latin font library. Register privately, not as Windows fonts.
inline constexpr const wchar_t *stock_face_files[]{L"body.ttf",L"heading.ttf"};
inline constexpr const wchar_t *stock_face_names[]{L"gta_art_deco_regular",L"gta_art_deco_condensed_bold"};

static inline std::filesystem::path stock_module_dir() {
    HMODULE module{};
    wchar_t buffer[4096];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&stock_module_dir),&module)) return {};
    const DWORD size=GetModuleFileNameW(module,buffer,(DWORD)std::size(buffer));
    return size && size<std::size(buffer) ? std::filesystem::path(buffer).parent_path() : std::filesystem::path{};
}
inline std::filesystem::path stock_local_theme(bool plugin) {
    const auto dir=stock_module_dir();
    if (dir.empty()) return {};
    return (plugin ? dir/L"gta6-custom-radio" : dir)/stock_theme_dir;
}
inline bool stock_file_present(const std::filesystem::path &p) {
    const auto attrs=GetFileAttributesW(p.c_str());
    return attrs!=INVALID_FILE_ATTRIBUTES && !(attrs&FILE_ATTRIBUTE_DIRECTORY);
}
struct StockArtwork {
    HDC source{};
    HBITMAP bitmap{};
    HGDIOBJ previous{};
    UINT width{}, height{};
    explicit StockArtwork(const std::filesystem::path &dir) : StockArtwork(dir,art_file,0) {}
    StockArtwork(const std::filesystem::path &dir,const std::filesystem::path &file,UINT pixels) {
        if (dir.empty() || !stock_file_present(dir/file)) return;
        auto com=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
        if (FAILED(com) && com!=RPC_E_CHANGED_MODE) return;
        load(dir/file,pixels);
        if (SUCCEEDED(com)) CoUninitialize();
    }
    ~StockArtwork() {
        if (source && previous) SelectObject(source,previous);
        if (bitmap) DeleteObject(bitmap);
        if (source) DeleteDC(source);
    }
    StockArtwork(const StockArtwork &)=delete;
    StockArtwork &operator=(const StockArtwork &)=delete;
    bool available() const { return previous!=nullptr; }
    void draw(HDC dc,int w,int h,BYTE brightness,int x=0,int y=0) const {
        if (available() && brightness) {
            BLENDFUNCTION alpha{AC_SRC_OVER,0,brightness,AC_SRC_ALPHA};
            GdiAlphaBlend(dc,x,y,w,h,source,0,0,(int)width,(int)height,alpha);
        }
    }
private:
    void load(const std::filesystem::path &file,UINT pixels) {
        using Microsoft::WRL::ComPtr;
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converted;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateDecoderFromFilename(file.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,&decoder)) ||
            FAILED(decoder->GetFrame(0,&frame)) || FAILED(frame->GetSize(&width,&height)) ||
            !width || !height || width>4096 || height>4096 || FAILED(factory->CreateFormatConverter(&converted))) return;
        IWICBitmapSource *source_image=frame.Get();
        ComPtr<IWICBitmapScaler> scaler;
        if (pixels) {
            if (pixels>512 || width!=height || FAILED(factory->CreateBitmapScaler(&scaler)) ||
                FAILED(scaler->Initialize(source_image,pixels,pixels,WICBitmapInterpolationModeFant))) return;
            source_image=scaler.Get(); width=height=pixels;
        }
        if (FAILED(converted->Initialize(source_image,GUID_WICPixelFormat32bppPBGRA,WICBitmapDitherTypeNone,
                                         nullptr,0.,WICBitmapPaletteTypeCustom))) return;
        BITMAPINFO bi{};
        bi.bmiHeader={sizeof(BITMAPINFOHEADER),(LONG)width,-(LONG)height,1,32,BI_RGB,width*height*4};
        void *bits=nullptr;
        bitmap=CreateDIBSection(nullptr,&bi,DIB_RGB_COLORS,&bits,nullptr,0);
        if (!bitmap || !bits ||
            FAILED(converted->CopyPixels(nullptr,width*4,width*height*4,static_cast<BYTE*>(bits)))) return;
        source=CreateCompatibleDC(nullptr);
        if (source) previous=SelectObject(source,bitmap);
        if (previous==HGDI_ERROR) previous=nullptr;
    }
};
struct StockFaces {
    std::array<std::wstring,2> files{};
    const std::filesystem::path theme;
    bool bundled[2]{};
    // Key by graphic and role: all resolutions replace, rather than grow, these slots.
    struct Slot { int size{}; std::unique_ptr<StockArtwork> picture; };
    mutable std::map<std::pair<std::string,int>,Slot> prompts;
    bool draw_prompt(HDC dc,int x,int y,int px,const char *name,int role,BYTE alpha) const {
        if (!name || theme.empty() || px<=0) return false;
        auto &slot=prompts[{name,role}];
        if (px!=slot.size || !slot.picture) {
            slot.size=px;
            slot.picture=std::make_unique<StockArtwork>(theme/L"prompts",std::string(name)+".png",px);
        }
        if (!slot.picture->available()) return false;
        slot.picture->draw(dc,px,px,alpha,x,y); return true;
    }
    explicit StockFaces(const std::filesystem::path &dir) : theme(dir) {
        if (dir.empty()) return;
        for (size_t i=0;i<files.size();++i) {
            auto p=dir/stock_face_files[i];
            if(AddFontResourceExW(p.c_str(),FR_PRIVATE,nullptr)>0)files[i]=p.wstring();
            else{
                const auto fallback=dir.parent_path()/L"fonts"/(i?L"BarlowCondensed-Bold.ttf":L"Barlow-SemiBold.ttf");
                if(AddFontResourceExW(fallback.c_str(),FR_PRIVATE,nullptr)>0){
                    files[i]=fallback.wstring();
                    bundled[i]=true;
                }
            }
        }
    }
    ~StockFaces() {
        for (const auto &p : files) if (!p.empty()) RemoveFontResourceExW(p.c_str(),FR_PRIVATE,nullptr);
    }
    StockFaces(const StockFaces &)=delete;
    StockFaces &operator=(const StockFaces &)=delete;
    const wchar_t *face(int role) const {
        const int i = role>=2;
        if(bundled[i])return i?L"Barlow Condensed":L"Barlow SemiBold";
        return files[i].empty() ? nullptr : stock_face_names[i];
    }
};
}
