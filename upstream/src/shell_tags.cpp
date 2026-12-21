// shell_tags.cpp  --  see shell_tags.hpp.
#include "shell_tags.hpp"

#include <windows.h>
#include <shobjidl.h>
#include <propsys.h>
#include <propkey.h>
#include <propvarutil.h>

namespace fm {
namespace {

std::string utf8(const wchar_t* w)
{
    if (!w || !*w) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s((size_t)n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

} // namespace

bool shell_tags(const std::wstring& path, std::string& title, std::string& artist, double& seconds)
{
    // Windows only finds the file by its full path.
    wchar_t full[MAX_PATH * 4];
    const DWORD fl = GetFullPathNameW(path.c_str(), (DWORD)(sizeof full / sizeof full[0]), full, nullptr);
    const wchar_t* p = fl > 0 && fl < sizeof full / sizeof full[0] ? full : path.c_str();
    IPropertyStore* ps = nullptr;
    if (FAILED(SHGetPropertyStoreFromParsingName(p, nullptr, GPS_DEFAULT, IID_PPV_ARGS(&ps))) || !ps)
        return false;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(ps->GetValue(PKEY_Title, &v)) && v.vt == VT_LPWSTR) title = utf8(v.pwszVal);
    PropVariantClear(&v);
    // Artist is a list ("A; B"): joined with ", ".
    if (SUCCEEDED(ps->GetValue(PKEY_Music_Artist, &v))) {
        if (v.vt == VT_LPWSTR) artist = utf8(v.pwszVal);
        else if (v.vt == (VT_VECTOR | VT_LPWSTR))
            for (ULONG i = 0; i < v.calpwstr.cElems; ++i)
                artist += (i ? ", " : "") + utf8(v.calpwstr.pElems[i]);
    }
    PropVariantClear(&v);
    if (SUCCEEDED(ps->GetValue(PKEY_Media_Duration, &v)) && v.vt == VT_UI8)
        seconds = (double)v.uhVal.QuadPart / 1e7;
    PropVariantClear(&v);
    ps->Release();
    return true;
}

} // namespace fm
