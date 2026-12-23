// The interface: the layout of the former web viewer - creatures on the left, the model in the middle, its data on the right.
#include "app.hpp"

#include <imgui_impl_dx11.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

using ImGui::GetWindowDrawList;

namespace catalog {
namespace {

constexpr ImU32 kLine = IM_COL32(0x43, 0x44, 0x48, 255), kAccent = IM_COL32(0xd6, 0xc9, 0xa6, 255), kDim = IM_COL32(0x99, 0x9a, 0x9d, 255),
                kText = IM_COL32(0xe5, 0xe4, 0xe0, 255), kRaised = IM_COL32(0x36, 0x37, 0x3a, 255), kSelected = IM_COL32(0x4a, 0x44, 0x34, 255),
                kBack = IM_COL32(0x25, 0x26, 0x28, 255);

ImFont* bold() {
    const auto& fonts = ImGui::GetIO().Fonts->Fonts;
    return fonts.Size > 1 ? fonts[1] : nullptr;
}

// A row of joined buttons; returns the one pressed, or -1.
int segments(const char* id, const char* const* names, int count, int chosen) {
    int pressed = -1;
    ImGui::PushID(id);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {1, 0});
    for (int i = 0; i < count; ++i) {
        if (i) ImGui::SameLine();
        const bool on = i == chosen;
        ImGui::PushStyleColor(ImGuiCol_Button, on ? kAccent : kRaised);
        if (on) { ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kAccent); ImGui::PushStyleColor(ImGuiCol_ButtonActive, kAccent); }
        ImGui::PushStyleColor(ImGuiCol_Text, on ? IM_COL32(0x26, 0x24, 0x1e, 255) : kDim);
        if (ImGui::Button(names[i])) pressed = i;
        ImGui::PopStyleColor(on ? 4 : 2);
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
    return pressed;
}

void column(const char* name, ImVec2 at, ImVec2 size, ImGuiWindowFlags more = 0) {
    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize(size);
    ImGui::Begin(name, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | more);
}

std::string clipped(const std::string& text, float width) {   // with an ellipsis when it does not fit
    if (ImGui::CalcTextSize(text.c_str()).x <= width) return text;
    std::string s = text;
    while (!s.empty() && ImGui::CalcTextSize((s + "\xe2\x80\xa6").c_str()).x > width) {
        do s.pop_back(); while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xc0) == 0x80);
        if (!s.empty() && static_cast<unsigned char>(s.back()) >= 0xc0) s.pop_back();
    }
    return s + "\xe2\x80\xa6";
}

const char* const kKinds[] = {"colour", "normal", "rough/metal", "occlusion", "glow"};
constexpr unsigned kFlags[] = {MapColor, MapNormal, MapOrm, MapAo, MapGlow};

}  // namespace

void App::ui() {
    if (!window_open_ && source_.texture) {
        source_ = {};
        renderer_.context()->ClearState();
        renderer_.context()->Flush();
    }
    const auto screen = ImGui::GetIO().DisplaySize;
    const float left = std::round(px(300)), right = std::round(px(340)), bar = std::round(ImGui::GetFrameHeight() + px(12));
    const float width = std::max(px(120), screen.x - left - right);
    list_column({0, 0}, {left, screen.y});
    data_column({screen.x - right, 0}, {right, screen.y});
    const bool model = renderer_.model() != nullptr, clips = model && !renderer_.model()->clips.empty();
    toolbar({left, 0}, width, bar);
    middle({left, bar}, {width, screen.y - bar * (clips ? 2 : 1)});
    if (clips) clip_bar({left, screen.y - bar}, width, bar);
    if (window_open_) texture_window();
}

// ---- left

const App::Tile* App::tile(const Listed& model) {
    const auto file = tile_file(model);
    if (file.empty()) return nullptr;
    auto [at, fresh] = tiles_.try_emplace(file.string());
    if (fresh) {
        at->second.loading = true;
        pictures_->post([this, file, key = file.string()]() -> Worker::Apply {
            std::error_code none;
            const auto time = std::filesystem::last_write_time(file, none);
            std::shared_ptr<Picture> read;
            try { if (!none) read = std::make_shared<Picture>(read_picture(file, 128)); } catch (const std::exception&) {}
            return [this, key, read, time, found = !none] {
                auto& t = tiles_[key];
                t.loading = false;
                t.time = found ? time : std::filesystem::file_time_type{};
                if (read) t.texture = renderer_.upload(*read, Texel::Color, true);
            };
        });
    }
    return &at->second;
}

