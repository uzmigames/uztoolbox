#include "uzasset/uv_view.hpp"
#include "uzasset/inspection.hpp"
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
std::size_t checks{}, notifications{}, last_face{};
HWND last_sender{};
void check(bool value, const char* message) {
    if(!value) throw std::runtime_error(message);
    ++checks;
}
LRESULT CALLBACK parent_proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if(message==WM_APP+42) {
        ++notifications; last_face=static_cast<std::size_t>(wp); last_sender=reinterpret_cast<HWND>(lp); return 0;
    }
    return DefWindowProcW(hwnd,message,wp,lp);
}
struct Windows {
    HWND parent{}, child{};
    ~Windows() { if(parent) DestroyWindow(parent); }
};
struct Capture {
    HDC dc{};
    HBITMAP bitmap{};
    HGDIOBJ old{};
    unsigned* pixels{};
    Capture() {
        BITMAPINFO info{}; info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=640; info.bmiHeader.biHeight=-480;
        info.bmiHeader.biPlanes=1; info.bmiHeader.biBitCount=32; info.bmiHeader.biCompression=BI_RGB;
        dc=CreateCompatibleDC(nullptr);
        bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,reinterpret_cast<void**>(&pixels),nullptr,0);
        if(dc && bitmap) old=SelectObject(dc,bitmap);
    }
    ~Capture() { if(old) SelectObject(dc,old); if(bitmap) DeleteObject(bitmap); if(dc) DeleteDC(dc); }
    std::size_t count(unsigned rgb) const {
        std::size_t n{};
        for(int i=0;i<640*480;++i) if((pixels[i]&0xffffff)==rgb) ++n;
        return n;
    }
};
uzasset::Triangle triangle(double u,std::uint32_t material) {
    uzasset::Triangle t{};
    t.positions={uzasset::Vec3{0,0,0},uzasset::Vec3{1,0,0},uzasset::Vec3{0,1,0}};
    t.uv=std::array<uzasset::Vec2,3>{uzasset::Vec2{u,0},uzasset::Vec2{u+1,0},uzasset::Vec2{u,1}};
    t.material_domain=material; return t;
}
}
int main() {
    try {
        WNDCLASSEXW wc{}; wc.cbSize=sizeof(wc); wc.lpfnWndProc=parent_proc;
        wc.hInstance=GetModuleHandleW(nullptr); wc.lpszClassName=L"UzAssetUvTestParent";
        check(RegisterClassExW(&wc)!=0,"register hidden test parent");
        Windows windows;
        windows.parent=CreateWindowExW(0,wc.lpszClassName,L"UV test",WS_OVERLAPPED,0,0,640,480,nullptr,nullptr,wc.hInstance,nullptr);
        check(windows.parent!=nullptr,"create hidden parent");
        windows.child=uzasset::create_uv_view(windows.parent,1008);
        check(windows.child!=nullptr,"create UV canvas");
        SetWindowPos(windows.child,nullptr,0,0,640,480,SWP_NOACTIVATE|SWP_NOZORDER);
        check(!IsWindowVisible(windows.parent),"test parent remains hidden");
        uzasset::Mesh mesh; mesh.triangles={triangle(0,0),triangle(2,7),triangle(4,7)};
        uzasset::InspectionReport report;
        uzasset::FaceDiagnostic bad; bad.triangle=1; bad.material_domain=7; bad.issues={"synthetic diagnostic"};
        report.faces.push_back(bad);
        uzasset::uv_view_set_mesh(windows.child,&mesh,&report);
        check(!uzasset::uv_view_selected_face(windows.child),"new mesh has no selected face");
        uzasset::uv_view_set_material(windows.child,7);
        SendMessageW(windows.child,WM_KEYDOWN,VK_RIGHT,0);
        check(uzasset::uv_view_selected_face(windows.child)==1,"filtered keyboard selection keeps original sparse face ID1");
        check(notifications==1 && last_face==1 && last_sender==windows.child,"parent receives original face ID and HWND");
        SendMessageW(windows.child,WM_KEYDOWN,VK_RIGHT,0);
        check(uzasset::uv_view_selected_face(windows.child)==2 && last_face==2,"next key selects original face ID2");
        SendMessageW(windows.child,WM_KEYDOWN,VK_RIGHT,0);
        check(uzasset::uv_view_selected_face(windows.child)==1,"keyboard selection wraps filtered list");
        SendMessageW(windows.child,WM_KEYDOWN,VK_LEFT,0);
        check(uzasset::uv_view_selected_face(windows.child)==2,"backward keyboard selection wraps");
        wchar_t title[128]{}; GetWindowTextW(windows.child,title,128);
        check(std::wstring(title)==L"UV view - Selected face: 2","accessible window name follows actual selection");
        const auto before=notifications;
        uzasset::uv_view_select_face(windows.child,2);
        check(notifications==before,"programmatic selection does not echo user notification");
        Capture capture;
        check(capture.dc && capture.bitmap && capture.pixels,"allocate hidden capture");
        SendMessageW(windows.child,WM_PRINTCLIENT,reinterpret_cast<WPARAM>(capture.dc),PRF_CLIENT);
        GdiFlush();
        check(capture.count(0x3bdcca)>100,"selected triangle rendered turquoise");
        check(capture.count(0xee6667)>50,"diagnostic triangle rendered red");
        check(capture.count(0x2b2e30)+capture.count(0x313436)>1000,"UV checker visible in hidden capture");
        uzasset::uv_view_set_material(windows.child,0);
        check(!uzasset::uv_view_selected_face(windows.child),"material change clears incompatible selection");
        uzasset::uv_view_set_mesh(windows.child,&mesh,&report);
        SendMessageW(windows.child,WM_KEYDOWN,VK_RIGHT,0);
        SendMessageW(windows.child,WM_KEYDOWN,VK_RIGHT,0);
        check(uzasset::uv_view_selected_face(windows.child)==1,"new mesh resets material filter");
        SendMessageW(windows.child,WM_KEYDOWN,VK_ESCAPE,0);
        check(!uzasset::uv_view_selected_face(windows.child) && last_face==(std::numeric_limits<std::size_t>::max)(),"escape clears and notifies SIZE_MAX");
        uzasset::uv_view_select_face(windows.child,99999);
        check(!uzasset::uv_view_selected_face(windows.child),"out-of-range selection rejected");
        // Blender-like canvas: UVs arrive in the UDIM convention (the workbench loads them with load_gltf_udim), and
        // (0,0) is drawn bottom-left. The lower-left half of the tile must render below and left of the upper-right half.
        struct Centroid { double x{}, y{}; std::size_t n{}; };
        auto selected_centroid=[&](const uzasset::Mesh& m) {
            uzasset::uv_view_set_mesh(windows.child,&m,nullptr);
            uzasset::uv_view_fit(windows.child); uzasset::uv_view_select_face(windows.child,0);
            SendMessageW(windows.child,WM_PRINTCLIENT,reinterpret_cast<WPARAM>(capture.dc),PRF_CLIENT); GdiFlush();
            Centroid c;
            for(int i=0;i<640*480;++i) if((capture.pixels[i]&0xffffff)==0x3bdcca) { c.x+=i%640; c.y+=i/640; ++c.n; }
            if(c.n) { c.x/=static_cast<double>(c.n); c.y/=static_cast<double>(c.n); }
            return c;
        };
        uzasset::Mesh lower; lower.triangles.push_back(triangle(0,0));  // (0,0) (1,0) (0,1)
        uzasset::Mesh upper; upper.triangles.push_back(triangle(0,0));
        upper.triangles[0].uv=std::array<uzasset::Vec2,3>{uzasset::Vec2{1,1},uzasset::Vec2{0,1},uzasset::Vec2{1,0}};
        const Centroid low=selected_centroid(lower), high=selected_centroid(upper);
        check(low.n>100 && high.n>100,"orientation triangles rendered");
        check(low.y>high.y+20,"UV v grows upward on the canvas (origin bottom-left, as in Blender)");
        check(low.x+20<high.x,"UV u grows to the right on the canvas");
        uzasset::Mesh huge; huge.triangles.push_back(triangle(0,0));
        const double maximum=(std::numeric_limits<double>::max)();
        huge.triangles[0].uv=std::array<uzasset::Vec2,3>{uzasset::Vec2{-maximum,-maximum},uzasset::Vec2{maximum,-maximum},uzasset::Vec2{0,maximum}};
        uzasset::uv_view_set_mesh(windows.child,&huge,nullptr);
        uzasset::uv_view_fit(windows.child); uzasset::uv_view_select_face(windows.child,0);
        SendMessageW(windows.child,WM_PRINTCLIENT,reinterpret_cast<WPARAM>(capture.dc),PRF_CLIENT); GdiFlush();
        check(capture.count(0x3bdcca)>100,"maximum finite UV fits and captures selected triangle without overflow");
        check((*huge.triangles[0].uv)[0].x==-maximum,"UV display preserves source coordinates");
        // Texture channel background (phase18 1.4): a 2 x 2 image (top row red, green; bottom row blue, white) drawn over
        // tile 0 with its top row at v = 1. After fit on the unit triangle the tile spans 400 px centred in the 640 x 480
        // capture: x 120..520, y 40 (v = 1)..440 (v = 0); samples avoid the wire lines and the diagonal.
        uzasset::Mesh unit; unit.triangles.push_back(triangle(0,0));
        uzasset::uv_view_set_mesh(windows.child,&unit,nullptr); uzasset::uv_view_fit(windows.child);
        uzasset::UvBackground background; background.width=2; background.height=2; background.label=L"texture base colour of material 0 (2x2)";
        background.bgra={0,0,255,255, 0,255,0,255, 255,0,0,255, 255,255,255,255}; // BGRA: red, green / blue, white
        uzasset::uv_view_set_background(windows.child,&background);
        SendMessageW(windows.child,WM_PRINTCLIENT,reinterpret_cast<WPARAM>(capture.dc),PRF_CLIENT); GdiFlush();
        auto at=[&](int x,int y){return capture.pixels[y*640+x]&0xffffff;};
        check(at(200,200)==0xff0000,"top-left texel (u 0.2, v 0.6) is red: image top row sits at v = 1");
        check(at(400,160)==0x00ff00,"top-right texel (u 0.7, v 0.7) is green");
        check(at(200,360)==0x0000ff,"bottom-left texel (u 0.2, v 0.2) is blue");
        check(at(400,360)==0xffffff,"bottom-right texel (u 0.7, v 0.2) is white");
        check(at(60,240)==0x2b2e30||at(60,240)==0x313436,"outside tile 0 the checker remains");
        uzasset::uv_view_set_background(windows.child,nullptr);
        SendMessageW(windows.child,WM_PRINTCLIENT,reinterpret_cast<WPARAM>(capture.dc),PRF_CLIENT); GdiFlush();
        check(at(200,200)==0x2b2e30||at(200,200)==0x313436,"null background restores the checker inside the tile");
        uzasset::uv_view_set_background(windows.child,&background);
        uzasset::uv_view_set_mesh(windows.child,&unit,nullptr); uzasset::uv_view_fit(windows.child);
        SendMessageW(windows.child,WM_PRINTCLIENT,reinterpret_cast<WPARAM>(capture.dc),PRF_CLIENT); GdiFlush();
        check(at(200,200)==0x2b2e30||at(200,200)==0x313436,"set_mesh drops the borrowed background");
        uzasset::uv_view_set_mesh(windows.child,nullptr,nullptr);
        SendMessageW(windows.child,WM_PRINTCLIENT,reinterpret_cast<WPARAM>(capture.dc),PRF_CLIENT); GdiFlush();
        check(!uzasset::uv_view_selected_face(windows.child),"null mesh clears selection safely");
        check(capture.count(0xd8dde0)>10,"empty state renders text");
        std::cout<<"uv_view_tests: "<<checks<<" assertions passed\n";
        return 0;
    } catch(const std::exception& error) {
        std::cerr<<"uv_view_tests: "<<error.what()<<'\n'; return 1;
    }
}
