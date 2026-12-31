#include "tailor.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <numbers>
#include <optional>
#include <stdexcept>

namespace catalog::tailor {

using json = nlohmann::json;

namespace {

constexpr double kRadian = std::numbers::pi / 180;

double rounded(double v, double steps) { return std::round(v * steps) / steps + 0.; }   // no "-0"

Matrix about(const Three& axis, double degrees) {
    const double long_ = std::hypot(axis[0], axis[1], axis[2]);
    if (long_ < 1e-12) return {};
    const double c = std::cos(degrees * kRadian), s = std::sin(degrees * kRadian), t = 1 - c, x = axis[0] / long_, y = axis[1] / long_, z = axis[2] / long_;
    return {{{t * x * x + c, t * x * y - s * z, t * x * z + s * y, 0}, {t * x * y + s * z, t * y * y + c, t * y * z - s * x, 0}, {t * x * z - s * y, t * y * z + s * x, t * z * z + c, 0}, {0, 0, 0, 1}}};
}

Matrix turned(const Three& degrees) { return about({0, 0, 1}, degrees[2]) * about({0, 1, 0}, degrees[1]) * about({1, 0, 0}, degrees[0]); }

Three degrees_of(const Matrix& r) {
    const double side = std::hypot(r.m[0][0], r.m[1][0]);
    if (side < 1e-9) return {std::atan2(-r.m[1][2], r.m[1][1]) / kRadian, std::atan2(-r.m[2][0], side) / kRadian, 0};
    return {std::atan2(r.m[2][1], r.m[2][2]) / kRadian, std::atan2(-r.m[2][0], side) / kRadian, std::atan2(r.m[1][0], r.m[0][0]) / kRadian};
}

Matrix read_matrix(const json& rows) {
    Matrix a;
    for (int i = 0; i < 4; ++i) for (int k = 0; k < 4; ++k) a.m[i][k] = rows.at(i).at(k).get<double>();
    return a;
}

Matrix place(const json& told) {   // {"matrix": 3 x 3, "place": 3}; nothing told: as it lies
    Matrix a;
    if (!told.is_object()) return a;
    for (int i = 0; i < 3; ++i) {
        for (int k = 0; k < 3; ++k) a.m[i][k] = told.at("matrix").at(i).at(k).get<double>();
        a.m[i][3] = told.at("place").at(i).get<double>();
    }
    return a;
}

json known(const std::map<std::string, json>& all, const std::string& name) {
    const auto found = all.find(name);
    return found == all.end() ? json() : found->second;
}

std::string text_of(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + file.filename().string());
    return {std::istreambuf_iterator<char>(in), {}};
}

json written(const ByHand& h) {
    json out{{"matrix", nullptr}, {"from", h.from}, {"scale", rounded(h.scale, 1e5)}, {"air_mm", rounded(h.air, 100)}, {"order", h.order}, {"centre", h.centre}};
    if (h.moved()) {
        const auto m = h.matrix();
        out["matrix"] = json::array();
        for (const auto& row : m.m) out["matrix"].push_back({row[0], row[1], row[2], row[3]});
    }
    for (int i = 0; i < 3; ++i) {
        out["move_mm"].push_back(rounded(h.move[i] * 1000, 1000));
        out["turn_deg"].push_back(rounded(h.turn[i], 1000));
    }
    return out;
}

// Where the member `key` of the outermost object stands in the text: from its first quote to the end of its value.
std::optional<std::pair<std::size_t, std::size_t>> member(const std::string& text, const std::string& key) {
    int depth = 0;
    std::optional<std::size_t> from;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '"') {
            const auto begin = i++;
            while (i < text.size() && text[i] != '"') i += text[i] == '\\' ? 2 : 1;
            if (depth == 1 && !from && text.compare(begin + 1, i - begin - 1, key) == 0) {
                const auto after = text.find_first_not_of(" \t\r\n", i + 1);
                if (after != std::string::npos && text[after] == ':') from = begin;
            }
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']' || c == ',') {
            if (from && depth == 1) return std::pair{*from, text.find_last_not_of(" \t\r\n", i - 1) + 1};
            if (c != ',') --depth;
        }
    }
    return std::nullopt;
}

}  // namespace

