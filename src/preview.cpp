#include "uzasset/preview.hpp"
#include <windows.h>
#include <windowsx.h>
#include <tlhelp32.h>
#include <bcrypt.h>
#include <nlohmann/json.hpp>
#define SPNG_STATIC
#include "spng/spng.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <map>
#include <utility>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace uzasset {
namespace {
using Json=nlohmann::json;
struct FrameStats { float fps,frame_ms; std::uint32_t draw_calls,vertices,triangles,frame_index,device_removed; };
static_assert(sizeof(FrameStats)==28);
constexpr int kViewportWidth=1280,kViewportHeight=720;
constexpr std::uintmax_t kMaxPngBytes=64ull*1024*1024,kMaxManifestBytes=16ull*1024*1024;
constexpr std::uint32_t kMaxImageSide=16384; constexpr std::uint64_t kMaxImagePixels=64ull*1024*1024;
std::string utf8(const std::filesystem::path& p) { auto s=p.u8string(); return {reinterpret_cast<const char*>(s.data()),s.size()}; }
[[noreturn]] void fail(const std::string& s) { throw std::runtime_error("Preview: "+s); }
struct StagedFile {
    std::filesystem::path temporary,output;
    explicit StagedFile(const std::filesystem::path& destination,const void* bytes,std::size_t size):output(std::filesystem::absolute(destination)) {
        temporary=output.wstring()+L".uzasset-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64())+L".tmp";
        HANDLE file=CreateFileW(temporary.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(file==INVALID_HANDLE_VALUE)fail("cannot create capture staging file");
        try {
            std::size_t offset{};
            while(offset<size) {
                auto amount=static_cast<DWORD>((std::min)(size-offset,std::size_t{1}<<20));DWORD written{};
                if(!WriteFile(file,static_cast<const unsigned char*>(bytes)+offset,amount,&written,nullptr)||!written)fail("capture staging write failed");
                offset+=written;
            }
            if(!FlushFileBuffers(file))fail("capture staging flush failed");
            CloseHandle(file);
        } catch(...) {CloseHandle(file);DeleteFileW(temporary.c_str());throw;}
    }
    ~StagedFile(){if(!temporary.empty())DeleteFileW(temporary.c_str());}
    void publish() {
        if(!MoveFileExW(temporary.c_str(),output.c_str(),MOVEFILE_WRITE_THROUGH))fail("capture publication refused; destination may exist");
        temporary.clear();
    }
};
std::string hex(const unsigned char* bytes,std::size_t size) {
    std::string out; for(std::size_t i=0;i<size;++i){out+="0123456789abcdef"[bytes[i]>>4];out+="0123456789abcdef"[bytes[i]&15];} return out;
}
struct Sha256 {
    BCRYPT_ALG_HANDLE alg{}; BCRYPT_HASH_HANDLE hash{};
    Sha256() {
        if(BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)fail("SHA256 unavailable");
        if(BCryptCreateHash(alg,&hash,nullptr,0,nullptr,0,0)<0){BCryptCloseAlgorithmProvider(alg,0);fail("SHA256 initialization failed");}
    }
    ~Sha256(){if(hash)BCryptDestroyHash(hash);BCryptCloseAlgorithmProvider(alg,0);}
    Sha256(const Sha256&)=delete; Sha256& operator=(const Sha256&)=delete;
    void update(const void* bytes,std::size_t size) {
        std::size_t done{};
        while(done<size){const auto chunk=static_cast<ULONG>((std::min)(size-done,std::size_t{1}<<30));
            if(BCryptHashData(hash,const_cast<PUCHAR>(static_cast<const unsigned char*>(bytes)+done),chunk,0)<0)fail("SHA256 update failed");done+=chunk;}
    }
    std::string finish(){unsigned char bytes[32]; if(BCryptFinishHash(hash,bytes,32,0)<0)fail("SHA256 finish failed"); return hex(bytes,32);}
};
std::string hash_bytes(const void* bytes,std::size_t size){Sha256 h;h.update(bytes,size);return h.finish();}
std::string hash_file(const std::filesystem::path& p) {
    std::ifstream f(p,std::ios::binary); if(!f)fail("cannot hash "+utf8(p));
    Sha256 h; std::array<unsigned char,65536> block{};
    while(f) { f.read(reinterpret_cast<char*>(block.data()),block.size()); h.update(block.data(),static_cast<std::size_t>(f.gcount())); }
    if(!f.eof())fail("hash read failed");
    return h.finish();
}
std::vector<unsigned char> read_file(const std::filesystem::path& p,std::uintmax_t limit,const char* what) {
    std::error_code ec; const auto size=std::filesystem::file_size(p,ec);
    if(ec)fail(std::string("cannot read ")+what+": "+utf8(p));
    if(size>limit)fail(std::string(what)+" exceeds "+std::to_string(limit)+" bytes: "+utf8(p));
    std::ifstream f(p,std::ios::binary); if(!f)fail(std::string("cannot read ")+what+": "+utf8(p));
    std::vector<unsigned char> bytes(static_cast<std::size_t>(size));
    if(size&&!f.read(reinterpret_cast<char*>(bytes.data()),static_cast<std::streamsize>(size)))fail(std::string("read failed for ")+what+": "+utf8(p));
    return bytes;
}
struct Rgba8 { std::uint32_t width{},height{}; std::vector<unsigned char> pixels; };
Rgba8 decode_rgba8(const std::vector<unsigned char>& png,const char* what) {
    std::unique_ptr<spng_ctx,decltype(&spng_ctx_free)> ctx(spng_ctx_new(0),spng_ctx_free);
    if(!ctx)fail("spng: cannot create a decoder");
    int err=spng_set_png_buffer(ctx.get(),png.data(),png.size());
    spng_ihdr ihdr{};
    if(!err)err=spng_get_ihdr(ctx.get(),&ihdr);
    if(err)fail(std::string(what)+" is not a readable PNG: "+spng_strerror(err));
    if(ihdr.bit_depth!=8)fail(std::string(what)+" must be an 8-bit PNG (bit depth "+std::to_string(ihdr.bit_depth)+")");
    if(ihdr.width==0||ihdr.height==0||ihdr.width>kMaxImageSide||ihdr.height>kMaxImageSide||std::uint64_t(ihdr.width)*ihdr.height>kMaxImagePixels)
        fail(std::string(what)+" size is outside the supported range");
    std::size_t size{};
    if(!err)err=spng_decoded_image_size(ctx.get(),SPNG_FMT_RGBA8,&size);
    Rgba8 image{ihdr.width,ihdr.height,{}};
    image.pixels.resize(size);
    if(!err)err=spng_decode_image(ctx.get(),image.pixels.data(),size,SPNG_FMT_RGBA8,0);
    if(err)fail(std::string(what)+" could not be decoded: "+spng_strerror(err));
    if(size!=std::size_t(ihdr.width)*ihdr.height*4)fail(std::string(what)+" decoded size mismatch");
    return image;
}
std::vector<unsigned char> encode_grey8(const std::vector<unsigned char>& grey,std::uint32_t width,std::uint32_t height) {
    std::unique_ptr<spng_ctx,decltype(&spng_ctx_free)> ctx(spng_ctx_new(SPNG_CTX_ENCODER),spng_ctx_free);
    if(!ctx)fail("spng: cannot create an encoder");
    spng_ihdr ihdr{}; ihdr.width=width; ihdr.height=height; ihdr.bit_depth=8; ihdr.color_type=SPNG_COLOR_TYPE_GRAYSCALE;
    int err=spng_set_option(ctx.get(),SPNG_ENCODE_TO_BUFFER,1);
    if(!err)err=spng_set_ihdr(ctx.get(),&ihdr);
    if(!err)err=spng_encode_image(ctx.get(),grey.data(),grey.size(),SPNG_FMT_PNG,SPNG_ENCODE_FINALIZE);
    if(err)fail(std::string("difference image encoding failed: ")+spng_strerror(err));
    std::size_t size{}; std::unique_ptr<void,decltype(&std::free)> png(spng_get_png_buffer(ctx.get(),&size,&err),std::free);
    if(!png||err)fail(std::string("difference image encoding failed: ")+spng_strerror(err));
    return {static_cast<const unsigned char*>(png.get()),static_cast<const unsigned char*>(png.get())+size};
}
// The comparison itself, on decoded pixels; the grey difference image (maximum absolute RGB difference per pixel)
// is returned through `difference` when requested.
ImageComparison compare_rgba(const Rgba8& a,const Rgba8& b,std::uint8_t tolerance,std::vector<unsigned char>* difference) {
    if(a.width!=b.width||a.height!=b.height)
        fail("reference size "+std::to_string(b.width)+"x"+std::to_string(b.height)+" differs from the capture "+std::to_string(a.width)+"x"+std::to_string(a.height));
    ImageComparison out; out.width=a.width; out.height=a.height;
    out.compared_pixels=std::uint64_t(a.width)*a.height;
    if(difference)difference->assign(static_cast<std::size_t>(out.compared_pixels),0);
    std::uint64_t total_abs{};
    for(std::uint64_t i=0;i<out.compared_pixels;++i) {
        int pixel_max=0;
        for(int c=0;c<3;++c){const int d=std::abs(int(a.pixels[i*4+c])-int(b.pixels[i*4+c])); pixel_max=(std::max)(pixel_max,d); total_abs+=std::uint64_t(d);}
        if(difference)(*difference)[static_cast<std::size_t>(i)]=static_cast<unsigned char>(pixel_max);
        out.max_abs_difference=static_cast<std::uint8_t>((std::max)(int(out.max_abs_difference),pixel_max));
        if(pixel_max>tolerance) {
            ++out.mismatching_pixels;
            const std::int64_t x=std::int64_t(i%a.width),y=std::int64_t(i/a.width);
            if(out.box_left<0||x<out.box_left)out.box_left=x; if(out.box_right<0||x>out.box_right)out.box_right=x;
            if(out.box_top<0||y<out.box_top)out.box_top=y; if(out.box_bottom<0||y>out.box_bottom)out.box_bottom=y;
        }
    }
    out.mismatch_fraction=out.compared_pixels?double(out.mismatching_pixels)/double(out.compared_pixels):0.0;
    out.mean_abs_difference=out.compared_pixels?double(total_abs)/(3.0*double(out.compared_pixels)):0.0;
    return out;
}
Json comparison_json(const ImageComparison& c,const std::filesystem::path& reference,const std::filesystem::path& difference,std::uint8_t tolerance) {
    return {{"method","per-pixel RGB difference of two 8-bit PNGs of equal size; alpha ignored; a pixel mismatches when any channel differs by more than the tolerance"},
            {"reference_path",utf8(std::filesystem::absolute(reference))},{"reference_sha256",c.second_sha256},{"tolerance",tolerance},
            {"width",c.width},{"height",c.height},{"compared_pixels",c.compared_pixels},{"mismatching_pixels",c.mismatching_pixels},
            {"mismatch_fraction",c.mismatch_fraction},{"max_abs_difference",c.max_abs_difference},{"mean_abs_difference",c.mean_abs_difference},
            {"mismatch_box",c.box_left<0?Json(nullptr):Json{{"left",c.box_left},{"top",c.box_top},{"right",c.box_right},{"bottom",c.box_bottom}}},
            {"difference_path",difference.empty()?Json(nullptr):Json(utf8(std::filesystem::absolute(difference)))},
            {"difference_sha256",c.difference_sha256.empty()?Json(nullptr):Json(c.difference_sha256)},
            {"difference_encoding",difference.empty()?Json(nullptr):Json("8-bit grey PNG: per pixel the maximum absolute RGB difference")}};
}
struct Api {
    HMODULE module{};
    const char* (__cdecl *version)(); const char* (__cdecl *backend)();
    void (__cdecl *engine_dir)(const char*); void (__cdecl *content_root)(const char*);
    int (__cdecl *init)(); void (__cdecl *shutdown)();
    int (__cdecl *create)(void*,int,int); void (__cdecl *destroy)();
    void (__cdecl *resize)(int,int); FrameStats (__cdecl *render)();
    int (__cdecl *load)(const char*); const char* (__cdecl *tree)();
    const char* (__cdecl *component)(std::uint32_t,const char*);
    void (__cdecl *editor)(int); void (__cdecl *mouse)(float,float);
    void (__cdecl *button)(int,int); void (__cdecl *key)(int,int); void (__cdecl *scroll)(float);
    int (__cdecl *capture)(std::uint8_t**,std::uint32_t*); void (__cdecl *free_buffer)(std::uint8_t*);
    void (__cdecl *log)(void (__cdecl *)(int,const char*,const char*));
    // Optional in the 0.7.0 C ABI (present in the qualified DLL): editor selection outline + gizmo.
    void (__cdecl *select)(std::uint32_t){}; std::uint32_t (__cdecl *selected)(){};
    template<class T> void bind(T& target,const char* name) {
        auto p=GetProcAddress(module,name); if(!p)fail(std::string("runtime lacks ABI export ")+name);
        target=reinterpret_cast<T>(p);
    }
    template<class T> void bind_optional(T& target,const char* name) {
        auto p=GetProcAddress(module,name); target=p?reinterpret_cast<T>(p):nullptr;
    }
    explicit Api(const std::filesystem::path& dll) {
        module=LoadLibraryExW(dll.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if(!module)fail("runtime DLL/dependency load failed, Win32="+std::to_string(GetLastError()));
        // Tracy joins DLL-owned threads at static destruction. Hot unloading under
        // the Windows loader lock deadlocks; retain this trusted runtime until exit.
        HMODULE pinned{};
        if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                             reinterpret_cast<LPCWSTR>(module),&pinned))
            fail("cannot retain runtime module for process lifetime");
        try {
            bind(version,"uz_runtime_version");bind(backend,"uz_runtime_backend");bind(engine_dir,"uz_set_engine_dir");
            bind(content_root,"uz_set_content_root");bind(init,"uz_runtime_init");bind(shutdown,"uz_runtime_shutdown");
            bind(create,"uz_create_viewport");bind(destroy,"uz_destroy_viewport");bind(resize,"uz_resize_viewport");
            bind(render,"uz_render_frame");bind(load,"uz_load_scene");bind(tree,"uz_get_scene_tree");
            bind(component,"uz_get_component_json");bind(editor,"uz_set_editor_mode");bind(mouse,"uz_on_mouse_move");
            bind(button,"uz_on_mouse_button");bind(key,"uz_on_key");bind(scroll,"uz_on_scroll");
            bind(capture,"uz_capture_screenshot");bind(free_buffer,"uz_free_buffer");bind(log,"uz_set_log_callback");
            bind_optional(select,"uz_select_entity");bind_optional(selected,"uz_get_selected_entity");
            const char* reported=version();
            if(!reported||std::string(reported)!="0.7.0")fail("runtime version is not the qualified 0.7.0 C ABI");
        } catch(...) {module=nullptr;throw;}
    }
    ~Api()=default;
    Api(const Api&)=delete; Api& operator=(const Api&)=delete;
};
std::mutex log_mutex;
std::vector<std::string> errors;
std::set<std::string> loaded_assets,loaded_textures;
std::ofstream diagnostic_log; // UZASSET_PREVIEW_LOG=<new file>: every runtime log line, for diagnosis only
void __cdecl engine_log(int level,const char* category,const char* message) {
    std::lock_guard lock(log_mutex);
    if(diagnostic_log.is_open())diagnostic_log<<level<<' '<<(category?category:"")<<": "<<(message?message:"")<<'\n';
    // Runtime 0.7 has no resident-mesh query. This event follows successful
    // async upload in SyncWorldToDrawList; the frame mesh counter only counts ECS entities.
    if(level==2&&category&&std::strcmp(category,"Renderer")==0&&message) {
        const std::string_view text(message);
        const auto end=text.rfind("' loaded: meshId="),count=text.rfind(", gpu.indexCount=");
        if(text.starts_with("Mesh '")&&end!=std::string_view::npos&&end>=6&&count!=std::string_view::npos&&count>end) {
            const auto number=text.substr(count+17);std::uint32_t indices{};
            const auto parsed=std::from_chars(number.data(),number.data()+number.size(),indices);
            if(parsed.ec==std::errc{}&&parsed.ptr==number.data()+number.size()&&indices>0)
                loaded_assets.emplace(text.substr(6,end-6));
        }
        // Textures: "SceneRenderer: async texture uploaded '<path>' (id=..." or "SceneRenderer: flushed texture '<path>' (id=..."
        // (scene_texture_assets.cpp) once the texture is resident with its SRV.
        for(const std::string_view prefix:{std::string_view("SceneRenderer: async texture uploaded '"),std::string_view("SceneRenderer: flushed texture '")}) {
            if(!text.starts_with(prefix))continue;
            const auto close=text.find("' (id=",prefix.size());
            if(close!=std::string_view::npos)loaded_textures.emplace(text.substr(prefix.size(),close-prefix.size()));
        }
    }
    if(level>=4&&errors.size()<128)errors.emplace_back(std::string(category?category:"")+": "+(message?message:""));
}
// The smallest render size: a smaller window keeps this viewport, clipped by the window, so the runtime never sees a
// degenerate swap chain.
constexpr int kMinViewportSide=64;
void preview_note(const std::string& line) {
    std::cerr<<line<<'\n'<<std::flush;
    std::lock_guard lock(log_mutex);
    if(diagnostic_log.is_open())diagnostic_log<<"0 Preview: "<<line<<'\n'<<std::flush;
}
struct Host {
    Api* api{}; bool ready{},closed{};
    HWND engine{};          // the runtime's own window, a child of this host window
    HWND parent{};          // embedded: the workbench pane this window is a child of
    UINT focus_message{};   // embedded: posted to the pane when Tab leaves the view (wParam 1 = Shift+Tab)
    int view_width{},view_height{};
};
// The render size for a window client size, and the resize that follows it: uz_resize_viewport first (it compares
// with the runtime window's previous size), then the runtime window itself.
void fit_viewport(Host& host,int width,int height) {
    if(width<=0||height<=0||!host.ready)return;
    const int vw=(std::max)(width,kMinViewportSide),vh=(std::max)(height,kMinViewportSide);
    if(vw==host.view_width&&vh==host.view_height)return;
    host.api->resize(vw,vh);
    if(host.engine)SetWindowPos(host.engine,nullptr,0,0,vw,vh,SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER);
    host.view_width=vw;host.view_height=vh;
    if(host.parent)preview_note("Preview embed: viewport "+std::to_string(vw)+"x"+std::to_string(vh)+" for pane client "+std::to_string(width)+"x"+std::to_string(height));
}
LRESULT CALLBACK window_proc(HWND window,UINT msg,WPARAM w,LPARAM l) {
    auto* host=reinterpret_cast<Host*>(GetWindowLongPtrW(window,GWLP_USERDATA));
    if(msg==WM_NCCREATE) {host=static_cast<Host*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(host));}
    if(host&&msg==WM_CLOSE){host->closed=true;ShowWindow(window,SW_HIDE);return 0;}
    // A click in the runtime's window (a child without WS_EX_NOPARENTNOTIFY) gives this window the keyboard focus.
    if(host&&msg==WM_PARENTNOTIFY&&(LOWORD(w)==WM_LBUTTONDOWN||LOWORD(w)==WM_RBUTTONDOWN||LOWORD(w)==WM_MBUTTONDOWN)){SetFocus(window);return 0;}
    // Embedded: Tab hands the keyboard focus back to the workbench (next control; previous with Shift).
    if(host&&host->parent&&msg==WM_KEYDOWN&&w==VK_TAB){PostMessageW(host->parent,host->focus_message,GetKeyState(VK_SHIFT)<0?1:0,0);return 0;}
    if(host&&host->parent&&(msg==WM_KEYUP||msg==WM_CHAR)&&w==VK_TAB)return 0;
    if(host&&host->ready) {
        auto& api=*host->api;
        if(msg==WM_SIZE&&w!=SIZE_MINIMIZED){fit_viewport(*host,LOWORD(l),HIWORD(l));return 0;}
        if(msg==WM_MOUSEMOVE)api.mouse(static_cast<float>(GET_X_LPARAM(l)),static_cast<float>(GET_Y_LPARAM(l)));
        if(msg==WM_MOUSEWHEEL)api.scroll(static_cast<float>(GET_WHEEL_DELTA_WPARAM(w))/WHEEL_DELTA);
        if(msg==WM_KEYDOWN||msg==WM_KEYUP)api.key(static_cast<int>(w),msg==WM_KEYDOWN);
        if(msg==WM_LBUTTONDOWN||msg==WM_LBUTTONUP)api.button(0,msg==WM_LBUTTONDOWN);
        if(msg==WM_RBUTTONDOWN||msg==WM_RBUTTONUP)api.button(1,msg==WM_RBUTTONDOWN);
        if(msg==WM_MBUTTONDOWN||msg==WM_MBUTTONUP)api.button(2,msg==WM_MBUTTONDOWN);
    }
    return DefWindowProcW(window,msg,w,l);
}
Json parse_bounded(const std::vector<unsigned char>& bytes,const char* what) {
    auto j=Json::parse(bytes.begin(),bytes.end(),[what](int depth,Json::parse_event_t,Json&) {
        if(depth>64)fail(std::string(what)+" JSON nesting exceeds 64");
        return true;
    },true);
    return j;
}
Json read_scene(const std::filesystem::path& path) {
    if(path.extension()!=L".uzscene")fail("only .uzscene is supported by this runtime adapter; GLB requires cooking");
    const auto bytes=read_file(path,16ull*1024*1024,"scene");
    auto j=parse_bounded(bytes,"scene");
    if(!j.is_object()||!j.contains("entities")||!j["entities"].is_array()||j["entities"].empty())fail("scene has no entities");
    // This first read-only preview deliberately excludes executable scripts/prefabs.
    std::vector<const Json*> pending{&j}; std::size_t count{};
    while(!pending.empty()) {
        const auto* v=pending.back();pending.pop_back();if(++count>100000)fail("scene structure too large");
        if(v->is_object())for(auto it=v->begin();it!=v->end();++it) {
            if(it.key()=="script"||it.key()=="prefab"||it.key()=="skeletal_mesh")fail("scripts, prefabs and skeletal scenes unsupported");
            pending.push_back(&it.value());
        } else if(v->is_array())for(const auto& item:*v)pending.push_back(&item);
    }
    return j;
}
// Resources the scene references (mesh assets and material textures), resolved against the content root (the scene
// directory): each must be a regular file inside it; "builtin:" assets are the runtime's own and have no file.
struct Resource { std::string asset,kind; std::filesystem::path path; std::uintmax_t bytes{}; std::string sha256; bool builtin{}; };
std::vector<Resource> scene_resources(const Json& scene,const std::filesystem::path& content_root) {
    std::vector<Resource> out; std::set<std::string> seen;
    const auto add=[&](const std::string& asset,const char* kind) {
        if(asset.empty()||!seen.insert(asset).second)return;
        Resource r; r.asset=asset; r.kind=kind;
        if(asset.starts_with("builtin:")) r.builtin=true;
        else {
            const std::u8string u8(asset.begin(),asset.end());
            const std::filesystem::path relative(u8);
            if(relative.is_absolute())fail(std::string("scene ")+kind+" path must be relative to the scene directory: "+asset);
            std::error_code ec; r.path=std::filesystem::weakly_canonical(content_root/relative,ec);
            const auto root=std::filesystem::weakly_canonical(content_root,ec);
            const auto rel=r.path.lexically_relative(root);
            if(ec||rel.empty()||*rel.begin()==L"..")fail(std::string("scene ")+kind+" escapes the scene directory: "+asset);
            if(!std::filesystem::is_regular_file(r.path,ec))fail(std::string("scene ")+kind+" is not a file beside the scene: "+asset);
            r.bytes=std::filesystem::file_size(r.path,ec); r.sha256=hash_file(r.path);
        }
        out.push_back(std::move(r));
    };
    std::vector<const Json*> pending; for(const auto& e:scene.at("entities"))pending.push_back(&e);
    while(!pending.empty()) {
        const auto* node=pending.back();pending.pop_back();
        if(node->contains("components")&&node->at("components").is_object()) {
            const auto& components=node->at("components");
            if(components.contains("mesh")&&components.at("mesh").is_object()&&components.at("mesh").contains("asset")&&components.at("mesh").at("asset").is_string())
                add(components.at("mesh").at("asset").get<std::string>(),"mesh");
            if(components.contains("material")&&components.at("material").is_object())
                for(const char* key:{"albedo","normal","roughness","metallic","ao","emissive","orm"})
                    if(components.at("material").contains(key)&&components.at("material").at(key).is_string())
                        add(components.at("material").at(key).get<std::string>(),"texture");
        }
        if(node->contains("children")&&node->at("children").is_array())for(const auto& c:node->at("children"))pending.push_back(&c);
    }
    return out;
}
Json resources_json(const std::vector<Resource>& resources) {
    Json out=Json::array();
    for(const auto& r:resources)
        out.push_back(r.builtin?Json{{"asset",r.asset},{"kind","builtin"}}:Json{{"asset",r.asset},{"kind",r.kind},{"path",utf8(r.path)},{"bytes",r.bytes},{"sha256",r.sha256}});
    return out;
}
// A comparison key for paths on this case-insensitive filesystem: the canonical form (existing prefix resolved, the
// missing leaf kept) in lower case. Two destinations with equal keys are the same file.
std::wstring path_key(const std::filesystem::path& p) {
    std::error_code ec; auto canonical=std::filesystem::weakly_canonical(std::filesystem::absolute(p),ec);
    if(ec)canonical=std::filesystem::absolute(p).lexically_normal();
    std::wstring key=canonical.native();
    for(auto& c:key)c=static_cast<wchar_t>(towlower(c));
    return key;
}
// The cook manifest beside the scene, when there is one: every output it lists must hash to the file beside the
// scene, the scene file itself must be one of them (by canonical path, not by name) and every resource the scene
// references must be listed with the same hash. Only then is the manifest's provenance (source artifact hashes,
// camera, selection) the capture's.
Json cook_manifest_json(const std::filesystem::path& scene_path,const std::string& scene_hash,const std::vector<Resource>& resources) {
    const auto manifest_path=scene_path.parent_path()/L"manifest.json";
    std::error_code ec;
    if(!std::filesystem::is_regular_file(manifest_path,ec))return nullptr;
    const auto bytes=read_file(manifest_path,kMaxManifestBytes,"cook manifest");
    const auto manifest=parse_bounded(bytes,"cook manifest");
    if(!manifest.is_object()||manifest.value("schema","")!="uzasset.preview-cook-manifest@1")fail("manifest.json beside the scene is not uzasset.preview-cook-manifest@1");
    if(!manifest.contains("outputs")||!manifest.at("outputs").is_array()||manifest.at("outputs").empty())fail("cook manifest lists no outputs");
    std::map<std::wstring,std::string> listed; // path key -> sha256
    for(const auto& output:manifest.at("outputs")) {
        if(!output.is_object()||!output.contains("file")||!output.at("file").is_string()||!output.contains("sha256")||!output.at("sha256").is_string())
            fail("cook manifest output entry is malformed");
        const auto file=output.at("file").get<std::string>(); const auto expected=output.at("sha256").get<std::string>();
        const std::u8string u8(file.begin(),file.end()); const std::filesystem::path relative(u8);
        if(relative.is_absolute()||relative.empty())fail("cook manifest output path must be relative: "+file);
        const auto path=scene_path.parent_path()/relative;
        const auto rel=std::filesystem::weakly_canonical(path,ec).lexically_relative(std::filesystem::weakly_canonical(scene_path.parent_path(),ec));
        if(ec||rel.empty()||*rel.begin()==L"..")fail("cook manifest output escapes the scene directory: "+file);
        if(!std::filesystem::is_regular_file(path,ec))fail("cook manifest lists a file that is not beside the scene: "+file);
        const auto key=path_key(path);
        const auto actual=key==path_key(scene_path)?scene_hash:hash_file(path);
        if(actual!=expected)fail("cook manifest does not match the cooked file "+file);
        if(!listed.emplace(key,expected).second)fail("cook manifest lists "+file+" twice");
    }
    if(!listed.contains(path_key(scene_path)))fail("cook manifest does not list the scene file");
    for(const auto& r:resources) {
        if(r.builtin)continue;
        const auto it=listed.find(path_key(r.path));
        if(it==listed.end())fail("scene references a resource the cook manifest does not list: "+r.asset);
        if(it->second!=r.sha256)fail("cook manifest hash differs from the referenced resource: "+r.asset);
    }
    return {{"path",utf8(manifest_path)},{"sha256",hash_bytes(bytes.data(),bytes.size())},{"schema",manifest.value("schema","")},
            {"source_files",manifest.contains("source")&&manifest.at("source").is_object()?manifest.at("source").value("files",Json::array()):Json::array()},
            {"selection",manifest.value("selection",Json(nullptr))},
            {"camera",manifest.contains("scene")&&manifest.at("scene").is_object()?manifest.at("scene").value("camera",Json(nullptr)):Json(nullptr)},
            {"channel",manifest.contains("material_view")&&manifest.at("material_view").is_object()?manifest.at("material_view").value("channel",Json("none")):Json("none")},
            // Per-artifact notices of source material features the view does not render, and its assumptions.
            {"notices",manifest.contains("material_view")&&manifest.at("material_view").is_object()?manifest.at("material_view").value("notices",Json::array()):Json::array()},
            {"notices_omitted",manifest.contains("material_view")&&manifest.at("material_view").is_object()?manifest.at("material_view").value("notices_omitted",Json(0)):Json(0)},
            {"rendering_assumptions",manifest.contains("material_view")&&manifest.at("material_view").is_object()?manifest.at("material_view").value("rendering_assumptions",Json(nullptr)):Json(nullptr)},
            {"coordinate_mapping",manifest.contains("coordinate_basis")&&manifest.at("coordinate_basis").is_object()?manifest.at("coordinate_basis").value("position_mapping",Json(nullptr)):Json(nullptr)},
            {"listed_outputs",listed.size()},
            {"verified","every listed output hashes to the file beside the scene (canonical paths); the scene file and every mesh and texture the scene references are listed with their hashes"}};
}
// The one active camera of the scene: cameras at any nesting depth count, `active` defaults to true as in the
// loader, and anything but exactly one active camera is refused (the runtime renders only an active one, so the
// receipt must not describe another).
Json camera_json(const Json& scene) {
    std::size_t declared{}; std::vector<Json> active;
    std::vector<const Json*> pending; for(const auto& e:scene.at("entities"))pending.push_back(&e);
    while(!pending.empty()) {
        const auto* e=pending.back();pending.pop_back();
        if(e->contains("children")&&e->at("children").is_array())for(const auto& c:e->at("children"))pending.push_back(&c);
        if(!e->contains("components")||!e->at("components").is_object())continue;
        const auto& c=e->at("components");
        if(!c.contains("camera")||!c.at("camera").is_object())continue;
        ++declared;
        const auto& cam=c.at("camera");
        if(!cam.value("active",true))continue;
        const Json near_plane=cam.contains("near_clip")?cam.at("near_clip"):cam.value("near",Json(0.1));
        const Json far_plane=cam.contains("far_clip")?cam.at("far_clip"):cam.value("far",Json(1000.0));
        active.push_back({{"entity",e->value("name","")},{"position",c.contains("transform")&&c.at("transform").is_object()?c.at("transform").value("position",Json(nullptr)):Json(nullptr)},
                          {"look_at",cam.value("look_at",Json(nullptr))},{"fov",cam.value("fov",Json(60.0))},{"near",near_plane},
                          {"far",far_plane},{"active",true},{"declared_cameras",declared}});
    }
    if(active.size()!=1)fail("scene must declare exactly one active camera (found "+std::to_string(active.size())+" active of "+std::to_string(declared)+")");
    active.front()["declared_cameras"]=declared;
    return active.front();
}
// The camera the runtime reports after the load (uz_get_component_json "camera"/"transform" per entity of the
// scene tree): exactly one active camera, whose fields equal the declared one within float32 rounding.
Json runtime_camera_json(Api& api,const Json& tree,const Json& declared) {
    std::vector<const Json*> nodes; for(const auto& node:tree["entities"])nodes.push_back(&node);
    std::size_t cameras{}; std::vector<Json> active;
    while(!nodes.empty()) {
        const auto* node=nodes.back();nodes.pop_back();
        if(node->contains("children"))for(const auto& child:(*node)["children"])nodes.push_back(&child);
        if(!node->contains("id"))continue;
        const auto id=(*node)["id"].get<std::uint32_t>();
        // uz_get_component_json returns "null" for a component the entity lacks (runtime.cpp builds an empty json).
        const auto camera=Json::parse(api.component(id,"camera"));
        if(!camera.is_object()||!camera.contains("fov"))continue;
        ++cameras;
        if(!camera.value("active",false))continue;
        // A camera entity carries its position in the CameraComponent, which the 0.7 C ABI does not expose; the
        // "transform" component exists only for entities with a SceneComponent.
        const auto transform=Json::parse(api.component(id,"transform"));
        active.push_back({{"entity_id",id},{"entity",node->value("name","")},
                          {"position",transform.is_object()?transform.value("position",Json(nullptr)):Json(nullptr)},
                          {"fov",camera.at("fov")},{"near",camera.value("near",Json(nullptr))},{"far",camera.value("far",Json(nullptr))},{"active",true},{"runtime_cameras",cameras},
                          {"method","uz_get_component_json(id, \"camera\") per entity of uz_get_scene_tree; position only when the entity exposes a transform component"}});
    }
    if(active.size()!=1)fail("runtime reports "+std::to_string(active.size())+" active cameras of "+std::to_string(cameras)+"; expected exactly one");
    auto& camera=active.front(); camera["runtime_cameras"]=cameras;
    const auto close=[](double a,double b){return std::abs(a-b)<=1e-4*(std::max)({1.0,std::abs(a),std::abs(b)});};
    for(const char* key:{"fov","near","far"})
        if(!declared.at(key).is_number()||!camera.at(key).is_number()||!close(declared.at(key).get<double>(),camera.at(key).get<double>()))
            fail(std::string("runtime camera ")+key+" differs from the declared active camera");
    if(declared.at("position").is_array()&&declared.at("position").size()==3&&camera.at("position").is_array()&&camera.at("position").size()==3)
        for(int a=0;a<3;++a)
            if(!close(declared.at("position")[a].get<double>(),camera.at("position")[a].get<double>()))fail("runtime camera position differs from the declared active camera");
    if(declared.value("entity","")!=camera.value("entity",""))fail("runtime active camera entity differs from the declared one");
    return camera;
}
// The embedding parent of the workbench's docked 3D pane, checked before the runtime loads: a live
// UzAsset3DPreviewPane child of a UzAsset3DWorkbench window, both owned by this process's parent process, which runs
// this same executable and started before this process (a recycled process id is refused), and per-monitor-v2 DPI
// aware like this process.
HWND validate_embedding_parent(std::uintptr_t value) {
    const HWND parent=reinterpret_cast<HWND>(value);
    if(!value||!IsWindow(parent))fail("embedding parent is not a live window");
    wchar_t name[64]{};
    if(!GetClassNameW(parent,name,64)||std::wstring_view(name)!=L"UzAsset3DPreviewPane")fail("embedding parent is not a workbench 3D pane");
    if(!(GetWindowLongPtrW(parent,GWL_STYLE)&WS_CHILD))fail("embedding parent is not a child window");
    const HWND root=GetAncestor(parent,GA_ROOT);
    if(!root||!GetClassNameW(root,name,64)||std::wstring_view(name)!=L"UzAsset3DWorkbench")fail("embedding parent does not belong to a workbench window");
    DWORD owner{},root_owner{};
    if(!GetWindowThreadProcessId(parent,&owner)||!GetWindowThreadProcessId(root,&root_owner)||!owner||owner!=root_owner)fail("embedding parent window has no single owning process");
    DWORD started_by{};
    {
        const HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
        if(snapshot==INVALID_HANDLE_VALUE)fail("cannot read this process's parent process");
        PROCESSENTRY32W entry{sizeof(entry)};
        for(BOOL more=Process32FirstW(snapshot,&entry);more;more=Process32NextW(snapshot,&entry))
            if(entry.th32ProcessID==GetCurrentProcessId()){started_by=entry.th32ParentProcessID;break;}
        CloseHandle(snapshot);
    }
    if(!started_by||owner!=started_by)fail("embedding parent window is not owned by the process that started this preview");
    const HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,owner);
    if(!process)fail("cannot inspect the embedding parent process");
    struct Close{HANDLE h;~Close(){CloseHandle(h);}} close{process};
    FILETIME parent_created{},self_created{},unused1{},unused2{},unused3{};
    if(!GetProcessTimes(process,&parent_created,&unused1,&unused2,&unused3)||!GetProcessTimes(GetCurrentProcess(),&self_created,&unused1,&unused2,&unused3))
        fail("cannot read the process start times");
    if(CompareFileTime(&parent_created,&self_created)>0)fail("embedding parent process started after this preview (recycled process id)");
    std::wstring image(32768,L'\0'),own(32768,L'\0');
    DWORD image_size=static_cast<DWORD>(image.size());
    if(!QueryFullProcessImageNameW(process,0,image.data(),&image_size))fail("cannot read the embedding parent executable");
    image.resize(image_size);
    const DWORD own_size=GetModuleFileNameW(nullptr,own.data(),static_cast<DWORD>(own.size()));
    if(!own_size||own_size>=own.size())fail("cannot read this executable's path");
    own.resize(own_size);
    if(path_key(image)!=path_key(own))fail("embedding parent process is not this UzAsset3D executable");
    if(!AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(parent),DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        fail("embedding parent window is not per-monitor-v2 DPI aware");
    return parent;
}
int execute(const std::filesystem::path& dll_input,const std::filesystem::path& asset_input,
            const std::filesystem::path& output,const CaptureOptions& options,std::uintptr_t embed_parent=0) {
    const bool hidden=!output.empty();
    if(hidden&&embed_parent)fail("an embedded preview cannot capture");
    // Every window of this process is per-monitor-v2 DPI aware, like the runtime's own window (PlatformWindow::Create)
    // and the workbench pane; set before the first window. Fails harmlessly when already set.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HWND parent=embed_parent?validate_embedding_parent(embed_parent):nullptr;
    const unsigned frames=options.frames;
    if(hidden&&(frames<1||frames>600))fail("capture frame count must be 1..600");
    if(!dll_input.is_absolute())fail("renderer path must be absolute and explicitly trusted");
    const auto dll=std::filesystem::canonical(dll_input),asset=std::filesystem::canonical(asset_input);
    const auto scene=read_scene(asset); const auto source_hash=hash_file(asset);
    const auto resources=scene_resources(scene,asset.parent_path());
    const Json cook_manifest=cook_manifest_json(asset,source_hash,resources);
    const Json declared_camera=camera_json(scene);
    const auto dir=dll.parent_path();
    if(!std::filesystem::is_directory(dir/L"shaders/runtime"))fail("renderer package missing shaders/runtime beside DLL");
    auto sidecar=output; sidecar+=L".json";
    if(hidden) {
        // Every destination is checked before any rendering: nothing is published partially.
        if(std::filesystem::exists(output)||std::filesystem::exists(sidecar))fail("capture output already exists");
        std::error_code ec;
        if(!std::filesystem::is_directory(std::filesystem::absolute(output).parent_path(),ec))fail("capture output directory does not exist");
        std::vector<std::pair<std::wstring,const char*>> destinations{{path_key(output),"capture"},{path_key(sidecar),"receipt"}};
        if(!options.difference.empty())destinations.emplace_back(path_key(options.difference),"difference");
        if(!options.reference.empty())destinations.emplace_back(path_key(options.reference),"reference");
        for(std::size_t i=0;i<destinations.size();++i)
            for(std::size_t j=i+1;j<destinations.size();++j)
                if(destinations[i].first==destinations[j].first)fail(std::string("the ")+destinations[i].second+" and "+destinations[j].second+" paths name the same file");
        if(path_key(output)==path_key(asset)||path_key(sidecar)==path_key(asset))fail("capture destinations must not be the scene file");
    }
    std::optional<std::vector<unsigned char>> reference_png; std::string reference_hash;
    if(hidden&&!options.reference.empty()) {
        reference_png=read_file(options.reference,kMaxPngBytes,"reference image");
        reference_hash=hash_bytes(reference_png->data(),reference_png->size());
        decode_rgba8(*reference_png,"reference image"); // refused before any rendering
        if(!options.difference.empty()) {
            if(std::filesystem::exists(options.difference))fail("difference output already exists");
            std::error_code ec;
            if(!std::filesystem::is_directory(std::filesystem::absolute(options.difference).parent_path(),ec))fail("difference output directory does not exist");
        }
    } else if(!options.difference.empty()) fail("--difference requires --reference and --capture");
    Api api(dll); Host host{&api}; HWND window{};
    bool initialized{},viewport{};
    struct Cleanup {
        Api& api;Host& host;HWND& window;bool& init;bool& viewport;
        void finish(){
            host.ready=false;
            if(viewport){std::cerr<<"Preview lifecycle: destroy begin\n"<<std::flush;api.destroy();viewport=false;std::cerr<<"Preview lifecycle: destroy complete\n"<<std::flush;}
            if(init){
                std::cerr<<"Preview lifecycle: shutdown begin\n"<<std::flush;api.shutdown();init=false;std::cerr<<"Preview lifecycle: shutdown complete\n"<<std::flush;
                std::cerr<<"Preview lifecycle: detach log begin\n"<<std::flush;api.log(nullptr);std::cerr<<"Preview lifecycle: detach log complete\n"<<std::flush;
            }
            if(window){DestroyWindow(window);window=nullptr;}
        }
        ~Cleanup(){finish();}
    } cleanup{api,host,window,initialized,viewport};
    {
        std::lock_guard lock(log_mutex);errors.clear();loaded_assets.clear();loaded_textures.clear();
        wchar_t log_path[1024]{};
        const DWORD length=GetEnvironmentVariableW(L"UZASSET_PREVIEW_LOG",log_path,1024);
        if(length&&length<1024){diagnostic_log.open(std::filesystem::path(log_path),std::ios::app);}
    }
    api.engine_dir(utf8(dir).c_str());api.content_root(utf8(asset.parent_path()).c_str());
    if(!api.init())fail("runtime initialization failed");initialized=true;api.log(engine_log);
    int view_width=kViewportWidth,view_height=kViewportHeight;
    if(!hidden) {
        WNDCLASSW cls{};cls.lpfnWndProc=window_proc;cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"UzAsset3DPreviewHost";cls.hCursor=LoadCursorW(nullptr,MAKEINTRESOURCEW(32512));
        if(!RegisterClassW(&cls)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)fail("window class registration failed");
        if(parent) {
            // Embedded: a child of the workbench pane filling its client area; no parent notifications cross over.
            RECT pane{};GetClientRect(parent,&pane);
            window=CreateWindowExW(WS_EX_NOPARENTNOTIFY,cls.lpszClassName,L"3D viewport (UzEngine runtime)",WS_CHILD|WS_VISIBLE|WS_CLIPCHILDREN,
                                   0,0,pane.right,pane.bottom,parent,nullptr,cls.hInstance,&host);
            if(window&&GetParent(window)!=parent)fail("the preview window did not join the workbench pane");
            view_width=(std::max)(static_cast<int>(pane.right),kMinViewportSide);view_height=(std::max)(static_cast<int>(pane.bottom),kMinViewportSide);
        } else {
            window=CreateWindowExW(0,cls.lpszClassName,L"UzAsset3D - UzEngine Preview",WS_OVERLAPPEDWINDOW,CW_USEDEFAULT,CW_USEDEFAULT,kViewportWidth,kViewportHeight,nullptr,nullptr,cls.hInstance,&host);
        }
        if(!window)fail("native parent HWND creation failed");
    }
    if(!api.create(window,view_width,view_height))fail("DX12 viewport creation failed");viewport=true;
    // Editor mode applies to an existing viewport only (uz_set_editor_mode returns without one).
    api.editor(hidden?0:1);
    if(window) {
        // The runtime reparents its own window under this one; resizes move it (fit_viewport).
        host.engine=GetWindow(window,GW_CHILD);
        if(!host.engine||GetWindowThreadProcessId(host.engine,nullptr)!=GetCurrentThreadId())fail("runtime window not found under the preview window");
    }
    host.view_width=view_width;host.view_height=view_height;host.parent=parent;
    host.focus_message=parent?RegisterWindowMessageW(L"UzAsset3D.PreviewEmbed.Focus"):0;
    host.ready=true;
    if(!api.load(utf8(asset).c_str()))fail("scene load failed");
    const auto tree=Json::parse(api.tree());
    if(!tree.contains("entities")||tree["entities"].empty())fail("runtime loaded zero entities");
    std::size_t mesh_entities{};std::vector<const Json*> nodes;std::set<std::string> expected_assets;
    std::optional<std::uint32_t> selection_entity;
    for(const auto& node:tree["entities"])nodes.push_back(&node);
    while(!nodes.empty()) {
        const auto* node=nodes.back();nodes.pop_back();
        if(node->contains("id")) {
            const auto id=(*node)["id"].get<std::uint32_t>();
            auto comp=Json::parse(api.component(id,"mesh"));
            if(comp.contains("asset")&&!comp["asset"].get<std::string>().empty()){++mesh_entities;expected_assets.insert(comp["asset"].get<std::string>());}
            if(node->value("name","")=="PreviewSelection")selection_entity=id;
        }
        if(node->contains("children"))for(const auto& child:(*node)["children"])nodes.push_back(&child);
    }
    if(!mesh_entities)fail("runtime scene has no mesh components");
    const Json runtime_camera=runtime_camera_json(api,tree,declared_camera);
    // Windowed only: the editor outline/gizmo of the linked selection entity (uz_select_entity, 0.7.0 C ABI). The
    // hidden capture runs without editor overlays, where the entity's emissive material is the highlight.
    bool outline_selected=false;
    if(!hidden&&selection_entity&&api.select){api.select(*selection_entity);outline_selected=api.selected&&api.selected()==*selection_entity;}
    if(!hidden&&!parent)ShowWindow(window,SW_SHOW);
    if(parent) {
        // The pane's owner learns this window (and so where to send focus and close) only once the scene is loaded.
        DWORD owner{};GetWindowThreadProcessId(parent,&owner);
        char handle[32];std::snprintf(handle,sizeof(handle),"0x%llX",static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(parent)));
        preview_note(std::string("Preview embed: joined pane ")+handle+" of process "+std::to_string(owner)+"; window DPI "+std::to_string(GetDpiForWindow(window))+
                     ", per-monitor-v2 "+(AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(window),DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)?"yes":"no")+
                     "; viewport "+std::to_string(host.view_width)+"x"+std::to_string(host.view_height));
        if(!PostMessageW(parent,RegisterWindowMessageW(L"UzAsset3D.PreviewEmbed.Ready"),reinterpret_cast<WPARAM>(window),static_cast<LPARAM>(GetCurrentProcessId())))
            fail("cannot notify the workbench pane");
    }
    // Texture readiness: runtime 0.7 lazy-loads every map of a material whose inline albedo path is set
    // (scene_sync.cpp: !materialLoaded && !effAlbedoPath.empty()), asynchronously; maps of a material without an
    // albedo path are never requested. The capture waits (after the requested frames, within the deadline) until each
    // requested map is reported uploaded; materials read from .uzmaterial/.uzmat files are not evaluated here.
    std::set<std::string> expected_textures,unrequested_textures,unevaluated_materials;
    {
        std::vector<const Json*> pending; for(const auto& e:scene.at("entities"))pending.push_back(&e);
        while(!pending.empty()) {
            const auto* e=pending.back();pending.pop_back();
            if(e->contains("children")&&e->at("children").is_array())for(const auto& c:e->at("children"))pending.push_back(&c);
            if(!e->contains("components")||!e->at("components").is_object()||!e->at("components").contains("material"))continue;
            const auto& material=e->at("components").at("material");
            if(!material.is_object())continue;
            if(material.contains("asset")||material.contains("material_graph")){unevaluated_materials.insert(e->value("name",""));continue;}
            const bool requested=material.contains("albedo")&&material.at("albedo").is_string()&&!material.at("albedo").get<std::string>().empty();
            for(const char* key:{"albedo","normal","roughness","metallic","ao","emissive","orm"})
                if(material.contains(key)&&material.at(key).is_string()&&!material.at(key).get<std::string>().empty())
                    (requested?expected_textures:unrequested_textures).insert(material.at(key).get<std::string>());
        }
    }
    // The uploaded-texture log names the texture by its key path; a resolved file path ending in it also counts.
    const auto texture_confirmed=[](const std::string& asset) {
        if(loaded_textures.contains(asset))return true;
        std::string wanted="/"+asset;
        for(auto& c:wanted)c=static_cast<char>(c=='\\'?'/':std::tolower(static_cast<unsigned char>(c)));
        for(auto path:loaded_textures) {
            for(auto& c:path)c=static_cast<char>(c=='\\'?'/':std::tolower(static_cast<unsigned char>(c)));
            if(path.size()>=wanted.size()&&path.compare(path.size()-wanted.size(),wanted.size(),wanted)==0)return true;
        }
        return false;
    };
    const auto textures_ready=[&] {
        std::lock_guard lock(log_mutex);
        for(const auto& t:expected_textures)if(!texture_confirmed(t))return false;
        return true;
    };
    FrameStats stats{};unsigned rendered{},frames_until_textures{};const auto start=std::chrono::steady_clock::now();
    while(!host.closed) {
        MSG msg;while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){if(msg.message==WM_QUIT)host.closed=true;TranslateMessage(&msg);DispatchMessageW(&msg);}
        if(host.closed)break;
        if(parent) {
            // Embedded: the pane gone (its workbench closed or died) ends the preview like a close; otherwise the
            // window follows the pane's client size (WM_SIZE -> fit_viewport -> uz_resize_viewport).
            if(!IsWindow(parent)){preview_note("Preview embed: the workbench pane is gone; closing");break;}
            RECT pane{},own{};GetClientRect(parent,&pane);GetClientRect(window,&own);
            if(pane.right!=own.right||pane.bottom!=own.bottom)
                SetWindowPos(window,nullptr,0,0,pane.right,pane.bottom,SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER);
        }
        stats=api.render();if(stats.device_removed)fail("DX12 device removed");++rendered;
        if(hidden&&!frames_until_textures&&textures_ready())frames_until_textures=rendered;
        // The requested frames, then a further 8 frames after the last map arrived so it is drawn, not just resident.
        if(hidden&&rendered>=frames&&frames_until_textures&&rendered>=frames_until_textures+8)break;
        if(hidden&&std::chrono::steady_clock::now()-start>std::chrono::seconds(60)) {
            std::lock_guard lock(log_mutex);
            for(const auto& t:expected_textures)if(!texture_confirmed(t))fail("runtime has not confirmed resident texture: "+t);
            fail("capture render deadline exceeded");
        }
        Sleep(8);
    }
    if(hidden) {
        if(!stats.frame_index||stats.triangles!=mesh_entities)fail("runtime did not register every scene mesh entity in a rendered frame");
        {
            std::lock_guard lock(log_mutex);
            for(const auto& asset_path:expected_assets)
                if(!loaded_assets.contains(asset_path))fail("runtime has not confirmed resident mesh: "+asset_path);
        }
        std::uint8_t* png{};std::uint32_t size{};
        if(!api.capture(&png,&size)||!png)fail("runtime PNG capture failed");
        struct BufferGuard{Api& a;std::uint8_t* p;~BufferGuard(){if(p)a.free_buffer(p);}} buffer{api,png};
        const unsigned char signature[]={137,80,78,71,13,10,26,10};
        if(size<24||std::memcmp(png,signature,8)!=0)fail("runtime returned invalid PNG");
        if(hash_file(asset)!=source_hash)fail("source changed during preview");
        for(const auto& r:resources)if(!r.builtin&&hash_file(r.path)!=r.sha256)fail("scene resource changed during preview: "+r.asset);
        const std::vector<unsigned char> png_bytes(png,png+size);
        Json comparison=nullptr; std::optional<StagedFile> difference_file;
        if(reference_png) {
            const auto captured=decode_rgba8(png_bytes,"capture"),reference=decode_rgba8(*reference_png,"reference image");
            std::vector<unsigned char> grey;
            auto result=compare_rgba(captured,reference,options.tolerance,options.difference.empty()?nullptr:&grey);
            result.first_sha256=hash_bytes(png_bytes.data(),png_bytes.size()); result.second_sha256=reference_hash;
            if(!options.difference.empty()) {
                const auto encoded=encode_grey8(grey,result.width,result.height);
                result.difference_sha256=hash_bytes(encoded.data(),encoded.size());
                difference_file.emplace(options.difference,encoded.data(),encoded.size());
            }
            comparison=comparison_json(result,options.reference,options.difference,options.tolerance);
        }
        StagedFile image(output,png,size);
        Json evidence={{"schema","uzasset-preview-capture-v1"},{"renderer_path",utf8(dll)},{"renderer_sha256",hash_file(dll)},{"renderer_version",api.version()},
            {"backend",api.backend()},{"source_path",utf8(asset)},{"source_sha256",source_hash},{"png_sha256",hash_bytes(png_bytes.data(),png_bytes.size())},
            {"viewport",{{"width",kViewportWidth},{"height",kViewportHeight}}},{"editor_overlays",false},
            {"mesh_components",mesh_entities},{"rendered_frames",rendered},{"frame_index",stats.frame_index},
            {"runtime_entity_counter",stats.draw_calls},{"runtime_synced_mesh_counter",stats.triangles},{"scene",scene},
            {"resources",resources_json(resources)},{"cook_manifest",cook_manifest},{"camera",declared_camera},{"runtime_camera",runtime_camera},
            {"selection",{{"entity","PreviewSelection"},{"entity_id",selection_entity?Json(*selection_entity):Json(nullptr)},
                          {"source_faces",cook_manifest.is_object()&&cook_manifest.at("selection").is_object()?cook_manifest.at("selection").value("source_faces",Json::array()):Json::array()},
                          {"highlight","emissive material of the selection entity (no editor outline in the hidden capture)"}}},
            {"comparison",comparison},
            // Runtime facts behind every capture (UzEngine 0.7 sources); the cook manifest adds the view's own assumptions.
            {"rendering_assumptions",{{"texture_colour_spaces","albedo and emissive slots are uploaded as sRGB (decoded to linear when sampled); normal, roughness, metallic, ao and orm slots as linear (MaterialInterface::DefaultSlotIsSRGB)"},
                                      {"texture_sampling","material textures use the runtime's static sampler s0: 16x anisotropic, repeat wrapping (dx12_pso_creation.cpp)"},
                                      {"faces","opaque materials cull back faces (pipeline_geometry.cpp); inline scene materials carry no two-sided flag"},
                                      {"lighting","the lights the scene declares; any environment lighting, exposure and tonemapping are the runtime's defaults, not set by the preview"},
                                      {"output","uz_capture_screenshot reads back the 8-bit RGBA swapchain image after the runtime's post-processing (tonemap_ps.hlsl); display-referred, not linear"},
                                      {"cook",cook_manifest.is_object()?cook_manifest.value("rendering_assumptions",Json(nullptr)):Json(nullptr)},
                                      {"material_notices",cook_manifest.is_object()?cook_manifest.value("notices",Json::array()).size():0}}},
            {"mesh_readiness",{{"method","UzEngine 0.7 Renderer mesh-loaded log events; not GPU draw counts"},{"expected_assets",expected_assets},{"confirmed_assets",expected_assets},
                               {"texture_method","UzEngine 0.7 Renderer texture-uploaded log events (SceneRenderer: async texture uploaded / flushed texture); every map of a material with an albedo path is waited for"},
                               {"expected_textures",expected_textures},{"confirmed_textures",expected_textures},
                               {"textures_ready_at_frame",expected_textures.empty()?Json(nullptr):Json(frames_until_textures)},
                               {"unrequested_textures",unrequested_textures},{"unevaluated_materials",unevaluated_materials},
                               {"uploaded_texture_events",[&]{std::lock_guard lock(log_mutex);return loaded_textures;}()}}},
            {"limits",{"External UzEngine package required; not standalone renderer delivery.","Runtime module retained until process exit; hot unload/reload unsupported.","Runtime counters are entity/mesh counts, not actual draw/triangle counts.","PNG pixel/content validation is separate; capture alone is not visual acceptance.","Scene JSON and every referenced mesh resource are hashed before loading and rehashed after rendering; shaders and runtime content are not hashed.",cook_manifest.is_null()?"No cook manifest beside the scene: the source artifact hashes are not recorded.":"Source artifact hashes come from the verified cook manifest beside the scene."}}};
        api.free_buffer(buffer.p);buffer.p=nullptr;
        cleanup.finish();
        evidence["runtime_shutdown"]="complete";
        evidence["runtime_module_lifetime"]="process";
        bool runtime_failed{};
        {std::lock_guard lock(log_mutex);evidence["runtime_errors"]=errors;runtime_failed=!errors.empty();}
        evidence["state"]=runtime_failed?"captured_with_runtime_errors":"captured_visual_validation_pending";
        const auto serialized=evidence.dump(2);
        StagedFile receipt(sidecar,serialized.data(),serialized.size());
        // Receipt publishes last: a lone PNG after interruption is not a completed capture.
        image.publish();if(difference_file)difference_file->publish();receipt.publish();
        std::cout<<evidence.dump()<<'\n';
        if(runtime_failed)return 1;
    } else if(outline_selected) {
        std::cerr<<"Preview selection: entity "<<*selection_entity<<" outlined\n"<<std::flush;
    }
    return 0;
}
}
int run_preview(const std::filesystem::path& dll,const std::filesystem::path& asset){return execute(dll,asset,{},{});}
int run_embedded_preview(const std::filesystem::path& dll,const std::filesystem::path& asset,std::uintptr_t parent_window){
    if(!parent_window)fail("embedding parent is not a live window");
    return execute(dll,asset,{},{},parent_window);
}
int capture_preview(const std::filesystem::path& dll,const std::filesystem::path& asset,const std::filesystem::path& output,unsigned frames){CaptureOptions o;o.frames=frames;return execute(dll,asset,output,o);}
int capture_preview(const std::filesystem::path& dll,const std::filesystem::path& asset,const std::filesystem::path& output,const CaptureOptions& options){return execute(dll,asset,output,options);}
ImageComparison compare_png_files(const std::filesystem::path& first,const std::filesystem::path& second,const std::filesystem::path& difference,std::uint8_t tolerance) {
    if(!difference.empty()) {
        if(std::filesystem::exists(difference))fail("difference output already exists");
        if(path_key(difference)==path_key(first)||path_key(difference)==path_key(second))fail("the difference path names a compared image");
        std::error_code ec;
        if(!std::filesystem::is_directory(std::filesystem::absolute(difference).parent_path(),ec))fail("difference output directory does not exist");
    }
    const auto a=read_file(first,kMaxPngBytes,"first image"),b=read_file(second,kMaxPngBytes,"second image");
    const auto pa=decode_rgba8(a,"first image"),pb=decode_rgba8(b,"second image");
    std::vector<unsigned char> grey;
    auto result=compare_rgba(pa,pb,tolerance,difference.empty()?nullptr:&grey);
    result.first_sha256=hash_bytes(a.data(),a.size()); result.second_sha256=hash_bytes(b.data(),b.size());
    if(!difference.empty()) {
        const auto encoded=encode_grey8(grey,result.width,result.height);
        result.difference_sha256=hash_bytes(encoded.data(),encoded.size());
        StagedFile file(difference,encoded.data(),encoded.size()); file.publish();
    }
    return result;
}
}
