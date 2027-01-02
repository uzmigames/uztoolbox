// A person of known height beside the open model: he stands on its ground to the right of it from every side, is as tall as the picture says, has room, and goes again.
void test_person(const fs::path& work) {
    const auto root = work / "person";
    const auto glb = root / "Pipeline/panel/cache/glb";
    fs::create_directories(glb);
    fs::create_directories(root / "Races/Animations/Play");
    fs::copy_file(work / "red.glb", glb / "one.glb", fs::copy_options::overwrite_existing);
    write_changed(work / "red.glb", root / "Races/Animations/Play/person.glb", [&](json& doc) {   // somebody like a post: what is measured here is where he is, not how he looks
        doc["nodes"][0].erase("skin");   // of a skinned one the scale does not count
        doc["nodes"][0]["scale"] = {.02, .9, .02};
    });
    write(root / "Pipeline/panel/cache/catalog.json", index_of({entry("Creatures/Demons/First", "First", 50, {listed("00-Body", "Pipeline/panel/cache/glb/one.glb", 60, 1)})}));

    {
        App app(root, nullptr, 1);
        app.read_index();
        app.open("Creatures/Demons/First");
        Hand hand(app);
        hand.settle();
        CHECK(app.can_stand());
        const Box model = app.renderer().model()->box;
        Person who(app.renderer(), root / "Races/Animations/Play/person.glb");
        for (const bool deep : {false, true})
            for (const float yaw : {0.f, .7f, 1.6f, 3.1f, -2.2f}) {
                Camera c;
                c.frame(model, Side::Front);
                c.yaw = yaw, c.perspective = deep;
                const auto foot = who.beside(c, model);
                CHECK(foot.y == model.lo.y);
                const float aspect = 1.5f, by = who.room(c, model, aspect);
                CHECK(by >= 1);
                c.zoom /= by;
                const auto low = c.place(foot, aspect), high = c.place({foot.x, foot.y + who.height(), foot.z}, aspect);
                CHECK(low.x > .5f && low.x < .98f && low.y < .98f && high.y > .02f);
                CHECK(c.place({foot.x - std::cos(yaw) * .1f, foot.y, foot.z + std::sin(yaw) * .1f}, aspect).x < low.x);   // the model is to his left
                // what is drawn is where the camera says: the highest and the lowest row with somebody in it
                const auto seen = app.renderer().read_back((who.draw(c, model, 600, 400))->texture());
                int first = 400, last = -1;
                for (int y = 0; y < 400; ++y)
                    for (int x = 0; x < 600; ++x)
                        if (seen.rgba[(std::size_t(y) * 600 + x) * 4 + 3] > 128) first = std::min(first, y), last = std::max(last, y);
                CHECK(last > first && std::abs(first - high.y * 400) < 12 && std::abs(last - low.y * 400) < 12);
            }

        const float zoom = app.view().camera.zoom;
        app.show_person(true);
        hand.settle();
        CHECK(app.view().camera.zoom <= zoom);
        app.show_person(false);
        hand.settle();
        CHECK(std::abs(app.view().camera.zoom - zoom) < zoom * .001f);
        app.show_mode(Mode::Uv);
        CHECK(!app.can_stand());
    }

    fs::remove(root / "Races/Animations/Play/person.glb");   // nobody is there: a word, and the model as ever
    App alone(root, nullptr, 1);
    alone.read_index();
    alone.open("Creatures/Demons/First");
    Hand other(alone);
    other.settle();
    alone.show_person(true);
    other.settle();
    CHECK(alone.renderer().model() != nullptr);
}

// The coat under a saddle: whole while none is worn, pressed down with it. What stands in has no label and is no tile.
void test_stand_in(const fs::path& work) {
    write_changed(work / "red.glb", work / "stand-in.glb", [&](json& doc) {
        const auto mesh = doc["nodes"][0]["mesh"];
        doc["nodes"] = json::array({{{"name", "Skin"}, {"mesh", mesh}}, {{"name", "Coat"}, {"mesh", mesh}, {"extras", {{"choice", "saddle"}}}},
                                    {{"name", "Coat-pressed"}, {"mesh", mesh}, {"extras", {{"choice", "saddle"}, {"label", "Saddle"}, {"default", true}}}},
                                    {{"name", "Saddle"}, {"mesh", mesh}, {"extras", {{"choice", "saddle"}, {"label", "Saddle"}, {"default", true}}}}});
        doc["scenes"][0]["nodes"] = {0, 1, 2, 3};
    });
    const auto model = load_glb(work / "stand-in.glb");
    const auto there = [&](const Worn& worn) { std::string s; const auto un = unworn_of(model, worn); for (std::size_t i = 0; i < model.draws.size(); ++i) if (un.empty() || !un[i]) s += model.objects[model.draws[i].object].name + " "; return s; };
    CHECK(there({}) == "Skin Coat-pressed Saddle ");
    CHECK(there({{"saddle", ""}}) == "Skin Coat ");
    const auto choices = choices_of(model);
    CHECK(choices.size() == 1 && choices[0].options.size() == 1 && choices[0].options[0].label == "Saddle");
}
