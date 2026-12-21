#pragma once
#include "menu_ui.hpp"
#include "menu_theme.hpp"
#include "menu_stock_assets.hpp"
#include "menu_prompts.hpp"
#include <windows.h>
#include <array>
#include <memory>
#include <cmath>

namespace fm::menu {
inline COLORREF gdi_rgb(unsigned c) { return RGB(c>>24,c>>16,c>>8); }
inline void gdi_backdrop(HDC dc, int w, int h, unsigned c, const StockArtwork *art=nullptr) {
    constexpr int n = 8;
    std::array<TRIVERTEX,(n+1)*(n+1)> vertices{};
    std::array<GRADIENT_TRIANGLE,2*n*n> triangles{};
    const float fade = (c&255)/255.f;
    for (int y=0; y<=n; ++y) for (int x=0; x<=n; ++x) {
        const unsigned k=mix_rgb(0,stock_gradient(x/float(n),y/float(n)),fade);
        vertices[y*(n+1)+x]={x*w/n,y*h/n,
            COLOR16((k>>16)&0xff00),COLOR16((k>>8)&0xff00),COLOR16(k&0xff00),0};
    }
    for (int y=0; y<n; ++y) for (int x=0; x<n; ++x) {
        ULONG q=y*(n+1)+x;
        triangles[2*(n*y+x)]={q,q+1,q+n+2};
        triangles[2*(n*y+x)+1]={q,q+n+1,q+n+2};
    }
    if (!GdiGradientFill(dc,vertices.data(),(ULONG)vertices.size(),triangles.data(),(ULONG)triangles.size(),GRADIENT_FILL_TRIANGLE)) {
        RECT r{0,0,w,h};
        auto brush=CreateSolidBrush(gdi_rgb(mix_rgb(0,gradient[3],fade)));
        FillRect(dc,&r,brush); DeleteObject(brush);
    }
    if (art && art->available()) {
        SetViewportOrgEx(dc,w/2,h/2,nullptr);
        art->draw(dc,w-w/2,h-h/2,BYTE(c&255));
        SetViewportOrgEx(dc,0,0,nullptr);
    }
}
inline unsigned gdi_to_stock(COLORREF c) {
    return (unsigned(GetRValue(c))<<24)|(unsigned(GetGValue(c))<<16)|(unsigned(GetBValue(c))<<8)|255u;
}
struct MenuBitmap {
    HDC dc=nullptr;
    HBITMAP bmp=nullptr;
    HGDIOBJ previous=nullptr;
    unsigned *pixels=nullptr;
    MenuBitmap()=default;
    MenuBitmap(const MenuBitmap&)=delete;
    ~MenuBitmap() { clear(); }
    void clear() {
        if (dc && previous) SelectObject(dc,previous);
        if (bmp) DeleteObject(bmp);
        if (dc) DeleteDC(dc);
        dc=nullptr; bmp=nullptr; previous=nullptr; pixels=nullptr;
    }
    bool create(int w,int h) {
        clear();
        BITMAPINFO bi{};
        bi.bmiHeader={sizeof(BITMAPINFOHEADER),w,-h,1,32,BI_RGB};
        void *bits=nullptr;
        dc=CreateCompatibleDC(nullptr);
        bmp=CreateDIBSection(dc,&bi,DIB_RGB_COLORS,&bits,nullptr,0);
        pixels=static_cast<unsigned*>(bits);
        if (!dc || !bmp || !pixels) { clear(); return false; }
        previous=SelectObject(dc,bmp);
        if (!previous || previous==HGDI_ERROR) { previous=nullptr; clear(); return false; }
        SetBkMode(dc,TRANSPARENT);
        return true;
    }
};
// Stock's button_toggle prefab is vector geometry (rounded track + circle), not
// a sprite. Render one pixel of edge coverage at the final display size. Using
// a small premultiplied tile also preserves the focus gradient under the track.
inline bool gdi_tile(HDC dc, RECT r, unsigned c, bool outline, bool shard) {
    const int w=r.right-r.left, h=r.bottom-r.top;
    // Thumb position changes every animation frame, but the artwork does not.
    struct Tile { MenuBitmap image; int width{},height{}; unsigned color{}; bool outline{},shard{}; };
    static thread_local std::array<Tile,24> cache;
    static thread_local size_t next=0;
    auto draw=[&](const Tile &t) {
        BLENDFUNCTION alpha{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
        return GdiAlphaBlend(dc,r.left,r.top,w,h,t.image.dc,0,0,w,h,alpha)!=FALSE;
    };
    for (const auto &t : cache)
        if (t.width==w && t.height==h && t.color==c && t.outline==outline && t.shard==shard) return draw(t);
    auto &t=cache[next++%cache.size()];
    if (t.width!=w || t.height!=h) {
        if (!t.image.create(w,h)) { t.width=0; return false; }
    } else GdiFlush(); // The previous AlphaBlend must finish reading this tile first.
    t.width=w; t.height=h; t.color=c; t.outline=outline; t.shard=shard;
    const float radius=.5f*std::min(w,h), rim=std::max(1.f,h/21.f);
    const auto level=[](float t){return int(255.f*std::clamp(t,0.f,1.f)+.5f);};
    if(shard) {
        // Sample the two slanted edges at pixel centers. Keep fractional
        // coverage at both the stroke and the transparent outer edge.
        const float stroke_px=std::max(1.f,h*stock::border/stock::tab_h);
        const auto edge=outline ? mix_rgb(c,stock::stroke_off,stock::off_edge)
                                : mix_rgb(c,stock::stroke_on,stock::on_edge);
        for(int y=0;y<h;++y){
            const float top=y+.5f, bottom=h-top;
            const float left=bottom*stock::slope, right=w-top*stock::slope;
            auto* row=t.image.pixels+size_t(y)*w;
            for(int x=0;x<w;++x){
                const float d=std::min({top,bottom,x+.5f-left,right-(x+.5f)})+.5f;
                const int fill=level(d-stroke_px), line=level(d)-fill;
                unsigned pixel=unsigned(fill+line)<<24;
                for(int bit : {0,8,16})
                    pixel|=((((edge>>(bit+8))&255)*line+((c>>(bit+8))&255)*fill+127)/255)<<bit;
                row[x]=pixel;
            }
        }
        return draw(t);
    }
    for (int y=0;y<h;++y) {
        const float dy=std::max(0.f,std::abs(y+.5f-.5f*h)-(.5f*h-radius));
        unsigned *row=t.image.pixels+size_t(y)*w;
        for (int x=0;x<w;++x) {
            const float dx=std::max(0.f,std::abs(x+.5f-.5f*w)-(.5f*w-radius));
            const float coverage=radius+.5f-std::sqrt(dx*dx+dy*dy);
            const int inner=outline ? level(coverage-rim) : 0;
            const int edge=level(coverage)-inner, fill=(inner*59+127)/255; // translucent off-track
            unsigned pixel=unsigned(edge+fill)<<24;
            for (int shift : {0,8,16}) {
                const auto component=[shift](unsigned rgba){return (rgba>>(shift+8))&255u;};
                pixel |= ((component(c)*edge+component(ink)*fill+127)/255)<<shift;
            }
            row[x]=pixel;
        }
    }
    return draw(t);
}
inline void gdi_stock_shape(HDC dc,RECT r,unsigned c,Shape kind) {
    if (r.right<=r.left || r.bottom<=r.top) return;
    const bool shard=kind==Shape::tab || kind==Shape::active_tab;
    if ((shard || kind==Shape::capsule || kind==Shape::pill_outline) &&
        gdi_tile(dc,r,c,kind==Shape::pill_outline || kind==Shape::tab,shard)) return;
    const auto rgb=gdi_rgb(c);
    if (kind==Shape::selected || kind==Shape::rule) {
        const auto under=GetPixel(dc,r.right-1,(r.top+r.bottom)/2);
        const auto background=under==CLR_INVALID ? gradient[1] : gdi_to_stock(under);
        const auto finish=mix_rgb(background,c,kind==Shape::selected ? focus_end : 0.f);
        const auto mid=r.left+(r.right-r.left)*(kind==Shape::selected ? 51 : 52)/100;
        auto vertex=[](long x,long y,unsigned v) {
            return TRIVERTEX{x,y,COLOR16((v>>16)&0xff00),COLOR16((v>>8)&0xff00),COLOR16(v&0xff00),0};
        };
        TRIVERTEX stops[]{vertex(r.left,r.top,c),vertex(mid,r.bottom,c),
                          vertex(mid,r.top,c),vertex(r.right,r.bottom,finish)};
        GRADIENT_RECT strips[]{{0,1},{2,3}};
        if(GdiGradientFill(dc,stops,4,strips,2,GRADIENT_FILL_RECT_H))return;
    }
    unsigned fill=c;
    if (kind==Shape::pill_outline) {
        const auto under=GetPixel(dc,(r.left+r.right)/2,(r.top+r.bottom)/2);
        if (under!=CLR_INVALID) fill=mix_rgb(gdi_to_stock(under),ink,.23f);
    }
    HBRUSH brush=CreateSolidBrush(kind==Shape::pill_outline ? gdi_rgb(fill) : rgb);
    if (kind==Shape::tab || kind==Shape::active_tab || kind==Shape::capsule || kind==Shape::pill_outline) {
        const bool border=kind==Shape::tab || kind==Shape::pill_outline;
        const auto edge=kind==Shape::pill_outline ? c : mix_rgb(c,stock::stroke_off,stock::off_edge);
        auto pen=border ? CreatePen(PS_SOLID,std::max<LONG>(1,(r.bottom-r.top)/21),gdi_rgb(edge))
                        : GetStockObject(NULL_PEN);
        auto oldp=SelectObject(dc,pen), oldb=SelectObject(dc,brush);
        if (kind==Shape::tab || kind==Shape::active_tab) {
            const int skew=std::max(2,int((r.bottom-r.top)*stock::slope));
            const POINT points[]{{r.left+skew,r.top},{r.right-1,r.top},{r.right-skew-1,r.bottom-1},{r.left,r.bottom-1}};
            Polygon(dc,points,4);
        } else {
            const int diameter=std::min(r.right-r.left,r.bottom-r.top);
            RoundRect(dc,r.left,r.top,r.right+1,r.bottom+1,diameter,diameter);
        }
        SelectObject(dc,oldp); SelectObject(dc,oldb);
        if (border) DeleteObject(pen);
    } else {
        FillRect(dc,&r,brush);
    }
    DeleteObject(brush);
}
struct StockFonts {
    std::array<HFONT,std::size(font_scales)> fonts{};
    const StockFaces *assets;
    StockFonts(int w,int h,const StockFaces *faces=nullptr) : assets(faces) {
        h=std::min(h,w*9/16);
        for (int i=0;i<(int)fonts.size();++i) {
            const auto face=faces ? faces->face(i) : nullptr;
            fonts[i]=CreateFontW(-std::max(12,int(h*font_scales[i]+.5f)),0,0,0,face ? FW_NORMAL : i>=2 ? FW_BOLD : FW_SEMIBOLD,
                                FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,
                                ANTIALIASED_QUALITY,DEFAULT_PITCH,face ? face : L"Segoe UI");
        }
    }
    ~StockFonts() { for (auto f : fonts) if (f) DeleteObject(f); }
    size_t detail_fit(HDC dc,int w,const std::string &text) const {
        // Match DrawText's selected face, client width and integer bounds; the helper transports 383 bytes per draw.
        size_t bytes=std::min<size_t>(text.size(),383);
        while (bytes<text.size() && bytes && ((unsigned char)text[bytes]&0xc0)==0x80) --bytes;
        wchar_t wide[384]; int count=MultiByteToWideChar(CP_UTF8,0,text.data(),(int)bytes,wide,384),chars=0;
        if (!dc || !count) return std::min<size_t>(32,bytes);
        auto old=SelectObject(dc,fonts[1]); SIZE size{};
        const int room=int(info_right*w)-int(info_x*w)-2;
        const bool ok=GetTextExtentExPointW(dc,wide,count,std::max(1,room),&chars,nullptr,&size)!=0;
        if (old) SelectObject(dc,old);
        if (!ok) return std::min<size_t>(32,bytes);
        if (chars>=count) return bytes;
        if (chars && wide[chars-1]>=0xd800 && wide[chars-1]<=0xdbff) --chars;
        return chars ? (size_t)WideCharToMultiByte(CP_UTF8,0,wide,chars,nullptr,0,nullptr,nullptr) : 0;
    }
    void draw(HDC dc, float x, float y, int w, int h, const char *s, int size, unsigned c, Face face=Face::automatic) const {
        wchar_t buffer[384];
        int n=MultiByteToWideChar(CP_UTF8,0,s,size,buffer,384);
        if(n<=0) return;
        if (prompt_face(face)) {
            const int px=std::max(8,int(std::min(h,w*9/16)*prompt_scale(y)+.5f));
            if (assets && assets->draw_prompt(dc,int(x*w),int(y*h),px,prompt_file(face,{s,(size_t)size}),
                                               y<.15f ? 0 : y>=footer_y ? 1 : 2,BYTE(c))) return;
            // The local key atlas omits single letters. Give R the same square
            // keycap footprint as Tab instead of a bare, off-baseline letter.
            if(face==Face::prompt_key && n==1 && buffer[0]==L'R'){
                const int left=int(x*w),top=int(y*h);
                RECT key{left,top,left+px,top+px};
                const int saved=SaveDC(dc);
                if(saved){
                    SelectObject(dc,GetStockObject(NULL_PEN));
                    SelectObject(dc,GetStockObject(DC_BRUSH));
                    SetDCBrushColor(dc,gdi_rgb(c));
                    RoundRect(dc,left,top,key.right+1,key.bottom+1,px/3,px/3);
                    SelectObject(dc,fonts[0]);SetTextColor(dc,gdi_rgb(stock::label_on));
                    DrawTextW(dc,buffer,n,&key,DT_SINGLELINE|DT_NOPREFIX|DT_VCENTER|DT_CENTER);
                    RestoreDC(dc,saved);return;
                }
            }
            // A stripped theme still shows the actual binding, not a missing-file mark.
            auto original=SelectObject(dc,fonts[0]); SetTextColor(dc,gdi_rgb(c));
            RECT box{int(x*w),int(y*h),int(x*w)+px+px/3,int(y*h)+px};
            DrawTextW(dc,buffer,n,&box,DT_SINGLELINE|DT_NOPREFIX|DT_VCENTER|DT_CENTER);
            SelectObject(dc,original); return;
        }
        const int role = font_role(y,face);
        if (face==Face::heading || face==Face::tab || face==Face::compact_heading) CharUpperBuffW(buffer,(DWORD)n);
        auto original = fonts[role] ? SelectObject(dc, fonts[role]) : nullptr;
        SetTextColor(dc,gdi_rgb(c));
        RECT r{int(x*w),int(y*h),int(text_right(x,y,face)*w),h};
        if (face==Face::tab || face==Face::heading) {
            TEXTMETRICW tm{};
            GetTextMetricsW(dc,&tm);
            const float em=float(tm.tmHeight-tm.tmInternalLeading);
            const float center=y*h+(face==Face::heading ? em*.5f : 0.f);
            r.top=int(std::lround(center+stock::cap*em*.5f))-tm.tmAscent;
        }
        if(face==Face::tab) {
            // Preserve fractional tracking at small resolutions by distributing
            // the measured advance over the run, rather than rounding each gap.
            int dx[384]{}; SIZE extent{};
            if(GetTextExtentExPointW(dc,buffer,n,INT_MAX,nullptr,dx,&extent) && extent.cx>0){
                const auto* tab=stock_tab({s,size_t(size)});
                const float scale=std::min(w/3840.f,h/2160.f);
                const int width=tab ? int(std::lround(tab->advance*scale)) : extent.cx;
                int last=0;
                for(int i=0;i<n;++i){
                    const int end=MulDiv(dx[i],width,extent.cx);
                    dx[i]=end-last;last=end;
                }
                ExtTextOutW(dc,int(std::lround(x*w-width*.5f)),r.top,0,nullptr,buffer,n,dx);
            }
        } else DrawTextW(dc,buffer,n,&r,DT_SINGLELINE|DT_NOPREFIX|DT_END_ELLIPSIS|(face==Face::trailing_body ? DT_RIGHT : 0));
        if (original) SelectObject(dc,original);
    }
};
// Each helper process owns one pair of surfaces. Size changes rebuild them; UI
// changes copy the stable art/gradient and draw only the widgets and text.
struct MenuRaster {
    MenuBitmap frame, backdrop;
    std::unique_ptr<StockFonts> fonts;
    int width=0,height=0,brightness=-1;
    bool begin(int w,int h,unsigned c,const StockArtwork *art,const StockFaces *faces) {
        if (!fonts || w!=width || h!=height) {
            width=w; height=h; brightness=-1; fonts.reset();
            if (!frame.create(w,h) || !backdrop.create(w,h)) return false;
            fonts=std::make_unique<StockFonts>(w,h,faces);
        }
        if (brightness!=int(c&255)) {
            gdi_backdrop(backdrop.dc,w,h,c,art);
            brightness=c&255;
        }
        return BitBlt(frame.dc,0,0,w,h,backdrop.dc,0,0,SRCCOPY)!=FALSE;
    }
};
}
