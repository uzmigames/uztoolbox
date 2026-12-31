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
}
