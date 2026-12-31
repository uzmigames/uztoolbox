// The tab Items > ajustar: the pieces of a set moved by hand on the light model the command laid out. A move is one matrix on a mesh that is on the card already; nothing is worked out here.
// "Ajustar" runs Races/Fitting/Project/dress.py with the moved pieces held, and what it lays out is shown in place of what was there. The words of this column are Portuguese, by the owner's order.
#include "app.hpp"
#include "fall.hpp"
#include "ui_parts.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <utility>

namespace catalog {

using namespace DirectX;

namespace {

constexpr const char* kLaidOut = "Temp/high/show/Whole-high.glb";
constexpr const char* kFitted = "Temp/high/show/dressed.json";
constexpr const char* kPiecesFile = "Docs/scripts/pieces.json";

XMFLOAT4X4 for_card(const tailor::Matrix& a) {   // rows there
    XMFLOAT4X4 out;
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) out.m[r][c] = static_cast<float>(a.m[c][r]);
    return out;
}

tailor::Three three(FXMVECTOR v) { return {XMVectorGetX(v), XMVectorGetY(v), XMVectorGetZ(v)}; }

std::string last_line(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    in.seekg(0, std::ios::end);
    const auto size = static_cast<std::streamoff>(in.tellg());
    in.seekg(std::max<std::streamoff>(0, size - 2000));
    std::string line, last;
    while (std::getline(in, line)) {
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
        if (!line.empty()) last = line;
    }
    return last;
}

std::filesystem::file_time_type written_at(const std::filesystem::path& file) {
    std::error_code none;
    const auto time = std::filesystem::last_write_time(file, none);
    return none ? std::filesystem::file_time_type{} : time;
}

// Where a ray meets the plane through `on` that looks along `facing`.
XMVECTOR XM_CALLCONV on_plane(FXMVECTOR from, FXMVECTOR direction, FXMVECTOR on, GXMVECTOR facing) {
    const float along = XMVectorGetX(XMVector3Dot(direction, facing));
    if (std::abs(along) < 1e-6f) return on;
    return from + direction * (XMVectorGetX(XMVector3Dot(on - from, facing)) / along);
}

}  // namespace

// ---- which set

std::vector<std::string> App::adjustable() const {
    std::vector<std::string> out;
    std::error_code none;
    for (const auto& entry : library_->entries) if (entry.area == kAreas[4] && std::filesystem::exists(root_ / wide(entry.id) / kLaidOut, none)) out.push_back(entry.id);
    if (!tailoring_.set.empty() && std::find(out.begin(), out.end(), tailoring_.set) == out.end()) out.push_back(tailoring_.set);
    return out;
}

void App::show_adjust(const std::string& set) {
    if (adjust_ && set == tailoring_.set && entry_id_ == kAdjust) return;
    fall::note("adjusts %s", set.c_str());
    if (!fitting()) tailoring_.note.clear(), tailoring_.wrong = false;
    if (set != tailoring_.set) {
        tailoring_.set = set;
        tailoring_.chosen.clear();
        tailoring_.before.clear();
        tailoring_.hands.clear();
    }
    adjust_ = true;
    try_on_ = false;
    area_ = kAreas[4];
    show_fitted(false);
}

void App::leave_adjust() {
    if (!adjust_) return;
    adjust_ = false;
    open_area_.clear();   // what stands there is not of the list
    area_.clear();
    show_area(kAreas[4]);
    if (entry_id_ == kAdjust) clear_card();
}

void App::show_fitted(bool keep) {
    const auto folder = root_ / wide(tailoring_.set);
    tailoring_.stamp = written_at(folder / kFitted);
    tailoring_.held = false;
    Entry entry;
    entry.id = kAdjust;
    entry.name = tailoring_.set.substr(tailoring_.set.rfind('/') + 1);
    entry.area = kAreas[4];
    Listed model;
    model.piece = tailoring_.set;
    model.name = "ajustar";
    if (std::error_code none; !tailoring_.set.empty() && std::filesystem::exists(folder / kLaidOut, none)) model.glb = tailoring_.set + "/" + kLaidOut;
    entry.models = {model};
    show(entry, model, keep);
}

