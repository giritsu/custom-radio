// Offline VISE 0.4.0 pause regression. Build the gta6cr_vise_pause_contract
// target with GTA6CR_VISE_SOURCE set (x64 Release, MSVC v143; see build.yml).
// No game, radio config, music or downloaded build is needed.
#include <vise/game_ui_runtime.hpp>
#include "../src/menu_vise_route.hpp"
#include <cstdio>
#include <algorithm>

#define REQUIRE(x) do { if(!(x)){std::fprintf(stderr,"Failed at %d: %s\n",__LINE__,#x);return 1;} } while(0)
int main() {
    namespace ui = fm::pause_row::vise_route;
    const auto host=GetModuleHandleW(nullptr);
    const auto ptr=reinterpret_cast<uintptr_t>(&vise::core::game_ui_pause_route);
    REQUIRE(ui::verified(host,ptr));
    REQUIRE(!ui::verified(host,ptr+1));
    REQUIRE(!ui::verified(GetModuleHandleW(L"kernel32.dll"),ptr));
    REQUIRE(!ui::verified(host,reinterpret_cast<uintptr_t>(&vise::core::game_ui_pause_send)));
    std::puts("PASS relinked VISE handler accepted, wrong module/function/boundary rejected");

    std::array<unsigned char,ui::length> original{};
    std::memcpy(original.data(),reinterpret_cast<const void*>(ptr),original.size());
    REQUIRE(ui::compatible(original,original));
    REQUIRE(!ui::compatible(std::span(original).first(original.size()-1),original));
    REQUIRE(!ui::compatible(original,std::span(original).first(original.size()-1)));
    // Changes are made to byte arrays only. The live-vs-disk check must cover
    // every byte; a paired change is tolerated only in linker-owned fields.
    for(size_t i=0;i<original.size();++i){
        auto changed=original;
        changed[i]^=1;
        REQUIRE(!ui::compatible(changed,original));
        REQUIRE(!ui::compatible(original,changed));
        const bool fixup=std::any_of(ui::references.begin(),ui::references.end(),
            [i](size_t offset){return i>=offset && i<offset+sizeof(int32_t);});
        REQUIRE(ui::compatible(changed,changed)==fixup);
    }
    std::puts("PASS full live/disk equality, code changes and truncation checks");
    auto refs=original;
    int32_t nowhere=0;
    std::memcpy(refs.data()+ui::references[0],&nowhere,sizeof(nowhere));
    REQUIRE(!ui::valid_references(host,reinterpret_cast<uintptr_t>(refs.data())));
    unsigned char bad[16]{};
    REQUIRE(ui::callback(nullptr)==0 && ui::resolve(bad)==0);
    std::puts("PASS unrelated references and missing provider rejected");
    return 0;
}
