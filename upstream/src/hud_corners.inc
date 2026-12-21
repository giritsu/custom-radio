// Optional runner scaling for the radar. A setting changes a visible
// rectangle, never whether it is visible. Reuse the bindings reader's
// local-file rules; no filesystem or game queries on either render thread.
struct RadarPlacement {
    float scale=1.f;
    bool edges=false;
    void set(const std::string& key,const std::string& value){
        if(key=="HUD_PLACEMENT"){
            edges=value=="SCREEN EDGES" || value=="EDGES" || value=="1";
        }else if(key=="HUD_SCALE"){
            char* end=nullptr;
            float v=std::strtof(value.c_str(),&end);
            if(end!=value.c_str() && *end=='%' && !end[1]){v/=100.f;++end;}
            scale=(end && !*end && v>=.5f && v<=1.5f)?v:1.f;
        }
    }
    void parse(const std::string& text){
        for_each_line(text,[&](const std::string& raw){
            const auto line=trim(raw.substr(0,raw.find_first_of(";#")));
            const auto eq=line.find('=');
            if(eq!=std::string::npos)set(upper(trim(line.substr(0,eq))),upper(trim(line.substr(eq+1))));
        });
    }
};

RadarPlacement radar_placement(uint64_t now){
    static RadarPlacement cached;
    static uint64_t next=0;
    if(now<next)return cached;
    next=now+1000;
    static const std::wstring file=[]()->std::wstring {
        wchar_t path[4096]{};
        auto n=GetModuleFileNameW(nullptr,path,DWORD(std::size(path)));
        if(!n || n>=std::size(path) || path[1]!=L':')return {};
        std::wstring bin(path,n);
        bin=bin.substr(0,bin.find_last_of(L"\\/"));
        return bin.substr(0,bin.find_last_of(L"\\/"))+L"\\data\\7952987A\\settings.ini";
    }();
    static FILETIME stamp{};
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if(!file.empty() && GetFileAttributesExW(file.c_str(),GetFileExInfoStandard,&a) &&
       !(a.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_DEVICE|FILE_ATTRIBUTE_REPARSE_POINT)) &&
       !a.nFileSizeHigh && a.nFileSizeLow && a.nFileSizeLow<=1024*1024){
        if(CompareFileTime(&a.ftLastWriteTime,&stamp)==0)return cached;
        std::string text;
        if(!read_text(file,text))return cached;
        cached={};
        cached.parse(text);
        stamp=a.ftLastWriteTime;
    }else{cached={};stamp={};}
    if(const auto* scale=std::getenv("LARP_HUD_SCALE"))cached.set("HUD_SCALE",trim(scale));
    if(const auto* placement=std::getenv("LARP_HUD_PLACEMENT"))cached.set("HUD_PLACEMENT",upper(trim(placement)));
    return cached;
}

// Prefer explicit component states where the host publishes them. A
// missing component is not evidence that the radar or vehicle feed is off.
template<class Lookup>
fm::CornerHud corner_visibility(Lookup lookup){
    using vise::game::joaat32;
    auto state=[&](std::initializer_list<uint32_t> names){
        for(auto key:names){
            const auto v=lookup(key);
            if(v!=fm::WheelHud::unknown)return v;
        }
        return fm::WheelHud::unknown;
    };
    fm::CornerHud out{};
    out.map=state({joaat32("hud_radar"),joaat32("hud_minimap"),joaat32("ui_visibility_slot_radar")});
    out.gps=state({joaat32("hud_direction_indicator"),joaat32("hud_gps_directional"),
                   joaat32("ui_visibility_slot_direction_indicator")});
    out.vehicle=state({joaat32("hud_stat_info_panel"),joaat32("ui_visibility_slot_hud_stat_info_panel")});
    return out;
}

fm::CornerHud visible_corners(uint64_t now,fm::hud::CornerContext context){
    auto hud=corner_visibility(fm::hud_component);
    hud.context=context;
    if(hud.radar_space() || hud.gps==fm::WheelHud::shown){
        const auto placement=radar_placement(now);
        hud.scale=placement.scale;
        hud.edges=placement.edges;
    }
    static int last=-1;
    static uint64_t next=0;
    const int key=int(hud.map)+4*int(hud.gps)+16*int(hud.vehicle)+
                  64*context.gameplay+128*context.vehicle_name+256*context.car_wheel+512*hud.edges;
    static float scale=0.f;
    if((key!=last || hud.scale!=scale) && now>=next){
        auto word=[](fm::WheelHud v){return v==fm::WheelHud::shown?"shown":v==fm::WheelHud::hidden?"hidden":"unknown";};
        logf("radio HUD fit: %s map=%s gps=%s stats=%s; estimated radar=%d vehicle-name=%d right-stats=%d scale=%.2f edges=%d",
             context.gameplay?"gameplay":context.car_wheel?"car wheel":"speaker wheel",
             word(hud.map),word(hud.gps),word(hud.vehicle),
             hud.map==fm::WheelHud::unknown && hud.radar_space(),hud.name_space(),
             hud.vehicle==fm::WheelHud::unknown && hud.stats_space(),hud.scale,hud.edges);
        last=key;scale=hud.scale;next=now+500;
    }
    return hud;
}