// ---- what the hands did

// A model has come: which places its pieces have, and what the file of the set says was done to them.
void App::read_fit() {
    tailoring_.fitted = {};
    if (!in_adjust() || entry_id_ != kAdjust || !renderer_.model()) return;
    const auto folder = root_ / wide(tailoring_.set);
    try {
        tailoring_.fitted = tailor::read_fitted(folder / kFitted);
        tailoring_.hands = tailor::read_hands(folder / kPiecesFile);
    } catch (const std::exception& wrong) {
        tailoring_.note = wrong.what();
        tailoring_.wrong = true;
    }
    if (piece_objects(tailoring_.chosen).empty()) tailoring_.chosen.clear();
    lay_out();
}

std::vector<int> App::piece_objects(const std::string& piece) const {
    std::vector<int> out;
    if (const auto* model = renderer_.model(); model && !piece.empty())
        for (int i = 0; i < static_cast<int>(model->objects.size()); ++i) if (tailor::piece_of(model->objects[i].name) == piece) out.push_back(i);
    return out;
}

XMFLOAT4X4 App::shift_of(int object) const {
    const auto& name = renderer_.model()->objects[object].name;
    const auto piece = tailor::piece_of(name);
    const auto hand = tailoring_.hands.find(piece);
    const auto left = tailor::shift(tailoring_.fitted, piece, hand == tailoring_.hands.end() ? nullptr : &hand->second);
    return for_card(tailor::to_glb(tailor::is_right(name) ? tailor::mirrored(left) : left));
}

void App::lay_out() {
    if (!renderer_.model() || entry_id_ != kAdjust) return;
    std::vector<XMFLOAT4X4> all(renderer_.model()->objects.size());
    for (int i = 0; i < static_cast<int>(all.size()); ++i) all[i] = shift_of(i);
    renderer_.shift(std::move(all));
    ++view_.moved;
    wake();
}

tailor::ByHand App::hand_of(const std::string& piece) const {
    if (const auto at = tailoring_.hands.find(piece); at != tailoring_.hands.end()) return at->second;
    tailor::Three centre{};
    for (const int i : piece_objects(piece)) {
        const auto& object = renderer_.model()->objects[i];
        centre = tailor::from_glb(three((XMLoadFloat3(&object.box.lo) + XMLoadFloat3(&object.box.hi)) / 2));
        if (tailor::is_right(object.name)) centre[0] = -centre[0];
        else break;
    }
    return tailor::fresh(tailoring_.fitted, piece, centre);
}

void App::hand_to(const std::string& piece, const tailor::ByHand& hand) {
    if (hand.empty()) tailoring_.hands.erase(piece);
    else tailoring_.hands[piece] = hand;
    lay_out();
}

void App::begin_move() {   // one step to undo, however long it takes
    tailoring_.before.push_back(tailoring_.hands);
    if (tailoring_.before.size() > 200) tailoring_.before.erase(tailoring_.before.begin());
}

void App::end_move() {
    if (!tailoring_.before.empty() && tailoring_.before.back() == tailoring_.hands) tailoring_.before.pop_back();
    else keep_hands();
}

void App::keep_hands() {
    try {
        tailor::write_hands(root_ / wide(tailoring_.set) / kPiecesFile, tailoring_.hands);
    } catch (const std::exception& wrong) {
        tailoring_.note = wrong.what();
        tailoring_.wrong = true;
    }
}

bool App::undo_move() {
    if (tailoring_.before.empty()) return false;
    tailoring_.hands = std::move(tailoring_.before.back());
    tailoring_.before.pop_back();
    keep_hands();
    lay_out();
    return true;
}

