// Sets of armour on the body of the room of the animations (wardrobe.cpp).

void test_wardrobe(const fs::path& work) {
    const auto told = [](const auto& what) { try { what(); } catch (const std::runtime_error&) { return true; } return false; };
    CHECK(read_outfits(work / "no outfits.json").empty());
    const auto table = work / "outfits.json";
    write(table, R"({"schema":"uz.outfits/1","outfits":[{"id":"K","name":"Knight","file":"K.glb"}]})");
    const auto rows = read_outfits(table);
    CHECK(rows.size() == 1 && rows[0].body == "Male" && rows[0].name == "Knight");
    write(table, R"({"schema":"uz.outfits/1","outfits":[{"id":"K","name":"Knight","file":"K.glb"},{"id":"K","name":"Other","file":"O.glb"}]})");
    CHECK(told([&] { read_outfits(table); }));

    Skeleton s;
    s.names = {"root", "back", "arm"};
    auto o = std::make_shared<ArmourSet>();
    o->bones = {{"arm", Rigid{{0, 0, 0, 1}, {-.2f, -1.4f, 0}}}, {"back", Rigid{{0, 0, 0, 1}, {0, -1.4f, 0}}}, {"plate", {}}, {"a1", {}}, {"a2", {}}, {"b1", {}}, {"b2", {}}};   // in another order than the body
    o->helpers = {{2, 1, 0, {.2f, 1.4f, 0}, {}, true, {.5f, .5f, .5f}, {-1, -1, -1}, {1, 1, .2f}}};
    ArmourSet::Flap flap{1};
    flap.columns = {{{3, 4}, {{-.1f, 1.4f, -.2f}, {-.1f, 1.2f, -.2f}, {-.1f, 1.f, -.2f}}}, {{5, 6}, {{.1f, 1.4f, -.2f}, {.1f, 1.2f, -.2f}, {.1f, 1.f, -.2f}}}};
    o->flaps = {flap};
    o->drawn = {2, 0, 4};
    Dressed one(o, s);
    Joints places{{0, 0, 0}, {0, 1.4f, 0}, {.2f, 1.4f, 0}};
    Turned turns(3, Quat{0, 0, 0, 1});
    const auto near_to = [](const Vec3& a, const Vec3& b, float by) { return length(a - b) < by; };
    one.pose(places, turns, {}, 0, {}, 0);
    CHECK(near_to(one.worn(0) * Vec3{.5f, 1.4f, 0}, {.5f, 1.4f, 0}, 1e-4f));       // as it is bound: nothing moves
    CHECK(near_to(one.worn(4) * Vec3{-.1f, 1.f, -.2f}, {-.1f, 1.f, -.2f}, .02f));   // and the cape hangs
    turns[2] = from_vector({0, 0, .6f});
    one.pose(places, turns, {}, 1 / 60.f, {}, 0);
    CHECK(near_to(one.worn(0) * Vec3{.5f, 1.4f, 0}, Vec3{.2f, 1.4f, 0} + turns[2] * Vec3{.3f, 0, 0}, 1e-4f));   // by the name of the bone
    CHECK(std::abs(as_vector(one.worn(2).turn).z - .2f) < 1e-3f);                  // half of the turn is more than the plate may
    CHECK(near_to(one.worn(2) * Vec3{.2f, 1.4f, 0}, {.2f, 1.4f, 0}, 1e-4f));
    CHECK(one.matrices().size() == 3 && std::abs(one.matrices()[1].m[0][0] - std::cos(.6f)) < 1e-4f);
    for (int i = 0; i < 120; ++i) one.pose(places, turns, {}, 1 / 60.f, {0, 0, -6}, 0);
    const Vec3 blown = one.worn(4) * Vec3{-.1f, 1.f, -.2f};
    CHECK(blown.z < -.23f && blown.y < 1.4f);                                      // the wind takes it back
    for (auto& p : places) p = p + Vec3{9, 0, 0};
    one.pose(places, turns, {}, 1 / 60.f, {0, 0, -6}, 0);
    CHECK(near_to(one.worn(4) * Vec3{-.1f, 1.f, -.2f}, blown + Vec3{9, 0, 0}, .06f));   // set down somewhere else it comes along whole
    const auto end = [&] { return one.worn(4) * Vec3{-.1f, 1.f, -.2f} + places[0] * -1.f; };
    for (auto& p : places) p = p + Vec3{0, 0, 3};
    one.pose(places, turns, {}, .6f, {}, 0);
    CHECK(end().z < -.2f && end().y < 1.4f);                                       // a long halt while he walks on: it trails, it is not flung ahead of him
    for (int i = 0; i < 300; ++i) one.pose(places, turns, {}, 1 / 60.f, {}, 0);
    const Vec3 hangs = end();
    one.seat(true);
    for (int i = 0; i < 30; ++i) one.pose(places, turns, {}, 1 / 60.f, {}, 0);
    CHECK(end().z < hangs.z - .05f);                                               // thrown out behind him as he sits down
    for (int i = 0; i < 400; ++i) one.seat(true), one.pose(places, turns, {}, 1 / 60.f, {}, 0);
    CHECK(near_to(end(), {-.1f, 1.f, -.2f}, .1f));                                  // once: after that it hangs again

    auto held = std::make_shared<ArmourSet>(*o);
    held->flaps[0].columns[0].free = {.01f, .01f, .02f};                             // under a shield
    Dressed two(held, s);
    for (int i = 0; i < 120; ++i) two.pose(places, turns, {}, 1 / 60.f, {0, 0, -6}, 0);
    CHECK(near_to(two.worn(4) * Vec3{-.1f, 1.f, -.2f} + places[0] * -1.f, {-.1f, 1.f, -.2f}, .03f));   // the wind does not take it from where it is held

    o->skin = {{0, 1}, {2, 1}}, o->skin_of = 3;
    CHECK((skin_left(*o, {0, 1, 2, 3, 4, 5, 6, 7, 8}) == std::vector<std::uint32_t>{0, 1, 2, 6, 7, 8}));
    CHECK(told([&] { skin_left(*o, {0, 1, 2}); }));
    auto lost = std::make_shared<ArmourSet>(*o);
    lost->bones[0].name = "tail";
    CHECK(told([&] { Dressed(lost, s); }));

    // A round on a bone that is worked out here: the plate that stands off the arm keeps the cloth off it.
    auto plated = std::make_shared<ArmourSet>(*o);
    plated->bones[2].from_rest = Rigid{{0, 0, 0, 1}, {-.2f, -1.4f, 0}};
    plated->rounds = {{"plate", {-.3f, -.45f, -.19f}, {-.3f, -.15f, -.19f}, .05f}};   // in the axes of the plate: where the left column hangs
    Dressed three(plated, s);
    Joints stands{{0, 0, 0}, {0, 1.4f, 0}, {.2f, 1.4f, 0}};
    const Turned still(3, Quat{0, 0, 0, 1});
    three.pose(stands, still, {}, 0, {}, 0);
    const Vec3 pushed = three.cloth(0)[4 * 3];
    CHECK(std::hypot(pushed.x + .1f, pushed.z + .19f) > .045f);
    // A round for the sheets that name it: one that names none hangs as if it were not there.
    auto beside = std::make_shared<ArmourSet>(*plated), bare = std::make_shared<ArmourSet>(*plated);
    beside->rounds[0].named_only = true, bare->rounds.clear();
    Dressed passes(beside, s), free_of_it(bare, s);
    passes.pose(stands, still, {}, 0, {}, 0), free_of_it.pose(stands, still, {}, 0, {}, 0);
    CHECK(near_to(passes.cloth(0)[4 * 3], free_of_it.cloth(0)[4 * 3], 1e-5f) && length(passes.cloth(0)[4 * 3] - pushed) > .02f);
    // A collar that names the rounds it lies on meets no other one, and goes no farther than its own limits.
    const auto strays = [&](std::vector<std::string> on, std::vector<float> free, float drive) {
        auto collar = std::make_shared<ArmourSet>(*plated);
        collar->flaps[0].lies_on = std::move(on), collar->flaps[0].drive = drive;
        for (auto& c : collar->flaps[0].columns) c.free = free;
        Dressed worn(collar, s);
        worn.pose(stands, still, {}, 0, {}, 0);
        for (int i = 0; i < 60; ++i) worn.pose(stands, still, {}, 1 / 60.f, {}, 0);
        return length(worn.cloth(0)[4 * 3] + Vec3{.1f, -1.f, .2f});                 // how far the hem of the left chain is from its place
    };
    CHECK(strays({"arm"}, {.1f, .1f, .1f}, .1f) < .01f);
    CHECK(strays({"plate"}, {.1f, .1f, .1f}, .1f) > .03f);
    plated->rounds[0].named_only = true;
    CHECK(strays({"plate"}, {.1f, .1f, .1f}, .1f) > .03f);
    plated->rounds[0].named_only = false;
    CHECK(strays({"plate"}, {.01f, .01f, .01f}, .1f) < .015f);
    // And its place goes along with the plate by its share.
    auto leaning = std::make_shared<ArmourSet>(*plated);
    leaning->flaps[0].lies_on = {"none"}, leaning->flaps[0].with = 2;
    for (auto& c : leaning->flaps[0].columns) c.leans = {0, .5f, .5f}, c.free = {0, 0, 0};
    Dressed leant(leaning, s);
    Turned raised = still;
    raised[2] = from_vector({0, 0, .2f});
    leant.pose(stands, raised, {}, 0, {}, 0);
    const Vec3 low{-.1f, 1.f, -.2f}, along = leant.worn(2) * low;
    CHECK(length(along - low) > .02f && near_to(leant.cloth(0)[4 * 3], low + (along - low) * .5f, .002f));
    // Carried along quickly it stays as it lies: moved the whole way at the start of a step, a point ran ahead of its place and of the plate, and came back from the wrong side of it.
    auto carried = std::make_shared<ArmourSet>(*plated);
    carried->flaps[0].lies_on = {"plate"}, carried->flaps[0].with = 2, carried->flaps[0].drive = .1f;
    for (auto& c : carried->flaps[0].columns) c.leans = {0, 1, 1}, c.free = {.1f, .1f, .1f};
    Dressed quick(carried, s);
    Joints runs = stands;
    for (int i = 0; i < 60; ++i) quick.pose(runs, still, {}, i ? 1 / 60.f : 0, {}, 0);
    Vec3 lay = quick.cloth(0)[4 * 3] + runs[0] * -1.f;
    float leapt = 0;
    for (int i = 0; i < 60; ++i) {
        for (auto& p : runs) p.z += .1f;
        quick.pose(runs, still, {}, 1 / 60.f, {}, 0);
        const Vec3 lies = quick.cloth(0)[4 * 3] + runs[0] * -1.f;
        leapt = std::max(leapt, length(lies - lay)), lay = lies;
    }
    CHECK(leapt < .02f);
    plated->rounds[0].bone = "nowhere";
    CHECK(told([&] { Dressed(plated, s); }));

    // The two halves of a cape. The right one is held where it hangs, and a leg goes from under the left one across to the right.
    auto halves = std::make_shared<ArmourSet>();
    halves->bones = {{"back", Rigid{{0, 0, 0, 1}, {0, -1.4f, 0}}}, {"arm", Rigid{{0, 0, 0, 1}, {-.2f, -1.4f, 0}}}};
    const auto sheet = [](ArmourSet& set, float side, int columns, int rows, float deep) {
        ArmourSet::Flap flap{0};
        for (int c = 0; c < columns; ++c) {
            ArmourSet::Column column;
            for (int r = 0; r < rows; ++r) {
                if (r + 1 < rows) column.bones.push_back(static_cast<int>(set.bones.size())), set.bones.push_back({"c" + std::to_string(set.bones.size()), {}});
                column.points.push_back({side * (.03f + c * .2f / (columns - 1)), 1.4f - r * deep, -.2f});
            }
            flap.columns.push_back(column);
        }
        set.flaps.push_back(flap);
    };
    sheet(*halves, 1, 2, 3, .2f), sheet(*halves, -1, 2, 3, .2f);
    const auto crossed = [&](float overlap) {
        auto set = std::make_shared<ArmourSet>(*halves);
        set->overlap = overlap;
        for (auto& c : set->flaps[1].columns) c.free = {.01f, .01f, .01f};
        set->rounds = {{"arm", {0, -.45f, -.2f}, {0, -.15f, -.2f}, .05f}};
        Dressed worn(set, s);
        Joints at = stands;
        float most = -1;
        for (int i = 0; i < 90; ++i) {
            at[2].x = .3f - i * .4f / 90;
            worn.pose(at, still, {}, 1 / 60.f, {}, 0);
            const auto a = worn.cloth(0), b = worn.cloth(1);
            for (std::size_t y = 1; y < 5; ++y) most = std::max(most, b[y * 3].x - a[y * 3].x);
        }
        return most;
    };
    CHECK(crossed(-1) > .06f);       // nothing keeps them apart: the edge of the left half ends on the right of the right one
    CHECK(crossed(.02f) < .021f);    // each half keeps its side, and they lie over each other no more than they may

    // On an animal. The cape is held down to the hem, as under a shield, and the rear of the saddle stands where the hem hangs: nothing of it stays inside the saddle.
    const std::vector<Dressed::Place> animal{{{0, 1.f, -.25f}, {0, 0, 0, 1}}};
    const auto inside = [&](Dressed& worn) {
        int count = 0;
        for (const std::size_t f : {0u, 1u}) for (const auto& p : worn.cloth(f)) count += std::abs(p.x) < .3f && std::hypot(p.y - 1.f, p.z + .25f) < .078f;
        return count;
    };
    auto rides = std::make_shared<ArmourSet>(*halves);
    rides->mount_rounds = {{"saddle", {-.3f, 0, 0}, {.3f, 0, 0}, .08f}};
    auto under = std::make_shared<ArmourSet>(*rides);
    for (auto& f : under->flaps) for (auto& c : f.columns) c.free = {.012f, .012f, .012f};
    Dressed four(under, s);
    four.seat(true);
    for (int i = 0; i < 120; ++i) four.pose(stands, still, animal, 1 / 60.f, {}, 0);
    CHECK(inside(four) == 0);
    // Free below the shoulders and laid out behind him as he sits down: nothing of it ends inside the saddle either.
    Dressed five(rides, s);
    for (int i = 0; i < 60; ++i) five.pose(stands, still, {}, 1 / 60.f, {}, 0);   // he stands beside the animal
    five.seat(true);
    for (int i = 0; i < 240; ++i) five.pose(stands, still, animal, 1 / 60.f, {}, 0);
    CHECK(inside(five) == 0);

    // The painted map of its movement (cloth_motion.hpp): a cloth whose reach is painted to 0 stays where the clip has it whatever blows; one touch of the brush changes the map,
    // undo takes it back, what is saved is read as it was written, and a file that is saved anew outside is taken over.
    {
        auto painted = std::make_shared<ArmourSet>();
        painted->bones = halves->bones;
        sheet(*painted, 1, 4, 8, .13f);
        ArmourSet::Motion piece{"M_Cape", work / "Cape_ClothMotion.png"};
        const auto& columns = painted->flaps[0].columns;
        for (std::size_t c = 0; c < 4; ++c) for (std::size_t r = 0; r < 8; ++r) {
            piece.at.push_back(columns[c].points[r]);
            piece.uv.push_back((c + .5f) / 4), piece.uv.push_back((r + .5f) / 8);
            if (c && r) for (const std::size_t v : {(c - 1) * 8 + r - 1, c * 8 + r - 1, c * 8 + r, (c - 1) * 8 + r - 1, c * 8 + r, (c - 1) * 8 + r}) piece.triangles.push_back(static_cast<std::uint32_t>(v));
        }
        painted->motion.push_back(piece);
        std::filesystem::remove(piece.map);
        ClothMotion map;
        CHECK(map.open(*painted));
        CHECK(!ClothMotion().open(*halves));
        const auto hem = [&](const Vec3& wind) {
            Dressed worn(painted, s);
            for (int i = 0; i < 180; ++i) map.follow(worn), worn.pose(stands, still, {}, 1 / 60.f, wind, 0);
            return worn.cloth(0).back();
        };
        map.command("reload");
        const Vec3 hangs = hem({});
        map.command("reload");
        const float free = length(hem({0, 0, -8}) - hangs);
        for (const char* line : {"view r", "value 0", "fill"}) map.command(line);
        const float held = length(hem({0, 0, -8}) - hangs);
        std::printf("wardrobe: a wind of 8 m/s takes the hem %.3f m along, %.4f m with its reach painted to 0\n", free, held);
        CHECK(free > .15f);
        CHECK(held < .01f);
        const std::size_t last = painted->flaps[0].columns.size() * 2 - 2 + ((8 - 1) * 2) * ((4 - 1) * 2 + 1);   // the last point of the net
        CHECK(map.at_point(0, last)[0] == 0);
        const Vec3 corner = columns[3].points[7];
        for (const std::string line : {std::string("strength 1"), std::string("size 12"), "dab " + std::to_string(corner.x) + " " + std::to_string(corner.y) + " " + std::to_string(corner.z)}) map.command(line);
        CHECK(map.at_point(0, last)[0] > .2f);   // a point reads its four nearest corners; the touch was on one of them
        CHECK(map.at_point(0, 0)[0] == 0);
        map.command("undo");
        CHECK(map.at_point(0, last)[0] == 0);
        map.command("save");
        CHECK(read_picture(piece.map).rgba == map.picture().rgba);
        Picture outside = map.picture();
        for (std::size_t i = 0; i < outside.rgba.size(); i += 4) outside.rgba[i] = 200;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));   // the time of a file moves in steps of 16 ms, and what is written in the step of the save looks as if nobody had written
        write_png(piece.map, outside, true);
        for (const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(400); std::chrono::steady_clock::now() < until;) {}
        Dressed worn(painted, s);
        map.follow(worn);
        CHECK(map.at_point(0, last)[0] > .78f && map.at_point(0, last)[0] < .79f);
        bool refused = false;
        try { map.command("paint everything"); } catch (const std::runtime_error&) { refused = true; }
        CHECK(refused);
    }

    // What it costs: two sheets of the size of a real cape, with the rounds of a knight on a horse.
    const auto costs = [&](int rounds, float overlap, float laid) {
        auto set = std::make_shared<ArmourSet>();
        set->bones = halves->bones, set->overlap = overlap, set->laid = laid;
        sheet(*set, 1, 4, 8, .13f), sheet(*set, -1, 4, 8, .13f);
        for (int i = 0; i < rounds; ++i) (i % 3 ? set->rounds : set->mount_rounds).push_back({i % 3 ? "arm" : "saddle", {-.2f, -.3f - i * .02f, .1f}, {.2f, -.3f - i * .02f, .1f}, .06f});
        Dressed worn(set, s);
        const std::vector<Dressed::Place> under_him(set->mount_rounds.size(), Dressed::Place{{0, 1.4f, 0}, {0, 0, 0, 1}});
        worn.seat(true);
        worn.pose(stands, still, under_him, 0, {}, 0);
        const auto from = std::chrono::steady_clock::now();
        for (int i = 0; i < 600; ++i) worn.pose(stands, still, under_him, 1 / 60.f, {0, 0, -2}, 0);
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count() / 600;
    };
    const double before = costs(25, -1, 0), after = costs(34, .02f, 80);
    std::printf("wardrobe: the cloth of a cape takes %.3f ms a picture with 34 rounds and its halves kept apart, %.3f ms with 25 rounds and without\n", after, before);
    CHECK(after < 5);
}
