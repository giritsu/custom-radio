#include "../src/menu_draw.hpp"
#include "../src/menu_gdi.hpp"

#include <cstdio>
#include <set>

using namespace fm::menu;
int main() {
    MenuBitmap target;
    if (!target.create(168,96)) return 2;
    const RECT area{0,0,168,96};
    for (int h : {13,21,40}) {
        auto fill=CreateSolidBrush(RGB(36,30,42));
        FillRect(target.dc,&area,fill); DeleteObject(fill);
        const int left=6,top=7;
        const RECT track{left,top,left+2*h,top+h};
        gdi_stock_shape(target.dc,track,0xe1d3e5ff,Shape::pill_outline);
        const RECT thumb{98,top,98+h,top+h};
        gdi_stock_shape(target.dc,thumb,0xf9f9f9ff,Shape::capsule);
        // A diagonal cut through the outer left quadrant must have intermediate
        // colours. Neither a taller solid pen nor an opaque sprite qualifies.
        for (const RECT shape : {thumb,track}) {
            std::set<COLORREF> levels;
            for (int y=top;y<top+h;++y)
                for (int x=shape.left;x<shape.left+h/2;++x)
                    levels.insert(GetPixel(target.dc,x,y));
            if (levels.size() < (h==13 ? 6u : 8u) || !levels.count(RGB(36,30,42))) {
                std::fprintf(stderr,"FAIL h=%d %s distinct colors=%zu\n",h,shape.left==thumb.left?"thumb":"track",levels.size());
                return 1;
            }
        }
        if(GetPixel(target.dc,98+h/2,top+h/2)!=RGB(249,249,249) ||
           GetPixel(target.dc,98+h,top+h/2)!=RGB(36,30,42) ||
           GetPixel(target.dc,0,0)!=RGB(36,30,42)) return 3;
    }
    // The full path (not just the ellipsized list label) must survive proportional wrapping.
    for (int w : {1280,2560}) {
        StockFonts fonts(w,w*9/16);
        const std::string path="Albums\\MASSIVE_ATTACK-UNFINISHED_SYMPATHY_2016_REMASTER_LIVE-01.flac";
        View v{};v.visible=true;v.detail=path;
        std::string read;int lines=0;
        paint(v,[](auto...){},[&](float x,float y,const std::string &line,unsigned,Face f){
            if (x==info_x && y>.22f && f==Face::body) {
                if(fonts.detail_fit(target.dc,w,line)<line.size()) read+="!CLIPPED!";
                read+=line;++lines;
            }
        },Motion{},nullptr,[&](const std::string &s){return fonts.detail_fit(target.dc,w,s);});
        if(read!=path || lines<2) return 4;
        auto old=SelectObject(target.dc,fonts.fonts[1]); SIZE s{};
        GetTextExtentPoint32W(target.dc,L"On radio changes",16,&s);SelectObject(target.dc,old);
        if(s.cx>int(text_right(choice_value_x,row_y)*w)-int(choice_value_x*w)) return 5;
    }
    std::puts("Layout: full filename recovered across measured lines and choice fits at 720p/1440p.");
    std::puts("Switch raster: antialiased track and thumb at 13, 21 and 40 px; center, edge and outside pixels passed.");
}
