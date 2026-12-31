// The binary layout follows the public descriptions of the format and files read back; no SDK and no code of another
// exporter was used.
#include "uzasset/fbx_write.hpp"

#include <miniz.h>
#include <mikktspace.h>
#include <ufbx.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace uzasset::fbx {
namespace {

constexpr std::int64_t kTicksPerSecond = 46186158000;  // FBX time: this many ticks are one second
constexpr double kDegrees = 57.295779513082320876798154814105;

// ---- The file: nested records -------------------------------------------------------------------------------------

std::string deflated(const unsigned char* data, std::size_t bytes, int strategy) {
    mz_stream stream{};
    if (mz_deflateInit2(&stream, 6, MZ_DEFLATED, MZ_DEFAULT_WINDOW_BITS, 9, strategy) != MZ_OK) throw std::runtime_error("Cannot compress an array of the FBX");
    std::string out(mz_deflateBound(&stream, static_cast<mz_ulong>(bytes)), '\0');
    stream.next_in = data;
    stream.avail_in = static_cast<unsigned>(bytes);
    stream.next_out = reinterpret_cast<unsigned char*>(out.data());
    stream.avail_out = static_cast<unsigned>(out.size());
    const int end = mz_deflate(&stream, MZ_FINISH);
    out.resize(stream.total_out);
    mz_deflateEnd(&stream);
    if (end != MZ_STREAM_END) throw std::runtime_error("Cannot compress an array of the FBX");
    return out;
}

bool ufbx_unpacks(const std::string& packed, std::size_t bytes) {
    std::string out(bytes, '\0');
    ufbx_inflate_input in{};
    in.total_size = in.data_size = packed.size();
    in.data = packed.data();
    ufbx_inflate_retain keep{};
    return ufbx_inflate(out.data(), bytes, &in, &keep) == static_cast<std::ptrdiff_t>(bytes);
}

// A record is: end of the record, number of values, bytes of the values (three 32-bit numbers), its name, the values,
// the records inside it, and 13 zero bytes when it has records inside (or neither values nor records).
class File {
public:
    File() {
        out_.append("Kaydara FBX Binary  \0\x1a\0", 23);
        number<std::uint32_t>(7400);
    }

    void open(std::string_view name) {
        if (!stack_.empty()) {
            close_values();
            stack_.back().children = true;
        }
        stack_.push_back({out_.size()});
        out_.append(12, '\0');
        out_.push_back(static_cast<char>(name.size()));
        out_.append(name);
        stack_.back().values = out_.size();
    }

    void close(bool ends_with_zeros = false) {
        close_values();
        const Record r = stack_.back();
        stack_.pop_back();
        if (r.children || r.count == 0 || ends_with_zeros) out_.append(13, '\0');
        patch(r.start, out_.size());
        patch(r.start + 4, r.count);
        patch(r.start + 8, r.bytes);
    }

    File& value(bool v) { return tag('C').raw(static_cast<char>(v ? 1 : 0)); }
    File& value(std::int32_t v) { return tag('I').raw(v); }
    File& value(std::int64_t v) { return tag('L').raw(v); }
    File& value(double v) { return tag('D').raw(v); }
    File& value(std::string_view v) { return text('S', v); }
    File& value(const char* v) { return text('S', v); }
    File& bytes(std::string_view v) { return text('R', v); }

    File& array(const std::vector<double>& v) { return packed('d', v); }
    File& array(const std::vector<float>& v) { return packed('f', v); }
    File& array(const std::vector<std::int32_t>& v) { return packed('i', v); }
    File& array(const std::vector<std::int64_t>& v) { return packed('l', v); }

    // One record with one or more values and nothing inside.
    template <class... T> void leaf(std::string_view name, const T&... v) {
        open(name);
        (value(v), ...);
        close();
    }
    template <class T> void array_leaf(std::string_view name, const std::vector<T>& v) {
        open(name);
        array(v);
        close();
    }

    // A property: name, type, label, flags, then its values.
    template <class... T> void property(const char* name, const char* type, const char* label, const char* flags, const T&... v) {
        open("P");
        value(name).value(type).value(label).value(flags);
        (value(v), ...);
        close();
    }

    std::string finish() {
        out_.append(13, '\0');  // the end of the list of records
        // The foot: 16 bytes that belong to the fixed FileId and CreationTime of the head, zeros up to the next
        // multiple of 16, four zeros, the version, 120 zeros and 16 fixed bytes.
        out_.append("\xfa\xbc\xab\x09\xd0\xc8\xd4\x66\xb1\x76\xfb\x83\x1c\xf7\x26\x7e", 16);
        out_.append(16 - out_.size() % 16, '\0');
        out_.append(4, '\0');
        number<std::uint32_t>(7400);
        out_.append(120, '\0');
        out_.append("\xf8\x5a\x8c\x6a\xde\xf5\xd9\x7e\xec\xe9\x0c\xe3\x75\x8f\x29\x0b", 16);
        if (out_.size() > std::numeric_limits<std::uint32_t>::max()) throw std::invalid_argument("The FBX would be larger than 4 GB");
        return std::move(out_);
    }

private:
    struct Record {
        std::size_t start{}, values{}, count{}, bytes{};
        bool closed{}, children{};
    };

    File& tag(char type) {
        ++stack_.back().count;
        out_.push_back(type);
        return *this;
    }
    template <class T> File& raw(T v) {
        number(v);
        return *this;
    }
    template <class T> void number(T v) { out_.append(reinterpret_cast<const char*>(&v), sizeof(T)); }
    File& text(char type, std::string_view v) {
        tag(type).number(static_cast<std::uint32_t>(v.size()));
        out_.append(v);
        return *this;
    }
    template <class T> File& packed(char type, const std::vector<T>& v) {
        tag(type).number(static_cast<std::uint32_t>(v.size()));
        const std::size_t raw_bytes = v.size() * sizeof(T);
        if (raw_bytes > 0x7fffffffu) throw std::invalid_argument("An array of the FBX would be larger than 2 GB");
        const auto* data = reinterpret_cast<const unsigned char*>(v.data());
        if (raw_bytes > 128) {
            // DEFLATE lets the code lengths of its two tables run into each other, and miniz does that now and then. ufbx
            // 0.14.3, and with it Blender's importer, refuses such an array: it is packed again with the fixed tables.
            std::string small = deflated(data, raw_bytes, MZ_DEFAULT_STRATEGY);
            if (!ufbx_unpacks(small, raw_bytes)) small = deflated(data, raw_bytes, MZ_FIXED);
            if (small.size() < raw_bytes) {
                number<std::uint32_t>(1);
                number(static_cast<std::uint32_t>(small.size()));
                out_.append(small);
                return *this;
            }
        }
        number<std::uint32_t>(0);
        number(static_cast<std::uint32_t>(raw_bytes));
        out_.append(reinterpret_cast<const char*>(data), raw_bytes);
        return *this;
    }
    void close_values() {
        Record& r = stack_.back();
        if (r.closed) return;
        r.closed = true;
        r.bytes = out_.size() - r.values;
    }
    void patch(std::size_t at, std::size_t v) {
        if (v > std::numeric_limits<std::uint32_t>::max()) throw std::invalid_argument("The FBX would be larger than 4 GB");
        const auto small = static_cast<std::uint32_t>(v);
        std::memcpy(out_.data() + at, &small, 4);
    }

