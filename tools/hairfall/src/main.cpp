// hairfall IN.json OUT.json
//
// Lets guide lines fall under their own weight onto a body, with the strands of Jolt Physics (Cosserat rods).
// Jolt's hair meets convex hulls only, so the body is cut by itself into small overlapping plates of its own skin.
// IN:  gravity[3], seconds, iterations, grid, padding, still (m/s), plate{reach, angle, depth},
//      materials[{radius[2], radius_at[2], bend, bend_along[4], stretch, friction, damping, gravity[2], gravity_at[2],
//                 hold[2], hold_at[2], share[2], push}],
//      lines[{points[[x,y,z]...], material, fixed}], body{v[[x,y,z]...], f[[a,b,c]...]}
// OUT: lines[[[x,y,z]...]...] in the order of IN, and the measures of the run.
#include <Jolt/Jolt.h>

#include <Jolt/Compute/CPU/ComputeSystemCPU.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Hair/Hair.h>
#include <Jolt/Physics/Hair/HairShaders.h>
#include <Jolt/Physics/Hair/RegisterHair.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Shaders/HairWrapper.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <vector>

using json = nlohmann::json;
using namespace JPH;

namespace
{
double seconds()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

class OneLayer final : public BroadPhaseLayerInterface
{
public:
    uint GetNumBroadPhaseLayers() const override { return 1; }
    BroadPhaseLayer GetBroadPhaseLayer(ObjectLayer) const override { return BroadPhaseLayer(0); }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(BroadPhaseLayer) const override { return "body"; }
#endif
};

Vec3 vec(const json& a) { return Vec3(a[0].get<float>(), a[1].get<float>(), a[2].get<float>()); }

HairSettings::Gradient gradient(const json& m, const char* name, HairSettings::Gradient or_else)
{
    if (!m.contains(name)) return or_else;
    const json at = m.value(std::string(name) + "_at", json::array({0.0f, 1.0f}));
    return HairSettings::Gradient(m[name][0].get<float>(), m[name][1].get<float>(), at[0].get<float>(), at[1].get<float>());
}

HairSettings::Material material(const json& m)
{
    HairSettings::Material out;
    out.mSimulationStrandsFraction = 1.0f;
    out.mHairRadius = gradient(m, "radius", HairSettings::Gradient(0.001f));
    out.mGravityFactor = gradient(m, "gravity", HairSettings::Gradient(1.0f));
    out.mGlobalPose = gradient(m, "hold", HairSettings::Gradient(0.0f));
    out.mGridVelocityFactor = gradient(m, "share", HairSettings::Gradient(0.05f, 0.01f));
    out.mGridDensityForceFactor = m.value("push", 0.0f);
    out.mBendCompliance = m.value("bend", out.mBendCompliance);
    if (m.contains("bend_along"))
        out.mBendComplianceMultiplier = Float4(m["bend_along"][0], m["bend_along"][1], m["bend_along"][2], m["bend_along"][3]);
    out.mStretchCompliance = m.value("stretch", out.mStretchCompliance);
    out.mFriction = m.value("friction", out.mFriction);
    out.mLinearDamping = m.value("damping", out.mLinearDamping);
    out.mAngularDamping = m.value("damping", out.mAngularDamping);
    return out;
}

struct Body
{
    std::vector<Vec3> v;
    std::vector<std::array<int, 3>> f;
};

struct Plates
{
    Array<RefConst<Shape>> hulls;
    float worst = 0.0f; // how far a hull stands over the skin it was made of
    double sum = 0.0;
    size_t count = 0, refused = 0;
};

// Cuts the skin near the hair into plates: a patch grown from a seed while it is near and turned the same way,
// closed by the same patch pushed inward. What a plate stands over a hollow is measured and told.
Plates cut(const Body& body, const AABox& near, float reach, float angle, float depth)
{
    // Vertices of one place are one vertex, or the plates would stop at every seam of the mesh.
    std::map<std::array<int, 3>, int> places;
    std::vector<int> weld(body.v.size());
    std::vector<Vec3> at;
    for (size_t i = 0; i < body.v.size(); ++i)
    {
        const std::array<int, 3> key{int(std::lround(body.v[i].GetX() * 1e5f)), int(std::lround(body.v[i].GetY() * 1e5f)), int(std::lround(body.v[i].GetZ() * 1e5f))};
        const auto [it, fresh] = places.try_emplace(key, int(at.size()));
        if (fresh) at.push_back(body.v[i]);
        weld[i] = it->second;
    }
    std::vector<std::array<int, 3>> tris;
    std::vector<Vec3> normal, middle;
    std::vector<std::vector<int>> around(at.size());
    for (const auto& t : body.f)
    {
        const std::array<int, 3> w{weld[t[0]], weld[t[1]], weld[t[2]]};
        const Vec3 c = (at[w[0]] + at[w[1]] + at[w[2]]) / 3.0f;
        const Vec3 n = (at[w[1]] - at[w[0]]).Cross(at[w[2]] - at[w[0]]);
        if (!near.Contains(c) || n.Length() < 1e-12f) continue;
        for (int k : w) around[k].push_back(int(tris.size()));
        tris.push_back(w), normal.push_back(n.Normalized()), middle.push_back(c);
    }
    Plates out;
    std::vector<char> done(tris.size(), 0);
    std::vector<int> seen(tris.size(), -1);
    const float turn = std::cos(DegreesToRadians(angle));
    for (int seed = 0; seed < int(tris.size()); ++seed)
    {
        if (done[seed]) continue;
        std::vector<int> stack{seed};
        std::map<int, char> points;
        seen[seed] = seed;
        while (!stack.empty())
        {
            const int t = stack.back();
            stack.pop_back();
            const float far = (middle[t] - middle[seed]).Length();
            if (far < 0.7f * reach) done[t] = 1; // the outer ring stays free, so that the plates overlap
            for (int k : tris[t])
            {
                points[k] = 1;
                for (int u : around[k])
                    if (seen[u] != seed && normal[u].Dot(normal[seed]) > turn && (middle[u] - middle[seed]).Length() < reach)
                        seen[u] = seed, stack.push_back(u);
            }
        }
        done[seed] = 1;
        ConvexHullShapeSettings settings;
        settings.SetEmbedded();
        settings.mMaxConvexRadius = 0.0f;
        for (const auto& [k, unused] : points)
        {
            settings.mPoints.push_back(at[k]);
            settings.mPoints.push_back(at[k] - depth * normal[seed]);
        }
        Shape::ShapeResult made;
        for (float tolerance : {0.0005f, 0.001f, 0.002f, 0.004f})
        {
            settings.mHullTolerance = tolerance;
            settings.ClearCachedResult();
            made = settings.Create();
            if (made.IsValid()) break;
        }
        if (!made.IsValid())
        {
            ++out.refused;
            continue;
        }
        const ConvexHullShape* hull = static_cast<const ConvexHullShape*>(made.Get().GetPtr());
        for (const auto& [k, unused] : points)
        {
            float least = depth;
            for (const Plane& p : hull->GetPlanes())
                if (p.GetNormal().Dot(normal[seed]) > 0.3f) least = min(least, -p.SignedDistance(at[k] - hull->GetCenterOfMass()));
            out.worst = max(out.worst, least), out.sum += max(least, 0.0f), ++out.count;
        }
        out.hulls.push_back(made.Get());
    }
    return out;
}

int run(const char* in_path, const char* out_path)
{
    json in;
    {
        std::ifstream file(in_path);
        if (!file) throw std::runtime_error(std::string("cannot read ") + in_path);
        file >> in;
    }
    const double start = seconds();

    // The strands
    Array<HairSettings::SVertex> vertices;
    Array<HairSettings::SStrand> strands;
    Ref<HairSettings> settings = new HairSettings;
    for (const json& m : in.at("materials")) settings->mMaterials.push_back(material(m));
    AABox box;
    for (const json& line : in.at("lines"))
    {
        const uint32 first = uint32(vertices.size());
        const int fixed = line.value("fixed", 1);
        int i = 0;
        for (const json& p : line.at("points"))
        {
            Float3 at;
            vec(p).StoreFloat3(&at);
            box.Encapsulate(Vec3(at));
            vertices.push_back(HairSettings::SVertex(at, i++ < fixed ? 0.0f : 1.0f));
        }
        strands.push_back(HairSettings::SStrand(first, uint32(vertices.size()), line.value("material", 0u)));
        if (strands.back().VertexCount() < 3) throw std::runtime_error("a line has fewer than 3 points");
        if (strands.back().mMaterialIndex >= settings->mMaterials.size()) throw std::runtime_error("a line names a material that is not there");
    }
    if (strands.empty()) throw std::runtime_error("no lines");
    const float padding = in.value("padding", 0.3f);
    settings->mNumIterationsPerSecond = in.value("iterations", 360u);
    settings->mSimulationBoundsPadding = Vec3::sReplicate(padding);
    const uint32 grid = in.value("grid", 32u);
    settings->mGridSize = UVec4(grid, grid, grid, 0);
    settings->InitRenderAndSimulationStrands(vertices, strands);
    // The library puts the strands in an order of its own: find each again by its two ends.
    std::map<std::array<float, 6>, uint32> where;
    auto ends = [](const auto& points, const auto& s) {
        const Float3 a = points[s.mStartVtx].mPosition, b = points[s.mEndVtx - 1].mPosition;
        return std::array<float, 6>{a.x, a.y, a.z, b.x, b.y, b.z};
    };
    for (uint32 s = 0; s < settings->mSimStrands.size(); ++s) where[ends(settings->mSimVertices, settings->mSimStrands[s])] = s;
    std::vector<uint32> mine;
    for (const auto& s : strands)
    {
        const auto it = where.find(ends(vertices, s));
        if (it == where.end()) throw std::runtime_error("a line was lost by the library, or two lines are the same");
        mine.push_back(it->second);
    }
    float unused = 0.0f;
    settings->Init(unused);

    ComputeSystemResult system = CreateComputeSystemCPU();
    if (system.HasError()) throw std::runtime_error(system.GetError().c_str());
    HairRegisterShaders(StaticCast<ComputeSystemCPU>(system.Get()));
    ComputeQueueResult queue = system.Get()->CreateComputeQueue();
    if (queue.HasError()) throw std::runtime_error(queue.GetError().c_str());
    HairShaders shaders;
    shaders.Init(system.Get());
    if (!shaders.AllValid()) throw std::runtime_error("the hair programs of the library did not load");
    settings->InitCompute(system.Get());

    // The body
    OneLayer layers;
    ObjectVsBroadPhaseLayerFilter all_layers;
    ObjectLayerPairFilter all_pairs;
    PhysicsSystem physics;
    physics.Init(4096, 0, 1024, 1024, layers, all_layers, all_pairs);
    physics.SetGravity(vec(in.value("gravity", json::array({0.0f, 0.0f, -9.81f}))));
    Plates plates;
    if (in.contains("body"))
    {
        Body body;
        for (const json& p : in["body"].at("v")) body.v.push_back(vec(p));
        for (const json& t : in["body"].at("f"))
        {
            body.f.push_back({t[0].get<int>(), t[1].get<int>(), t[2].get<int>()});
            for (int k : body.f.back())
                if (k < 0 || k >= int(body.v.size())) throw std::runtime_error("a triangle of the body names a vertex that is not there");
        }
        const json p = in.value("plate", json::object());
        AABox near = box;
        near.ExpandBy(Vec3::sReplicate(padding));
        plates = cut(body, near, p.value("reach", 0.035f), p.value("angle", 30.0f), p.value("depth", 0.05f));
        for (const auto& hull : plates.hulls)
        {
            BodyCreationSettings b(hull, RVec3::sZero(), Quat::sIdentity(), EMotionType::Static, 0);
            if (physics.GetBodyInterface().CreateAndAddBody(b, EActivation::DontActivate).IsInvalid()) throw std::runtime_error("too many plates");
        }
        physics.OptimizeBroadPhase();
    }
    const double ready = seconds();

    // The fall
    Hair hair(settings, RVec3::sZero(), Quat::sIdentity(), 0);
    hair.Init(system.Get());
    constexpr float step = 1.0f / 60.0f;
    const int frames = int(std::ceil(in.value("seconds", 4.0f) / step));
    const float still = in.value("still", 0.002f);
    std::vector<Vec3> now(settings->mSimVertices.size(), Vec3::sZero()), before;
    int frame = 0;
    float fastest = 0.0f;
    while (frame < frames)
    {
        for (int i = 0; i < 10 && frame < frames; ++i, ++frame)
            hair.Update(step, Mat44::sIdentity(), nullptr, physics, shaders, system.Get(), queue.Get());
        hair.ReadBackGPUState(queue.Get());
        hair.LockReadBackBuffers();
        before = now;
        for (size_t i = 0; i < now.size(); ++i) now[i] = Vec3(hair.GetPositions()[i]);
        hair.UnlockReadBackBuffers();
        fastest = 0.0f;
        for (size_t i = 0; i < now.size(); ++i)
        {
            if (now[i].IsNaN()) throw std::runtime_error("the strands flew apart");
            fastest = max(fastest, (now[i] - before[i]).Length() / (10.0f * step));
        }
        if (frame > 30 && fastest < still) break;
    }
    const double end = seconds();

    json lines = json::array();
    for (uint32 s : mine)
    {
        json line = json::array();
        for (uint32 v = settings->mSimStrands[s].mStartVtx; v < settings->mSimStrands[s].mEndVtx; ++v)
            line.push_back({now[v].GetX(), now[v].GetY(), now[v].GetZ()});
        lines.push_back(std::move(line));
    }
    const json out{{"library", "Jolt Physics 5.7.0, strands on the processor"},
                   {"lines", std::move(lines)},
                   {"plates", plates.hulls.size()},
                   {"plates_refused", plates.refused},
                   {"plate_over_skin_worst_mm", plates.worst * 1000.0f},
                   {"plate_over_skin_mean_mm", plates.count ? 1000.0 * plates.sum / double(plates.count) : 0.0},
                   {"seconds_ready", ready - start},
                   {"seconds_fall", end - ready},
                   {"frames", frame},
                   {"fastest_at_end", fastest}};
    std::ofstream file(out_path);
    file << out;
    if (!file.flush()) throw std::runtime_error(std::string("cannot write ") + out_path);
    json say = out;
    say.erase("lines");
    say["lines"] = mine.size();
    std::cout << say.dump() << "\n";
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        std::cerr << "hairfall IN.json OUT.json\n";
        return 2;
    }
    RegisterDefaultAllocator();
    Factory::sInstance = new Factory();
    RegisterTypes();
    RegisterHair();
    int code = 1;
    try
    {
        code = run(argv[1], argv[2]);
    }
    catch (const std::exception& e)
    {
        std::cerr << "hairfall: " << e.what() << "\n";
    }
    UnregisterTypes();
    delete Factory::sInstance;
    Factory::sInstance = nullptr;
    return code;
}
