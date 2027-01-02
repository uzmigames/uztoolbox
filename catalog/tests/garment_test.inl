// A skirt simulated as a sheet (garment.cpp).

void test_garment() {
    const auto apron = [](int across, int down, float wide, float tall) {   // held at its upper edge, in front of the legs
        auto net = std::make_shared<GarmentNet>();
        auto& n = *net;
        const auto at = [&](int x, int y) { return y * across + x; };
        for (int y = 0; y < down; ++y) for (int x = 0; x < across; ++x) {
            n.points.push_back({(x / float(across - 1) - .5f) * wide, 1.f - y / float(down - 1) * tall, .11f});
            n.hangs.push_back(y ? x : -1), n.hangs_by.push_back(y / float(down - 1) * tall);
            n.reach.push_back(y / float(down - 1) * .9f), n.margin.push_back(.006f);
            if (x) n.stretch.emplace_back(at(x - 1, y), at(x, y));
            if (y) n.stretch.emplace_back(at(x, y - 1), at(x, y));
            if (x && y) n.shear.emplace_back(at(x - 1, y - 1), at(x, y)), n.shear.emplace_back(at(x, y - 1), at(x - 1, y));
            if (x > 1) n.bend.emplace_back(at(x - 2, y), at(x, y));
            if (y > 1) n.bend.emplace_back(at(x, y - 2), at(x, y));
            if (x && y) for (const int p : {at(x - 1, y - 1), at(x - 1, y), at(x, y), at(x - 1, y - 1), at(x, y), at(x, y - 1)}) n.triangles.push_back(p);
        }
        return net;
    };
    const auto net = apron(15, 31, .4f, .7f);
    const int hem = 30 * 15 + 7, half = 15 * 15 + 7;
    Garment cloth(net);
    Garment::Frame now;
    now.pose = net->points;
    const auto knee = [&](float lifted) {   // 0: the thigh hangs, 1: it lies level
        const float a = lifted * 1.5708f;
        const Vec3 hip{0, .84f, 0}, to = hip + Vec3{0, -std::cos(a), std::sin(a)} * .42f;
        now.rounds = {{hip, to, .09f, .07f}, {to, to + Vec3{0, -.4f, 0}, .07f, .05f}};
    };
    const auto depth = [&] {   // of the thigh and the calf in the net, its triangles too
        float most = -1;
        for (std::size_t t = 0; t < net->triangles.size(); t += 3) {
            const Vec3 p[] = {cloth.at(net->triangles[t]), cloth.at(net->triangles[t + 1]), cloth.at(net->triangles[t + 2])};
            for (const Vec3& q : {p[0], (p[0] + p[1]) * .5f, (p[1] + p[2]) * .5f, (p[2] + p[0]) * .5f, (p[0] + p[1] + p[2]) * (1 / 3.f)}) for (const auto& r : now.rounds) {
                const Vec3 along = r.to - r.from;
                const float s = std::clamp(dot(q - r.from, along) / dot(along, along), 0.f, 1.f);
                most = std::max(most, r.radius + (r.radius_to - r.radius) * s - length(q - r.from - along * s));
            }
        }
        return most;
    };

    // It hangs as it is cut, and stays held.
    knee(0);
    for (int i = 0; i < 180; ++i) cloth.fall(now, 1 / 60.f, {}, 0);
    CHECK(length(cloth.at(7) - net->points[7]) < 1e-5f);
    CHECK(std::abs(cloth.at(hem).y - .3f) < .015f && cloth.longest() < 1.03f);

    // A knee that comes up in a quarter of a second lifts it and does not go through; what is below the knee hangs, and is no board from belt to hem.
    float deepest = -1, longest = 1;
    for (int i = 1; i <= 15; ++i) knee(i / 15.f), cloth.fall(now, 1 / 60.f, {}, 0), deepest = std::max(deepest, depth()), longest = std::max(longest, cloth.longest());
    for (int i = 0; i < 60; ++i) cloth.fall(now, 1 / 60.f, {}, 0), deepest = std::max(deepest, depth());
    CHECK(deepest < .005f);
    CHECK(longest < 1.25f);
    CHECK(cloth.at(half).z > .25f);
    const Vec3 upper = cloth.at(half) - cloth.at(7), lower = cloth.at(hem) - cloth.at(half);
    CHECK(dot(upper, lower) / (length(upper) * length(lower)) < .9f);

    // No time, no movement; begun again it is where the clip has it.
    const Vec3 stays = cloth.at(hem);
    cloth.fall(now, 0, {}, 0);
    CHECK(length(cloth.at(hem) - stays) < 1e-5f);
    cloth.reset(), knee(0), cloth.fall(now, 0, {}, 0);
    CHECK(length(cloth.at(hem) - net->points[hem]) < .01f);

    // Walking off it stays behind, and it comes to rest.
    for (int i = 1; i <= 20; ++i) {
        now.hip = {0, 0, i * .03f};
        for (std::size_t p = 0; p < now.pose.size(); ++p) now.pose[p] = net->points[p] + now.hip;
        knee(0);
        for (auto& r : now.rounds) r.from = r.from + now.hip, r.to = r.to + now.hip;
        cloth.fall(now, 1 / 60.f, {}, 0);
    }
    CHECK(length(cloth.at(7) - now.pose[7]) < 1e-5f);
    CHECK(cloth.at(hem).z < now.pose[hem].z - .01f);
    for (int i = 0; i < 240; ++i) cloth.fall(now, 1 / 60.f, {}, 0);
    const Vec3 rest = cloth.at(hem);
    for (int i = 0; i < 30; ++i) cloth.fall(now, 1 / 60.f, {}, 0);
    CHECK(length(cloth.at(hem) - rest) < .004f);

    // What lies under another layer is drawn beneath it, even where it has come out in front; beside it nothing is moved, and the net stays as it fell.
    auto both = std::make_shared<GarmentNet>(*apron(9, 9, .2f, .2f));
    const auto under = apron(21, 9, .6f, .2f);
    const int top = static_cast<int>(both->points.size()), first = static_cast<int>(both->triangles.size() / 3);
    for (const auto& p : under->points) both->points.push_back({p.x, p.y, .105f}), both->hangs.push_back(-1), both->hangs_by.push_back(0), both->margin.push_back(.006f);
    for (const auto t : under->triangles) both->triangles.push_back(t + top);
    for (const auto& [a, b] : under->stretch) both->stretch.emplace_back(a + top, b + top);
    both->reach.assign(both->points.size(), 0.f);
    both->over = {{40, first, .005f}};
    Garment layers(both);
    Garment::Frame out;
    out.pose = both->points;
    for (std::size_t i = top; i < out.pose.size(); ++i) out.pose[i].z = .14f;
    layers.fall(out, 0, {}, 0);
    std::vector<Matrix34> drawn(both->points.size());
    layers.matrices(drawn.data());
    for (int i = 0; i < static_cast<int>(drawn.size()); ++i) {
        const auto& r = drawn[i].m[2];
        const Vec3 p = both->points[i];
        const float z = r[0] * p.x + r[1] * p.y + r[2] * p.z + r[3], aside = std::abs(p.x);
        CHECK(std::abs(layers.at(i).z - out.pose[i].z) < 1e-5f);
        if (i >= top && aside < .11f) CHECK(z < .1f);
        else if (i < top || aside > .16f) CHECK(std::abs(z - out.pose[i].z) < 1e-4f);
    }

    // What is wrong in its data is said.
    const auto told = [](const GarmentNet& n) { try { n.check(); } catch (const std::runtime_error&) { return true; } return false; };
    auto wrong = *net;
    CHECK(!told(wrong));
    wrong.triangles[4] = 5000;
    CHECK(told(wrong));
    wrong = *net, wrong.reach.assign(wrong.reach.size(), 1.f);
    CHECK(told(wrong));
    wrong = *net, wrong.margin.pop_back();
    CHECK(told(wrong));

    // What a whole coat costs.
    const auto large = apron(61, 61, 1.2f, .7f);
    Garment coat(large);
    knee(.5f), now.hip = {}, now.pose = large->points;
    for (int i = 0; i < 8; ++i) now.rounds.push_back(now.rounds[i % 2]);
    coat.fall(now, 0, {}, 0);
    const auto from = std::chrono::steady_clock::now();
    for (int i = 0; i < 300; ++i) coat.fall(now, 1 / 60.f, {0, 0, -2}, 0);
    const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count() / 300;
    std::printf("garment: a net of %zu points takes %.3f ms a picture; deepest leg %.1f mm, longest link %.3f\n", coat.count(), took, deepest * 1000, longest);
    CHECK(took < 5);
}