bool App::row(const Entry& entry, const Listed& model, bool sub, bool selected) {
    const float side = px(sub ? 34.f : 52.f), pad = px(5), indent = sub ? px(16) : 0;
    const auto at = ImGui::GetCursorScreenPos();
    const ImVec2 size{ImGui::GetContentRegionAvail().x, side + pad * 2};
    ImGui::PushID(sub ? model.piece.c_str() : "whole");
    const bool pressed = ImGui::InvisibleButton("row", size);
    ImGui::PopID();
    if (!ImGui::IsItemVisible()) return pressed;
    auto* draw = GetWindowDrawList();
    const ImVec2 end{at.x + size.x, at.y + size.y};
    if (selected || ImGui::IsItemHovered()) draw->AddRectFilled(at, end, selected ? kSelected : kRaised, px(4));
    const ImVec2 lo{at.x + pad + indent, at.y + pad}, hi{lo.x + side, lo.y + side};
    const auto* t = tile(model);
    if (t && t->texture.picture) draw->AddImageRounded(reinterpret_cast<ImTextureID>(t->texture.picture.Get()), lo, hi, {0, 0}, {1, 1}, IM_COL32_WHITE, px(3));
    else draw->AddRectFilled(lo, hi, IM_COL32(0x3f, 0x40, 0x44, 255), px(3));
    const float x = hi.x + px(9), room = end.x - x - pad, line = ImGui::GetTextLineHeight();
    if (sub) {
        const auto count = model.triangles ? shortened(model.triangles) : std::string();
        const float tail = ImGui::CalcTextSize(count.c_str()).x;
        draw->AddText({x, lo.y + (side - line) / 2}, selected ? kText : kDim, clipped(model.name, room - tail - px(6)).c_str());
        draw->AddText({end.x - pad - tail, lo.y + (side - line) / 2}, kDim, count.c_str());
        return pressed;
    }
    std::int64_t clips = 0;
    std::size_t variants = 0;
    for (const auto& m : entry.models) { clips = std::max(clips, m.clips); variants += !m.variant.empty(); }
    std::string facts = entry.scenery ? std::to_string(entry.models.size() - 1) + " props"
                      : entry.models.size() - variants > 1 ? std::to_string(entry.models.size() - variants) + " models"
                      : model.triangles ? shortened(model.triangles) + " tris" : "being prepared";
    if (clips) facts += "  \xc2\xb7  " + std::to_string(clips) + " anims";
    if (variants) facts += "  \xc2\xb7  " + std::to_string(variants) + (variants > 1 ? " variants" : " variant");
    const float little = ImGui::GetStyle().FontSizeBase * .82f;
    draw->AddText({x, lo.y - px(1)}, kText, clipped(entry.name, room).c_str());
    ImGui::PushFont(nullptr, little);
    draw->AddText({x, lo.y + line}, kDim, clipped(entry.family + "  \xc2\xb7  " + ago(entry.time, static_cast<double>(std::time(nullptr))), room).c_str());
    draw->AddText({x, lo.y + line + ImGui::GetTextLineHeight() * .98f}, kDim, clipped(facts, room).c_str());
    ImGui::PopFont();
    return pressed;
}

