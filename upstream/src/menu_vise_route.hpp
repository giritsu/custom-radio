#pragma once
// The already-registered Windows x64 VISE pause handler may be shared.
// No search, no DLL version check and no probe calls into unknown code.
// VISE releases the game's entry before unloading its plugins; leave it alone.
#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>

namespace fm::pause_row::vise_route {
struct File {
    HANDLE h;
    ~File(){ if(h && h!=INVALID_HANDLE_VALUE) CloseHandle(h); }
};

// Profile of game_ui_pause_route, VISE v0.4.0 (2f43815), Windows x64 Release.
// SHA-256 of the named function's COFF section before linking. Only its seven
// IMAGE_REL_AMD64_REL32 references may move when unrelated code changes.
// These offsets are local to this function, not addresses in a particular DLL.
constexpr size_t length = 368;
constexpr std::array<size_t,7> references{37,57,144,266,286,352,363};
constexpr std::array<unsigned char,32> digest{
    0x85,0x93,0x63,0xd2,0x54,0xe5,0x45,0x9d,0xf0,0x2d,0xbe,0xdf,0xcc,0x4c,0x68,0x6a,
    0xd4,0x53,0xe4,0x3b,0xc3,0x5f,0x0a,0xda,0x93,0xa1,0x8a,0x5f,0x76,0x5b,0xbb,0x3a
};
static_assert(references.back()+sizeof(int32_t)<=length);

inline bool compatible(std::span<const unsigned char> live,
                       std::span<const unsigned char> file) noexcept {
    // Compare every byte to this installation, INCLUDING its linked targets.
    if(live.size()!=length || file.size()!=length ||
       std::memcmp(live.data(),file.data(),length)!=0) return false;
    std::array<unsigned char,length> code{};
    std::memcpy(code.data(),file.data(),length);
    for(auto offset:references) std::memset(code.data()+offset,0,sizeof(int32_t));
    BCRYPT_ALG_HANDLE alg=nullptr;
    if(BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0) return false;
    std::array<unsigned char,32> actual{};
    const auto status=BCryptHash(alg,nullptr,0,code.data(),ULONG(code.size()),
                                 actual.data(),ULONG(actual.size()));
    BCryptCloseAlgorithmProvider(alg,0);
    return status>=0 && actual==digest;
}

// Check a whole range before reading it, not just its first page.
inline DWORD image_region(const void* owner,uintptr_t start,size_t bytes) noexcept {
    MEMORY_BASIC_INFORMATION m{};
    if(!owner || !start || !VirtualQuery(reinterpret_cast<const void*>(start),&m,sizeof(m)) ||
       m.AllocationBase!=owner || m.Type!=MEM_IMAGE || m.State!=MEM_COMMIT ||
       (m.Protect&(PAGE_NOACCESS|PAGE_GUARD)) || bytes>m.RegionSize ||
       start-reinterpret_cast<uintptr_t>(m.BaseAddress)>m.RegionSize-bytes) return 0;
    return m.Protect&0xff;
}

inline bool valid_references(HMODULE core,uintptr_t fn) noexcept {
    std::array<uintptr_t,references.size()> to{};
    for(size_t i=0;i<references.size();++i){
        const auto at=fn+references[i];
        int32_t displacement=0;
        std::memcpy(&displacement,reinterpret_cast<const void*>(at),sizeof(displacement));
        to[i]=at+sizeof(displacement)+static_cast<intptr_t>(displacement);
        if(i<2){
            // Distinct atomic pointers: original handler and current UI runtime.
            const DWORD access=image_region(core,to[i],sizeof(uintptr_t));
            if(to[i]%alignof(uintptr_t) ||
               (access!=PAGE_READWRITE && access!=PAGE_WRITECOPY)) return false;
        }else{
            // Lock, unlock, open page and two calls to the same error reporter.
            if(image_region(core,to[i],1)!=PAGE_EXECUTE_READ ||
               (to[i]>=fn && to[i]<fn+length)) return false;
        }
    }
    return to[0]!=to[1] && to[2]!=to[3] && to[4]!=to[2] && to[4]!=to[3] && to[5]==to[6];
}

inline bool verified(HMODULE core,uintptr_t fn) noexcept {
    if(image_region(core,fn,length)!=PAGE_EXECUTE_READ) return false;
    DWORD64 base=0;
    const auto info=RtlLookupFunctionEntry(fn,&base,nullptr);
    if(!info || base!=reinterpret_cast<uintptr_t>(core) || base+info->BeginAddress!=fn ||
       info->EndAddress<=info->BeginAddress || info->EndAddress-info->BeginAddress!=length ||
       !valid_references(core,fn)) return false;

    wchar_t path[1024]{};
    const auto n=GetModuleFileNameW(core,path,DWORD(std::size(path)));
    if(!n || n>=std::size(path)) return false;
    File file{CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr)};
    if(file.h==INVALID_HANDLE_VALUE) return false;
    File image{CreateFileMappingW(file.h,nullptr,PAGE_READONLY|SEC_IMAGE_NO_EXECUTE,0,0,nullptr)};
    if(!image.h) return false;
    const auto disk=MapViewOfFile(image.h,FILE_MAP_READ,0,0,0);
    if(!disk) return false;
    const auto offset=reinterpret_cast<uintptr_t>(disk)+info->BeginAddress;
    const bool ok=image_region(disk,offset,length)!=0 &&
        compatible({reinterpret_cast<const unsigned char*>(fn),length},
                   {reinterpret_cast<const unsigned char*>(offset),length});
    UnmapViewOfFile(disk);
    return ok;
}


// VISE's pause registration occupies exactly the game's 16-byte UI command
// entry. Only this one entry may be shared. Never follow arbitrary chains.
inline uintptr_t callback(const unsigned char* entry) noexcept {
    constexpr unsigned char prefix[]={0xff,0x25,0,0,0,0};
    static_assert(sizeof(uintptr_t)==8);
    if(!entry || std::memcmp(entry,prefix,sizeof(prefix)) || entry[14]!=0x90 || entry[15]!=0x90)
        return 0;
    uintptr_t fn=0;
    std::memcpy(&fn,entry+sizeof(prefix),sizeof(fn));
    return fn;
}

inline uintptr_t resolve(const unsigned char* entry) noexcept {
    const auto fn=callback(entry);
    const auto core=GetModuleHandleW(L"vise_core.dll");
    if(!fn || !core || !GetProcAddress(core,"vise_core_get_status")) return 0;
    return verified(core,fn) ? fn : 0;
}
} // namespace fm::pause_row::vise_route
