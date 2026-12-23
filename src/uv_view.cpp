#include "uzasset/uv_view.hpp"
#include "uzasset/inspection.hpp"
#include <windowsx.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <new>
#include <string>
#include <unordered_set>
#include <vector>

namespace uzasset {
namespace {
constexpr wchar_t class_name[] = L"UzAssetUvView";
constexpr std::size_t face_limit = 100000;
struct View {
    const Mesh* mesh{};
    const InspectionReport* report{};
    const UvBackground* background{};
    std::optional<std::uint32_t> material;
    std::optional<std::size_t> selected;
    std::vector<std::size_t> visible;
    std::unordered_set<std::size_t> defects;
    double divisor{1}, center_x{0.5}, center_y{0.5}, scale{300};
    double pan_x{}, pan_y{};
    bool panning{}, limited{};
    std::size_t omitted{};
    POINT last{};
};
View* state(HWND hwnd) { return reinterpret_cast<View*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)); }
void selection_name(HWND hwnd, const View& v) {
    const std::wstring name=v.selected ? L"UV view - Selected face: "+std::to_wstring(*v.selected) : L"UV view - No selected face";
    SetWindowTextW(hwnd,name.c_str());
}
bool finite_uv(const Triangle& tri) {
    if (!tri.uv) return false;
    for (auto p : *tri.uv) if (!std::isfinite(p.x) || !std::isfinite(p.y)) return false;
    return true;
}
void rebuild(View& v) {
    v.visible.clear(); v.defects.clear(); v.omitted = 0; v.limited = false;
    if (!v.mesh) return;
    const auto count = (std::min)(face_limit, v.mesh->triangles.size());
    v.limited = count < v.mesh->triangles.size();
    for (std::size_t i = 0; i < count; ++i) {
        const auto& t = v.mesh->triangles[i];
        if (v.material && t.material_domain != *v.material) continue;
        if (finite_uv(t)) v.visible.push_back(i); else ++v.omitted;
    }
    if (v.report) {
        for (std::size_t i = 0; i < (std::min)(face_limit, v.report->faces.size()); ++i) {
            const auto& f = v.report->faces[i];
            if (!f.issues.empty()) v.defects.insert(f.triangle);
        }
        for (std::size_t i = 0; i < (std::min)(face_limit, v.report->overlaps.size()); ++i) {
            v.defects.insert(v.report->overlaps[i].first);
            v.defects.insert(v.report->overlaps[i].second);
        }
        v.limited = v.limited || v.report->overlaps.size() > face_limit || v.report->faces.size() > face_limit;
    }
}
struct Screen { double x, y; };
Screen screen(const View& v, const RECT& r, Vec2 p) {
    const double x=(p.x / v.divisor - v.center_x) * v.scale + (r.right-r.left)*0.5 + v.pan_x;
    const double y=-(p.y / v.divisor - v.center_y) * v.scale + (r.bottom-r.top)*0.5 + v.pan_y;
    return {std::clamp(x,-1000000.0,1000000.0),std::clamp(y,-1000000.0,1000000.0)};
}
LONG pixel(double value) { return static_cast<LONG>(std::clamp(value, -1000000.0, 1000000.0)); }
void fit(HWND hwnd, View& v) {
    RECT r{}; GetClientRect(hwnd, &r);
    v.divisor = 1;
    for (auto i : v.visible) for (auto p : *v.mesh->triangles[i].uv)
        v.divisor = (std::max)({v.divisor, std::abs(p.x), std::abs(p.y)});
    double lo_x = 0, lo_y = 0, hi_x = 1/v.divisor, hi_y = 1/v.divisor;
    bool first = true;
    for (auto i : v.visible) for (auto p : *v.mesh->triangles[i].uv) {
        const double x = p.x/v.divisor, y = p.y/v.divisor;
        if (first) { lo_x=hi_x=x; lo_y=hi_y=y; first=false; }
        lo_x=(std::min)(lo_x,x); hi_x=(std::max)(hi_x,x);
        lo_y=(std::min)(lo_y,y); hi_y=(std::max)(hi_y,y);
    }
    v.center_x=lo_x*0.5+hi_x*0.5; v.center_y=lo_y*0.5+hi_y*0.5;
    const double span=(std::max)({hi_x-lo_x,hi_y-lo_y,1e-12});
    v.scale=std::clamp((std::max)(32.0, static_cast<double>((std::min)(r.right,r.bottom))-80)/span,1e-6,1e12);
    v.pan_x=v.pan_y=0;
    InvalidateRect(hwnd,nullptr,FALSE);
}
void notify_selection(HWND hwnd, View& v, std::optional<std::size_t> face) {
    v.selected=face; selection_name(hwnd,v); InvalidateRect(hwnd,nullptr,FALSE);
    SendMessageW(GetParent(hwnd), WM_APP+42,
        static_cast<WPARAM>(face.value_or((std::numeric_limits<std::size_t>::max)())), reinterpret_cast<LPARAM>(hwnd));
}
double cross(Screen a, Screen b, Screen p) { return (b.x-a.x)*(p.y-a.y)-(b.y-a.y)*(p.x-a.x); }
void pick(HWND hwnd, View& v, Screen p) {
    RECT r{}; GetClientRect(hwnd,&r);
    for (auto it=v.visible.rbegin(); it!=v.visible.rend(); ++it) {
        const auto& uv=*v.mesh->triangles[*it].uv;
        auto a=screen(v,r,uv[0]), b=screen(v,r,uv[1]), c=screen(v,r,uv[2]);
        const double area=cross(a,b,c);
        if (std::abs(area)<1e-8) continue;
        const double x=cross(a,b,p), y=cross(b,c,p), z=cross(c,a,p);
        if ((x>=0 && y>=0 && z>=0) || (x<=0 && y<=0 && z<=0)) { notify_selection(hwnd,v,*it); return; }
    }
    notify_selection(hwnd,v,std::nullopt);
}
void draw_face(HDC dc, const View& v, const RECT& r, std::size_t i) {
    const auto& t=v.mesh->triangles[i];
    if (!finite_uv(t) || (v.material && t.material_domain!=*v.material)) return;
    POINT pts[4]{};
    for (int k=0;k<3;++k) { auto p=screen(v,r,(*t.uv)[k]); pts[k]={pixel(p.x),pixel(p.y)}; }
    pts[3]=pts[0]; Polyline(dc,pts,4);
}
void paint(HWND hwnd, View& v, HDC supplied=nullptr) {
    std::wstring status=L"UV  |  "+std::to_wstring(v.visible.size())+L" faces";
    if(v.selected) status+=L"  |  Face "+std::to_wstring(*v.selected);
    if(v.background) status+=L"  |  "+v.background->label;
    if(v.omitted) status+=L"  |  "+std::to_wstring(v.omitted)+L" missing/nonfinite UV";
    if(v.limited) status+=L"  |  Display limited to first 100000 faces/pairs";
    if(v.report && !v.report->overlap_complete) status+=L"  |  Overlap inspection incomplete";
    PAINTSTRUCT ps{}; HDC target=supplied ? supplied : BeginPaint(hwnd,&ps);
    RECT r{}; GetClientRect(hwnd,&r);
    if (r.right<=0 || r.bottom<=0) { if(!supplied) EndPaint(hwnd,&ps); return; }
    HDC dc=CreateCompatibleDC(target); HBITMAP bitmap=CreateCompatibleBitmap(target,r.right,r.bottom);
    if (!dc || !bitmap) { if(dc) DeleteDC(dc); if(bitmap) DeleteObject(bitmap); if(!supplied) EndPaint(hwnd,&ps); return; }
    const auto old_bitmap=SelectObject(dc,bitmap);
    HBRUSH background=CreateSolidBrush(RGB(31,34,36)); FillRect(dc,&r,background); DeleteObject(background);
    // Tile loops are bounded independently of zoom, coordinate magnitude and mesh size.
    const double unit=v.scale/v.divisor;
    if (unit>=12 && unit<=1e9 && v.divisor<=1e12) {
        const double left=v.center_x*v.divisor+(-r.right*0.5-v.pan_x)/unit;
        const double bottom=v.center_y*v.divisor+(v.pan_y-r.bottom*0.5)/unit;
        const double step=unit>=128 ? 0.125 : 1.0;
        const double x0=std::floor(left/step)*step, y0=std::floor(bottom/step)*step;
        HBRUSH checker[2]={CreateSolidBrush(RGB(43,46,48)),CreateSolidBrush(RGB(49,52,54))};
        for(int y=0;y<130;++y) {
            auto sy=screen(v,r,{x0,y0+y*step}); if(sy.y < -unit*step) break;
            for(int x=0;x<130;++x) {
                auto a=screen(v,r,{x0+x*step,y0+y*step}),b=screen(v,r,{x0+(x+1)*step,y0+(y+1)*step});
                if(a.x>r.right) break;
                RECT cell{pixel(a.x),pixel(b.y),pixel(b.x+1),pixel(a.y+1)};
                FillRect(dc,&cell,checker[(x+y)&1]);
            }
        }
        DeleteObject(checker[0]); DeleteObject(checker[1]);
    }
    const auto origin=screen(v,r,{0,0}), corner=screen(v,r,{1,1});
    // A texture channel under the layout: the whole image stretched over tile 0 (its top row at v = 1), clipped to
    // the client area; the checker stays visible outside the tile.
    if(v.background && v.background->width && v.background->height &&
       v.background->bgra.size()==std::size_t(v.background->width)*v.background->height*4 && corner.x>origin.x && origin.y>corner.y) {
        BITMAPINFO info{}; info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=static_cast<LONG>(v.background->width); info.bmiHeader.biHeight=-static_cast<LONG>(v.background->height);
        info.bmiHeader.biPlanes=1; info.bmiHeader.biBitCount=32; info.bmiHeader.biCompression=BI_RGB;
        const double left=std::clamp(origin.x,-1.0e6,1.0e6), top=std::clamp(corner.y,-1.0e6,1.0e6);
        const double width=std::clamp(corner.x-origin.x,1.0,1.0e6), height=std::clamp(origin.y-corner.y,1.0,1.0e6);
        SetStretchBltMode(dc,COLORONCOLOR);
        StretchDIBits(dc,pixel(left),pixel(top),static_cast<int>(width),static_cast<int>(height),0,0,
                      static_cast<int>(v.background->width),static_cast<int>(v.background->height),
                      v.background->bgra.data(),&info,DIB_RGB_COLORS,SRCCOPY);
    }
    HPEN tile=CreatePen(PS_SOLID,1,RGB(102,109,112)); auto old_pen=SelectObject(dc,tile);
    auto old_brush=SelectObject(dc,GetStockObject(HOLLOW_BRUSH));
    Rectangle(dc,pixel(origin.x),pixel(corner.y),pixel(corner.x),pixel(origin.y));
    HPEN wire=CreatePen(PS_SOLID,1,RGB(164,172,177)), defect=CreatePen(PS_SOLID,1,RGB(238,102,103));
    SelectObject(dc,wire);
    for(auto i:v.visible) if(!v.defects.contains(i)) draw_face(dc,v,r,i);
    SelectObject(dc,defect);
    for(auto i:v.visible) if(v.defects.contains(i)) draw_face(dc,v,r,i);
    HPEN selected=CreatePen(PS_SOLID,3,RGB(59,220,202)); SelectObject(dc,selected);
    if(v.mesh && v.selected && *v.selected<v.mesh->triangles.size()) draw_face(dc,v,r,*v.selected);
    SelectObject(dc,old_pen); SelectObject(dc,old_brush);
    DeleteObject(tile); DeleteObject(wire); DeleteObject(defect); DeleteObject(selected);
    SetBkMode(dc,TRANSPARENT); SetTextColor(dc,RGB(216,221,224));
    const UINT dpi=GetDpiForWindow(hwnd);
    LOGFONTW font_info{}; GetObjectW(GetStockObject(DEFAULT_GUI_FONT),sizeof(font_info),&font_info);
    font_info.lfHeight=-MulDiv(13,static_cast<int>(dpi ? dpi : 96),96);
    HFONT font=CreateFontIndirectW(&font_info);
    auto old_font=SelectObject(dc,font ? font : GetStockObject(DEFAULT_GUI_FONT));
    const int margin=MulDiv(8,static_cast<int>(dpi ? dpi : 96),96);
    RECT bar{margin,margin,r.right-margin,margin*6}; DrawTextW(dc,status.c_str(),-1,&bar,DT_LEFT|DT_WORDBREAK|DT_NOPREFIX);
    if(v.visible.empty()) { RECT empty{16,r.bottom/2-12,r.right-16,r.bottom/2+30}; DrawTextW(dc,L"No UV faces in this material",-1,&empty,DT_CENTER|DT_WORDBREAK); }
    if(GetFocus()==hwnd) { RECT focus{2,2,r.right-2,r.bottom-2}; DrawFocusRect(dc,&focus); }
    SelectObject(dc,old_font); if(font) DeleteObject(font);
    BitBlt(target,0,0,r.right,r.bottom,dc,0,0,SRCCOPY);
    SelectObject(dc,old_bitmap); DeleteObject(bitmap); DeleteDC(dc); if(!supplied) EndPaint(hwnd,&ps);
}
LRESULT procedure_impl(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    auto* v=state(hwnd);
    if(message==WM_NCCREATE) {
        v=new(std::nothrow) View;
        if(!v) return FALSE;
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(v)); return TRUE;
    }
    if(!v) return DefWindowProcW(hwnd,message,wp,lp);
    switch(message) {
    case WM_NCDESTROY: SetWindowLongPtrW(hwnd,GWLP_USERDATA,0); delete v; return DefWindowProcW(hwnd,message,wp,lp);
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(hwnd,*v); return 0;
    case WM_PRINT: case WM_PRINTCLIENT: if(wp) paint(hwnd,*v,reinterpret_cast<HDC>(wp)); return 0;
    case WM_SIZE: case WM_DPICHANGED_AFTERPARENT: case WM_SETFOCUS: case WM_KILLFOCUS: InvalidateRect(hwnd,nullptr,FALSE); return 0;
    case WM_GETDLGCODE: return DLGC_WANTARROWS;
    case WM_LBUTTONDOWN: SetFocus(hwnd); pick(hwnd,*v,{static_cast<double>(GET_X_LPARAM(lp)),static_cast<double>(GET_Y_LPARAM(lp))}); return 0;
    case WM_LBUTTONDBLCLK: SetFocus(hwnd); fit(hwnd,*v); return 0;
    case WM_MBUTTONDOWN: SetFocus(hwnd); v->panning=true; v->last={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)}; SetCapture(hwnd); return 0;
    case WM_MBUTTONUP: v->panning=false; if(GetCapture()==hwnd) ReleaseCapture(); return 0;
    case WM_CAPTURECHANGED: v->panning=false; return 0;
    case WM_MOUSEMOVE:
        if(v->panning) { POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)}; v->pan_x=std::clamp(v->pan_x+p.x-v->last.x,-1e9,1e9); v->pan_y=std::clamp(v->pan_y+p.y-v->last.y,-1e9,1e9); v->last=p; InvalidateRect(hwnd,nullptr,FALSE); } return 0;
    case WM_MOUSEWHEEL: {
        POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)}; ScreenToClient(hwnd,&p); RECT r{}; GetClientRect(hwnd,&r);
        const double next=std::clamp(v->scale*std::pow(1.2,GET_WHEEL_DELTA_WPARAM(wp)/120.0),1e-6,1e12), ratio=next/v->scale;
        v->pan_x=std::clamp(p.x-r.right*0.5-(p.x-r.right*0.5-v->pan_x)*ratio,-1e9,1e9);
        v->pan_y=std::clamp(p.y-r.bottom*0.5-(p.y-r.bottom*0.5-v->pan_y)*ratio,-1e9,1e9);
        v->scale=next; InvalidateRect(hwnd,nullptr,FALSE); return 0;
    }
    case WM_KEYDOWN:
        if(wp=='F' || wp==VK_HOME) { fit(hwnd,*v); return 0; }
        if(wp==VK_ESCAPE) { notify_selection(hwnd,*v,std::nullopt); return 0; }
        if((wp==VK_LEFT || wp==VK_RIGHT || wp==VK_UP || wp==VK_DOWN) && !v->visible.empty()) {
            auto it=v->selected ? std::find(v->visible.begin(),v->visible.end(),*v->selected):v->visible.end();
            const bool forward=wp==VK_RIGHT || wp==VK_DOWN;
            if(it==v->visible.end()) it=v->visible.begin();
            else if(forward) { if(++it==v->visible.end()) it=v->visible.begin(); }
            else { if(it==v->visible.begin()) it=v->visible.end(); --it; }
            notify_selection(hwnd,*v,*it); return 0;
        }
        break;
    }
    return DefWindowProcW(hwnd,message,wp,lp);
}
LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) noexcept {
    try { return procedure_impl(hwnd,message,wp,lp); }
    catch(...) {
        SetWindowTextW(hwnd,L"UV view - display unavailable");
        if(message==WM_PAINT) ValidateRect(hwnd,nullptr);
        return message==WM_NCCREATE ? FALSE : 0;
    }
}
} // namespace
HWND create_uv_view(HWND parent,int control_id) {
    WNDCLASSEXW wc{}; wc.cbSize=sizeof(wc); wc.style=CS_DBLCLKS; wc.lpfnWndProc=procedure;
    wc.hInstance=GetModuleHandleW(nullptr); wc.hCursor=LoadCursorW(nullptr,MAKEINTRESOURCEW(32515)); wc.lpszClassName=class_name;
    if(!RegisterClassExW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return nullptr;
    return CreateWindowExW(WS_EX_CLIENTEDGE,class_name,L"UV view",WS_CHILD|WS_VISIBLE|WS_TABSTOP,
        0,0,100,100,parent,reinterpret_cast<HMENU>(static_cast<INT_PTR>(control_id)),wc.hInstance,nullptr);
}
void uv_view_set_mesh(HWND hwnd,const Mesh* mesh,const InspectionReport* report) {
    if(auto* v=state(hwnd)) { v->mesh=mesh; v->report=report; v->background=nullptr; v->material.reset(); v->selected.reset(); selection_name(hwnd,*v); rebuild(*v); fit(hwnd,*v); }
}
void uv_view_set_background(HWND hwnd,const UvBackground* background) {
    if(auto* v=state(hwnd)) { v->background=background; InvalidateRect(hwnd,nullptr,FALSE); }
}
void uv_view_set_material(HWND hwnd,std::optional<std::uint32_t> material) {
    if(auto* v=state(hwnd)) {
        v->material=material;
        if(v->selected && v->mesh && material && v->mesh->triangles[*v->selected].material_domain!=*material) v->selected.reset();
        selection_name(hwnd,*v); rebuild(*v); fit(hwnd,*v);
    }
}
void uv_view_select_face(HWND hwnd,std::optional<std::size_t> face) {
    if(auto* v=state(hwnd)) { v->selected=(v->mesh && face && *face<v->mesh->triangles.size()) ? face : std::nullopt; selection_name(hwnd,*v); InvalidateRect(hwnd,nullptr,FALSE); }
}
void uv_view_fit(HWND hwnd) { if(auto* v=state(hwnd)) fit(hwnd,*v); }
std::optional<std::size_t> uv_view_selected_face(HWND hwnd) { if(auto* v=state(hwnd)) return v->selected; return std::nullopt; }
} // namespace uzasset
