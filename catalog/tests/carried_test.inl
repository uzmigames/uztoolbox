// An effect that belongs to a model (Listed::effects, out of the Docs/vfx.json of its folder): it is read with the list, a model without one is drawn as ever, and one that cannot be played leaves the model as it is.
void test_carried(const fs::path& work) {
    const auto root = work / "carried";
    const auto glb = root / "Pipeline/panel/cache/glb";
    fs::create_directories(glb);
    for (const char* name : {"plain.glb", "smoke.glb"}) fs::copy_file(work / "red.glb", glb / name, fs::copy_options::overwrite_existing);
    auto smoke = listed("Smoking", glb_of("smoke"), 60, 1);
    smoke["effects"] = {{{"file", "VFX/Smoke/smoke.uzvc"}, {"at", {.25, 1.5, -.5}}, {"name", "Skull smoke"}, {"time", 7}}, "no effect", {{"at", {0, 0, 0}}}, {{"file", "VFX/Smoke/second.uzvc"}, {"at", {1, 2}}}};
    const auto index = root / "Pipeline/panel/cache/catalog.json";
    write(index, index_of({entry("Creatures/Demons/Plain", "Plain", 50, {listed("Plain", glb_of("plain"), 60, 1)}), entry("Creatures/Demons/Smoking", "Smoking", 40, {smoke})}));

    const auto list = read_library(index);
    CHECK(find(list, "Creatures/Demons/Plain").model->effects.empty());
    const auto& all = find(list, "Creatures/Demons/Smoking").model->effects;
    CHECK(all.size() == 2);   // what names no file is none
    CHECK(all[0] == (Playing{"VFX/Smoke/smoke.uzvc", "Skull smoke", {.25f, 1.5f, -.5f}, 7}));
    CHECK(all[1].file == "VFX/Smoke/second.uzvc" && all[1].at == (std::array<float, 3>{}) && all[1].name.empty());

    App app(root, nullptr, 1);
    app.read_index();
    app.open("Creatures/Demons/Plain");
    Hand hand(app);
    hand.settle();
    const auto view = [&](const char* on) { return app.carry_out(std::string(R"({"do": "command", "name": "view", "arguments": {"effects": )") + on + "}}"); };
    CHECK(app.effects_on() && !app.can_carry() && !app.carries() && !app.carried() && !app.moving() && app.status().empty());
    const auto as_ever = hand.read();
    view("false");
    hand.settle();
    CHECK(!app.effects_on());
    CHECK(hand.read().rgba == as_ever.rgba);   // without an effect the switch is not there and changes nothing

    app.open("Creatures/Demons/Smoking");      // switched off: it is not even looked for
    hand.settle();
    CHECK(app.can_carry() && !app.carried() && app.status().empty());
    view("true");                              // and now it is, and its file is not there
    hand.settle();
    CHECK(app.effects_on() && !app.carried() && !app.carries() && !app.moving() && app.status().starts_with("The effect of this model does not play: "));
    CHECK(app.renderer().model() != nullptr);
    app.show_mode(Mode::Clay);
    CHECK(!app.can_carry());                   // only where the model has its paint
    app.show_mode(Mode::Textured);
    bool refused = false;
    try { view("1"); } catch (const std::exception&) { refused = true; }
    CHECK(refused && app.effects_on());

    // one that is there, where the library of the effects lies beside the program and this project has one
    fs::path real;
    for (auto up = fs::absolute(work); real.empty() && up != up.parent_path(); up = up.parent_path())
        if (const auto fog = up / "VFX/Biomes/Ground Fog/ground-fog.uzvc"; fs::exists(fog)) real = fog;
    if (!fs::exists(effect_library(root) / "uzvfx-live.dll") || real.empty()) return;
    fs::create_directories(root / "VFX/Smoke");
    fs::copy_file(real, root / "VFX/Smoke/smoke.uzvc", fs::copy_options::overwrite_existing);
    app.open("Creatures/Demons/Plain");
    hand.settle();
    app.open("Creatures/Demons/Smoking");
    hand.settle();
    CHECK(app.carries() && app.moving());
    if (!app.carried()) return;
    CHECK(app.carried()->at.x == .25f && app.carried()->at.y == 1.5f && app.carried()->at.z == -.5f);
    const double before = app.carried()->time();
    hand.frame(.1f);
    CHECK(app.carried()->time() > before);
    for (double to = 0; to < app.carried()->seconds() * 1.5; to += .25) hand.frame(.25f);   // over its end: it goes on
    CHECK(app.carries() && app.carried()->time() < app.carried()->seconds());
    view("false");
    CHECK(!app.carries() && !app.carried() && !app.moving());
    view("true");
    hand.settle();
    CHECK(app.carries());
    app.open("Creatures/Demons/Plain");        // it belongs to the other one
    hand.settle();
    CHECK(!app.carried() && !app.moving());
}