void App::list_column(ImVec2 at, ImVec2 size) {
    column("list", at, size);
    GetWindowDrawList()->AddLine({at.x + size.x - 1, at.y}, {at.x + size.x - 1, at.y + size.y}, kLine);
    char text[128];
    const auto length = filter_.copy(text, sizeof text - 1);
    text[length] = 0;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - px(122));
    if (ImGui::InputTextWithHint("##filter", "filter (name, family)", text, sizeof text)) filter_ = text;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    static const char* const orders[] = {"newest", "name", "animations", "triangles"};
    int order = static_cast<int>(order_);
    if (ImGui::Combo("##order", &order, orders, 4)) order_ = static_cast<Order>(order);
    ImGui::BeginChild("rows");
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, px(1)});
    const auto shown = arrange(library_, filter_, order_);
    std::string wanted;
    bool scenery = false;
    for (const auto* e : shown) {
        if (e->scenery && !scenery) {
            scenery = true;
            ImGui::Dummy({1, px(8)});
            ImGui::PushFont(bold(), 0);
            ImGui::TextColored(ImColor(kAccent), "Environments");
            ImGui::PopFont();
        }
        ImGui::PushID(e->id.c_str());
        const bool open = e->id == entry_id_, many = e->models.size() > 1;
        if (row(*e, e->models.front(), false, open && (!many || (e->scenery && piece_ == e->models.front().piece)))) wanted = e->id;
        if (open && many)
            for (const auto& m : e->models) {
                if (e->scenery && &m == &e->models.front()) continue;   // the level itself is the row above
                if (row(*e, m, true, m.piece == piece_)) wanted = e->id + '/' + m.piece;
            }
        ImGui::PopID();
    }
    if (shown.empty()) ImGui::TextDisabled(library_.entries.empty() ? "The list is being made." : "Nothing matches the filter.");
    ImGui::PopStyleVar();
    ImGui::EndChild();
    ImGui::End();
    if (!wanted.empty() && wanted != (piece_.empty() ? entry_id_ : entry_id_ + '/' + piece_)) open(wanted);
}

// ---- middle

void App::toolbar(ImVec2 at, float width, float height) {
    column("toolbar", at, {width, height}, ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::SetCursorPosY((height - ImGui::GetFrameHeight()) / 2);
    ImGui::BeginDisabled(!renderer_.model());
    static const char* const modes[] = {"textured", "clay", "wire", "UV"};
    static const char* const sides[] = {"front", "\xc2\xbe", "side", "back"};
    if (const int m = segments("mode", modes, 4, static_cast<int>(view_.mode)); m >= 0) view_.mode = static_cast<Mode>(m);
    ImGui::SameLine(0, px(14));
    if (const int s = segments("side", sides, 4, -1); s >= 0) show_side(static_cast<Side>(s));
    if (renderer_.model() && !renderer_.model()->clips.empty()) {
        ImGui::SameLine(0, px(14));
        ImGui::Checkbox("skeleton", &view_.skeleton);
    }
    ImGui::SameLine(0, px(14));
    ImGui::Checkbox("grid", &view_.grid);
    ImGui::EndDisabled();
    GetWindowDrawList()->AddLine({at.x, at.y + height - 1}, {at.x + width, at.y + height - 1}, kLine);
    ImGui::End();
}

void App::picture(ImDrawList* draw, const Texture& texture, ImVec2 lo, ImVec2 hi, ImVec2 uv0, ImVec2 uv1, DirectX::XMFLOAT4 mask) {
    struct Data { Renderer* renderer; ID3D11ShaderResourceView* view; DirectX::XMFLOAT4 mask; };
    const Data data{&renderer_, texture.picture.Get(), mask};
    draw->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
        const auto& d = *static_cast<const Data*>(cmd->UserCallbackData);
        d.renderer->begin_picture_ui(d.view, d.mask);
    }, const_cast<Data*>(&data), sizeof data);
    draw->AddImage(reinterpret_cast<ImTextureID>(texture.picture.Get()), lo, hi, uv0, uv1);
    draw->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState);
}