    std::string out_;
    std::vector<Record> stack_;
};

std::string class_name(const std::string& name, const char* type) { return name + std::string("\0\x01", 2) + type; }

// ---- Turns ---------------------------------------------------------------------------------------------------------

// The angles in degrees of R = Rz * Ry * Rx, the order "XYZ" of FBX. Two sets of angles, and each plus any whole turn,
// give the same turn; the one nearest to `near` is taken, so that a curve does not jump between two keys.
Double3 angles(const Mat4& m, const Double3& near) {
    const double sine = std::clamp(-m[8], -1.0, 1.0);
    Double3 a, b;
    if (std::hypot(m[0], m[4]) > 1e-9) {
        a = {std::atan2(m[9], m[10]) * kDegrees, std::atan2(-m[8], std::hypot(m[0], m[4])) * kDegrees, std::atan2(m[4], m[0]) * kDegrees};
        b = {a[0] + 180, 180 - a[1], a[2] + 180};
    } else {
        // Y stands at 90 degrees: X and Z turn about the same axis. Z stays where it was.
        const double z = near[2] / kDegrees;
        const double x = sine > 0 ? z + std::atan2(m[1], m[5]) : -z + std::atan2(-m[1], m[5]);
        a = {x * kDegrees, sine > 0 ? 90.0 : -90.0, near[2]};
        b = a;
    }
    double distance[2]{};
    Double3* sets[2] = {&a, &b};
    for (std::size_t s = 0; s < 2; ++s)
        for (std::size_t i = 0; i < 3; ++i) {
            double& v = (*sets[s])[i];
            v += 360 * std::round((near[i] - v) / 360);
            distance[s] += std::abs(v - near[i]);
        }
    return distance[1] < distance[0] ? b : a;
}

struct Place {
    Double3 move{}, turn{}, scale{1, 1, 1};
};

Double3 scaled(const Double3& v, double by) { return {v[0] * by, v[1] * by, v[2] * by}; }

Mat4 parent_relative(const Scene& scene, std::size_t bone) {
    const Bone& b = scene.bones[bone];
    return b.parent < 0 ? b.rest : multiply(inverse_rigid(scene.bones[static_cast<std::size_t>(b.parent)].rest), b.rest);
}

// The matrix of a point in the scene, in the frame of the file and its unit, as FBX stores it: the columns of a matrix
// for column vectors, one after the other.
std::vector<double> stored(const Mat4& m, double unit) {
    std::vector<double> out(16);
    for (std::size_t c = 0; c < 4; ++c)
        for (std::size_t r = 0; r < 4; ++r) out[c * 4 + r] = m[r * 4 + c] * (c == 3 && r < 3 ? unit : 1.0);
    return out;
}
Mat4 to_file(const Mat4& m) {  // -90 degrees about X: (x, y, z) -> (x, z, -y)
    static constexpr Mat4 turn{1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1};
    return multiply(turn, m);
}

// ---- The scene in the file ------------------------------------------------------------------------------------------

struct Ids {
    std::int64_t next{100000001};
    std::int64_t take() { return next++; }
};

struct Link {
    std::int64_t from{}, to{};
    std::string property;  // empty: object to object
};

int time_mode(double fps) {
    static const std::map<double, int> modes = {{120, 1}, {100, 2}, {60, 3}, {50, 4}, {48, 5}, {30, 6}, {25, 10}, {24, 11}, {1000, 12}, {96, 15}, {72, 16}};
    const auto it = modes.find(fps);
    return it == modes.end() ? 14 : it->second;
}

void head(File& f, double unit_factor, double fps, bool clip) {
    f.open("FBXHeaderExtension");
    f.leaf("FBXHeaderVersion", 1003);
    f.leaf("FBXVersion", 7400);
    f.leaf("EncryptionType", 0);
    f.open("CreationTimeStamp");
    f.leaf("Version", 1000);
    f.leaf("Year", 1970);
    f.leaf("Month", 1);
    f.leaf("Day", 1);
    f.leaf("Hour", 10);
    f.leaf("Minute", 0);
    f.leaf("Second", 0);
    f.leaf("Millisecond", 0);
    f.close();
    f.leaf("Creator", "UzToolbox UzAsset3D FBX writer 1");
    f.open("SceneInfo");
    f.value(class_name("GlobalInfo", "SceneInfo")).value("UserData");
    f.leaf("Type", "UserData");
    f.leaf("Version", 100);
    f.open("MetaData");
    f.leaf("Version", 100);
    for (const char* key : {"Title", "Subject", "Author", "Keywords", "Revision", "Comment"}) f.leaf(key, "");
    f.close();
    f.open("Properties70");
    f.property("Original", "Compound", "", "");
    f.property("Original|ApplicationVendor", "KString", "", "", "Uzmi Games");
    f.property("Original|ApplicationName", "KString", "", "", "UzToolbox");
    f.property("LastSaved", "Compound", "", "");
    f.property("LastSaved|ApplicationVendor", "KString", "", "", "Uzmi Games");
    f.property("LastSaved|ApplicationName", "KString", "", "", "UzToolbox");
    f.close();
    f.close();
    f.close();
    // These three belong together with the foot of the file; the time is fixed, so the same scene gives the same bytes.
    f.open("FileId");
    f.bytes(std::string_view("\x28\xb3\x2a\xeb\xb6\x24\xcc\xc2\xbf\xc8\xb0\x2a\xa9\x2b\xfc\xf1", 16));
    f.close();
    f.leaf("CreationTime", "1970-01-01 10:00:00:000");
    f.leaf("Creator", "UzToolbox UzAsset3D FBX writer 1");

    f.open("GlobalSettings");
    f.leaf("Version", 1000);
    f.open("Properties70");
    const auto whole = [&](const char* name, int v) { f.property(name, "int", "Integer", "", v); };
    whole("UpAxis", 1);
    whole("UpAxisSign", 1);
    whole("FrontAxis", 2);
    whole("FrontAxisSign", 1);
    whole("CoordAxis", 0);
    whole("CoordAxisSign", 1);
    whole("OriginalUpAxis", -1);
    whole("OriginalUpAxisSign", 1);
    f.property("UnitScaleFactor", "double", "Number", "", unit_factor);
    f.property("OriginalUnitScaleFactor", "double", "Number", "", unit_factor);
    f.property("AmbientColor", "ColorRGB", "Color", "", 0.0, 0.0, 0.0);
    f.property("DefaultCamera", "KString", "", "", "Producer Perspective");
    f.property("TimeMode", "enum", "", "", time_mode(fps));
    f.property("TimeSpanStart", "KTime", "Time", "", std::int64_t{0});
    f.property("TimeSpanStop", "KTime", "Time", "", kTicksPerSecond);
    f.property("CustomFrameRate", "double", "Number", "", fps);
    f.close();
    f.close();

    f.open("Documents");
    f.leaf("Count", 1);
    f.open("Document");
    f.value(std::int64_t{100000000}).value("Scene").value("Scene");
    f.open("Properties70");
    f.property("SourceObject", "object", "", "");
    f.property("ActiveAnimStackName", "KString", "", "", clip ? "Scene" : "");
    f.close();
    f.leaf("RootNode", std::int64_t{0});
    f.close();
    f.close();
    f.open("References");
    f.close();
}

void definitions(File& f, const std::vector<std::pair<const char*, std::size_t>>& counts) {
    std::size_t sum = 1;
    for (const auto& c : counts) sum += c.second;
    f.open("Definitions");
    f.leaf("Version", 100);
    f.leaf("Count", static_cast<std::int32_t>(sum));
    const auto type = [&](const char* name, std::size_t n) {
        if (!n) return;
        f.open("ObjectType");
        f.value(name);
        f.leaf("Count", static_cast<std::int32_t>(n));
        f.close();
    };
    type("GlobalSettings", 1);
    for (const auto& c : counts) type(c.first, c.second);
    f.close();
}

void connections(File& f, const std::vector<Link>& links) {
    f.open("Connections");
    for (const Link& l : links) {
        f.open("C");
        f.value(l.property.empty() ? "OO" : "OP").value(l.from).value(l.to);
        if (!l.property.empty()) f.value(l.property);
        f.close();
    }
    f.close();
}

void model(File& f, std::int64_t id, const std::string& name, const char* type, const Place& p, bool moves) {
    f.open("Model");
    f.value(id).value(class_name(name, "Model")).value(type);
    f.leaf("Version", 232);
    f.open("Properties70");
    const char* flags = moves ? "A+" : "A";
    f.property("Lcl Translation", "Lcl Translation", "", flags, p.move[0], p.move[1], p.move[2]);
    f.property("Lcl Rotation", "Lcl Rotation", "", flags, p.turn[0], p.turn[1], p.turn[2]);
    f.property("Lcl Scaling", "Lcl Scaling", "", flags, p.scale[0], p.scale[1], p.scale[2]);
    f.property("DefaultAttributeIndex", "int", "Integer", "", 0);
    f.property("InheritType", "enum", "", "", 1);
    f.close();
    f.leaf("MultiLayer", 0);
    f.leaf("MultiTake", 0);
    f.leaf("Shading", true);
    f.leaf("Culling", "CullingOff");
    f.close();
}

const Place kStanding{{0, 0, 0}, {-90, 0, 0}, {1, 1, 1}};
const Place kInGroup{{0, 0, 0}, {0, 0, 0}, {1, 1, 1}};

// The node above the skeleton. It has no attribute object: Unreal takes a parent with a "Null" attribute for one more
// bone, unless the file says that Blender wrote it (FFbxImporter::GetRootSkeleton).
constexpr const char* kArmature = "Armature";

struct Skeleton {
    std::int64_t armature{};
    std::vector<std::int64_t> bones, attributes;
};

Skeleton skeleton_ids(const Scene& scene, Ids& ids) {
    Skeleton s;
    s.armature = ids.take();
    for (std::size_t b = 0; b < scene.bones.size(); ++b) s.bones.push_back(ids.take());
    for (std::size_t b = 0; b < scene.bones.size(); ++b) s.attributes.push_back(ids.take());
    return s;
}

void skeleton_objects(File& f, const Scene& scene, const Skeleton& s, const std::vector<Place>& places, bool moves) {
    model(f, s.armature, kArmature, "Null", kStanding, moves);
    for (std::size_t b = 0; b < scene.bones.size(); ++b) model(f, s.bones[b], scene.bones[b].name, "LimbNode", places[b], moves);
    for (std::size_t b = 0; b < scene.bones.size(); ++b) {
        f.open("NodeAttribute");
        f.value(s.attributes[b]).value(class_name(scene.bones[b].name, "NodeAttribute")).value("LimbNode");
        f.leaf("TypeFlags", "Skeleton");
        f.open("Properties70");
        f.property("Size", "double", "Number", "", 330.0);  // how large a viewer draws the joint
        f.close();
        f.close();
    }
}

void skeleton_links(const Scene& scene, const Skeleton& s, std::vector<Link>& links) {
    links.push_back({s.armature, 0, {}});
    for (std::size_t b = 0; b < scene.bones.size(); ++b) {
        const int parent = scene.bones[b].parent;
        links.push_back({s.bones[b], parent < 0 ? s.armature : s.bones[static_cast<std::size_t>(parent)], {}});
        links.push_back({s.attributes[b], s.bones[b], {}});
    }
}

// Equal rows once, with an index per entry. `group` keeps rows apart that belong to different vertices.
template <std::size_t N> struct Table {
    std::vector<double> values;
    std::vector<std::int32_t> index;

    Table(const std::vector<std::array<double, N>>& rows, const std::vector<std::uint32_t>* group) {
        struct Key {
            std::array<std::uint64_t, N + 1> bits;
            bool operator==(const Key& other) const { return bits == other.bits; }
        };
        struct Hash {
            std::size_t operator()(const Key& k) const {
                std::uint64_t h = 1469598103934665603ull;
                for (const auto b : k.bits) {
                    h = (h ^ b) * 1099511628211ull;
                    h ^= h >> 29;
                }
                return static_cast<std::size_t>(h);
            }
        };
        std::unordered_map<Key, std::int32_t, Hash> seen;
        seen.reserve(rows.size() / 2);
        index.reserve(rows.size());
        for (std::size_t i = 0; i < rows.size(); ++i) {
            Key k{};
            for (std::size_t c = 0; c < N; ++c) {
                const double v = rows[i][c] + 0.0;  // -0 and 0 are one value
                std::memcpy(&k.bits[c], &v, 8);
            }
            k.bits[N] = group ? (*group)[i] : 0;
            const auto [it, fresh] = seen.try_emplace(k, static_cast<std::int32_t>(values.size() / N));
            if (fresh) values.insert(values.end(), rows[i].begin(), rows[i].end());
            index.push_back(it->second);
        }
    }
};

void layer_head(File& f, const char* type, int index, int version, const std::string& name, const char* mapping, const char* reference) {
    f.open(type);
    f.value(index);
    f.leaf("Version", version);
    f.leaf("Name", name);
    f.leaf("MappingInformationType", mapping);
    f.leaf("ReferenceInformationType", reference);
}

template <std::size_t N> std::vector<double> flat(const std::vector<std::array<double, N>>& rows, double unit = 1.0) {
    std::vector<double> out;
    out.reserve(rows.size() * N);
    for (const auto& r : rows)
        for (const double v : r) out.push_back(v * unit);
    return out;
}

std::vector<Double3> smooth_normals(const Mesh& m, const std::vector<Double3>* offsets) {
    const auto at = [&](std::uint32_t v) {
        Double3 p = m.positions[v];
        if (offsets)
            for (int c = 0; c < 3; ++c) p[c] += (*offsets)[v][c];
        return p;
    };
    std::vector<Double3> out(m.positions.size(), Double3{});
    for (std::size_t p = 0; p < m.face_count(); ++p)
        for (std::uint32_t k = m.face_offsets[p] + 2; k < m.face_offsets[p + 1]; ++k) {
            const std::uint32_t corners[3]{m.corners[m.face_offsets[p]], m.corners[k - 1], m.corners[k]};
            const Double3 a = at(corners[0]), b = at(corners[1]), c = at(corners[2]);
            const Double3 u{b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v{c[0] - a[0], c[1] - a[1], c[2] - a[2]};
            const Double3 n{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
            for (const std::uint32_t corner : corners)
                for (int i = 0; i < 3; ++i) out[corner][i] += n[i];
        }
    for (Double3& n : out) {
        const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (length > 0)
            for (double& x : n) x /= length;
    }
    return out;
}

// One morph: only the vertices that move, and how far their normal goes with them.
void shape_geometry(File& f, std::int64_t id, const Mesh& m, const Morph& morph, const std::vector<Double3>& made, double unit) {
    const std::vector<Double3> normals = smooth_normals(m, &morph.offsets);
    std::vector<std::int32_t> held;
    std::vector<Double3> moves, turns;
    for (std::size_t v = 0; v < m.positions.size(); ++v) {
        const Double3 turn{normals[v][0] - made[v][0], normals[v][1] - made[v][1], normals[v][2] - made[v][2]};
        if (morph.offsets[v] == Double3{} && turn == Double3{}) continue;
        held.push_back(static_cast<std::int32_t>(v)), moves.push_back(morph.offsets[v]), turns.push_back(turn);
    }
    f.open("Geometry");
    f.value(id).value(class_name(morph.name, "Geometry")).value("Shape");
    f.leaf("Version", 100);
    f.array_leaf("Indexes", held);
    f.array_leaf("Vertices", flat(moves, unit));
    f.array_leaf("Normals", flat(turns));
    f.close();
}

void geometry(File& f, std::int64_t id, const Mesh& m, double unit) {
    f.open("Geometry");
    f.value(id).value(class_name(m.name, "Geometry")).value("Mesh");
    f.open("Properties70");
    f.close();
    f.leaf("GeometryVersion", 124);
    f.array_leaf("Vertices", flat(m.positions, unit));

    // The last corner of a polygon is stored as -(vertex + 1). Edges: the first corner of every edge, once.
    std::vector<std::int32_t> polygons, edges;
    polygons.reserve(m.corners.size());
    std::unordered_set<std::uint64_t> seen;
    seen.reserve(m.corners.size());
    for (std::size_t p = 0; p < m.face_count(); ++p) {
        const std::uint32_t first = m.face_offsets[p], last = m.face_offsets[p + 1] - 1;
        for (std::uint32_t c = first; c <= last; ++c) {
            const std::uint64_t v = m.corners[c], w = m.corners[c == last ? first : c + 1];
            polygons.push_back(c == last ? -static_cast<std::int32_t>(v) - 1 : static_cast<std::int32_t>(v));
            if (seen.insert(std::min(v, w) << 32 | std::max(v, w)).second) edges.push_back(static_cast<std::int32_t>(c));
        }
    }
    f.array_leaf("PolygonVertexIndex", polygons);
    f.array_leaf("Edges", edges);

    std::vector<std::pair<const char*, int>> first;  // layer 0; every further UV or colour layer gets a layer of its own
    std::vector<std::vector<std::pair<const char*, int>>> further;
    const auto place = [&](const char* type, std::size_t i) {
        if (i == 0) {
            first.emplace_back(type, 0);
            return;
        }
        if (further.size() < i) further.resize(i);
        further[i - 1].emplace_back(type, static_cast<int>(i));
    };
    if (!m.face_smooth.empty()) {
        layer_head(f, "LayerElementSmoothing", 0, 102, "", "ByPolygon", "Direct");
        f.array_leaf("Smoothing", std::vector<std::int32_t>(m.face_smooth.begin(), m.face_smooth.end()));
        f.close();
    }
    const bool by_vertex = !m.vertex_normals.empty();
    if (by_vertex || !m.corner_normals.empty()) {
        const Table<3> t(by_vertex ? m.vertex_normals : m.corner_normals, nullptr);
        layer_head(f, "LayerElementNormal", 0, 101, "", by_vertex ? "ByVertice" : "ByPolygonVertex", "IndexToDirect");
        f.array_leaf("Normals", t.values);
        f.array_leaf("NormalsIndex", t.index);
        f.close();
        place("LayerElementNormal", 0);
    }
    if (!m.corner_tangents.empty()) {
        std::vector<Double3> tangent, side;
        for (std::size_t c = 0; c < m.corners.size(); ++c) {
            const Double4& t = m.corner_tangents[c];
            const Double3& n = by_vertex ? m.vertex_normals[m.corners[c]] : m.corner_normals[c];
            tangent.push_back({t[0], t[1], t[2]});
            side.push_back({(n[1] * t[2] - n[2] * t[1]) * t[3], (n[2] * t[0] - n[0] * t[2]) * t[3], (n[0] * t[1] - n[1] * t[0]) * t[3]});
        }
        const std::string name = m.uv_layers.empty() ? "" : m.uv_layers[0].name;
        layer_head(f, "LayerElementBinormal", 0, 101, name, "ByPolygonVertex", "Direct");
        f.array_leaf("Binormals", flat(side));
        f.close();
        layer_head(f, "LayerElementTangent", 0, 101, name, "ByPolygonVertex", "Direct");
        f.array_leaf("Tangents", flat(tangent));
        f.close();
        place("LayerElementBinormal", 0);
        place("LayerElementTangent", 0);
    }
    if (!m.face_smooth.empty()) place("LayerElementSmoothing", 0);
    for (std::size_t i = 0; i < m.color_layers.size(); ++i) {
        const Table<4> t(m.color_layers[i].values, nullptr);
        layer_head(f, "LayerElementColor", static_cast<int>(i), 101, m.color_layers[i].name, "ByPolygonVertex", "IndexToDirect");
        f.array_leaf("Colors", t.values);
        f.array_leaf("ColorIndex", t.index);
        f.close();
        place("LayerElementColor", i);
    }
    for (std::size_t i = 0; i < m.uv_layers.size(); ++i) {
        const Table<2> t(m.uv_layers[i].values, &m.corners);
        layer_head(f, "LayerElementUV", static_cast<int>(i), 101, m.uv_layers[i].name, "ByPolygonVertex", "IndexToDirect");
        f.array_leaf("UV", t.values);
        f.array_leaf("UVIndex", t.index);
        f.close();
        place("LayerElementUV", i);
    }
    if (!m.materials.empty()) {
        const bool one = m.materials.size() == 1 || m.face_materials.empty();
        layer_head(f, "LayerElementMaterial", 0, 101, "", one ? "AllSame" : "ByPolygon", "IndexToDirect");
        f.array_leaf("Materials", one ? std::vector<std::int32_t>{0} : std::vector<std::int32_t>(m.face_materials.begin(), m.face_materials.end()));
        f.close();
        place("LayerElementMaterial", 0);
    }
    const auto layer = [&](int number, const std::vector<std::pair<const char*, int>>& elements) {
        f.open("Layer");
        f.value(number);
        f.leaf("Version", 100);
        for (const auto& [type, index] : elements) {
            f.open("LayerElement");
            f.leaf("Type", type);
            f.leaf("TypedIndex", index);
            f.close();
        }
        f.close();
    };
    layer(0, first);
    for (std::size_t i = 0; i < further.size(); ++i) layer(static_cast<int>(i) + 1, further[i]);
    f.close();
}

void material(File& f, std::int64_t id, const Material& m) {
    f.open("Material");
    f.value(id).value(class_name(m.name, "Material")).value("");
    f.leaf("Version", 102);
    f.leaf("ShadingModel", "Phong");
    f.leaf("MultiLayer", 0);
    f.open("Properties70");
    const auto rgb = [&](const char* name, const Double3& c) { f.property(name, "Color", "", "A", c[0], c[1], c[2]); };
    const auto one = [&](const char* name, double v) { f.property(name, "Number", "", "A", v); };
    // FBX has no roughness: engines read the slot and its maps, a viewer the shine of the Phong model.
    const double shine = (1 - m.roughness) * (1 - m.roughness) * 100;
    rgb("DiffuseColor", m.base_color);
    rgb("EmissiveColor", m.emissive_color);
    one("EmissiveFactor", m.emissive_factor);
    rgb("AmbientColor", {0, 0, 0});
    one("AmbientFactor", 0);
    rgb("SpecularColor", m.base_color);
    one("SpecularFactor", 0.25);
    one("Shininess", shine);
    one("ShininessExponent", shine);
    rgb("ReflectionColor", m.base_color);
    one("ReflectionFactor", m.metallic);
    f.close();
    f.close();
}

} // namespace

void keep_for_fbx(Scene& scene, bool trim) {
    for (Material& m : scene.materials)
        for (std::string* map : {&m.base_color_map, &m.emissive_map, &m.normal_map}) map->erase(0, map->rfind('/') + 1);
    std::vector<char> keep(scene.bones.size());
    for (std::size_t b = 0; b < keep.size(); ++b) keep[b] = scene.bones[b].deform && !trim;
    for (const Mesh& m : scene.meshes)
        if (m.skin)
            for (const SkinWeight& w : m.skin->weights)
                if (w.weight > 0) keep[w.bone] = 1;
    if (trim && std::none_of(keep.begin(), keep.end(), [](char k) { return k; })) throw std::invalid_argument("No mesh of the scene has weights: there is nothing to say which bones it uses");
    for (std::size_t b = keep.size(); b-- > 0;)  // parents stand before their children
        if (keep[b] && scene.bones[b].parent >= 0) keep[static_cast<std::size_t>(scene.bones[b].parent)] = 1;
    if (std::all_of(keep.begin(), keep.end(), [](char k) { return k; })) return;
    std::vector<int> place(keep.size(), -1);
    std::vector<Bone> bones;
    for (std::size_t b = 0; b < keep.size(); ++b) {
        if (!keep[b]) continue;
        place[b] = static_cast<int>(bones.size());
        bones.push_back(scene.bones[b]);
        if (bones.back().parent >= 0) bones.back().parent = place[static_cast<std::size_t>(bones.back().parent)];
    }
    for (Mesh& m : scene.meshes) {
        if (!m.skin) continue;
        Skin kept;
        kept.offsets.push_back(0);
        for (std::size_t v = 0; v + 1 < m.skin->offsets.size(); ++v) {
            for (std::uint32_t k = m.skin->offsets[v]; k < m.skin->offsets[v + 1]; ++k) {
                const SkinWeight& w = m.skin->weights[k];
                if (keep[w.bone]) kept.weights.push_back({static_cast<std::uint32_t>(place[w.bone]), w.weight});
            }
            kept.offsets.push_back(static_cast<std::uint32_t>(kept.weights.size()));
        }
        m.skin = std::move(kept);
    }
    for (Clip& c : scene.clips) {
        const auto thin = [&](auto& values) {
            std::size_t to = 0;
            for (std::size_t i = 0; i < values.size(); ++i)
                if (keep[i % keep.size()]) values[to++] = values[i];
            values.resize(to);
        };
        thin(c.translation);
        thin(c.rotation);
        thin(c.scale);
    }
    scene.bones = std::move(bones);
}

void straighten_root(Scene& scene) {
    for (std::size_t b = 0; b < scene.bones.size(); ++b) {
        Bone& root = scene.bones[b];
        if (root.parent >= 0 || root.name != "root") continue;
        Mat4 turn = inverse_rigid(root.rest);  // old rest -> new rest: only the turn is taken out
        turn[3] = turn[7] = turn[11] = 0;
        const Mat4 back = inverse_rigid(turn);
        root.rest = multiply(root.rest, turn);
        const auto to_quaternion = [](const Mat4& m) {
            Double4 q{};
            const double trace = m[0] + m[5] + m[10];
            if (trace > 0) {
                const double s = std::sqrt(trace + 1) * 2;
                q = {(m[9] - m[6]) / s, (m[2] - m[8]) / s, (m[4] - m[1]) / s, s / 4};
            } else if (m[0] > m[5] && m[0] > m[10]) {
                const double s = std::sqrt(1 + m[0] - m[5] - m[10]) * 2;
                q = {s / 4, (m[1] + m[4]) / s, (m[2] + m[8]) / s, (m[9] - m[6]) / s};
            } else if (m[5] > m[10]) {
                const double s = std::sqrt(1 + m[5] - m[0] - m[10]) * 2;
                q = {(m[1] + m[4]) / s, s / 4, (m[6] + m[9]) / s, (m[2] - m[8]) / s};
            } else {
                const double s = std::sqrt(1 + m[10] - m[0] - m[5]) * 2;
                q = {(m[2] + m[8]) / s, (m[6] + m[9]) / s, s / 4, (m[4] - m[1]) / s};
            }
            return q;
        };
        for (Clip& clip : scene.clips) {
            for (std::size_t key = 0; key <= clip.frames; ++key) {
                const std::size_t row = key * scene.bones.size();
                if (!clip.scale.empty() && clip.scale[row + b] != Double3{1, 1, 1})
                    throw std::invalid_argument("Clip " + clip.name + " scales the root: its axes cannot be straightened");
                const auto change = [&](std::size_t bone, const Mat4& local) {
                    clip.translation[row + bone] = {local[3], local[7], local[11]};
                    clip.rotation[row + bone] = to_quaternion(local);
                };
                change(b, multiply(compose(clip.translation[row + b], clip.rotation[row + b], {1, 1, 1}), turn));
                for (std::size_t c = 0; c < scene.bones.size(); ++c)
                    if (scene.bones[c].parent == static_cast<int>(b)) change(c, multiply(back, compose(clip.translation[row + c], clip.rotation[row + c], {1, 1, 1})));
            }
        }
        return;
    }
}

void add_tangents(Scene& scene) {
    for (Mesh& m : scene.meshes) {
        if (m.uv_layers.empty()) throw std::invalid_argument("Mesh " + m.name + " has no UV layer: no tangents");
        if (m.corner_normals.empty() && m.vertex_normals.empty()) throw std::invalid_argument("Mesh " + m.name + " has no normals: no tangents");
        for (std::size_t p = 0; p < m.face_count(); ++p)
            if (m.face_offsets[p + 1] - m.face_offsets[p] > 4) throw std::invalid_argument("Mesh " + m.name + " has polygons with more than four corners: no tangents");
        m.corner_tangents.assign(m.corners.size(), {});
        SMikkTSpaceInterface calls{};
        static constexpr auto corner = [](const Mesh& a, int face, int vert) { return a.face_offsets[static_cast<std::size_t>(face)] + static_cast<std::uint32_t>(vert); };
        static constexpr auto owner = [](const SMikkTSpaceContext* c) { return static_cast<Mesh*>(c->m_pUserData); };
        calls.m_getNumFaces = [](const SMikkTSpaceContext* c) { return static_cast<int>(owner(c)->face_count()); };
        calls.m_getNumVerticesOfFace = [](const SMikkTSpaceContext* c, const int face) {
            const Mesh& a = *owner(c);
            return static_cast<int>(a.face_offsets[static_cast<std::size_t>(face) + 1] - a.face_offsets[static_cast<std::size_t>(face)]);
        };
        calls.m_getPosition = [](const SMikkTSpaceContext* c, float* out, const int face, const int vert) {
            const Mesh& a = *owner(c);
            for (std::size_t i = 0; i < 3; ++i) out[i] = static_cast<float>(a.positions[a.corners[corner(a, face, vert)]][i]);
        };
        calls.m_getNormal = [](const SMikkTSpaceContext* c, float* out, const int face, const int vert) {
            const Mesh& a = *owner(c);
            const std::uint32_t k = corner(a, face, vert);
            const Double3& n = a.vertex_normals.empty() ? a.corner_normals[k] : a.vertex_normals[a.corners[k]];
            for (std::size_t i = 0; i < 3; ++i) out[i] = static_cast<float>(n[i]);
        };
        calls.m_getTexCoord = [](const SMikkTSpaceContext* c, float* out, const int face, const int vert) {
            const Mesh& a = *owner(c);
            for (std::size_t i = 0; i < 2; ++i) out[i] = static_cast<float>(a.uv_layers[0].values[corner(a, face, vert)][i]);
        };
        calls.m_setTSpaceBasic = [](const SMikkTSpaceContext* c, const float* t, const float side, const int face, const int vert) {
            Mesh& a = *owner(c);
            a.corner_tangents[corner(a, face, vert)] = {t[0], t[1], t[2], side};
        };
        SMikkTSpaceContext context{&calls, &m};
        if (!genTangSpaceDefault(&context)) throw std::runtime_error("MikkTSpace gave no tangents for mesh " + m.name);
    }
}

std::string write_mesh_file(const Scene& scene, const WriteOptions& options) {
    validate_scene(scene);
    if (scene.meshes.empty()) throw std::invalid_argument("The scene has no mesh");
    if (options.levels && std::any_of(scene.meshes.begin(), scene.meshes.end(), [](const Mesh& m) { return m.skin.has_value(); }))
        throw std::invalid_argument("Levels of detail in one file are written for meshes without weights only");
    for (const Material& m : scene.materials)
        for (const std::string* map : {&m.base_color_map, &m.emissive_map, &m.normal_map})
            if (map->find('/') != std::string::npos) throw std::invalid_argument("material " + m.name + ": a map is written without a folder");
    const double unit = options.metres ? 1.0 : 100.0;
    const bool skinned = std::any_of(scene.meshes.begin(), scene.meshes.end(), [](const Mesh& m) { return m.skin.has_value(); });
    Ids ids;
    std::vector<Link> links;
    const Skeleton skeleton = skinned ? skeleton_ids(scene, ids) : Skeleton{};

    struct MeshIds {
        std::int64_t model{}, geometry{}, skin{}, pose{};
        std::vector<std::int64_t> clusters;
        std::int64_t blend{};
        std::vector<std::array<std::int64_t, 2>> morphs{};  // the channel and its shape
    };
    std::vector<MeshIds> meshes;
    if (skinned) skeleton_links(scene, skeleton, links);
    std::map<std::uint32_t, std::int64_t> material_ids;  // the materials that a slot names, in the order of the scene
    for (const Mesh& m : scene.meshes)
        for (const auto slot : m.materials) material_ids.emplace(slot, 0);
    std::size_t skins = 0;
    for (const Mesh& m : scene.meshes) {
        MeshIds i{ids.take(), ids.take(), 0, 0, {}};
        if (m.skin) {
            ++skins;
            i.skin = ids.take();
            i.pose = ids.take();
            for (std::size_t b = 0; b < scene.bones.size(); ++b) i.clusters.push_back(ids.take());
        }
        meshes.push_back(std::move(i));
    }
    std::size_t blends = 0, morphs = 0;
    for (std::size_t i = 0; i < scene.meshes.size(); ++i) {
        if (scene.meshes[i].morphs.empty()) continue;
        ++blends, morphs += scene.meshes[i].morphs.size();
        meshes[i].blend = ids.take();
        for (std::size_t k = 0; k < scene.meshes[i].morphs.size(); ++k) {
            const std::int64_t channel = ids.take(), shape = ids.take();
            meshes[i].morphs.push_back({channel, shape});
        }
    }
    for (auto& [slot, id] : material_ids) id = ids.take();
    const std::int64_t group = options.levels ? ids.take() : 0, group_attribute = options.levels ? ids.take() : 0;
    struct Map {
        std::int64_t texture{}, video{};
        std::string file;
        const char* channel{};
        const char* property{};
        std::int64_t material{};
    };
    std::vector<Map> maps;
    std::map<std::string, std::int64_t> videos;
    for (const auto& [slot, id] : material_ids) {
        const Material& m = scene.materials[slot];
        const auto map = [&, owner = id](const std::string& file, const char* channel, const char* property) {
            if (file.empty()) return;
            auto& video = videos[file];
            if (!video) video = ids.take();
            maps.push_back({ids.take(), video, file, channel, property, owner});
        };
        map(m.base_color_map, "base_color_texture", "DiffuseColor");
        map(m.emissive_map, "emission_color_texture", "EmissiveColor");
        map(m.normal_map, "normalmap_texture", "NormalMap");
    }

    File f;
    head(f, options.metres ? 100.0 : 1.0, 24, false);
    const std::size_t bones = skinned ? scene.bones.size() : 0;
    definitions(f, {{"NodeAttribute", bones + (group ? 1 : 0)}, {"Geometry", scene.meshes.size() + morphs}, {"Model", scene.meshes.size() + bones + (skinned || group ? 1 : 0)}, {"Pose", skins}, {"Deformer", skins * (bones + 1) + blends + morphs},
                    {"Material", material_ids.size()}, {"Texture", maps.size()}, {"Video", videos.size()}});
    f.open("Objects");
    for (std::size_t i = 0; i < scene.meshes.size(); ++i) geometry(f, meshes[i].geometry, scene.meshes[i], unit);
    for (std::size_t i = 0; i < scene.meshes.size(); ++i) {
        const Mesh& m = scene.meshes[i];
        if (m.morphs.empty()) continue;
        const std::vector<Double3> made = smooth_normals(m, nullptr);
        f.open("Deformer");
        f.value(meshes[i].blend).value(class_name(m.name, "Deformer")).value("BlendShape");
        f.leaf("Version", 100);
        f.close();
        links.push_back({meshes[i].blend, meshes[i].geometry, {}});
        for (std::size_t k = 0; k < m.morphs.size(); ++k) {
            const auto [channel, shape] = meshes[i].morphs[k];
            shape_geometry(f, shape, m, m.morphs[k], made, unit);
            f.open("Deformer");
            f.value(channel).value(class_name(m.morphs[k].name, "SubDeformer")).value("BlendShapeChannel");
            f.leaf("Version", 100);
            f.leaf("DeformPercent", 0.0);
            f.array_leaf("FullWeights", std::vector<double>{100.0});
            f.close();
            links.push_back({channel, meshes[i].blend, {}});
            links.push_back({shape, channel, {}});
        }
    }
    if (skinned) {
        std::vector<Place> places;
        for (std::size_t b = 0; b < bones; ++b) {
            const Mat4 local = parent_relative(scene, b);
            places.push_back({scaled({local[3], local[7], local[11]}, unit), angles(local, {0, 0, 0}), {1, 1, 1}});
        }
        skeleton_objects(f, scene, skeleton, places, false);
    }
    if (group) {  // the turn stands on the group, the levels lie in it without a place of their own
        model(f, group, scene.name, "Null", kStanding, false);
        f.open("NodeAttribute");
        f.value(group_attribute).value(class_name(scene.name, "NodeAttribute")).value("LodGroup");
        f.leaf("TypeFlags", "Null");
        f.close();
        links.push_back({group, 0, {}});
        links.push_back({group_attribute, group, {}});
    }
    for (std::size_t i = 0; i < scene.meshes.size(); ++i) {
        const Mesh& m = scene.meshes[i];
        model(f, meshes[i].model, m.node, "Mesh", group ? kInGroup : kStanding, false);
        links.push_back({meshes[i].model, group, {}});
        links.push_back({meshes[i].geometry, meshes[i].model, {}});
        for (const auto slot : m.materials) links.push_back({material_ids.at(slot), meshes[i].model, {}});
    }
    static constexpr Mat4 kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const std::vector<double> standing = stored(to_file(kIdentity), unit);
    for (std::size_t i = 0; i < scene.meshes.size(); ++i) {
        const Mesh& m = scene.meshes[i];
        if (!m.skin) continue;
        f.open("Pose");
        f.value(meshes[i].pose).value(class_name(m.name, "Pose")).value("BindPose");
        f.leaf("Type", "BindPose");
        f.leaf("Version", 100);
        f.leaf("NbPoseNodes", static_cast<std::int32_t>(bones + 2));
        const auto pose = [&](std::int64_t node, const std::vector<double>& matrix) {
            f.open("PoseNode");
            f.leaf("Node", node);
            f.array_leaf("Matrix", matrix);
            f.close();
        };
        pose(meshes[i].model, standing);
        pose(skeleton.armature, standing);
        for (std::size_t b = 0; b < bones; ++b) pose(skeleton.bones[b], stored(to_file(scene.bones[b].rest), unit));
        f.close();

        f.open("Deformer");
        f.value(meshes[i].skin).value(class_name(kArmature, "Deformer")).value("Skin");
        f.leaf("Version", 101);
        f.leaf("Link_DeformAcuracy", 50.0);  // spelled like this in the format
        f.close();
        links.push_back({meshes[i].skin, meshes[i].geometry, {}});
        std::vector<std::vector<std::int32_t>> held(bones);
        std::vector<std::vector<double>> by(bones);
        for (std::size_t v = 0; v < m.positions.size(); ++v)
            for (std::uint32_t k = m.skin->offsets[v]; k < m.skin->offsets[v + 1]; ++k) {
                const SkinWeight& w = m.skin->weights[k];
                if (w.weight <= 0) continue;
                held[w.bone].push_back(static_cast<std::int32_t>(v));
                by[w.bone].push_back(w.weight);
            }
        for (std::size_t b = 0; b < bones; ++b) {
            f.open("Deformer");
            f.value(meshes[i].clusters[b]).value(class_name(scene.bones[b].name, "SubDeformer")).value("Cluster");
            f.leaf("Version", 100);
            f.leaf("UserData", "", "");
            if (!held[b].empty()) {
                f.array_leaf("Indexes", held[b]);
                f.array_leaf("Weights", by[b]);
            }
            f.array_leaf("Transform", stored(inverse_rigid(scene.bones[b].rest), unit));  // the mesh as the bone sees it
            f.array_leaf("TransformLink", stored(to_file(scene.bones[b].rest), unit));    // the bone in the world
            f.array_leaf("TransformAssociateModel", standing);
            f.close();
            links.push_back({meshes[i].clusters[b], meshes[i].skin, {}});
            links.push_back({skeleton.bones[b], meshes[i].clusters[b], {}});
        }
    }
    for (const auto& [slot, id] : material_ids) material(f, id, scene.materials[slot]);
    for (const Map& m : maps) {
        f.open("Texture");
        f.value(m.texture).value(class_name(m.channel, "Texture")).value("");
        f.leaf("Type", "TextureVideoClip");
        f.leaf("Version", 202);
        f.leaf("TextureName", class_name(m.channel, "Texture"));
        f.leaf("Media", class_name(m.file, "Video"));
        f.leaf("FileName", m.file);
        f.leaf("RelativeFilename", m.file);
        f.open("Properties70");
        f.property("UseMaterial", "bool", "", "", 1);
        f.close();
        f.close();
        links.push_back({m.texture, m.material, m.property});
        links.push_back({m.video, m.texture, {}});
    }
    for (const auto& [file, id] : videos) {
        f.open("Video");
        f.value(id).value(class_name(file, "Video")).value("Clip");
        f.leaf("Type", "Clip");
        f.open("Properties70");
        f.property("Path", "KString", "Url", "", file);
        f.close();
        f.leaf("UseMipMap", 0);
        f.leaf("Filename", file);
        f.leaf("RelativeFilename", file);
        f.close();
    }
    f.close();
    connections(f, links);
    f.open("Takes");
    f.leaf("Current", "");
    f.close();
    return f.finish();
}

std::string write_clip_file(const Scene& scene, std::size_t index, const WriteOptions& options) {
    validate_scene(scene);
    const Clip& clip = scene.clips.at(index);
    const double unit = options.metres ? 1.0 : 100.0;
    const std::size_t bones = scene.bones.size(), keys = static_cast<std::size_t>(clip.frames) + 1;
    Ids ids;
    std::vector<Link> links;
    const Skeleton skeleton = skeleton_ids(scene, ids);
    skeleton_links(scene, skeleton, links);
    const std::int64_t stack = ids.take(), layer = ids.take();
    links.push_back({layer, stack, {}});

    // Node 0 is the armature, which stands still; the bones follow.
    std::vector<std::vector<Place>> tracks(bones + 1, std::vector<Place>(keys, kStanding));
    for (std::size_t b = 0; b < bones; ++b) {
        Double3 before{};
        for (std::size_t k = 0; k < keys; ++k) {
            const std::size_t at = k * bones + b;
            before = angles(compose({}, clip.rotation[at], {1, 1, 1}), before);
            tracks[b + 1][k] = {scaled(clip.translation[at], unit), before, clip.scale.empty() ? Double3{1, 1, 1} : clip.scale[at]};
        }
    }
    std::vector<std::int64_t> times;
    for (std::size_t k = 0; k < keys; ++k) times.push_back(std::llround(static_cast<double>(k) * static_cast<double>(kTicksPerSecond) / clip.fps));

    File f;
    head(f, options.metres ? 100.0 : 1.0, clip.fps, true);
    definitions(f, {{"NodeAttribute", bones}, {"Model", bones + 1}, {"AnimationStack", 1}, {"AnimationLayer", 1}, {"AnimationCurveNode", (bones + 1) * 3}, {"AnimationCurve", (bones + 1) * 9}});
    f.open("Objects");
    // Besides its keys a file holds one pose without a time. It is the last key, as in the files Blender writes.
    std::vector<Place> still;
    for (std::size_t b = 0; b < bones; ++b) still.push_back(tracks[b + 1].back());
    skeleton_objects(f, scene, skeleton, still, true);
    f.open("AnimationStack");
    f.value(stack).value(class_name("Scene", "AnimStack")).value("");
    f.open("Properties70");
    f.property("LocalStart", "KTime", "Time", "", std::int64_t{0});
    f.property("LocalStop", "KTime", "Time", "", times.back());
    f.property("ReferenceStart", "KTime", "Time", "", std::int64_t{0});
    f.property("ReferenceStop", "KTime", "Time", "", times.back());
    f.close();
    f.close();
    f.open("AnimationLayer");
    f.value(layer).value(class_name("Scene", "AnimLayer")).value("");
    f.close(true);
    struct Channel {
        const char* name;
        const char* property;
        Double3 Place::*part;
    };
    static constexpr Channel kChannels[] = {{"T", "Lcl Translation", &Place::move}, {"R", "Lcl Rotation", &Place::turn}, {"S", "Lcl Scaling", &Place::scale}};
    static constexpr const char* kAxes[] = {"d|X", "d|Y", "d|Z"};
    for (std::size_t n = 0; n <= bones; ++n) {
        const std::int64_t node = n == 0 ? skeleton.armature : skeleton.bones[n - 1];
        for (const Channel& channel : kChannels) {
            const std::int64_t group = ids.take();
            f.open("AnimationCurveNode");
            f.value(group).value(class_name(channel.name, "AnimCurveNode")).value("");
            f.open("Properties70");
            const Double3& last = tracks[n].back().*channel.part;
            for (std::size_t a = 0; a < 3; ++a) f.property(kAxes[a], "Number", "", "A", last[a]);
            f.close();
            f.close();
            links.push_back({group, layer, {}});
            links.push_back({group, node, channel.property});
            for (std::size_t a = 0; a < 3; ++a) {
                std::vector<float> values;
                for (std::size_t k = 0; k < keys; ++k) values.push_back(static_cast<float>((tracks[n][k].*channel.part)[a]));
                const std::int64_t curve = ids.take();
                f.open("AnimationCurve");
                f.value(curve).value(class_name("", "AnimCurve")).value("");
                f.leaf("Default", last[a]);
                f.leaf("KeyVer", 4008);
                f.array_leaf("KeyTime", times);
                f.array_leaf("KeyValueFloat", values);
                // One entry for all keys: straight lines between them; the tangents are not used then.
                f.array_leaf("KeyAttrFlags", std::vector<std::int32_t>{0x6104});
                f.array_leaf("KeyAttrDataFloat", std::vector<float>{0, 0, 0, 0});
                f.array_leaf("KeyAttrRefCount", std::vector<std::int32_t>{static_cast<std::int32_t>(keys)});
                f.close();
                links.push_back({curve, group, kAxes[a]});
            }
        }
    }
    f.close();
    connections(f, links);
    f.open("Takes");
    f.leaf("Current", "");
    f.open("Take");
    f.value("Scene");
    f.leaf("FileName", "Scene.tak");
    f.leaf("LocalTime", std::int64_t{0}, times.back());
    f.leaf("ReferenceTime", std::int64_t{0}, times.back());
    f.close();
    f.close();
    return f.finish();
}

} // namespace uzasset::fbx
