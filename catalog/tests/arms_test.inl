// What lies in the hands of the players while they are animated: the table, the fingers, the tiles, and the choice from one start to the next.
json arm_entry(const std::string& id, const std::string& name, const char* place, int hands, const char* bone, float x) {
    return {{"id", id}, {"name", name}, {"file", id + ".glb"}, {"place", place}, {"hands", hands}, {"pace", "medium"}, {"length", 1.1}, {"weight", 1.4},
            {"at", {{"bone", bone}, {"Male", {{"p", {x, 0, 0}}, {"q", {0, 0, 0, 1}}}}, {"Female", {{"p", {x / 2, 0, 0}}, {"q", {0, 0, 0, 1}}}}}}, {"fingers", json::object()}};
}

void test_arms(const fs::path& work) {
    const auto root = work / "arms", animations = root / "Races/Animations", weapons = animations / "Weapons";
    auto saved = fs::file_time_type::clock::now();
    const auto save = [&](const fs::path& file, const std::string& text) { write(file, text); fs::last_write_time(file, saved += std::chrono::seconds(2)); };
    const auto table = [&](std::vector<json> all) { save(weapons / "weapons.json", json{{"schema", "uz.weapons/1"}, {"weapons", all}}.dump()); };
    const auto refused = [&](const std::string& text) { write(work / "bad_weapons.json", text); try { read_arms(work / "bad_weapons.json"); } catch (const std::runtime_error& e) { return std::string(e.what()).starts_with("weapons: "); } return false; };
    const auto sword = arm_entry("Sword", "Long sword", "weapon", 1, "hand_r", .1f), maul = arm_entry("Maul", "Maul", "weapon", 2, "hand_r", .1f), shield = arm_entry("Shield", "Shield", "offhand", 1, "hand_l", .1f);

    // ---- the table
    auto closed = sword;
    closed["fingers"] = {{"hand_r", {{"one_r", {.7071068, 0, 0, .7071068}}}}, {"hand_l", {{"one_l", {0, 0, 0, 1}}}}};
    closed["fingers_Female"] = {{"hand_r", {{"one_r", {0, 0, 0, 1}}}}};
    table({closed, maul, shield});
    const auto read = read_arms(weapons / "weapons.json");
    CHECK(read.size() == 3 && read[0].name == "Long sword" && read[0].pace == "medium" && !read[0].offhand && read[1].hands == 2 && read[2].offhand && about(read[0].length, 1.1f) && about(read[0].weight, 1.4f));
    CHECK(read[0].fingers.at("Male").size() == 1 && about(read[0].fingers.at("Male").at("one_r").x, .7071f) && about(read[0].fingers.at("Female").at("one_r").x, 0));   // the hand that holds, and no other
    CHECK(refused("{") && refused(R"({"schema": "another", "weapons": []})") && refused(R"({"schema": "uz.weapons/1", "weapons": [{"id": "A"}]})"));
    auto wrong = sword;
    wrong["place"] = "foot";
    CHECK(refused(json{{"schema", "uz.weapons/1"}, {"weapons", {wrong}}}.dump()) && refused(json{{"schema", "uz.weapons/1"}, {"weapons", {sword, sword}}}.dump()));
    wrong = sword;
    wrong["file"] = "../Sword.glb";
    CHECK(refused(json{{"schema", "uz.weapons/1"}, {"weapons", {wrong}}}.dump()));

    auto smoking = sword;   // what plays on it, and where, seen from its origin
    smoking["effects"] = {{{"file", "VFX/Smoke/smoke.uzvc"}, {"at", {0, .745, .03}}, {"name", "Smoke"}}};
    table({smoking, maul});
    const auto plays = read_arms(weapons / "weapons.json");
    CHECK(plays[1].effects.empty() && plays[0].effects.size() == 1 && plays[0].effects[0].file == "VFX/Smoke/smoke.uzvc" && about(plays[0].effects[0].at[1], .745f) && about(plays[0].effects[0].at[2], .03f));
    smoking["effects"][0]["at"] = {0, 1};
    CHECK(refused(json{{"schema", "uz.weapons/1"}, {"weapons", {smoking}}}.dump()));

    // ---- the fingers over the pose
    {
        auto s = small_body();
        for (const auto& [name, on] : {std::pair{"one_r", "hand_r"}, {"two_r", "one_r"}, {"one_l", "hand_l"}}) {
            s.parent.push_back(s.bone(on));
            s.names.push_back(name);
            s.place.push_back({0, -.05f, 0});
            s.turn.push_back({});
        }
        Joints places(s.names.size());
        Turned turns(s.names.size());
        for (std::size_t i = 1; i < s.names.size(); ++i) places[i] = places[s.parent[i]] + s.place[i];
        const auto as_it_was = places;
        check_bones(s, read);
        lay_fingers(s, read[0].fingers.at("Male"), places, turns);
        const int hand = s.bone("hand_r"), one = s.bone("one_r"), two = s.bone("two_r"), left = s.bone("one_l");
        CHECK(about(length(places[hand] - as_it_was[hand]), 0) && about(length(places[left] - as_it_was[left]), 0) && about(turns[one].x, .7071f) && about(turns[hand].x, 0));
        CHECK(about(places[two].y, places[one].y, .001f) && about(std::abs(places[two].z - places[one].z), .05f, .001f));   // the next joint goes along
        const auto at = arm_at(s, read[0], "Male", places, turns), hers = arm_at(s, read[0], "Female", places, turns);
        CHECK(about(at.p.x - places[hand].x, .1f) && about(hers.p.x - places[hand].x, .05f));
        bool told = false;
        try { check_bones(small_body(), read); } catch (const std::runtime_error&) { told = true; }
        CHECK(told);
    }

    // ---- what a clip is made for, and what goes into the hands for it
    {
        auto blade = arm_entry("Blade", "Blade", "weapon", 1, "hand_r", .1f);
        blade["kinds"] = {"one-handed sword"};
        table({sword, blade, maul, shield});
        const auto all = read_arms(weapons / "weapons.json");
        const Hands with_shield{"Male", "Sword", "Shield"}, bare{"Male", "", ""};
        CHECK(fits({"Sword"}, with_shield, all) && fits({"one-handed"}, with_shield, all) && fits({"off-hand"}, with_shield, all) && !fits({"Maul", "none"}, with_shield, all) && !fits({"one-handed sword"}, with_shield, all));
        CHECK(fits({"none"}, bare, all) && !fits({"Sword"}, bare, all));
        CHECK(hands_for({"one-handed sword"}, with_shield, all) == (Hands{"Male", "Blade", "Shield"}) && hands_for({"one-handed"}, with_shield, all) == with_shield);
        CHECK(fits({"two-handed"}, hands_for({"two-handed"}, with_shield, all), all) && fits({"none"}, hands_for({"none"}, with_shield, all), all));
    }

    // ---- legs and trunk apart: hips and feet of the one, hands of the other as they are over its own chest, and no jump on the way there
    {
        const auto s = small_body();
        const auto m = small_moves(s);
        auto legs = m.pose(m.clips[1], 10), trunk = m.pose(m.clips[0], 10);
        for (int k = 0; k < kMoving; ++k) legs.turn[k] = looking(.11f * (k % 5) - .2f), trunk.turn[k] = looking(.09f - .03f * (k % 7));   // no more than a waist can turn
        const auto bearing = [&](const BodyPose& p, const char* name) {
            Quat q{};
            for (int b = s.bone(name); b >= 0; b = s.parent[b]) q = (s.moving_at[b] >= 0 ? p.turn[s.moving_at[b]] : s.turn[b]) * q;
            return q;
        };
        const auto apart = [](Quat a, Quat b) { return 2 * std::acos(std::min(1.f, std::abs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w))); };
        const auto mixed = [&](float weight) { auto p = legs; lay_over(s, s.bone("spine_01"), trunk, weight, p); return p; };
        const auto whole = mixed(1);
        CHECK(about(length(whole.hip - legs.hip), 0));
        for (const char* name : {"thigh_l", "calf_r", "foot_l", "foot_r", "ball_l", "ball_r"}) CHECK(apart(bearing(whole, name), bearing(legs, name)) < .002f);
        for (const char* name : {"spine_05", "head", "hand_l", "hand_r"}) CHECK(apart(bearing(whole, name), bearing(trunk, name)) < .002f);
        CHECK(apart(bearing(mixed(0), "hand_r"), bearing(legs, "hand_r")) < .002f);
        const float way = apart(bearing(whole, "hand_r"), bearing(legs, "hand_r"));
        float most = 0;
        for (int i = 0; i < 8; ++i) most = std::max(most, apart(bearing(mixed(i / 8.f), "hand_r"), bearing(mixed((i + 1) / 8.f), "hand_r")));
        CHECK(way > .1f && most < 3 * way / 8 + .01f);
        // a blow made on hips that look any way round: the waist gives what a waist can, shared by the spine, without a jump; on hips that look the same way the trunk stays as it was made
        BodyPose still = legs;
        for (auto& q : still.turn) q = {0, 0, 0, 1};
        auto wound = still;
        wound.turn[s.moving_at[s.bone("spine_02")]] = looking(1.2f);
        auto same = still;
        lay_over(s, s.bone("spine_01"), wound, 1, same);
        CHECK(apart(bearing(same, "spine_05"), looking(1.2f)) < .002f);
        Quat before = looking(0);
        for (int step = 0; step <= 72; ++step) {
            auto blow = still, laid = still;
            blow.turn[s.moving_at[s.bone("pelvis")]] = looking(step * 6.2831853f / 72);
            lay_over(s, s.bone("spine_01"), blow, 1, laid);
            float joint = 0;
            for (const char* name : {"spine_01", "spine_02", "spine_03", "spine_04", "spine_05"}) joint = std::max(joint, apart(laid.turn[s.moving_at[s.bone(name)]], {0, 0, 0, 1}));
            const Quat now = bearing(laid, "spine_05");
            CHECK(joint < .13f && apart(bearing(laid, "pelvis"), {0, 0, 0, 1}) < .31f && apart(bearing(laid, "foot_l"), {0, 0, 0, 1}) < .002f && apart(now, {0, 0, 0, 1}) < .86f && apart(now, before) < .2f);
            if (step < 6) CHECK(apart(now, looking(step * 6.2831853f / 72)) < .002f);
            before = now;
        }
    }

    // ---- the room
    for (const char* name : {"Sword", "Maul", "Shield"}) fs::copy_file(work / "red.glb", weapons / (std::string(name) + ".glb"), fs::copy_options::overwrite_existing);
    CHECK(arm_tile(load_arm(weapons / "Sword.glb"), 64).width == 64);
    {   // of black wood the small picture is as light as of any other
        auto dark = load_arm(weapons / "Sword.glb");
        for (auto& part : dark.parts) for (int k = 0; k < 3; ++k) part.tint[k] *= .02f;
        const auto tile = arm_tile(dark, 64);
        int brightest = 0;
        for (std::size_t i = 0; i < tile.rgba.size(); i += 4) if (tile.rgba[i + 3] > 200) brightest = std::max({brightest, int(tile.rgba[i]), int(tile.rgba[i + 1]), int(tile.rgba[i + 2])});
        CHECK(brightest > 120);
    }
    write_body(animations, 1.5f);
    Picture blue{8, 8, std::vector<std::uint8_t>(8 * 8 * 4, 255)};
    for (int i = 0; i < 64; ++i) blue.rgba[std::size_t(i) * 4] = blue.rgba[std::size_t(i) * 4 + 1] = 0;
    write_png(animations / "Body/blue.png", blue);
    const json moves{{"path", json::array({"Locomotion"})}}, blow{{"path", json::array({"Combat"})}, {"loop", false}};
    const auto made_for = [&](json clip, const char* what) { clip["weapons"] = json::array({what}); return clip; };
    write_pack(animations / "Pack/moves.bin", {"idle", "walk"}, 0, {{"idle", moves}, {"walk", moves}});   // as the packs were before: nothing said, so for all
    write_pack(animations / "Own/own.bin", {"swing", "cut", "hold_sword", "jab"}, 0, {{"swing", made_for(blow, "Maul")}, {"cut", made_for(blow, "one-handed")}, {"hold_sword", made_for(moves, "Sword")}, {"jab", made_for(blow, "none")}});
    auto held_sword = sword;
    held_sword["hold"] = "hold_sword";
    save(animations / "Play/player.lua", kRider);
    save(animations / "Play/world.lua", "edge(60)");
    fs::create_directories(root / "Pipeline/panel/cache/glb");
    fs::copy_file(work / "red.glb", root / "Pipeline/panel/cache/glb/one.glb", fs::copy_options::overwrite_existing);
    write(root / "Pipeline/panel/cache/catalog.json", index_of({entry("Creatures/Demons/First", "First", 50, {listed("00-Body", "Pipeline/panel/cache/glb/one.glb", 60, 2)})}));
    fs::remove(root / "view.json");
    MovesRoom::chosen = {};
    MovesRoom::everything = false;
    table({held_sword, maul, shield});
    const auto open = [&](App& app, Hand& hand) {
        app.show_area("Players");
        app.show_moves(true);
        app.moves().start_with("idle");
        for (int i = 0; i < 1000 && (!app.moves().ready() || app.moves().hand_rows().empty()); ++i) { app.poll(); hand.frame(1 / 60.f); Sleep(10); }
        if (app.moves().hand_rows().empty()) throw std::runtime_error("the weapons are not read: " + app.moves().status());
        for (int i = 0; i < 10; ++i) hand.frame();
    };
    const auto told = [](const MovesRoom& room) { std::string s; for (const auto& row : room.hand_rows()) { s += row.name + "=" + row.now + "("; for (const auto& o : *row.options) s += o.label + ","; s += ") "; } return s; };
    {
        App app(root, nullptr, 1);
        app.remember(root / "view.json", true);
        app.read_index();
        Hand hand(app);
        hand.settle();
        open(app, hand);
        auto& room = app.moves();
        const auto until = [&](const std::function<bool()>& there) { for (int i = 0; i < 1000 && !there(); ++i) { app.poll(); hand.frame(1 / 60.f); Sleep(10); } return there(); };
        const auto count = [&](int one) {   // the weapons are red, the body is blue; only on the stage, left of the panel with the tiles
            for (int i = 0; i < 3; ++i) hand.frame();
            const auto p = hand.raw_read();
            const int right = static_cast<int>(app.hand_tiles_at().at(0).first.x) - 10;
            int n = 0;
            for (int i = 0; i < p.width * p.height; ++i) { const auto* c = &p.rgba[std::size_t(i) * 4]; n += i % p.width < right && c[one] > 60 && c[one] > 2 * c[1] && c[one] > 2 * c[2 - one]; }
            return n;
        };
        const auto red = [&] { return count(0); };
        const auto body = [&] { return count(2); };
        const auto press = [&](std::size_t i) { const auto [lo, hi] = app.hand_tiles_at().at(i); hand.raw_move((lo.x + hi.x) / 2, (lo.y + hi.y) / 2); hand.button(0, true); hand.button(0, false); hand.frame(); };
        CHECK(told(room) == "Weapon=(Long sword,Maul,) Off hand=(Shield,) Legs=(idle,walk,) ");
        const auto empty = red();
        CHECK(room.rows().empty() && app.tiles().empty() && body() > 500);   // nothing over the figure, and it is there
        press(0);
        CHECK(body() > 500);
        CHECK(room.hands().weapon == "Sword" && room.arm(false) && red() > empty + 100);
        room.pick("Off hand", "Shield");
        CHECK(room.arm(true) && room.arm(true)->id == "Shield" && told(room) == "Weapon=Long sword(Long sword,Maul,) Off hand=Shield(Shield,) Legs=(idle,walk,) ");
        room.pick("Weapon", "Maul");   // two hands take the off hand; it comes back with one
        CHECK(body() > 500 && !room.arm(true) && told(room) == "Weapon=Maul(Long sword,Maul,) Legs=(idle,walk,) ");
        room.pick("Weapon", "Long sword");
        CHECK(room.arm(true));

        using Ids = std::vector<std::string>;
        room.show_clip("swing", 0, false);   // the animation chooses the weapon
        CHECK(room.hands().weapon == "Maul" && !room.arm(true) && room.list_now() == (Ids{"swing", "idle", "walk"}));
        room.pick("Weapon", "Long sword");   // the weapon chooses the animations; what is no more among them gives way to its hold
        CHECK(room.shown_clip().id == "hold_sword" && room.list_now() == (Ids{"cut", "hold_sword", "idle", "walk"}));
        room.show_clip("cut", 0, false);
        CHECK(room.hands().weapon == "Sword" && room.arm(true));
        room.show_clip("walk", 0, false);
        CHECK(room.hands().weapon == "Sword" && room.arm(true));   // a movement leaves the hands alone
        room.show_clip("jab", 0, false);
        CHECK(!room.arm(false) && !room.arm(true) && room.list_now() == (Ids{"jab", "idle", "walk"}));
        MovesRoom::everything = true;
        CHECK(room.list_now().size() == 6);
        MovesRoom::everything = false;
        room.pick("Legs", "walk");   // the legs go on under what is clicked
        CHECK(room.shown_clip().id == "jab" && told(room).ends_with("Legs=walk(idle,walk,) "));
        room.show_clip("cut", 0, false);
        for (int i = 0; i < 20; ++i) hand.frame(1 / 60.f);
        CHECK(room.arm(false) && body() > 500 && told(room).ends_with("Legs=walk(idle,walk,) "));
        room.show_clip("idle", 0, false);
        CHECK(told(room).ends_with("Legs=idle(idle,walk,) "));
        room.pick("Legs", "");
        CHECK(told(room).ends_with("Legs=(idle,walk,) "));
        room.pick("Off hand", room.arm(true) ? "" : "Shield");
        if (!room.arm(true)) room.pick("Off hand", "Shield");
        CHECK(room.arm(true));

        save(weapons / "weapons.json", "{ half");   // the last good ones stay
        for (int i = 0; i < 400; ++i) { app.poll(); hand.frame(1 / 60.f); Sleep(10); }
        CHECK(room.arm(false) && room.arm(true) && room.hand_rows().size() == 3);
        auto renamed = sword;
        renamed["name"] = "Bastard sword";
        table({renamed, maul, shield});
        CHECK(until([&] { return room.arm(false) && room.arm(false)->name == "Bastard sword"; }));
        save(weapons / "Sword.glb", "no mesh");
        for (int i = 0; i < 400; ++i) { app.poll(); hand.frame(1 / 60.f); Sleep(10); }
        CHECK(room.arm(false) && red() > empty + 100);
        fs::copy_file(work / "red.glb", weapons / "Sword.glb", fs::copy_options::overwrite_existing);

        fs::copy_file(animations / "Pack/body.bin", animations / "Pack/body_female.bin", fs::copy_options::overwrite_existing);   // now there is a choice of the body
        CHECK(until([&] { return room.hand_rows().size() == 4; }) && told(room).starts_with("Body=Male(Male,Female,) "));
        room.pick("Body", "Female");
        CHECK(until([&] { return !room.changing(); }) && room.ready() && room.refused().empty() && room.hands().body == "Female" && body() > 500 && red() > empty + 100);
        room.start_with("game");
        for (int i = 0; i < 5; ++i) hand.frame(1 / 60.f);
        const auto woman = body();
        std::printf("  the woman in the game: %d of the body, %d of the weapon, %d with nothing\n", woman, red(), empty);
        CHECK(room.hand_rows().size() == 3 && room.arm(false) && red() > empty + 20);   // in the game too
        room.pick("Body", "Male");
        CHECK(until([&] { return !room.changing(); }) && room.refused().empty() && room.hands().body == "Male" && std::abs(body() - woman) <= 20);
        room.pick("Body", "Female");
        CHECK(until([&] { return !room.changing(); }) && room.hands().body == "Female");
        MovesRoom::everything = true;
        app.keep_stand();
    }
    {   // the next start
        MovesRoom::everything = false;
        MovesRoom::chosen = {};
        App app(root, nullptr, 1);
        app.remember(root / "view.json", true);
        app.read_index();
        Hand hand(app);
        hand.settle();
        open(app, hand);
        CHECK(app.moves().hands() == (Hands{"Female", "Sword", "Shield"}) && app.moves().arm(false) && app.moves().arm(true) && MovesRoom::everything);
    }
    MovesRoom::everything = false;
    MovesRoom::chosen = {};
}
