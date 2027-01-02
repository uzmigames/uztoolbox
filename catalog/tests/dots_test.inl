// A model of very many triangles in a portrait: drawn once into dots, which the lamps light (renderer_dots.cpp). It has to look as when every lamp draws it again.
void test_dots(const fs::path& work) {
    Mesh ball;   // a ball of a metre, 2 * 400 * 400 triangles of about 4 mm
    constexpr int kRound = 400;
    for (int y = 0; y <= kRound; ++y) for (int x = 0; x <= kRound; ++x) {
        const float a = x * 6.2831853f / kRound, b = y * 3.1415927f / kRound;
        Vertex v{};
        v.position = {std::sin(b) * std::cos(a) / 2, std::cos(b) / 2, std::sin(b) * std::sin(a) / 2};
        v.normal = {v.position.x * 2, v.position.y * 2, v.position.z * 2};
        ball.vertices.push_back(v);
    }
    for (std::uint32_t y = 0; y < kRound; ++y) for (std::uint32_t x = 0; x < kRound; ++x) {
        const auto a = y * (kRound + 1) + x, b = a + kRound + 1;
        ball.indices.insert(ball.indices.end(), {a, a + 1, b, b, a + 1, b + 1});
    }
    Draw all{};
    all.index_count = static_cast<std::uint32_t>(ball.indices.size());
    ball.draws = {all, all};
    const std::atomic<bool> on{false}, stopped{true};
    const auto few = coarser(ball, {1, 0}, .02f, on);
    CHECK(few.parts.size() == 2 && few.parts[0].count == few.corners.size() && few.parts[1].count == 0);   // a draw without a scale is left out
    CHECK(!few.corners.empty() && few.corners.size() % 3 == 0 && few.corners.size() * 10 < ball.indices.size());
    CHECK(few.away > 0 && few.away < .01f);   // half a cell across is the most
    bool inside = true;
    for (const auto& p : few.places) inside &= std::abs(std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z) - .5f) < .004f;
    for (const auto i : few.corners) inside &= i < few.places.size();
    CHECK(inside);
    CHECK(coarser(ball, {1, 1}, .02f, stopped).corners.empty());

    write_glb(work / "dots.glb", {40, 60, 200}, false, Made::Scene);   // two boxes without a skin; the first becomes the ball
    Studio studio;
    studio.lamps = {{false, {.3f, .5f, .8f}, {20, 20}, 3, {1, 1, 1}, 4}};
    studio.rounds = 16;
    const auto was = std::exchange(Renderer::dots_from, 1);
    const auto shown = [&](const char* name, bool dots, bool moves) {
        Renderer::dots = dots;
        Renderer r;
        Model model = load_glb(work / name);
        model.draws[0].first_index = static_cast<std::uint32_t>(model.indices.size());
        model.draws[0].index_count = all.index_count;
        model.draws[0].base_vertex = static_cast<std::uint32_t>(model.vertices.size());
        model.vertices.insert(model.vertices.end(), ball.vertices.begin(), ball.vertices.end());
        model.indices.insert(model.indices.end(), ball.indices.begin(), ball.indices.end());
        r.open(std::move(model), true);
        View v;
        v.camera.frame(r.model()->box, Side::Front);
        v.camera.yaw = .6f;
        v.mode = Mode::Cinematic;
        r.studio = studio;
        r.studio_step = 0;
        r.studio_moves = moves;
        r.draw(v, 300, 300);
        CHECK(r.by_dots() == dots);
        r.finish_dots();   // the coarse shadows are there from now on
        r.draw(v, 300, 300);
        return r.read_back(r.drawn());
    };
    for (const bool moves : {false, true}) {
        const auto before = shown("dots.glb", false, moves), now = shown("dots.glb", true, moves);
        int far_off = 0, worst = 0;
        double sum = 0;
        for (int y = 0; y < 300; ++y) for (int x = 0; x < 300; ++x) {
            const int d = apart(at(before, x, y), at(now, x, y));
            sum += d;
            worst = std::max(worst, d);
            far_off += d > 12;
        }
        std::printf("dots %s: middle difference %.3f, worst %d, %d over 12\n", moves ? "in motion" : "at rest", sum / 90000, worst, far_off);
        CHECK(sum / 90000 < (moves ? 1.5 : .6) && far_off < (moves ? 900 : 200));
    }
    Renderer::dots = true;
    Renderer::dots_from = was;
}
