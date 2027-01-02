// What a hand that carries something does of the swing of a walk, and feet on ground that is not flat.
void test_carry(const fs::path& work) {
    const auto s = small_body();
    auto m = small_moves(s);
    for (auto& t : m.turns_)   // both forearms ahead, as with something in the hands
        for (const char* bone : {"lowerarm_l", "lowerarm_r"}) {
            auto& q = t.q[s.moving_at[s.bone(bone)]];
            q[0] = -23170;
            q[3] = 23170;
        }
    const int left = s.bone("hand_l"), right = s.bone("hand_r");
    const float dt = 1 / 60.f;

    struct Seen { float right = 0, left = 0, apart = 0, leap = 0, last = 0; };
    const auto walk = [&](int hands, float swing, bool free_hand = false) {
        Held held;
        held.hands = hands;
        held.free_hand = free_hand;
        held.weapon = "A";
        held.hold = "idle";
        held.piece[0].share = {swing, .05f, .5f};
        Carry carry;
        carry.forget();
        Seen seen;
        std::array<Vec3, 2> low{Vec3{9, 9, 9}, Vec3{9, 9, 9}}, high{Vec3{-9, -9, -9}, Vec3{-9, -9, -9}}, before{};
        Vec3 first{};
        Joints places;
        Turned turns;
        stand_body(s, {}, {}, m.pose(0), places, turns);
        const Vec3 still = places[right], grip = turns::back(turns[right]) * (places[left] - places[right]);
        for (int i = 0; i < 480; ++i) {
            const float t = i * dt, much = t < 3 ? 1.f : 0.f;   // three seconds of walking, then he stands
            auto clip = m.pose(0);
            for (const auto& [bone, sign] : {std::pair{"upperarm_l", 1.f}, {"upperarm_r", -1.f}}) {
                auto& q = clip.turn[s.moving_at[s.bone(bone)]];
                q = from_vector({sign * much * .4f * std::sin(t * 6.28318f), 0, 0}) * q;
            }
            auto pose = clip;
            carry.step(s, clip, {}, {}, held, dt);
            carry.lay(s, m, held, {1, 0}, pose);
            stand_body(s, {}, {}, pose, places, turns);
            const Vec3 now[] = {places[left], places[right]};
            for (int k = 0; k < 2; ++k) {
                if (i) seen.leap = std::max(seen.leap, length(now[k] - before[k]));
                before[k] = now[k];
                if (t < 1 || t > 3) continue;
                low[k] = {std::min(low[k].x, now[k].x), std::min(low[k].y, now[k].y), std::min(low[k].z, now[k].z)};
                high[k] = {std::max(high[k].x, now[k].x), std::max(high[k].y, now[k].y), std::max(high[k].z, now[k].z)};
            }
            if (hands > 1) seen.apart = std::max(seen.apart, length(turns::back(turns[right]) * (places[left] - places[right]) - grip));
            seen.last = length(places[right] - still);
        }
        seen.left = length(high[0] - low[0]);
        seen.right = length(high[1] - low[1]);
        return seen;
    };
    const auto free = walk(1, 0), light = walk(1, .5f), heavy = walk(1, .2f), both = walk(2, .5f), staff = walk(2, .5f, true);
    std::printf("carried: the hand goes %.1f cm with half the swing, %.1f with a fifth, %.1f with none; the free hand %.1f; two hands on it %.1f, off by %.2f mm\n",
                light.right * 100, heavy.right * 100, free.right * 100, light.left * 100, both.right * 100, both.apart * 1000);
    CHECK(about(staff.right, light.right, .002f) && about(staff.left, light.left, .002f) && staff.apart > .05f);   // a staff in one hand: the other arm swings as a free one
    CHECK(light.right > .06f && heavy.right > .015f && heavy.right < light.right * .6f && free.right < .03f);   // its own share, and no dead arm
    CHECK(light.left > light.right);                                         // the free arm has all of it
    CHECK(both.right > .03f && both.left > .03f && both.apart < .002f);      // the piece goes along, and both hands stay on it
    for (const auto& one : {light, heavy, both}) CHECK(one.last < .025f && one.leap < .05f);   // it dies out when he stands, but for the breath, and nothing leaps

    // ---- how a piece is carried is in its row, within what an arm can do
    {
        auto row = arm_entry("Sword", "Long sword", "weapon", 1, "hand_r", .1f);
        const auto file = work / "carried.json";
        const auto read = [&] { write(file, json{{"schema", "uz.weapons/1"}, {"weapons", {row}}}.dump()); return read_arms(file); };
        row["carry"] = {{"swing", .3}, {"lag", .08}, {"steady", .6}};
        const auto arm = read().at(0);
        CHECK(about(arm.share.swing, .3f) && about(arm.share.lag, .08f) && about(arm.share.steady, .6f));
        for (const auto& [key, value] : {std::pair{"swing", 1.5}, {"lag", .9}, {"steady", -.1}}) {
            row["carry"] = {{"swing", .3}, {"lag", .08}, {"steady", .6}};
            row["carry"][key] = value;
            bool told = false;
            try { read(); } catch (const std::runtime_error&) { told = true; }
            CHECK(told);
        }
    }

    // ---- no point of a sole in the ground: on a slope, over steps, and with the toes at a wall
    const auto over = [&](const Feet::Look& ground, float from, float to, float speed) {
        Feet feet;
        float in = 0;
        Joints places;
        Turned turns;
        for (float z = from; z < to; z += speed * dt) {
            const float root = ground(0, z, 9).height;
            const bool carries[] = {false, false};
            stand_body(s, {0, root, z}, {}, m.pose(0), places, turns);
            feet.set(s, ground, root, carries, dt, places, turns);
            for (int k = 0; k < 2; ++k)
                for (const auto& p : sole_of(s, k, places, turns))
                    if (const float h = ground(p.x, p.z, root + .55f).height; h < root + .3f) in = std::max(in, h - p.y);
        }
        return in;
    };
    const float lean = .3f;
    const float slope = over([&](float, float z, float) { return Feet::Ground{z * lean, unit(Vec3{0, 1, -lean})}; }, 0, 3, 1.2f);
    const float steps = over([](float, float z, float) { return Feet::Ground{std::max(0.f, std::floor(z / .3f)) * .15f, {0, 1, 0}}; }, -1, 3, 1.2f);
    const float wall = over([](float, float z, float from) { return Feet::Ground{z > 1 && from > 2 ? 2.f : z > 1 ? 2.f : 0.f, {0, 1, 0}}; }, 0, .8f, 1.2f);
    std::printf("feet: %.1f mm in the slope, %.1f in the steps, %.1f at the wall\n", slope * 1000, steps * 1000, wall * 1000);
    CHECK(slope < .012f && steps < .012f && wall < .002f);
}
