// A paint that is being made: what its folder tells, the steps of the bar, what is new in a version, and its maps on the open model without a new GLB.
void test_paint(const fs::path& work) {
    const auto root = work / "paint";
    const std::string place = "Creatures/Demons/First/Temp/paint/Body/work";
    const auto folder = root / place;
    const auto flat = [](const fs::path& file, int size, std::array<std::uint8_t, 3> left, std::array<std::uint8_t, 3> right) {   // two halves
        Picture p{size, size, {}};
        for (int i = 0; i < size * size; ++i) { const auto& c = i % size < size / 2 ? left : right; p.rgba.insert(p.rgba.end(), {c[0], c[1], c[2], 255}); }
        fs::create_directories(file.parent_path());
        write_png(file, p);
    };
    const auto version = [&](int n, std::vector<std::string> done, std::array<std::uint8_t, 3> left, std::array<std::uint8_t, 3> right, bool whole = false) {
        char name[8];
        std::snprintf(name, sizeof name, "%03d", n);
        for (const auto& to : {folder / "progress" / name, folder / "progress/steps" / name}) {
            json told{{"done", done}, {"total", 2}};
            if (whole) told["export"] = true;
            fs::create_directories(to);
            write(to / "progress.json", told.dump());
            flat(to / "Body_BaseColor.png", to.parent_path().filename() == "steps" ? 8 : 16, left, right);
        }
        if (n > 2) for (const auto& old : fs::directory_iterator(folder / "progress")) if (const auto o = old.path().filename().string(); o != "steps" && std::stoi(o) < n - 1) fs::remove_all(old.path());   // the two newest stay
    };
    constexpr std::array<std::uint8_t, 3> blue{20, 20, 200}, green{20, 200, 20}, grey{153, 153, 153};

    {   // the folder
        CHECK(read_paint(root / "nowhere", "Body").versions.empty());
        version(1, {"Skin"}, grey, green);
        fs::create_directories(folder / "progress/002");   // half written: without its colour
        const auto one = read_paint(folder, "Body");
        CHECK(one.versions.size() == 1 && one.versions[0].number == 1 && one.versions[0].done == std::vector<std::string>{"Skin"} && one.versions[0].total == 2 && !one.versions[0].finished());
        CHECK(!one.versions[0].folder.empty() && !one.versions[0].kept.empty() && one.versions[0].time > 0);
        version(2, {"Skin", "Horn"}, blue, green);
        version(3, {"Skin", "Horn"}, blue, blue, true);
        const auto three = read_paint(folder, "Body");
        CHECK(three.versions.size() == 3 && three.versions[0].folder.empty() && !three.versions[0].kept.empty() && three.versions[1].finished() && !three.versions[1].whole && three.versions[2].whole);

        const auto second = load_paint(three.versions[1], "Body", &three.versions[0]);   // the left half is new
        CHECK(second.base.width > 0 && second.normal.width == 0 && std::abs(second.share - .5f) < .1f);
        const auto& f = second.fresh;
        CHECK(f.width > 0 && at(f, f.width / 4, f.height / 2).r > 200 && at(f, f.width * 3 / 4 + 1, f.height / 2).r < 50);
        CHECK(load_paint(three.versions[1], "Body", nullptr).base.width > 0 && throws([&] { load_paint(three.versions[1], "Head", nullptr); }));
        const double last = three.versions[2].time;
        CHECK(!paint_gives_way(three, last - 5, true, last + 1) && !paint_gives_way(three, last + 90, false, last + 91) && paint_gives_way(three, last + 90, true, last + 91) && !paint_gives_way(three, last + 5, true, last + 6));
        auto half = three;
        half.versions.pop_back(), half.versions.back().done.pop_back();
        half.told = half.versions.back().time;
        CHECK(!paint_gives_way(half, half.told + 5, true, half.told + 6) && paint_gives_way(half, half.told + 5, true, half.told + 5000));

        half.now = "Horn";   // what the panel says of it
        CHECK(paint_doing(half, half.told + 65) == "Horn, 1:05" && paint_doing(half, half.told + 1000).empty());
        half.now = "";
        CHECK(paint_doing(half, half.told + 4) == "the next material is made ready, 0:04");
        half.waiting = {"Horn"};
        CHECK(paint_doing(half, half.told) == "Horn is painted, its look comes, 0:00");
        write(folder / "progress/now.json", R"({"now": "", "painted": ["Horn"], "export": true})");
        const auto laid = read_paint(folder, "Body");
        CHECK(laid.told > 0 && paint_doing(laid, laid.told) == "Horn comes onto the model, 0:00");
        write(folder / "progress/now.json", R"({"now": "", "painted": [], "export": false})");
        const auto rests = read_paint(folder, "Body");
        CHECK(paint_doing(rests, rests.told + 1).empty());
    }

    {   // the steps
        Timeline line;
        CHECK(line.at() == -1 && !line.tick(5));
        line.grow(3);
        CHECK(line.at() == 2 && line.following());
        line.go(0);
        line.grow(4);
        CHECK(line.at() == 0 && !line.following());
        line.play();
        CHECK(line.playing() && line.tick(line.pace + .01) && line.at() == 1);
        line.pause();
        CHECK(!line.tick(9) && line.at() == 1);
        line.play();
        for (int i = 0; i < 9; ++i) line.tick(line.pace + .01);
        CHECK(line.at() == 3 && line.following() && !line.playing());
        line.go(-5);
        CHECK(line.at() == 0);
        line.live();
        CHECK(line.at() == 3 && line.following());
        CHECK(fresh_light(fresh_seconds + .1) == 0 && fresh_light(fresh_seconds / 4) > .3f);

        PaintState a, b;
        a.versions.resize(2), b.versions.resize(1);
        a.versions[0].time = 1, b.versions[0].time = 2, a.versions[1].time = 3;
        const auto moments = paint_moments({a, b});
        CHECK(moments.size() == 3 && moments[1].set == 1 && paint_at(moments, 0, 2) == (std::vector<int>{0, -1}) && paint_at(moments, 2, 2) == (std::vector<int>{1, 0}));
    }

    // in the program: the next version comes by itself, its new half stands out for a moment, the bar goes back, and a preview with maps of its own takes over
    fs::remove_all(folder / "progress");
    const auto glb = root / "Pipeline/panel/cache/glb";
    fs::create_directories(glb);
    fs::copy_file(work / "red.glb", glb / "one.glb", fs::copy_options::overwrite_existing);
    auto model = listed("00-Body", "Pipeline/panel/cache/glb/one.glb", 60, 2);
    model["paints"] = json::array({{{"folder", place}, {"set", "Body"}}});
    write(root / "Pipeline/panel/cache/catalog.json", index_of({entry("Creatures/Demons/First", "First", 50, {model})}));
    App app(root, nullptr, 1);
    app.read_index();
    app.remember(root / "view.json", true);
    app.open("Creatures/Demons/First");
    Hand hand(app);
    const auto middle = [&] { auto& r = app.renderer(); const auto p = r.read_back(r.drawn()); return at(p, p.width / 2, p.height / 2); };
    const auto until = [&](auto seen) {   // in a second or two; as the window draws
        for (int i = 0; i < 400; ++i) {
            app.poll();
            hand.frame(.016f);
            if (seen(middle())) return true;
            Sleep(10);
        }
        return false;
    };
    hand.settle();
    const auto red = middle();
    CHECK(red.r > red.b + 50);
    const auto* open = app.renderer().model();
    version(1, {"Skin"}, blue, blue);
    CHECK(until([](auto c) { return c.b > c.r + 50; }));
    version(2, {"Skin", "Horn"}, green, green);
    CHECK(until([](auto c) { return c.r > c.b + 60 && c.r > 110; }));        // orange while it is new
    CHECK(until([](auto c) { return c.g > c.r + 50 && c.g > c.b + 50; }));
    CHECK(app.renderer().model() == open);                                     // the same GLB all the time
    hand.key(ImGuiKey_Home);
    CHECK(until([](auto c) { return c.b > c.r + 50 && c.b > c.g + 50; }));
    version(3, {"Skin", "Horn"}, red.r > 0 ? grey : blue, grey, true);          // who looks back is not pulled on
    for (int i = 0; i < 80; ++i) { app.poll(); hand.frame(.016f); Sleep(10); }
    for (int i = 0; i < 200; ++i) { app.poll(); hand.frame(.016f); Sleep(10); CHECK(middle().b > middle().g + 50); }   // nor does it stand out anew when its large maps are cleared away
    hand.key(ImGuiKey_End);
    CHECK(until([](auto c) { return std::abs(int(c.r) - int(c.b)) < 30 && std::abs(int(c.r) - int(c.g)) < 30; }));
}