// A picture that fits its place: the wheel zooms at the cursor, a drag moves it, a click goes between whole and real pixels.
void App::pan_picture(const char* id, ImVec2 at, ImVec2 size, const Texture& texture, PanView& pan, DirectX::XMFLOAT4 mask) {
    ImGui::SetCursorScreenPos(at);
    ImGui::InvisibleButton(id, size);
    const auto& io = ImGui::GetIO();
    const float fit = std::min(size.x / texture.width, size.y / texture.height);
    const ImVec2 middle{at.x + size.x / 2, at.y + size.y / 2};
    const auto zoom_to = [&](float zoom) {   // the point under the cursor stays there
        const ImVec2 off{io.MousePos.x - middle.x, io.MousePos.y - middle.y};
        const float before = fit * pan.zoom, after = fit * zoom;
        pan.centre.x += off.x / texture.width * (1 / before - 1 / after);
        pan.centre.y += off.y / texture.height * (1 / before - 1 / after);
        pan.zoom = zoom;
    };
    if (ImGui::IsItemHovered() && io.MouseWheel != 0) zoom_to(std::clamp(pan.zoom * std::pow(1.15f, io.MouseWheel), 1.f, 40.f));
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0)) {
        pan.centre.x -= io.MouseDelta.x / (fit * pan.zoom * texture.width);
        pan.centre.y -= io.MouseDelta.y / (fit * pan.zoom * texture.height);
    } else if (ImGui::IsItemDeactivated() && io.MouseDragMaxDistanceSqr[0] < io.MouseDragThreshold * io.MouseDragThreshold) {
        zoom_to(pan.zoom > 1.001f ? 1.f : std::max(1.001f, 1 / fit));
    }
    for (int axis = 0; axis < 2; ++axis) {   // the picture never leaves its place
        const float shown = (axis ? size.y : size.x) / (fit * pan.zoom * (axis ? texture.height : texture.width));
        auto& c = axis ? pan.centre.y : pan.centre.x;
        c = shown >= 1 ? .5f : std::clamp(c, shown / 2, 1 - shown / 2);
    }
    const float w = texture.width * fit * pan.zoom, h = texture.height * fit * pan.zoom;
    const ImVec2 lo{std::round(middle.x - pan.centre.x * w), std::round(middle.y - pan.centre.y * h)}, hi{lo.x + std::round(w), lo.y + std::round(h)};
    auto* draw = GetWindowDrawList();
    draw->PushClipRect(at, {at.x + size.x, at.y + size.y}, true);
    picture(draw, texture, lo, hi, {0, 0}, {1, 1}, mask);
    draw->PopClipRect();
}

