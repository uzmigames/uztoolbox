// "ajustar": the owner moves a piece of a set by hand, the command lays the rest out round it. The command here is a stand-in that writes down what it was told.

static bool near_to(const tailor::Three& a, const tailor::Three& b, double most = 1e-6) {
    return std::abs(a[0] - b[0]) < most && std::abs(a[1] - b[1]) < most && std::abs(a[2] - b[2]) < most;
}

static std::string all_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// A mesh a node: boxes, given by their middle and their size in the axes of the file (up +Y, front +Z).
static void write_boxes(const fs::path& file, const std::vector<std::tuple<std::string, std::array<float, 3>, std::array<float, 3>>>& boxes) {
    std::string bytes;
    json views = json::array(), accessors = json::array(), meshes = json::array(), nodes = json::array(), scene = json::array();
    const auto put = [&](const auto& what, int target, int type, const char* shape, std::size_t count, json more) {
        const std::size_t from = bytes.size();
        bytes.append(reinterpret_cast<const char*>(what.data()), what.size() * sizeof(what[0]));
        views.push_back({{"buffer", 0}, {"byteOffset", from}, {"byteLength", bytes.size() - from}, {"target", target}});
        more.update({{"bufferView", views.size() - 1}, {"componentType", type}, {"count", count}, {"type", shape}});
        accessors.push_back(more);
        return accessors.size() - 1;
    };
    for (const auto& [name, middle, size] : boxes) {
        std::vector<float> points, normals;
        std::vector<std::uint32_t> corners;
        for (int axis = 0; axis < 3; ++axis)
            for (int side : {-1, 1}) {
                const auto first = static_cast<std::uint32_t>(points.size() / 3);
                const int u = (axis + 1) % 3, v = (axis + 2) % 3;
                for (auto [a, b] : {std::pair{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}) {
                    float p[3], n[3] = {};
                    p[axis] = middle[axis] + side * size[axis] / 2, p[u] = middle[u] + a * size[u] / 2, p[v] = middle[v] + b * size[v] / 2;
                    n[axis] = static_cast<float>(side);
                    points.insert(points.end(), p, p + 3), normals.insert(normals.end(), n, n + 3);
                }
                for (std::uint32_t k : side > 0 ? std::array{0u, 1u, 2u, 0u, 2u, 3u} : std::array{0u, 2u, 1u, 0u, 3u, 2u}) corners.push_back(first + k);
            }
        json lo = json::array(), hi = json::array();
        for (int i = 0; i < 3; ++i) lo.push_back(middle[i] - size[i] / 2), hi.push_back(middle[i] + size[i] / 2);
        const auto p = put(points, 34962, 5126, "VEC3", points.size() / 3, {{"min", lo}, {"max", hi}});
        const auto n = put(normals, 34962, 5126, "VEC3", normals.size() / 3, json::object());
        const auto i = put(corners, 34963, 5125, "SCALAR", corners.size(), json::object());
        meshes.push_back({{"name", name}, {"primitives", {{{"attributes", {{"POSITION", p}, {"NORMAL", n}}}, {"indices", i}}}}});
        scene.push_back(nodes.size());
        nodes.push_back({{"name", name}, {"mesh", meshes.size() - 1}});
    }
    auto head = json{{"asset", {{"version", "2.0"}}}, {"scene", 0}, {"scenes", {{{"nodes", scene}}}}, {"nodes", nodes}, {"meshes", meshes}, {"accessors", accessors}, {"bufferViews", views},
                     {"buffers", {{{"byteLength", bytes.size()}}}}}.dump();
    head.resize((head.size() + 3) / 4 * 4, ' ');
    const auto word = [](std::size_t value) { const auto v = static_cast<std::uint32_t>(value); return std::string(reinterpret_cast<const char*>(&v), 4); };
    write(file, "glTF" + word(2) + word(28 + head.size() + bytes.size()) + word(head.size()) + "JSON" + head + word(bytes.size()) + std::string("BIN\0", 4) + bytes);
}

static void test_adjust_numbers(const fs::path& work) {
    using namespace catalog::tailor;
    CHECK(piece_of("Tasset|right") == "Tasset" && piece_of("Tasset") == "Tasset" && is_right("Tasset|right") && !is_right("Tasset"));

    ByHand hand;
    hand.centre = {.2, 0, 1};
    CHECK(hand.empty() && hand.matrix() == Matrix{});
    hand.scale = 1.1;
    hand.turn = {0, 0, 90};
    CHECK(near_to(at(hand.matrix(), hand.centre), hand.centre));                       // it turns and grows round its middle
    CHECK(near_to(at(hand.matrix(), {.3, 0, 1}), {.2, .11, 1}));
    hand.move = {.01, .02, .03};
    CHECK(near_to(at(hand.matrix(), hand.centre), {.21, .02, 1.03}));
    CHECK(near_to(at(inverse(hand.matrix()), at(hand.matrix(), {.5, .6, .7})), {.5, .6, .7}));
    CHECK(near_to(at(mirrored(hand.matrix()), {-.3, 0, 1}), {-.21, .13, 1.03}));       // the other side does the same, seen in a mirror
    ByHand turned = hand;
    turned.turn_by({0, 0, 1}, -90);
    CHECK(near_to(turned.turn, {0, 0, 0}, 1e-4));
    CHECK(near_to(from_glb(to_glb(Three{1, 2, 3})), {1, 2, 3}) && near_to(to_glb(Three{0, -1, 0}), {0, 0, 1}));   // the front of the machine is -Y, of a GLB +Z
    CHECK(near_to(at(to_glb(hand.matrix()), to_glb(Three{.3, 0, 1})), to_glb(at(hand.matrix(), {.3, 0, 1}))));

    // The file of the set is written by others and read by people: every letter but ours stays.
    const auto file = work / "adjust-pieces.json";
    for (const std::string end : {"\n", "\r\n"}) {
        const std::string before = "{" + end + "  \"Helmet\": {\"deg\": 1.50, \"what\": \"a } and a \\\" in it\"}," + end + "  \"Tasset\": {}" + end + "}" + end;
        write(file, before);
        CHECK(read_hands(file).empty());
        hand.from = json::parse(R"({"matrix": [[1, 0, 0], [0, 1, 0], [0, 0, 1]], "place": [0.1, 0.25, 0.5]})");
        write_hands(file, {{"Tasset", hand}});
        const auto one = all_of(file);
        CHECK(one.starts_with(before.substr(0, before.find("  \"Tasset\"") + 14)));
        CHECK(json::parse(one).at("by_hand").at("Tasset").at("from") == hand.from);
        const auto again = read_hands(file);
        CHECK(again.size() == 1 && near_to(again.at("Tasset").move, hand.move) && near_to(again.at("Tasset").turn, hand.turn, 1e-4) && std::abs(again.at("Tasset").scale - 1.1) < 1e-6);
        CHECK(held_names({{"Tasset", hand}, {"Helmet", hand}, {"Boot", {}}}) == "Helmet,Tasset");
        write_hands(file, {{"Tasset", hand}, {"Helmet", hand}});
        CHECK(read_hands(file).size() == 2);
        write_hands(file, {});
        CHECK(!json::parse(all_of(file)).contains("by_hand") || json::parse(all_of(file)).at("by_hand").empty());
        CHECK(all_of(file).starts_with(before.substr(0, before.find("  \"Tasset\"") + 14)));
    }
    write(file, "{ this is no file of ours");
    bool said = false;
    try { write_hands(file, {{"Tasset", hand}}); } catch (const std::exception&) { said = true; }
    CHECK(said && all_of(file) == "{ this is no file of ours");
}

void test_adjust(const fs::path& work) {
    test_adjust_numbers(work);

    const auto root = work / "adjust";
    const std::string set = "Equipment/Plate/Tin Man";
    const auto folder = root / fs::path(set), show = folder / "Temp/high/show", pieces = folder / "Docs/scripts/pieces.json";
    fs::remove_all(root);
    fs::create_directories(show);
    fs::create_directories(folder / "Docs/scripts");
    fs::create_directories(root / "Pipeline/panel/cache");
    fs::create_directories(root / "Races/Fitting/Project");
    write(root / "Pipeline/panel/cache/catalog.json", index_of({}));
    // The helmet in the middle of the picture, the tassets well apart.
    write_boxes(show / "Whole-high.glb", {{"Helmet", {0, 1, 0}, {.5f, .5f, .5f}}, {"Tasset", {.6f, 1, 0}, {.2f, .3f, .2f}}, {"Tasset|right", {-.6f, 1, 0}, {.2f, .3f, .2f}}});
    write(pieces, "{\n  \"Helmet\": {},\n  \"Tasset\": {}\n}\n");
    write(root / "Races/Fitting/Project/dress.py", R"(import json, sys
from pathlib import Path
folder = Path(sys.argv[1])
(folder / 'told.json').write_text(json.dumps(sys.argv[1:]))
if (folder / 'fail').exists():
    print('começou\no elmo não cabe')
    sys.exit(3)
hands = json.loads((folder / 'Docs/scripts/pieces.json').read_text(encoding='utf-8')).get('by_hand', {})
held = sys.argv[sys.argv.index('--hold') + 1].split(',') if '--hold' in sys.argv else []
one = {'matrix': [[1, 0, 0], [0, 1, 0], [0, 0, 1]], 'place': [0, 0, 0]}
(folder / 'Temp/high/show/dressed.json').write_text(json.dumps({'places': {'Helmet': one, 'Tasset': one}, 'held': {n: hands[n] for n in held}}))
print('done')
)");

    App app(root, nullptr, 1);
    Hand hand(app);
    hand.settle();
    const auto finish = [&] { for (int i = 0; app.fitting() && i < 3000; ++i) Sleep(10), app.poll(); CHECK(!app.fitting()); hand.settle(); };
    const auto look = [&] {   // the picture itself, with the pointer away from it
        hand.raw_move(2, 2);
        for (int i = 0; i < 400 && (i < 8 || app.wants_frame() || app.renderer().unfinished()); ++i) hand.frame();
        const auto all = hand.read();
        std::vector<std::uint8_t> middle;
        for (int y = 120; y < 760; ++y) middle.insert(middle.end(), &all.rgba[(std::size_t(y) * all.width + 340) * 4], &all.rgba[(std::size_t(y) * all.width + 1240) * 4]);
        return middle;
    };

    app.show_adjust(set);
    hand.settle();
    CHECK(app.in_adjust() && app.renderer().model() && app.renderer().model()->objects.size() == 3);
    CHECK(!app.move_piece("Tasset", {10, 0, 0}, {0, 0, 0}, 1).empty() && app.hands().empty());   // the machine has not laid it out yet: there is no place to move it from
    CHECK(app.fit());
    CHECK(app.fitting() && !app.fit());                                                           // one at a time
    finish();
    CHECK(app.tailor_note() == "Pronto.");
    CHECK(json::parse(all_of(folder / "told.json")) == json({set, "--show"}));

    // The hand: a piece is chosen first, then pulled; without that a drag turns the camera.
    const float x = 300 + (1616 - 640) / 2.f, y = 869 / 2.f;
    hand.drag(0, x, y, x + 80, y);
    CHECK(app.hands().empty());
    app.show_adjust(set);
    hand.click(x, y);
    const auto start = look();
    hand.drag(0, x, y, x + 60, y - 20);
    CHECK(app.hands().size() == 1 && app.hands().contains("Helmet"));
    if (app.hands().contains("Helmet")) {
        const auto& helmet = app.hands().at("Helmet");
        CHECK(helmet.move[2] > .005 && std::hypot(helmet.move[0], helmet.move[1]) > .02 && helmet.scale == 1 && helmet.turn == tailor::Three{});
        CHECK(json::parse(all_of(pieces)).at("by_hand").contains("Helmet"));                       // in the file as soon as it is let go
    }
    CHECK(look() != start);
    CHECK(app.undo_move());
    CHECK(app.hands().empty() && look() == start && tailor::read_hands(pieces).empty());
    CHECK(!app.undo_move());

    // Both sides at once, held by the command, and what comes back stands where it was put.
    CHECK(app.move_piece("Nothing", {10, 0, 0}, {0, 0, 0}, 1) != "");
    CHECK(app.move_piece("Tasset", {30, 0, 100}, {0, 0, 0}, 1) == "");
    CHECK(look() != start);
    CHECK(app.fit());
    finish();
    CHECK(app.tailor_note() == "Pronto." && app.hands().contains("Tasset"));
    CHECK(json::parse(all_of(folder / "told.json")) == json({set, "--hold", "Tasset", "--show"}));

    // It fails: its last line is shown, and what was done by hand stays.
    write(folder / "fail", "");
    CHECK(app.fit());
    finish();
    CHECK(app.tailor_note().ends_with("elmo não cabe") && app.hands().contains("Tasset"));

    app.leave_adjust();
    hand.settle();
    CHECK(!app.in_adjust());
}
