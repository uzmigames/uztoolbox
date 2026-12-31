// write_png keeps no alpha. Not packed: one block of the file after the other.
void write_png_with_alpha(const fs::path& file, const Picture& p) {
    const auto big = [](std::string& to, std::uint32_t v) { for (int k = 24; k >= 0; k -= 8) to += static_cast<char>(v >> k & 255); };
    std::string lines, out = "\x89PNG\r\n\x1a\n", head, body = "\x78\x01";
    for (int y = 0; y < p.height; ++y) lines += '\0', lines.append(reinterpret_cast<const char*>(&p.rgba[std::size_t(y) * p.width * 4]), std::size_t(p.width) * 4);
    std::uint32_t a = 1, b = 0;
    for (const unsigned char c : lines) a = (a + c) % 65521, b = (b + a) % 65521;
    for (std::size_t at = 0; at < lines.size(); at += 65535) {
        const auto size = static_cast<std::uint16_t>(std::min<std::size_t>(65535, lines.size() - at)), other = static_cast<std::uint16_t>(~size);
        body += static_cast<char>(at + size == lines.size());
        for (const auto v : {size, other}) body += static_cast<char>(v & 255), body += static_cast<char>(v >> 8);
        body.append(lines, at, size);
    }
    big(body, b << 16 | a);
    big(head, p.width), big(head, p.height);
    head += std::string("\x08\x06\0\0\0", 5);   // 8 bits, RGBA
    const auto part = [&](const char* name, const std::string& data) {
        const std::string all = name + data;
        std::uint32_t crc = ~0u;
        for (const unsigned char c : all) { crc ^= c; for (int k = 0; k < 8; ++k) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0); }
        big(out, static_cast<std::uint32_t>(data.size())), out += all, big(out, ~crc);
    };
    part("IHDR", head), part("IDAT", body), part("IEND", "");
    std::ofstream(file, std::ios::binary).write(out.data(), static_cast<std::streamsize>(out.size()));
}