void App::middle(ImVec2 at, ImVec2 size) {
    if (size.x < 8 || size.y < 8) return;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, kBack);
    column("view", at, size, ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (const auto* model = renderer_.model()) {
        ImGui::InvisibleButton("model", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
        const auto& io = ImGui::GetIO();
        auto& c = view_.camera;
        const float aspect = size.x / size.y;
        if (view_.mode == Mode::Uv) {
            const float side = std::max(64.f, std::min(size.x, size.y) - 30) * view_.uv_zoom;
            if (ImGui::IsItemActive()) { view_.uv_centre.x -= io.MouseDelta.x / side; view_.uv_centre.y -= io.MouseDelta.y / side; }
            if (ImGui::IsItemHovered() && io.MouseWheel != 0) {
                const float zoom = std::clamp(view_.uv_zoom * std::pow(1.15f, io.MouseWheel), 1.f, 40.f), k = 1 / side - 1 / (side * zoom / view_.uv_zoom);
                view_.uv_centre.x += (io.MousePos.x - at.x - size.x / 2) * k;
                view_.uv_centre.y += (io.MousePos.y - at.y - size.y / 2) * k;
                view_.uv_zoom = zoom;
            }
            if (view_.uv_zoom <= 1) view_.uv_centre = {.5f, .5f};
        } else {
            if (ImGui::IsItemActive() && ImGui::IsMouseDown(0)) {
                c.yaw = std::remainder(c.yaw - io.MouseDelta.x * 2 * DirectX::XM_PI / size.y, 2 * DirectX::XM_PI);
                c.pitch = std::clamp(c.pitch + io.MouseDelta.y * 2 * DirectX::XM_PI / size.y, -1.56f, 1.56f);
            } else if (ImGui::IsItemActive()) {
                const float unit = c.extent(aspect) * 2 / size.y, x = -io.MouseDelta.x * unit, y = io.MouseDelta.y * unit;
                c.target.x += std::cos(c.yaw) * x - std::sin(c.yaw) * std::sin(c.pitch) * y;
                c.target.y += std::cos(c.pitch) * y;
                c.target.z += -std::sin(c.yaw) * x - std::cos(c.yaw) * std::sin(c.pitch) * y;
            }
            if (ImGui::IsItemHovered() && io.MouseWheel != 0) c.zoom = std::clamp(c.zoom * std::pow(1.1f, io.MouseWheel), .1f, 60.f);
        }
        view_.maps = MapAll & ~maps_off_;
        const int w = static_cast<int>(size.x), h = static_cast<int>(size.y);
        if (model_changed_ || !(view_ == drawn_view_) || w != drawn_width_ || h != drawn_height_) {   // else the last picture still holds
            drawn_ = renderer_.draw(view_, w, h);
            drawn_view_ = view_;
            drawn_width_ = w;
            drawn_height_ = h;
            model_changed_ = false;
        }
        GetWindowDrawList()->AddImage(reinterpret_cast<ImTextureID>(drawn_), at, {at.x + w, at.y + h});
        (void)model;
    } else if (whole_.picture) {
        const float edge = px(14);
        pan_picture("whole", {at.x + edge, at.y + edge}, {size.x - edge * 2, size.y - edge * 2}, whole_, whole_pan_, {1, 1, 1, 1});
    }
    std::string note = status_;
    if (note.empty() && builder_.running() && building_key_ == shown_.key && !shown_.key.empty()) note = "a new version is being prepared\xe2\x80\xa6";
    if (!note.empty()) GetWindowDrawList()->AddText({at.x + px(12), at.y + px(8)}, kAccent, note.c_str());
    ImGui::End();
}

void App::clip_bar(ImVec2 at, float width, float height) {
    column("clips", at, {width, height}, ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::SetCursorPosY((height - ImGui::GetFrameHeight()) / 2);
    const auto& clips = renderer_.model()->clips;
    const auto start = [&](int i) { view_.clip = i; view_.time = 0; playing = true; };
    const float length = clips[std::max(0, view_.clip)].duration;
    ImGui::SetNextItemWidth(px(210));
    if (ImGui::BeginCombo("##clip", view_.clip >= 0 ? clips[view_.clip].name.c_str() : "", ImGuiComboFlags_HeightLarge)) {
        for (int i = 0; i < static_cast<int>(clips.size()); ++i) {
            if (ImGui::Selectable(clips[i].name.c_str(), i == view_.clip)) start(i);
            if (i == view_.clip && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY(.5f);
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button(playing ? "pause" : "play", {px(62), 0})) playing = !playing;
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("speed");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(px(84));
    ImGui::SliderFloat("##speed", &speed, .05f, 2, "", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
    ImGui::SameLine();
    const float after = ImGui::GetCursorPosX() + ImGui::CalcTextSize("0.00x").x + px(12);   // the number beside the handle, never under it
    ImGui::Text("%.2fx", speed);
    ImGui::SameLine(after);
    char clock[48];
    std::snprintf(clock, sizeof clock, "%.2f / %.2f s", view_.time, length);
    const float room = px(108);
    ImGui::SetNextItemWidth(std::max(px(60), ImGui::GetContentRegionAvail().x - room));
    if (ImGui::SliderFloat("##time", &view_.time, 0, length, "", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput)) playing = false;
    ImGui::SameLine();
    ImGui::SetCursorPosX(width - px(8) - ImGui::CalcTextSize(clock).x);
    ImGui::TextDisabled("%s", clock);
    GetWindowDrawList()->AddLine(at, {at.x + width, at.y}, kLine);
    ImGui::End();
}

// ---- right

void App::data_column(ImVec2 at, ImVec2 size) {
    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("data", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    GetWindowDrawList()->AddLine(at, {at.x, at.y + size.y}, kLine);
    if (shown_name_.empty()) { ImGui::End(); return; }
    const auto title = [&](const char* text) {
        ImGui::Dummy({1, px(4)});
        ImGui::PushFont(bold(), 0);
        ImGui::TextColored(ImColor(kAccent), "%s", text);
        ImGui::PopFont();
    };
    ImGui::PushFont(bold(), ImGui::GetStyle().FontSizeBase * 1.25f);
    ImGui::TextUnformatted(shown_name_.c_str());
    ImGui::PopFont();
    if (!shown_.label.empty()) ImGui::SetItemTooltip("%s", shown_.label.c_str());
    char when[48] = "";
    const auto t = static_cast<std::time_t>(shown_.time);
    std::tm local{};
    if (t && !localtime_s(&local, &t)) std::strftime(when, sizeof when, "%d %b, %H:%M", &local);
    ImGui::TextDisabled("%s", ((several_ ? shown_.name + "  \xc2\xb7  " : std::string()) + shown_family_ + "  \xc2\xb7  " + when).c_str());

    const auto* model = renderer_.model();
    if (model) {
        title("Model");
        if (ImGui::BeginTable("numbers", 2, ImGuiTableFlags_BordersInnerH)) {
            const auto line = [&](const char* name, const std::string& value) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", name);
                ImGui::TableNextColumn();
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(value.c_str()).x));
                ImGui::TextUnformatted(value.c_str());
            };
            const auto count = [](std::int64_t source, std::size_t here) { return source ? source : static_cast<std::int64_t>(here); };
            const auto cm = [](float a, float b) { return std::to_string(std::lround((b - a) * 100)); };
            const auto& b = model->box;
            line("triangles", thousands(count(shown_.triangles, model->triangles())));
            line("vertices", thousands(count(shown_.vertices, model->vertices.size())));
            line("size (W \xc3\x97 D \xc3\x97 H)", cm(b.lo.x, b.hi.x) + " \xc3\x97 " + cm(b.lo.z, b.hi.z) + " \xc3\x97 " + cm(b.lo.y, b.hi.y) + " cm");
            if (shown_.objects > 1) line("objects", thousands(shown_.objects));
            line("materials", thousands(count(shown_.materials, model->materials.size() - 1)));
            if (model->bones()) line("bones", thousands(count(shown_.bones, model->bones())));
            if (!model->clips.empty()) line("animations", thousands(static_cast<std::int64_t>(model->clips.size())));
            if (shown_.reduced) line("on screen", "reduced to " + shortened(static_cast<std::int64_t>(model->triangles())));
            ImGui::EndTable();
        }
        title("Textures");
        if (shown_.textures.empty()) ImGui::TextDisabled("Not painted yet.");
        else {
            float x = 0;
            for (int i = 0; i < 5; ++i) {
                if (!(renderer_.maps() & kFlags[i])) continue;
                const float width = ImGui::GetFrameHeight() + ImGui::CalcTextSize(kKinds[i]).x + ImGui::GetStyle().ItemInnerSpacing.x;
                if (x > 0 && x + width < ImGui::GetContentRegionAvail().x) ImGui::SameLine(0, px(12));
                else x = 0;
                x += width + px(12);
                bool on = !(maps_off_ & kFlags[i]);
                if (ImGui::Checkbox(kKinds[i], &on)) maps_off_ ^= kFlags[i];
            }
        }
        const float gap = px(6), side = std::floor((ImGui::GetContentRegionAvail().x - gap * 2) / 3);
        for (const auto& set : shown_.textures) {
            ImGui::PushID(set.name.c_str());
            if (shown_.textures.size() > 1) ImGui::TextDisabled("%s", set.name.c_str());
            int column = 0;
            for (const auto& map : set.maps) {
                if (column++ % 3) ImGui::SameLine(0, gap);
                ImGui::BeginGroup();
                const auto lo = ImGui::GetCursorScreenPos();
                if (ImGui::InvisibleButton(map.kind.c_str(), {side, side})) open_texture(map.kind, 0);
                const ImVec2 hi{lo.x + side, lo.y + side};
                auto* draw = GetWindowDrawList();
                draw->AddRectFilled(lo, hi, IM_COL32(0, 0, 0, 255));
                DirectX::XMFLOAT4 mask;   // the copy already on the card: nothing more to load
                if (const auto* copy = renderer_.map_picture(map.kind, set.name, mask); copy && ImGui::IsItemVisible()) picture(draw, *copy, lo, hi, {0, 0}, {1, 1}, mask);
                draw->AddRect(lo, hi, ImGui::IsItemHovered() ? kAccent : kLine);
                const char* name = map_title(map.kind);
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.f, (side - ImGui::CalcTextSize(name).x) / 2));
                ImGui::TextDisabled("%s", name);
                ImGui::EndGroup();
            }
            ImGui::PopID();
        }
        if (!model->clips.empty()) {
            title("Animations");
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x, 0});
            ImGuiListClipper rows;
            const float height = ImGui::GetTextLineHeight() + px(7);
            rows.Begin(static_cast<int>(model->clips.size()), height);
            while (rows.Step())
                for (int i = rows.DisplayStart; i < rows.DisplayEnd; ++i) {
                    ImGui::PushID(i);
                    const auto lo = ImGui::GetCursorScreenPos();
                    const ImVec2 span{ImGui::GetContentRegionAvail().x, height};
                    if (ImGui::InvisibleButton("clip", span)) { view_.clip = i; view_.time = 0; playing = true; }
                    auto* draw = GetWindowDrawList();
                    if (i == view_.clip || ImGui::IsItemHovered()) draw->AddRectFilled(lo, {lo.x + span.x, lo.y + span.y}, i == view_.clip ? kSelected : kRaised);
                    draw->AddLine({lo.x, lo.y + span.y - 1}, {lo.x + span.x, lo.y + span.y - 1}, kLine);
                    char length[24];
                    std::snprintf(length, sizeof length, "%.1f s", model->clips[i].duration);
                    const float tail = ImGui::CalcTextSize(length).x;
                    draw->AddText({lo.x + px(4), lo.y + px(3)}, kText, clipped(model->clips[i].name, span.x - tail - px(16)).c_str());
                    draw->AddText({lo.x + span.x - tail - px(4), lo.y + px(3)}, kDim, length);
                    ImGui::PopID();
                }
            ImGui::PopStyleVar();
        }
    } else if (whole_.picture) {
        ImGui::Dummy({1, px(6)});
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", ("Render only, " + std::to_string(whole_.width) + " \xc3\x97 " + std::to_string(whole_.height) + ". There is no 3D preview of it yet.").c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
}

