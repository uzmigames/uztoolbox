// Where one sees through a body. Two pictures with different backgrounds differ where the background is seen; it is counted where the same view without relief shows body for `inside` pixels to every side.
// At the outline a relief may take pixels away, as deep as it is: what it took there comes back as `edge`.
struct SeenThrough { int holes = 0, edge = 0, body = 0, x = -1, y = -1; Picture with, without; };
SeenThrough seen_through(Renderer& r, View v, int width, int height, float deep, bool moves) {
    Studio dark, bright;
    dark.lamps = {{false, {.3f, .5f, .8f}, {20, 20}, 3, {1, 1, 1}, 4, 1}};
    dark.rounds = 2;
    bright = dark;
    dark.middle = dark.edge = {0, 0, 0};
    bright.middle = bright.edge = {1, 1, 1};
    v.mode = Mode::Cinematic;
    const auto of = [&](const Studio& s, unsigned maps) {
        r.studio = s;
        r.studio_moves = moves;
        v.maps = maps;
        if (moves) r.draw(v, width, height); else r.draw_done(v, width, height);
        return r.read_back(r.drawn());
    };
    const auto open = [&](const Picture& a, const Picture& b) {
        std::vector<char> o(std::size_t(width) * height);
        for (std::size_t i = 0; i < o.size(); ++i) o[i] = std::abs(a.rgba[i * 4 + 1] - b.rgba[i * 4 + 1]) > 100;
        return o;
    };
    SeenThrough s;
    s.without = of(dark, MapAll & ~MapHeight);
    const auto before = open(s.without, of(bright, MapAll & ~MapHeight));
    s.with = of(dark, MapAll);
    const auto after = open(s.with, of(bright, MapAll));
    const int inside = static_cast<int>(std::ceil(deep / 100 / (v.camera.extent(float(width) / height) * 2) * height)) + 3;      // the relief is never deeper than that in the picture
    std::vector<int> sum(std::size_t(width + 1) * (height + 1));
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x)
        sum[std::size_t(y + 1) * (width + 1) + x + 1] = before[std::size_t(y) * width + x] + sum[std::size_t(y) * (width + 1) + x + 1] + sum[std::size_t(y + 1) * (width + 1) + x] - sum[std::size_t(y) * (width + 1) + x];
    for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
        const auto i = std::size_t(y) * width + x;
        s.body += !before[i];
        if (before[i] || !after[i]) continue;
        const int l = std::max(x - inside, 0), t = std::max(y - inside, 0), e = std::min(x + inside + 1, width), b = std::min(y + inside + 1, height);
        const int near_ = sum[std::size_t(b) * (width + 1) + e] - sum[std::size_t(t) * (width + 1) + e] - sum[std::size_t(b) * (width + 1) + l] + sum[std::size_t(t) * (width + 1) + l];
        if (near_) ++s.edge; else if (!s.holes++) s.x = x, s.y = y;
    }
    r.studio.reset();
    r.studio_moves = false;
    return s;
}
// A closed tube of plates that lie over each other like those of a belly, with normals smoothed over the rims as a low poly has them.
void write_plates(const fs::path& from, const fs::path& to, const std::string& height, double depth) {
    using namespace DirectX;
    std::vector<std::array<float, 2>> line = {{0.f, 0.f}, {0.f, .3f}};
    for (int k = 0; k < 6; ++k) for (const auto& p : {std::array{.09f, .345f}, {.19f, .37f}, {.2f, .36f}, {.17f, .31f}}) line.push_back({k * .17f + p[0], p[1]});
    line.push_back({1.25f, 0.f});
    constexpr int kAround = 40;
    const int rings = static_cast<int>(line.size());
    std::vector<float> places, normals, uvs;
    std::vector<std::uint32_t> faces;
    float along = 0;
    for (int i = 0; i < rings; ++i) {
        const auto &a = line[std::max(i - 1, 0)], &b = line[std::min(i + 1, rings - 1)], &p = line[i];
        float nr = b[0] - a[0], nz = -(b[1] - a[1]);
        const float n = std::hypot(nr, nz);
        if (i) along += std::hypot(p[0] - a[0], p[1] - a[1]);
        for (int k = 0; k <= kAround; ++k) {
            const float w = k * XM_2PI / kAround, c = std::cos(w), s = std::sin(w);
            places.insert(places.end(), {p[1] * c, p[0], p[1] * s});
            normals.insert(normals.end(), {nr / n * c, nz / n, nr / n * s});
            uvs.insert(uvs.end(), {k * 12.f / kAround, along * 7});
            if (i + 1 == rings || k == kAround) continue;
            const std::uint32_t q = i * (kAround + 1) + k, up = q + kAround + 1;
            faces.insert(faces.end(), {q, up, q + 1, q + 1, up, up + 1});
        }
    }
    std::string block;
    std::vector<std::array<std::size_t, 2>> parts;
    const auto add = [&](const void* data, std::size_t size) {
        parts.push_back({block.size(), size});
        block.append(static_cast<const char*>(data), size);
        while (block.size() % 4) block += '\0';
    };
    add(places.data(), places.size() * 4), add(normals.data(), normals.size() * 4), add(uvs.data(), uvs.size() * 4), add(faces.data(), faces.size() * 4), add(height.data(), height.size());
    write_changed(from, to, [&](json& doc) {
        auto& views = doc["bufferViews"];
        const auto start = views.back()["byteOffset"].get<std::size_t>(), first = views.size() - 1;
        views.erase(views.size() - 1);
        for (const auto& p : parts) views.push_back({{"buffer", 0}, {"byteOffset", start + p[0]}, {"byteLength", p[1]}});
        auto& lists = doc["accessors"];
        const auto base = lists.size();
        const std::size_t many = places.size() / 3;
        lists.push_back({{"bufferView", first}, {"componentType", 5126}, {"count", many}, {"type", "VEC3"}, {"min", {-.37, 0., -.37}}, {"max", {.37, 1.25, .37}}});
        lists.push_back({{"bufferView", first + 1}, {"componentType", 5126}, {"count", many}, {"type", "VEC3"}});
        lists.push_back({{"bufferView", first + 2}, {"componentType", 5126}, {"count", many}, {"type", "VEC2"}});
        lists.push_back({{"bufferView", first + 3}, {"componentType", 5125}, {"count", faces.size()}, {"type", "SCALAR"}});
        auto& part = doc["meshes"][0]["primitives"];
        const auto paint = part[0]["material"];
        part = json::array({{{"attributes", {{"POSITION", base}, {"NORMAL", base + 1}, {"TEXCOORD_0", base + 2}}}, {"indices", base + 3}, {"material", paint}}});
        doc["images"].push_back({{"bufferView", first + 4}, {"mimeType", "image/png"}});
        doc["textures"].push_back({{"source", doc["images"].size() - 1}});
        doc["materials"][0]["extras"]["relief"] = {{"height", doc["textures"].size() - 1}, {"depth", depth}};
        doc["materials"][0]["doubleSided"] = false;
    }, block);
}
// Another model is looked at the same way: UZ_RELIEF_MODEL=FILE [UZ_RELIEF_CLIP=swim_trial], with pictures of the worst places in the folder of the test.
void test_relief_whole(const fs::path& work, const std::string& height) {
    using namespace DirectX;
    write_plates(work / "bare.glb", work / "plates.glb", height, 4);
    Renderer r;
    r.open(load_glb(work / "plates.glb"), true);
    int holes = 0, edge[2] = {};
    for (const float yaw : {0.f, .5f, 1.1f}) for (const float pitch : {-1.2f, -.5f, 0.f, .6f, 1.25f}) for (const float zoom : {.6f, 1.f, 4.f}) for (const bool moves : {true, false}) {
        if (!moves && zoom != 1) continue;
        View v;
        v.camera.frame(r.model()->box, Side::Front);
        v.camera.yaw = yaw, v.camera.pitch = pitch, v.camera.zoom = zoom;
        const auto s = seen_through(r, v, 480, 480, 4, moves);
        if (s.holes) std::printf("plates: yaw %g pitch %g zoom %g%s: %d holes, the first at %d %d\n", yaw, pitch, zoom, moves ? "" : " at rest", s.holes, s.x, s.y);
        holes += s.holes, edge[moves] += s.edge;
        if (yaw == .5f && pitch == -.5f && zoom == 1) write_png(work / (moves ? "plates-moving.png" : "plates-rest.png"), s.with);
    }
    std::printf("plates: %d pixels of the outline taken at rest, %d in motion\n", edge[0], edge[1]);
    CHECK(holes == 0 && edge[0] > 500 && edge[1] > 500);      // whole inside, stepped at the outline

    const char* other = std::getenv("UZ_RELIEF_MODEL");
    if (!other) return;
    r.open(load_glb(other), true);
    const auto& m = *r.model();
    float deep = 0;
    for (const auto& x : m.materials) if (x.relief.height >= 0) deep = std::max(deep, x.relief.depth);
    const char* named = std::getenv("UZ_RELIEF_CLIP");
    int clip = -1;
    for (std::size_t i = 0; named && i < m.clips.size(); ++i) if (m.clips[i].name == named) clip = static_cast<int>(i);
    int count = 0, all = 0, cut[2] = {};
    for (int frame = 0; frame < (clip < 0 ? 1 : 4); ++frame) for (const float yaw : {0.f, .8f, 1.57f, 2.5f, 3.9f, 5.2f}) for (const float pitch : {-.7f, .1f, .9f}) for (const float zoom : {1.f, 3.f, 8.f}) {
        View v;
        v.clip = frame ? clip : -1;
        v.time = frame ? m.clips[clip].duration * (frame - .5f) / 3 : 0;
        v.camera.frame(m.box, Side::Front);
        v.camera.yaw = yaw, v.camera.pitch = pitch;
        v.camera.fit(m, v.clip, v.time);
        v.camera.zoom = zoom;
        if (zoom > 1) {      // near: a place of the body that this pose puts there
            const auto whole = v.camera;
            auto chosen = whole.target;
            float best = 1e9f;
            for (int k = 0; k < 9; ++k) {
                XMVECTOR from, to;
                whole.ray(.2f + .3f * (k % 3), .3f + .2f * (k / 3), 1.5f, from, to);
                XMStoreFloat3(&v.camera.target, from + to * XMVectorGetX(XMVector3Dot(XMLoadFloat3(&whole.target) - from, to)));
                const float off = std::abs(seen_through(r, v, 150, 100, deep, true).body / 15000.f - .75f);
                if (off < best) best = off, chosen = v.camera.target;
            }
            v.camera.target = chosen;
        }
        const bool moves = count % 5 != 0;      // every fifth at rest, which takes many pictures
        const auto s = seen_through(r, v, 1200, 800, deep, moves);
        all += s.holes, cut[moves] += s.edge;
        ++count;
        if (s.holes || count % 20 == 1) {
            std::printf("frame %d yaw %g pitch %g zoom %g: %d holes of %d, %d at the outline; first %d %d\n", frame, yaw, pitch, zoom, s.holes, s.body, s.edge, s.x, s.y);
            char name[80];
            std::snprintf(name, sizeof name, "holes-%05d-%03d.png", std::min(s.holes, 99999), count);
            write_png(work / name, s.with);
        }
    }
    std::printf("%s: %d cameras, %d holes; %d pixels of the outline taken at rest, %d in motion\n", other, count, all, cut[0], cut[1]);
    CHECK(count >= 12 && all == 0 && cut[0] > 0 && cut[1] > 0);      // where nothing is cut the count says nothing
}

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
    test_relief_whole(work, height);
}
