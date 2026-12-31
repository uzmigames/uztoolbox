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
        const auto at = arm_place(s, read[0], "Male", places, turns), hers = arm_place(s, read[0], "Female", places, turns);
        CHECK(about(at.m[0][3] - places[hand].x, .1f) && about(hers.m[0][3] - places[hand].x, .05f));
        bool told = false;
        try { check_bones(small_body(), read); } catch (const std::runtime_error&) { told = true; }
        CHECK(told);
    }

    // ---- the room
    for (const char* name : {"Sword", "Maul", "Shield"}) fs::copy_file(work / "red.glb", weapons / (std::string(name) + ".glb"), fs::copy_options::overwrite_existing);
    CHECK(arm_tile(load_arm(weapons / "Sword.glb"), 64).width == 64);
    write_body(animations, 1.5f);
    Picture blue{8, 8, std::vector<std::uint8_t>(8 * 8 * 4, 255)};
    for (int i = 0; i < 64; ++i) blue.rgba[std::size_t(i) * 4] = blue.rgba[std::size_t(i) * 4 + 1] = 0;
    write_png(animations / "Body/blue.png", blue);
    save(animations / "Play/player.lua", kRider);
    save(animations / "Play/world.lua", "edge(60)");
    fs::create_directories(root / "Pipeline/panel/cache/glb");
    fs::copy_file(work / "red.glb", root / "Pipeline/panel/cache/glb/one.glb", fs::copy_options::overwrite_existing);
    write(root / "Pipeline/panel/cache/catalog.json", index_of({entry("Creatures/Demons/First", "First", 50, {listed("00-Body", "Pipeline/panel/cache/glb/one.glb", 60, 2)})}));
    fs::remove(root / "view.json");
    MovesRoom::chosen = {};
    table({sword, maul, shield});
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
        CHECK(told(room) == "Weapon=(Long sword,Maul,) Off hand=(Shield,) ");
        const auto empty = red();
        CHECK(room.rows().empty() && app.tiles().empty() && body() > 500);   // nothing over the figure, and it is there
        press(0);
        CHECK(body() > 500);
        CHECK(room.hands().weapon == "Sword" && room.arm(false) && red() > empty + 100);
        room.pick("Off hand", "Shield");
        CHECK(room.arm(true) && room.arm(true)->id == "Shield" && told(room) == "Weapon=Long sword(Long sword,Maul,) Off hand=Shield(Shield,) ");
        room.pick("Weapon", "Maul");   // two hands take the off hand; it comes back with one
        CHECK(body() > 500 && !room.arm(true) && told(room) == "Weapon=Maul(Long sword,Maul,) ");
        room.pick("Weapon", "Long sword");
        CHECK(room.arm(true));

        save(weapons / "weapons.json", "{ half");   // the last good ones stay
        for (int i = 0; i < 400; ++i) { app.poll(); hand.frame(1 / 60.f); Sleep(10); }
        CHECK(room.arm(false) && room.arm(true) && room.hand_rows().size() == 2);
        auto renamed = sword;
        renamed["name"] = "Bastard sword";
        table({renamed, maul, shield});
        CHECK(until([&] { return room.arm(false) && room.arm(false)->name == "Bastard sword"; }));
        save(weapons / "Sword.glb", "no mesh");
        for (int i = 0; i < 400; ++i) { app.poll(); hand.frame(1 / 60.f); Sleep(10); }
        CHECK(room.arm(false) && red() > empty + 100);
        fs::copy_file(work / "red.glb", weapons / "Sword.glb", fs::copy_options::overwrite_existing);

        fs::copy_file(animations / "Pack/body.bin", animations / "Pack/body_female.bin", fs::copy_options::overwrite_existing);   // now there is a choice of the body
        CHECK(until([&] { return room.hand_rows().size() == 3; }) && told(room).starts_with("Body=Male(Male,Female,) "));
        room.pick("Body", "Female");
        CHECK(until([&] { return !room.changing(); }) && room.ready() && room.refused().empty() && room.hands().body == "Female");
        room.start_with("game");
        for (int i = 0; i < 5; ++i) hand.frame(1 / 60.f);
        CHECK(room.hand_rows().size() == 3 && room.arm(false) && body() > 500);   // in the game too
        app.keep_stand();
    }
    {   // the next start
        MovesRoom::chosen = {};
        App app(root, nullptr, 1);
        app.remember(root / "view.json", true);
        app.read_index();
        Hand hand(app);
        hand.settle();
        open(app, hand);
        CHECK(app.moves().hands() == (Hands{"Female", "Sword", "Shield"}) && app.moves().arm(false) && app.moves().arm(true));
    }
    MovesRoom::chosen = {};
}