// ---- texture window

void App::texture_window() {
    const auto screen = ImGui::GetIO().DisplaySize;
    DirectX::XMFLOAT4 mask{1, 1, 1, 1};
    const Texture* copy = renderer_.map_picture(source_file_.kind, source_set_, mask);   // until the source file is read
    const Texture* shown = source_ready_ ? &source_ : copy;
    if (source_ready_) mask = {1, 1, 1, 1};
    if (channel_ > 0) mask = {channel_ == 1 ? 1.f : 0.f, channel_ == 2 ? 1.f : 0.f, channel_ == 3 ? 1.f : 0.f, mask.w};
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(screen);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0x1b, 0x1c, 0x1e, 255));
    ImGui::Begin("texture", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PopStyleColor();
    if (ImGui::IsWindowAppearing()) ImGui::SetWindowFocus();
    ImGui::AlignTextToFramePadding();
    ImGui::PushFont(bold(), 0);
    ImGui::TextUnformatted(map_title(source_file_.kind));
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::TextDisabled("%s", (shown_name_ + "  \xc2\xb7  " + source_file_.size + (source_ready_ ? "" : "  \xc2\xb7  reading the source file\xe2\x80\xa6")).c_str());
    static const char* const channels[] = {"rgb", "r", "g", "b"};
    const float close = px(64), segment = px(150);
    ImGui::SameLine(std::max(px(420), screen.x - close - segment - px(24)));
    if (const int c = segments("channel", channels, 4, channel_); c >= 0) channel_ = c;
    ImGui::SameLine(screen.x - close - px(8));
    const bool leave = ImGui::Button("close", {close, 0}) || ImGui::IsKeyPressed(ImGuiKey_Escape);
    const auto at = ImGui::GetCursorScreenPos();
    if (shown) pan_picture("source", at, {screen.x - px(16), screen.y - at.y - px(8)}, *shown, source_pan_, mask);
    ImGui::End();
    if (leave) {   // ui() lets the texture go in the next frame: this one still draws it
        window_open_ = source_ready_ = false;
        ++source_load_;
        wake();
    }
}

}  // namespace catalog