std::string App::move_piece(const std::string& piece, const tailor::Three& millimetres, const tailor::Three& degrees, double scale) {
    if (model_changed_) list_pieces();
    if (piece_objects(piece).empty()) return "There is no piece " + piece + " here.";
    if (tailoring_.fitted.places.empty()) return "The machine has not laid the set out yet.";
    begin_move();
    auto hand = hand_of(piece);
    for (int i = 0; i < 3; ++i) hand.move[i] = millimetres[i] / 1000;
    hand.turn = degrees;
    hand.scale = scale;
    hand_to(piece, hand);
    end_move();
    tailoring_.chosen = piece;
    return tailoring_.wrong ? tailoring_.note : std::string();
}

// ---- the command

bool App::fit() {
    if (fitting() || tailoring_.set.empty()) return false;
    std::string held = tailor::held_names(tailoring_.hands);
    if (!std::all_of(held.begin(), held.end(), [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_' || c == ','; })) return tailoring_.note = "Nome de peça estranho: " + held, tailoring_.wrong = true, false;
    auto command = kPython + std::wstring(L" -X utf8 -B -u \"") + (root_ / "Races/Fitting/Project/dress.py").wstring() + L"\" \"" + wide(tailoring_.set).wstring() + L"\"";
    if (!held.empty()) command += L" --hold " + wide(held).wstring();
    command += L" --show";
    tailoring_.running = tailoring_.set;
    tailoring_.began = std::chrono::steady_clock::now();
    tailoring_.note.clear();
    tailoring_.wrong = !tailor_.start(command, root_, cache_ / "dress.log");
    if (tailoring_.wrong) tailoring_.note = "O Python não foi encontrado.";
    fall::note("fits %s, held: %s", tailoring_.set.c_str(), held.c_str());
    wake();
    return !tailoring_.wrong;
}

void App::fit_done(unsigned long code) {
    const bool here = tailoring_.running == tailoring_.set;
    if (here) {
        tailoring_.wrong = code != 0;
        tailoring_.note = code ? "Não deu: " + last_line(cache_ / "dress.log") : "Pronto.";
        if (!code && in_adjust()) show_fitted(true);
    }
    if (!code) refresh_at_ = 1;   // its row in the list too
    wake();
}

// Somebody else laid the set out again while it is looked at.
void App::look_at_fit() {
    const auto now = std::chrono::steady_clock::now();
    if (!in_adjust() || entry_id_ != kAdjust || opening_ || fitting() || tailoring_.held || now - tailoring_.looked < std::chrono::seconds(1)) return;
    tailoring_.looked = now;
    if (const auto stamp = written_at(root_ / wide(tailoring_.set) / kFitted); stamp != tailoring_.stamp && stamp != std::filesystem::file_time_type{}) show_fitted(true);
}

// ---- the mouse, on the model

int App::object_under(float x, float y, float aspect, float* reach) const {
    const auto& model = *renderer_.model();
    XMVECTOR from, direction;
    view_.camera.ray(x, y, aspect, from, direction);
    std::vector<char> seen(model.objects.size());
    for (std::size_t d = 0; d < model.draws.size(); ++d) if (!left_out(view_.hidden, model, model.draws[d])) seen[model.draws[d].object] = 1;
    int found = -1;
    float nearest = std::numeric_limits<float>::max();
    for (int i = 0; i < static_cast<int>(seen.size()); ++i) {
        if (!seen[i]) continue;
        const auto shift = shift_of(i);
        const auto back = XMMatrixInverse(nullptr, XMLoadFloat4x4(&shift));
        float here = 0;
        if (hit(model, XMVector3Transform(from, back), XMVector3TransformNormal(direction, back), i, &here) >= 0 && here < nearest) nearest = here, found = i;   // a ray keeps its length through a matrix
    }
    if (reach) *reach = nearest;
    return found;
}

// True: the hand has a piece, the camera stays.
bool App::adjust_mouse(ImVec2 at, ImVec2 size) {
    const auto& io = ImGui::GetIO();
    auto& t = tailoring_;
    if (entry_id_ != kAdjust) return false;
    const float aspect = size.x / size.y, x = (io.MousePos.x - at.x) / size.x, y = (io.MousePos.y - at.y) / size.y;
    const auto ray_to = [&](float u, float v, FXMVECTOR on, FXMVECTOR facing) {
        XMVECTOR from, direction;
        view_.camera.ray(u, v, aspect, from, direction);
        return on_plane(from, direction, on, facing);
    };
    if (ImGui::IsItemActivated() && ImGui::IsMouseClicked(0) && !t.fitted.places.empty()) {
        float reach = 0;
        t.under = object_under(x, y, aspect, &reach);
        if (t.under >= 0 && tailor::piece_of(renderer_.model()->objects[t.under].name) == t.chosen) {
            XMVECTOR from, direction, straight, ahead;
            view_.camera.ray(x, y, aspect, from, direction);
            view_.camera.ray(.5f, .5f, aspect, straight, ahead);
            XMStoreFloat3(&t.grabbed, from + direction * reach);
            XMStoreFloat3(&t.facing, ahead);
            t.start = hand_of(t.chosen);
            t.turns = io.KeyShift;
            t.held = true;
            begin_move();
        }
    }
    const bool still = io.MouseDragMaxDistanceSqr[0] < io.MouseDragThreshold * io.MouseDragThreshold;
    if (t.held && ImGui::IsItemActive() && !still) {
        const auto grabbed = XMLoadFloat3(&t.grabbed), facing = XMLoadFloat3(&t.facing);
        const double side = tailor::is_right(renderer_.model()->objects[t.under].name) ? -1 : 1;   // the other side does the same in the mirror
        auto hand = t.start;
        if (t.turns) {
            const auto axis = [&](FXMVECTOR of) {
                auto a = tailor::from_glb(three(XMVector3Normalize(of)));
                a[1] *= side, a[2] *= side;
                return a;
            };
            const auto pulled = ImGui::GetMouseDragDelta(0, 0);
            hand.turn_by(axis(ray_to(.5f, .4f, grabbed, facing) - ray_to(.5f, .5f, grabbed, facing)), pulled.x * .3);
            hand.turn_by(axis(ray_to(.6f, .5f, grabbed, facing) - ray_to(.5f, .5f, grabbed, facing)), pulled.y * .3);
        } else {
            const auto by = tailor::from_glb(three(ray_to(x, y, grabbed, facing) - grabbed));
            hand.move = {t.start.move[0] + by[0] * side, t.start.move[1] + by[1], t.start.move[2] + by[2]};
        }
        hand_to(t.chosen, hand);
    }
    if (ImGui::IsItemDeactivated()) {
        if (std::exchange(t.held, false)) end_move();
        else if (still && ImGui::IsMouseReleased(0)) t.chosen = t.under >= 0 ? tailor::piece_of(renderer_.model()->objects[t.under].name) : std::string();
    }
    const bool hovered = ImGui::IsItemHovered();
    if (hovered && io.KeyShift && io.MouseWheel != 0 && !t.chosen.empty() && !t.held) {
        begin_move();
        auto hand = hand_of(t.chosen);
        hand.scale = std::clamp(hand.scale * std::pow(1.01, io.MouseWheel), .5, 2.);
        hand_to(t.chosen, hand);
        end_move();
        return true;
    }
    if (!t.held && hovered && !ImGui::IsItemActive() && !t.fitted.places.empty()) {
        if (const int under = object_under(x, y, aspect, nullptr); under >= 0) {
            const auto piece = tailor::piece_of(renderer_.model()->objects[under].name);
            ImGui::SetMouseCursor(piece == t.chosen ? ImGuiMouseCursor_ResizeAll : ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("%s", piece.c_str());
        }
    }
    if (!t.chosen.empty() && !t.held && !covered() && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape)) t.chosen.clear();
    return t.held;
}

// A box of thin lines round the chosen piece, both sides of it.
void App::chosen_box(ImVec2 at, ImVec2 size) {
    if (tailoring_.chosen.empty() || entry_id_ != kAdjust || !renderer_.model()) return;
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(at, {at.x + size.x, at.y + size.y}, true);
    for (const int i : piece_objects(tailoring_.chosen)) {
        const auto& box = renderer_.model()->objects[i].box;
        const auto shift = shift_of(i);
        ImVec2 corner[8];
        for (int c = 0; c < 8; ++c) {
            XMFLOAT3 p;
            XMStoreFloat3(&p, XMVector3Transform(XMVectorSet(c & 1 ? box.hi.x : box.lo.x, c & 2 ? box.hi.y : box.lo.y, c & 4 ? box.hi.z : box.lo.z, 1), XMLoadFloat4x4(&shift)));
            const auto seen = view_.camera.place(p, size.x / size.y);
            corner[c] = {at.x + seen.x * size.x, at.y + seen.y * size.y};
        }
        for (int c = 0; c < 8; ++c) for (int axis = 1; axis < 8; axis <<= 1) if (!(c & axis)) draw->AddLine(corner[c], corner[c | axis], kBlue, px(1));
    }
    draw->PopClipRect();
}

// ---- the column on the left

void App::adjust_column() {
    auto& t = tailoring_;
    const auto label = [&](const char* text) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", text);
        ImGui::SameLine(px(90));
        ImGui::SetNextItemWidth(-1);
    };
    const auto title = [](const std::string& id) { return id.substr(id.rfind('/') + 1); };
    label("Conjunto");
    if (ImGui::BeginCombo("##of", t.set.empty() ? "nenhum" : title(t.set).c_str())) {
        for (const auto& id : adjustable()) if (ImGui::Selectable((title(id) + "##" + id).c_str(), id == t.set)) show_adjust(id);
        ImGui::EndCombo();
    }
    if (t.set.empty()) {
        ImGui::Spacing();
        ImGui::TextWrapped("Nenhum conjunto montado ainda.");
        return;
    }
    std::vector<std::string> pieces;
    if (const auto* model = entry_id_ == kAdjust ? renderer_.model() : nullptr)
        for (const auto& object : model->objects) if (const auto piece = tailor::piece_of(object.name); std::find(pieces.begin(), pieces.end(), piece) == pieces.end()) pieces.push_back(piece);
    std::sort(pieces.begin(), pieces.end());
    const bool ready = !pieces.empty() && !t.fitted.places.empty();
    label("Peça");
    ImGui::BeginDisabled(!ready);
    if (ImGui::BeginCombo("##piece", t.chosen.empty() ? "clique numa peça" : t.chosen.c_str(), ImGuiComboFlags_HeightLarge)) {
        for (const auto& piece : pieces) {
            const bool changed = t.hands.contains(piece);
            if (ImGui::Selectable((piece + (changed ? "  (mexida)" : "") + "##" + piece).c_str(), piece == t.chosen)) t.chosen = piece;
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ImGui::Spacing();
    if (ready && !t.chosen.empty()) {
        auto hand = hand_of(t.chosen);
        bool changed = false, done = false;
        const auto took = [&] {   // the widget above: a step to undo from the moment it is taken until it is let go
            if (ImGui::IsItemActivated()) begin_move();
            done |= ImGui::IsItemDeactivated();
        };
        float move[3], turn[3];
        for (int i = 0; i < 3; ++i) move[i] = static_cast<float>(hand.move[i] * 1000), turn[i] = static_cast<float>(hand.turn[i]);
        static const char* const axes[] = {"lado", "fundo", "altura"};
        ImGui::TextDisabled("Mover (mm)");
        for (int i = 0; i < 3; ++i) {
            ImGui::PushID(i);
            label(axes[i]);
            if (ImGui::DragFloat("##move", &move[i], .5f, -1000, 1000, "%.1f")) hand.move[i] = move[i] / 1000., changed = true;
            took();
            ImGui::PopID();
        }
        ImGui::TextDisabled("Virar (graus)");
        static const char* const turns[] = {"tombar", "inclinar", "girar"};
        for (int i = 0; i < 3; ++i) {
            ImGui::PushID(10 + i);
            label(turns[i]);
            if (ImGui::DragFloat("##turn", &turn[i], .2f, -180, 180, "%.1f")) hand.turn[i] = turn[i], changed = true;
            took();
            ImGui::PopID();
        }
        label("Tamanho");
        float percent = static_cast<float>(hand.scale * 100);
        if (ImGui::DragFloat("##scale", &percent, .1f, 50, 200, "%.1f %%")) hand.scale = std::clamp(percent / 100., .5, 2.), changed = true;
        took();
        label("Folga (mm)");
        ImGui::BeginDisabled(hand.moved());
        float air = static_cast<float>(hand.air);
        if (ImGui::DragFloat("##air", &air, .1f, -20, 40, "%+.1f")) hand.air = air, changed = true;
        took();
        ImGui::EndDisabled();
        if (hand.moved() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Só para peça que a máquina coloca");
        ImGui::TextDisabled("Camada");
        static const char* const orders[] = {"atrás", "máquina", "na frente"};
        if (const int to = segments("order", orders, 3, hand.order + 1); to >= 0 && to - 1 != hand.order) begin_move(), hand.order = to - 1, changed = done = true;
        ImGui::Spacing();
        ImGui::BeginDisabled(!t.hands.contains(t.chosen));
        if (ImGui::Button("Voltar ao lugar da máquina", {-1, 0})) {
            begin_move();
            hand = {};
            changed = done = true;
        }
        ImGui::EndDisabled();
        if (changed) hand_to(t.chosen, hand);
        if (done) end_move();
    } else if (ready) {
        ImGui::TextWrapped("Clique numa peça e arraste. Shift + arrastar vira, Shift + roda muda o tamanho. Os dois lados mexem juntos.");
    } else if (entry_id_ == kAdjust && !opening_) {
        ImGui::TextWrapped("Aperte Ajustar uma vez para a máquina montar.");
    }
    ImGui::BeginDisabled(t.before.empty() || t.held);
    if (ImGui::Button("Desfazer (Ctrl+Z)", {-1, 0})) undo_move();
    ImGui::EndDisabled();
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    if (fitting()) {
        const auto at = ImGui::GetCursorScreenPos();
        const float line = ImGui::GetTextLineHeight();
        work_sign(ImGui::GetWindowDrawList(), {at.x + px(7), at.y + line / 2}, px(4.5f), false);
        const auto seconds = static_cast<int>(std::chrono::duration<double>(std::chrono::steady_clock::now() - t.began).count());
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + px(20));
        ImGui::Text("Ajustando  %d:%02d", seconds / 60, seconds % 60);
        ImGui::PushStyleColor(ImGuiCol_Text, kDim);
        ImGui::TextWrapped("%s", last_line(cache_ / "dress.log").c_str());
        ImGui::PopStyleColor();
        wake();
    } else {
        if (ImGui::Button("Ajustar", {-1, px(30)})) fit();
        const auto held = tailor::held_names(t.hands);
        ImGui::PushStyleColor(ImGuiCol_Text, kDim);
        ImGui::TextWrapped("%s", held.empty() ? "Nenhuma peça presa." : ("Presas: " + held).c_str());
        ImGui::PopStyleColor();
    }
    if (!t.note.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, t.wrong ? kWarn : kDim);
        ImGui::TextWrapped("%s", t.note.c_str());
        ImGui::PopStyleColor();
    }
}

}  // namespace catalog