Matrix operator*(const Matrix& a, const Matrix& b) {
    Matrix out;
    for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 4; ++k) {
            out.m[i][k] = 0;
            for (int j = 0; j < 4; ++j) out.m[i][k] += a.m[i][j] * b.m[j][k];
        }
    return out;
}

Matrix inverse(const Matrix& a) {
    const auto& m = a.m;
    const auto minor = [&](int r, int c) {
        const int r1 = (r + 1) % 3, r2 = (r + 2) % 3, c1 = (c + 1) % 3, c2 = (c + 2) % 3;
        return m[r1][c1] * m[r2][c2] - m[r1][c2] * m[r2][c1];
    };
    const double all = m[0][0] * minor(0, 0) + m[0][1] * minor(0, 1) + m[0][2] * minor(0, 2);
    if (std::abs(all) < 1e-18) throw std::runtime_error("a place that is flat");
    Matrix out;
    for (int i = 0; i < 3; ++i) for (int k = 0; k < 3; ++k) out.m[i][k] = minor(k, i) / all;
    for (int i = 0; i < 3; ++i) out.m[i][3] = -(out.m[i][0] * m[0][3] + out.m[i][1] * m[1][3] + out.m[i][2] * m[2][3]);
    return out;
}

Three at(const Matrix& a, const Three& p) {
    Three out;
    for (int i = 0; i < 3; ++i) out[i] = a.m[i][0] * p[0] + a.m[i][1] * p[1] + a.m[i][2] * p[2] + a.m[i][3];
    return out;
}

Matrix mirrored(const Matrix& a) {
    Matrix out = a;
    for (int i = 0; i < 4; ++i) if (i) out.m[0][i] = -a.m[0][i], out.m[i][0] = -a.m[i][0];
    return out;
}

bool is_right(const std::string& node) { return node.ends_with(kRight); }
std::string piece_of(const std::string& node) { return node.substr(0, node.find('|')); }

bool ByHand::moved() const { return move != Three{} || turn != Three{} || scale != 1; }

Matrix ByHand::matrix() const {
    Matrix there, size, back;
    for (int i = 0; i < 3; ++i) there.m[i][3] = move[i] + centre[i], size.m[i][i] = scale, back.m[i][3] = -centre[i];
    return there * turned(turn) * size * back;
}

void ByHand::turn_by(const Three& axis, double degrees) { turn = degrees_of(about(axis, degrees) * turned(turn)); }

Fitted read_fitted(const std::filesystem::path& file) {
    Fitted out;
    const auto all = json::parse(text_of(file));
    for (const auto& [name, to] : {std::pair{"places", &out.places}, {"held", &out.held}})
        if (const auto told = all.find(name); told != all.end() && told->is_object()) for (const auto& [piece, value] : told->items()) (*to)[piece] = value;
    for (const auto& [piece, value] : out.places) place(value);   // a file that is wrong is heard of here
    for (const auto& [piece, value] : out.held) place(value.value("from", json()));
    return out;
}

Hands read_hands(const std::filesystem::path& pieces) {
    Hands out;
    const auto all = json::parse(text_of(pieces));
    const auto told = all.find("by_hand");
    if (told == all.end() || !told->is_object()) return out;
    for (const auto& [piece, one] : told->items()) {
        ByHand h;
        h.air = one.value("air_mm", 0.);
        h.order = one.value("order", 0);
        h.from = one.value("from", json());
        h.centre = one.value("centre", Three{});
        if (const auto rows = one.find("matrix"); rows != one.end() && rows->is_array()) {   // it alone counts: the numbers are read out of it
            auto m = read_matrix(*rows);
            const auto there = at(m, h.centre);
            const double scale = std::cbrt(m.m[0][0] * (m.m[1][1] * m.m[2][2] - m.m[1][2] * m.m[2][1]) - m.m[0][1] * (m.m[1][0] * m.m[2][2] - m.m[1][2] * m.m[2][0]) + m.m[0][2] * (m.m[1][0] * m.m[2][1] - m.m[1][1] * m.m[2][0]));
            if (!(scale > 0)) throw std::runtime_error(piece + " of by_hand has a matrix that is no move, turn and scale");
            for (auto& row : m.m) for (auto& v : row) v /= scale;
            const auto turn = degrees_of(m);
            for (int i = 0; i < 3; ++i) h.move[i] = rounded(there[i] - h.centre[i], 1e7), h.turn[i] = rounded(turn[i], 1e5);
            h.scale = rounded(scale, 1e6);
        }
        if (!h.empty()) out[piece] = h;
    }
    return out;
}