// The hues: the formula on the card against paint of the same colour, the paint as it is without a hue, files that cannot be read, and what is remembered.
void test_hues(const fs::path& work) {
    const auto root = work / "hues";
    const auto folder = root / "SmartMaterials/Hues";
    fs::create_directories(folder);
    const auto make_hues = [&] {   // 1: blue everywhere. 2: blue in the shadow, green in the light. 3: blue and rougher. 4: blue that glows
        json hues = json::array();
        Picture strips{kHueSteps, kHueRows, std::vector<std::uint8_t>(std::size_t{kHueSteps} * kHueRows * 4)};
        const char* names[] = {"Plain Blue", "Two Lights", "Dull Blue", "Lamp Blue"};
        for (int n = 1; n <= 4; ++n) {
            hues.push_back({{"number", n}, {"name", names[n - 1]}, {"name_pt", ""}, {"family", "blue"}, {"kind", "plain"}, {"swatch", "#1414c8"}, {"points", json::array()}});
            for (int x = 0; x < kHueSteps; ++x) {
                const bool green = n == 2 && x >= 32;
                const std::uint8_t row[2][4] = {{20, std::uint8_t(green ? 200 : 20), std::uint8_t(green ? 20 : 200), std::uint8_t(n == 4 ? 128 : 0)}, {std::uint8_t(n == 3 ? 160 : 128), 128, 0, 255}};
                for (int k = 0; k < 2; ++k) std::copy_n(row[k], 4, &strips.rgba[(std::size_t((n - 1) * 2 + k) * kHueSteps + x) * 4]);
            }
        }
        write_png_with_alpha(folder / "hues.png", strips);   // the alpha is the glow of a step
        write(folder / "hues.json", json{{"schema", "uz.hues/1"}, {"steps", 64}, {"families", {{{"id", "blue"}, {"name", "Blue"}, {"name_pt", "Azul"}}}}, {"hues", hues}}.dump());
    };
    make_hues();
    const auto flat = [&](const fs::path& file, std::array<std::uint8_t, 4> c) {
        Picture p{8, 8, {}};
        for (int i = 0; i < 64; ++i) p.rgba.insert(p.rgba.end(), c.begin(), c.end());
        fs::create_directories(file.parent_path());
        write_png(file, p);
    };
    const auto most = [](const Picture& a, const Picture& b) {   // the farthest of all points
        if (a.rgba.size() != b.rgba.size()) return 999;
        int d = 0;
        for (std::size_t i = 0; i < a.rgba.size(); ++i) d = std::max(d, std::abs(int(a.rgba[i]) - int(b.rgba[i])));
        return d;
    };

    const auto table = read_hues(folder);
    CHECK(table.hues.size() == 4 && table.find(2)->name == "Two Lights" && !table.find(0) && !table.find(5) && table.families.size() == 1);
    CHECK(table.find(2)->dark[2] == 200 && table.find(2)->light[1] == 200);
    CHECK(about(middle_light({.1f, .2f, .9f}), .2f) && middle_light({}) == 0);

    {   // the formula
        write_glb(work / "green.glb", {20, 200, 20});
        write_glb(work / "grey.glb", {90, 90, 90});   // no red: flesh is told by the paint, and keeps its wet shine under a hue
        Renderer r;
        const auto seen = [&](const char* file) {
            r.open(load_glb(work / file), true);
            View v;
            v.camera.frame(r.model()->box, Side::Front);
            r.draw(v, 200, 150);
            return r.read_back(r.drawn());
        };
        const auto blue = seen("blue.glb"), green = seen("green.glb"), grey = seen("grey.glb");
        r.hues().take(r, table);
        const float middle = r.model()->materials[0].middle;
        CHECK(about(middle, linear_colour(90), 2e-3f));
        View v;
        v.camera.frame(r.model()->box, Side::Front);
        const auto dyed = [&](int hue, float mid, const fs::path& mask = {}) {
            r.dye({Dyeing{mask, {unsigned(hue), 0, 0, 0}, {mid, 1, 1, 1}}});
            ++v.dyed;
            r.draw(v, 200, 150);
            return r.read_back(r.drawn());
        };
        CHECK(most(grey, dyed(0, middle)) == 0);           // hue 0 is the paint, to the byte
        CHECK(most(blue, dyed(1, middle)) <= 1);           // a hue of one colour is that paint
        CHECK(most(blue, dyed(2, middle * 4)) <= 1);       // two stops under the middle: the shadow of the strip
        CHECK(most(green, dyed(2, middle / 4)) <= 1);
        const auto rough = dyed(3, middle), glowing = dyed(4, middle);
        CHECK(most(blue, rough) > 0 && at(glowing, 100, 75).b > at(blue, 100, 75).b + 5);
        flat(root / "none.png", {0, 0, 0, 0});
        flat(root / "half.png", {128, 0, 0, 0});
        flat(root / "full.png", {255, 0, 0, 0});
        CHECK(most(grey, dyed(1, middle, root / "none.png")) <= 1 && most(blue, dyed(1, middle, root / "full.png")) <= 1);
        const auto half = at(dyed(1, middle, root / "half.png"), 100, 75);
        CHECK(half.r > at(blue, 100, 75).r + 20 && half.b > at(grey, 100, 75).b + 20);
        CHECK(throws([&] { dyed(1, middle, root / "lost.png"); }));
        r.dye({});
        ++v.dyed;
        r.draw(v, 200, 150);
        CHECK(r.read_back(r.drawn()).rgba == grey.rgba);
    }

    {   // which rows there are
        DyeSheet sheet;
        sheet.materials["Body"] = {"body.png", {{"Coat", .2f}, {"Skin", .1f}}};
        sheet.variants["Grey"]["Body"] = {"grey.png", {{"Coat", .5f}}};
        const std::vector<DyePart> parts{{"Body", "", "", .2f}, {"preview_Eyes", "", "", .1f}, {"Mane", "", "", .1f}, {"Saddle_Moon", "saddle", "Moon", .3f}, {"Bare", "", "", 0}};
        const auto rows = dye_rows(parts, sheet, "");
        CHECK(rows.size() == 4 && rows[0].key() == "Coat" && rows[2].key() == "Mane" && rows[3].key() == "Saddle.Saddle Moon" && rows[3].worn == "Moon");
        CHECK(dye_rows(parts, sheet, "Grey").size() == 3 && dye_rows(parts, sheet, "Grey")[0].places[0].mask == "grey.png");
        const auto dyes = dyeings(5, rows, {{"Skin", 3}});
        CHECK(dyes.size() == 5 && dyes[0].hues[1] == 3 && dyes[0].hues[0] == 0 && about(dyes[0].middles[1], .1f) && dyeings(5, rows, {}).empty());
    }

    // in the program: chosen, on the picture, and there again after a new start
    const auto glb = root / "Pipeline/panel/cache/glb";
    fs::create_directories(glb);
    fs::copy_file(work / "red.glb", glb / "one.glb", fs::copy_options::overwrite_existing);
    write(root / "Pipeline/panel/cache/catalog.json", index_of({entry("Creatures/Demons/First", "First", 50, {listed("00-Body", "Pipeline/panel/cache/glb/one.glb", 60, 2)})}));
    const auto start = [&](App& app) {
        app.read_index();
        app.remember(root / "view.json", true);
        app.open("Creatures/Demons/First");
    };
    const auto calm = [](App& app) { Hand hand(app); hand.settle(); auto& r = app.renderer(); const auto p = r.read_back(r.drawn()); return at(p, p.width / 2, p.height / 2); };
    {
        App app(root, nullptr, 1);
        start(app);
        const auto red = calm(app);
        CHECK(red.r > red.b + 50);
        CHECK(!app.set_hues("Tail=1").empty() && !app.set_hues("Body=9").empty() && !app.set_hues("Body").empty());
        CHECK(app.set_hues("body=1").empty());
        const auto blue = calm(app);
        CHECK(blue.b > blue.r + 50);
        app.pick_hue("Body");
        calm(app);   // the palette is drawn
    }
    {
        App app(root, nullptr, 1);
        start(app);
        const auto blue = calm(app);
        CHECK(blue.b > blue.r + 50);
        write(root / "Creatures/Demons/First/Docs/dye/dye.json", "{\"schema\": \"uz.dye/1\", ");   // half written
        app.use_areas({});
        CHECK(app.set_hues("all=0").empty());
        const auto red = calm(app);
        CHECK(red.r > red.b + 50);
    }
    fs::remove_all(root / "Creatures/Demons/First/Docs");
    write(folder / "hues.json", "{}");
    CHECK(throws([&] { read_hues(folder); }) && throws([&] { read_hues(root / "nowhere"); }) && throws([&] { read_dye(folder / "hues.json"); }));
    {
        App app(root, nullptr, 1);   // without a list everything is as painted, and one line says so
        start(app);
        const auto red = calm(app);
        CHECK(red.r > red.b + 50 && !app.set_hues("body=1").empty() && !app.hues_wrong().empty());
    }
}
