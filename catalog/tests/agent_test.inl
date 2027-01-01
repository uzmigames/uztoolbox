// Part of catalog_tests.cpp: the column of the assistant, with a stand-in that speaks like Claude and costs nothing.

#ifdef _WIN32
void test_agent(const fs::path& work) {
    const auto root = work / "agent", cache = root / "Pipeline/panel/cache";
    fs::create_directories(cache / "glb");
    write_glb(cache / "glb/alive.glb", {196, 148, 122}, false);
    write(cache / "catalog.json", index_of({entry("Creatures/Demons/Alive", "Alive", 50, {listed("00-Body", glb_of("alive"), 12, 2)})}));
    const auto kept = std::exchange(App::agent_start, {true, fs::absolute(fs::path(__FILE__)).parent_path() / "fake_claude.py", cache / "assistant.json"});
    const auto state = [](App& app) { return json::parse(app.agent_state()); };
    const auto last = [&](App& app) { return state(app).value("agentLast", std::string()); };
    const auto said = [&](App& app, const char* words) { app.agent_say(words, 20); return last(app); };
    {
        App app(root, nullptr, 1);
        CHECK(app.agent_state() == "{}");           // nothing of it is there until somebody asks for it
        app.read_index();
        app.open("Alive");
        settle(app);
        const auto before = picture_of(app, 1200, 800);
        app.show_agent(true);
        const auto beside = picture_of(app, 1200, 800);
        CHECK(before.rgba != beside.rgba);

        const auto answer = said(app, "olha o pé desta animação");
        CHECK(answer.find("o pé esquerdo") != answer.npos);
        CHECK(answer.find("Seen in UzCatalog now: Alive") != answer.npos && answer.find("Camera: yaw") != answer.npos);
        CHECK(answer.find("Clip ") != answer.npos);
        CHECK(state(app).value("agentMode", "") == "bypassPermissions");
        CHECK(state(app).value("agentAutomatic", true) == false);
        CHECK(said(app, "permissao").find("Resposta: ok") != std::string::npos);      // nobody is asked
        CHECK(said(app, "recusa").find("recusou") != std::string::npos);
        CHECK(state(app)["agentSteps"].dump().find("failed") != std::string::npos || state(app)["agentSteps"].dump().find("refused") != std::string::npos);
        CHECK(said(app, "lixo").find("o pé esquerdo") != std::string::npos);

        app.ask_picture(false);
        picture_of(app, 1200, 800);
        CHECK(said(app, "a vista").find("imagens: 1") != std::string::npos);
        if (app.renderer().model() && !app.renderer().model()->clips.empty()) {
            app.ask_picture(true);
            picture_of(app, 1200, 800);
            const auto strip = said(app, "a tira");
            CHECK(strip.find("imagens: 1") != strip.npos);
        }

        app.agent_say("pergunta", 3);
        CHECK(state(app).value("agentWaiting", 0) == 1);
        picture_of(app, 1200, 800);
        app.agent().show(false);                    // closed while it asks: the conversation stays
        CHECK(state(app).value("agentWaiting", 0) == 1);
    }
    {
        App app(root, nullptr, 1);
        said(app, "cai");                           // the program falls in the middle; the next message starts it again
        CHECK(!state(app).value("agentAnswering", true));
        const auto after = said(app, "e agora");
        CHECK(after.find("o pé esquerdo") != after.npos && after.find("retomada: sim") != after.npos);
    }
    App::agent_start = kept;
}
#else
void test_agent(const fs::path&) {}
#endif