void write_hands(const std::filesystem::path& pieces, const Hands& hands) {
    const auto text = text_of(pieces);   // as it is now: others write in it too
    const auto was = json::parse(text);
    if (!was.is_object()) throw std::runtime_error("pieces.json is no table");
    const std::string line = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::string own;
    for (const auto& [piece, h] : hands) if (!h.empty()) own += (own.empty() ? "" : ",") + line + "    " + json(piece).dump() + ": " + written(h).dump();
    if (!own.empty()) own = "\"by_hand\": {" + own + line + "  }";
    auto now = text;
    if (const auto there = member(text, "by_hand")) {
        auto [from, to] = *there;
        if (own.empty()) {   // with the comma it had
            const auto before = text.find_last_not_of(" \t\r\n", from - 1), after = text.find_first_not_of(" \t\r\n", to);
            if (text[before] == ',') from = before;
            else if (text[after] == ',') to = after + 1;
        }
        now.replace(from, to - from, own);
    } else if (!own.empty()) {
        const auto last = text.find_last_not_of(" \t\r\n", text.find_last_of('}') - 1) + 1;
        now.insert(last, (was.empty() ? "" : ",") + line + "  " + own);
    }
    if (now == text) return;
    auto without = was, check = json::parse(now);
    without.erase("by_hand");
    check.erase("by_hand");
    if (without != check) throw std::runtime_error("pieces.json could not be written without touching another line");
    auto beside = pieces;
    beside += ".new";
    {
        std::ofstream out(beside, std::ios::binary);
        out << now;
        if (!out.flush()) throw std::runtime_error("cannot write " + beside.filename().string());
    }
    std::filesystem::rename(beside, pieces);
}

// Where the mesh of the piece lies now, seen from the high: the place the command wrote, with what it was told to hold; of a soft piece only what was done to its mesh.
static Matrix lies(const Fitted& fitted, const std::string& piece) {
    if (const auto put = known(fitted.places, piece); put.is_object()) return place(put);
    const auto held = known(fitted.held, piece);
    return held.is_object() && held.contains("matrix") && held["matrix"].is_array() ? read_matrix(held["matrix"]) : Matrix();
}

static json machine_place(const Fitted& fitted, const std::string& piece) {   // before the hand
    const auto held = known(fitted.held, piece);
    return held.is_object() ? held.value("from", json()) : known(fitted.places, piece);
}

ByHand fresh(const Fitted& fitted, const std::string& piece, const Three& centre_now) {
    ByHand h;
    h.from = machine_place(fitted, piece);
    h.centre = at(place(h.from) * inverse(lies(fitted, piece)), centre_now);
    for (auto& v : h.centre) v = rounded(v, 1e5);
    return h;
}

Matrix shift(const Fitted& fitted, const std::string& piece, const ByHand* hand) {
    const auto before = place(hand ? hand->from : machine_place(fitted, piece));
    return (hand ? hand->matrix() * before : before) * inverse(lies(fitted, piece));
}

std::string held_names(const Hands& hands) {
    std::string out;
    for (const auto& [piece, h] : hands) if (h.moved()) out += (out.empty() ? "" : ",") + piece;
    return out;
}

Three to_glb(const Three& p) { return {p[0], p[2], -p[1]}; }
Three from_glb(const Three& p) { return {p[0], -p[2], p[1]}; }

Matrix to_glb(const Matrix& a) {
    static const Matrix axes{{{1, 0, 0, 0}, {0, 0, 1, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}}}, back{{{1, 0, 0, 0}, {0, 0, -1, 0}, {0, 1, 0, 0}, {0, 0, 0, 1}}};
    return axes * a * back;
}

}  // namespace catalog::tailor
