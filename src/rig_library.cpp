// uzasset_rig.dll: rig kernels a script calls many times per second in its own process, where starting UzAsset3D.exe for
// each call would cost more than the work. Plain C functions; no exception leaves them.
#include "uzasset/limb_contacts.hpp"

#include <cstdint>
#include <exception>
#include <vector>

#define UZRIG_API extern "C" __declspec(dllexport)

using uzasset::rig::LimbContacts;
using uzasset::rig::LimbContactsMesh;

// Raised when a function below changes its arguments or its meaning.
UZRIG_API std::int32_t uzrig_version() { return 1; }

// limb_start: limbs + 1 offsets into limb_vertices. The arrays are copied. Null for input that is refused.
UZRIG_API void* uzrig_contacts_create(std::int32_t vertices, const double* rest, std::int32_t faces, const std::int32_t* triangles,
                                      const std::int32_t* part, std::int32_t limbs, const std::int32_t* limb_start,
                                      const std::int32_t* limb_vertices, std::int32_t solids, const std::int32_t* solid, double skin,
                                      double cell) {
    try {
        if (vertices <= 0 || faces <= 0 || limbs < 0 || solids < 0 || !rest || !triangles || !part || !limb_start) return nullptr;
        LimbContactsMesh mesh;
        mesh.vertices = vertices;
        mesh.rest.assign(rest, rest + 3 * static_cast<std::size_t>(vertices));
        mesh.triangles.assign(triangles, triangles + 3 * static_cast<std::size_t>(faces));
        mesh.part.assign(part, part + faces);
        for (std::int32_t i = 0; i < limbs; ++i) {
            if (limb_start[i] < 0 || limb_start[i + 1] < limb_start[i]) return nullptr;
            mesh.limbs.emplace_back(limb_vertices + limb_start[i], limb_vertices + limb_start[i + 1]);
        }
        mesh.solid.assign(solid, solid + solids);
        mesh.skin = skin;
        mesh.cell = cell;
        return new LimbContacts(std::move(mesh));
    } catch (const std::exception&) {
        return nullptr;
    }
}

UZRIG_API void uzrig_contacts_free(void* contacts) { delete static_cast<LimbContacts*>(contacts); }

// The caller gives room for every limb vertex in near_* and for every limb vertex times (limbs + 1) in the others.
// Returns the number of vertices inside, or -1.
UZRIG_API std::int64_t uzrig_contacts_depths(void* contacts, const double* pose, std::int64_t* near_count, std::int32_t* near_vertex,
                                             std::int32_t* near_limb, std::int32_t* vertex, std::int32_t* limb, std::int32_t* part,
                                             double* way) {
    try {
        if (!contacts || !pose || !near_count) return -1;
        const auto found = static_cast<LimbContacts*>(contacts)->depths(pose);
        *near_count = static_cast<std::int64_t>(found.near_points.size());
        for (std::size_t i = 0; i < found.near_points.size(); ++i) {
            near_vertex[i] = found.near_points[i].vertex;
            near_limb[i] = found.near_points[i].limb;
        }
        for (std::size_t i = 0; i < found.inside.size(); ++i) {
            vertex[i] = found.inside[i].vertex;
            limb[i] = found.inside[i].limb;
            part[i] = found.inside[i].part;
            for (std::size_t k = 0; k < 3; ++k) way[3 * i + k] = found.inside[i].way[k];
        }
        return static_cast<std::int64_t>(found.inside.size());
    } catch (const std::exception&) {
        return -1;
    }
}
