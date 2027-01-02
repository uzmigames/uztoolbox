// Relief of a surface for each pixel (relief.hlsli): what the file tells, sixteen bits of it, and one clean step of which geometry says where everything has to be seen.
void test_relief(const fs::path& work) {
    const std::uint8_t deep[] = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 4, 0, 0, 0, 1, 16, 0, 0, 0, 0, 140, 199, 140, 82, 0, 0, 0, 17, 73, 68, 65, 84, 120, 156, 99,
                                 96, 96, 96, 96, 108, 96, 248, 255, 31, 0, 5, 11, 2, 128, 120, 134, 177, 235, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130};   // 0, 1, 32768, 65535
    const auto fine = read_height(deep, sizeof deep);
    CHECK(fine.width == 4 && fine.height == 1 && fine.rgba.size() == 16);
    const auto value = [&](int i) { return fine.rgba[i * 4] | fine.rgba[i * 4 + 1] << 8; };
    CHECK(value(0) == 0 && value(1) == 1 && std::abs(value(2) - 32768) <= 1 && value(3) == 65535);   // the converter of Windows rounds up by one

    // the front of the box is 1 m wide: its left half is the surface, its right half 10 cm in; the colour turns from red to green at .7 of the width, on the low floor
    const auto halves = [&](const char* name, float at, std::array<std::uint8_t, 3> left, std::array<std::uint8_t, 3> right) {
        Picture p{256, 256, {}};
        for (int i = 0; i < 256 * 256; ++i) { const auto& c = i % 256 < at * 256 ? left : right; p.rgba.insert(p.rgba.end(), {c[0], c[1], c[2], 255}); }
        write_png(work / name, p);
        std::ifstream in(work / name, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(in)), {});
    };
    const auto height = halves("step-height.png", .5f, {255, 255, 255}, {0, 0, 0}), colour = halves("step-colour.png", .7f, {200, 20, 20}, {20, 200, 20});
    const auto made = [&](const char* name, const json& relief) {
        write_changed(work / "bare.glb", work / name, [&](json& doc) {
            auto& views = doc["bufferViews"];
            const auto from = views.back()["byteOffset"].get<std::size_t>();
            views.back()["byteLength"] = height.size();
            views.push_back({{"buffer", 0}, {"byteOffset", from + height.size()}, {"byteLength", colour.size()}});
            for (const auto back : {2, 1}) {
                doc["images"].push_back({{"bufferView", views.size() - back}, {"mimeType", "image/png"}});
                doc["textures"].push_back({{"source", doc["images"].size() - 1}});
            }
            doc["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"]["index"] = 2;
            if (!relief.is_null()) doc["materials"][0]["extras"]["relief"] = relief;
        }, height + colour);
        return work / name;
    };
    const auto told = [](double depth, int picture = 1) { return json{{"height", picture}, {"depth", depth}}; };
    const auto stepped = made("step.glb", told(10)), plain = made("plain.glb", nullptr);
    const auto model = load_glb(stepped);
    CHECK(model.materials[0].relief.height == 1 && about(model.materials[0].relief.depth, 10) && model.images[1].texel == Texel::Height);
    CHECK(load_glb(plain).materials[0].relief.height == -1);
    CHECK(throws([&] { load_glb(made("step-none.glb", told(0))); }) && throws([&] { load_glb(made("step-where.glb", told(10, 9))); }) && throws([&] { load_glb(made("step-same.glb", told(10, 2))); }));

    Renderer r;
    View v;
    const auto seen = [&](const fs::path& file, float yaw, unsigned maps) {
        r.open(load_glb(file), true);
        v.camera.frame(r.model()->box, Side::Front);
        v.camera.yaw = yaw;
        v.maps = maps;
        r.draw(v, 800, 600);
        return r.read_back(r.drawn());
    };
    const auto on = [&](const Picture& p, float across) { const auto at_ = v.camera.place({across - .5f, 1, .5f}, 800.f / 600); return at(p, static_cast<int>(at_.x * 800), static_cast<int>(at_.y * 600)); };
    const auto green = [](Pixel c) { return c.g > c.r + 20; };
    const auto red = [](Pixel c) { return c.r > c.g + 20; };
    constexpr float kSide = 1.0471976f;   // 60 degrees: 10 cm deep are 17.3 cm aside
    const auto flat = seen(plain, kSide, MapAll), off = seen(stepped, kSide, MapAll & ~MapHeight), from_low = seen(stepped, kSide, MapAll);
    CHECK(flat.rgba == off.rgba);                                                 // without it, and switched off, a model looks as it always did
    CHECK(red(on(flat, .68f)) && green(on(flat, .72f)));
    CHECK(red(on(from_low, .85f)) && green(on(from_low, .90f)));                  // .7 + .173
    int dark = 0;
    for (float x = .51f; x < .85f; x += .004f) dark += on(from_low, x).r < on(flat, .6f).r * 7 / 10;
    CHECK(dark == 0);                                                             // the wall of the step does not shade itself
    const auto from_high = seen(stepped, -kSide, MapAll);
    CHECK(red(on(from_high, .48f)) && green(on(from_high, .56f)));                // .7 - .173: what lies close behind the step is hidden
    CHECK(seen(plain, -kSide, MapAll).rgba == seen(stepped, -kSide, MapAll & ~MapHeight).rgba);
    if (dark) std::printf("%d places of the wall are dark\n", dark);
}
