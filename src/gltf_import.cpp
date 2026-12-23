#include "uzasset/gltf_import.hpp"
#include <windows.h>
#include <bcrypt.h>
#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <stdexcept>
#include <unordered_set>
#include <unordered_map>

namespace uzasset {
namespace {
// Meshy/sculpt highs reach 3-4 million triangles and 70-150 MB as GLB (Barracoon 2026-10-27: a 2.82M-triangle,
// 67.6 MB hat high was refused at the former 64 MiB / 2M limits); the bounds stay finite against hostile input.
constexpr std::uint64_t source_limit = 1024ull << 20;
constexpr std::uint64_t buffer_limit = 1024ull << 20;
constexpr std::size_t triangle_limit = 20000000;
[[noreturn]] void fail(const std::string& s) { throw std::runtime_error(s); }
std::string utf8(const std::filesystem::path& p) {
    auto s = p.u8string(); return {reinterpret_cast<const char*>(s.data()), s.size()};
}
std::vector<unsigned char> read(const std::filesystem::path& p, std::uint64_t limit) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) fail("Cannot open source: " + utf8(p));
    auto n = f.tellg();
    if (n < 0 || static_cast<std::uint64_t>(n) > limit)
        fail("Source exceeds the byte limit of " + std::to_string(limit >> 20) + " MiB: " + utf8(p));
    std::vector<unsigned char> bytes(static_cast<std::size_t>(n));
    f.seekg(0);
    if (!bytes.empty() && !f.read(reinterpret_cast<char*>(bytes.data()), n)) fail("Source read failed");
    return bytes;
}
std::string digest(const std::vector<unsigned char>& bytes) {
    BCRYPT_ALG_HANDLE alg{}; BCRYPT_HASH_HANDLE hash{};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) fail("BCrypt SHA256 unavailable");
    struct Cleanup { BCRYPT_ALG_HANDLE a; BCRYPT_HASH_HANDLE& h; ~Cleanup() { if(h) BCryptDestroyHash(h); BCryptCloseAlgorithmProvider(a,0); } } cleanup{alg,hash};
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) < 0 ||
        BCryptHashData(hash, const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), 0) < 0) fail("SHA256 failed");
    unsigned char value[32];
    if (BCryptFinishHash(hash, value, sizeof(value), 0) < 0) fail("SHA256 failed");
    std::string out; const char* hex = "0123456789abcdef";
    for(auto b:value) { out += hex[b >> 4]; out += hex[b & 15]; }
    return out;
}
std::string decode_uri(const std::string& uri) {
    auto digit=[](char c)->int { if(c>='0'&&c<='9')return c-'0'; if(c>='a'&&c<='f')return c-'a'+10; if(c>='A'&&c<='F')return c-'A'+10; return -1; };
    std::string out;
    for(std::size_t i=0;i<uri.size();++i) {
        char c=uri[i];
        if(c=='%') { if(i+2>=uri.size()||digit(uri[i+1])<0||digit(uri[i+2])<0)fail("Invalid URI escape"); c=static_cast<char>(digit(uri[i+1])*16+digit(uri[i+2])); i+=2; }
        if(c=='\0')fail("NUL in buffer URI"); out+=c;
    }
    return out;
}
std::filesystem::path external_path(const std::filesystem::path& base, const char* uri) {
    auto s=decode_uri(uri);
    if(s.find(':')!=std::string::npos || s.find('?')!=std::string::npos || s.find('#')!=std::string::npos || s.find('\\')!=std::string::npos)fail("Unsupported buffer URI");
    const std::u8string encoded(s.begin(), s.end());
    auto rel=std::filesystem::path(encoded);
    if(rel.is_absolute()||rel.has_root_name()||rel.has_root_directory())fail("Absolute buffer path rejected");
    for(const auto& part:rel) if(part=="..")fail("Buffer traversal rejected");
    auto p=std::filesystem::canonical(base/rel);
    auto b=base.begin(), e=p.begin();
    for(;b!=base.end();++b,++e) if(e==p.end()||*b!=*e)fail("Buffer escapes source directory");
    return p;
}
void embedded_buffer(const cgltf_options& options, cgltf_buffer& buffer) {
    const std::string uri(buffer.uri);
    const auto comma=uri.find(',');
    if(comma==std::string::npos || (uri.substr(0,comma)!="data:application/octet-stream;base64" &&
       uri.substr(0,comma)!="data:application/gltf-buffer;base64"))fail("Unsupported data buffer encoding");
    const auto payload=uri.substr(comma+1);
    if(payload.size()!=((buffer.size+2)/3)*4)fail("Base64 buffer length mismatch");
    const std::size_t padding=buffer.size%3==0?0:3-buffer.size%3;
    for(std::size_t i=0;i<payload.size();++i) {
        const char c=payload[i];
        if(i>=payload.size()-padding) { if(c!='=')fail("Invalid base64 padding"); }
        else if(!((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='+'||c=='/'))fail("Invalid base64 byte");
    }
    if(cgltf_load_buffer_base64(&options,buffer.size,payload.c_str(),&buffer.data)!=cgltf_result_success)fail("Base64 decoding failed");
    buffer.data_free_method=cgltf_data_free_method_memory_free;
}
using Matrix=std::array<double,16>;
void validate_hierarchy(const cgltf_data& data) {
    std::unordered_map<const cgltf_node*,std::size_t> indices;
    for(std::size_t i=0;i<data.nodes_count;++i)indices.emplace(&data.nodes[i],i);
    auto index=[&](const cgltf_node* node) {
        const auto found=indices.find(node);
        if(found==indices.end())fail("Invalid hierarchy node pointer");
        return found->second;
    };
    std::vector<unsigned char> state(data.nodes_count), incoming(data.nodes_count);
    std::vector<std::size_t> depths(data.nodes_count);
    for(std::size_t i=0;i<data.nodes_count;++i) {
        if(state[i]==2)continue;
        std::vector<std::size_t> chain;
        const cgltf_node* current=&data.nodes[i];
        while(current) {
            const auto n=index(current);
            if(state[n]==2)break;
            if(state[n]==1)fail("Hierarchy cycle");
            state[n]=1; chain.push_back(n);
            if(chain.size()>257)fail("Hierarchy exceeds depth 256");
            current=current->parent;
        }
        for(auto it=chain.rbegin();it!=chain.rend();++it) {
            const auto* parent=data.nodes[*it].parent;
            depths[*it]=parent?depths[index(parent)]+1:0;
            if(depths[*it]>256)fail("Hierarchy exceeds depth 256");
            state[*it]=2;
        }
    }
    for(std::size_t i=0;i<data.nodes_count;++i) {
        const auto& node=data.nodes[i];
        for(std::size_t j=0;j<node.children_count;++j) {
            const auto child=index(node.children[j]);
            if(node.children[j]->parent!=&node||incoming[child])fail("Inconsistent child/parent relationship");
            incoming[child]=1;
        }
    }
    for(std::size_t i=0;i<data.nodes_count;++i)
        if(data.nodes[i].parent&&!incoming[i])fail("Parent does not list child");
    for(std::size_t i=0;i<data.scenes_count;++i)for(std::size_t j=0;j<data.scenes[i].nodes_count;++j) {
        const auto root=index(data.scenes[i].nodes[j]);
        if(data.nodes[root].parent)fail("Scene root has a parent");
    }
}
Matrix multiply(const Matrix& a,const Matrix& b) {
    Matrix r{}; for(int c=0;c<4;++c)for(int row=0;row<4;++row)for(int k=0;k<4;++k)r[c*4+row]+=a[k*4+row]*b[c*4+k]; return r;
}
Vec3 unit_or_fail(double x,double y,double z,const char* what) {
    const double length=std::sqrt(x*x+y*y+z*z);
    if(!std::isfinite(length)||length<=0)fail(std::string("Zero or nonfinite ")+what);
    return {x/length,y/length,z/length};
}
}

bool json_nesting_exceeds(const void* data,std::size_t size,std::size_t limit) {
    const auto* json=static_cast<const unsigned char*>(data);
    std::size_t depth=0; bool in_string=false,escaped=false;
    for(std::size_t i=0;i<size;++i) {
        const unsigned char ch=json[i];
        if(in_string) {
            if(escaped)escaped=false; else if(ch=='\\')escaped=true; else if(ch=='"')in_string=false;
        } else if(ch=='"')in_string=true;
        else if(ch=='{'||ch=='[') { if(++depth>limit)return true; }
        else if((ch=='}'||ch==']')&&depth)--depth;
    }
    return false;
}

void require_bounded_gltf_json(const void* data,std::size_t size) {
    const auto* bytes=static_cast<const unsigned char*>(data);
    auto u32=[&](std::size_t at){ std::uint32_t v; std::memcpy(&v,bytes+at,4); return v; };
    const unsigned char* json=bytes; std::size_t length=size;
    if(size>=20&&u32(0)==0x46546C67u) { // GLB: the JSON is the first chunk; a malformed header is left to cgltf
        length=std::min<std::size_t>(u32(12),size-20); json=bytes+20;
    }
    if(json_nesting_exceeds(json,length,kGltfJsonDepthLimit))
        fail("glTF JSON nesting exceeds "+std::to_string(kGltfJsonDepthLimit)+" levels");
}

static LoadedMesh load_impl(const std::filesystem::path& input, RichStaticMesh* rich) {
    const auto path=std::filesystem::canonical(input), base=path.parent_path();
    auto bytes=read(path,source_limit);
    LoadedMesh result; result.source_files.push_back({utf8(path),digest(bytes),bytes.size()});
    cgltf_options options{}; cgltf_data* raw{};
    require_bounded_gltf_json(bytes.data(),bytes.size());
    if(cgltf_parse(&options,bytes.data(),bytes.size(),&raw)!=cgltf_result_success)fail("Invalid glTF/GLB");
    std::unique_ptr<cgltf_data,decltype(&cgltf_free)> data(raw,cgltf_free);
    if(raw->extensions_required_count)fail("Required glTF extensions unsupported");
    if(raw->animations_count||raw->skins_count)fail("Animations and skins unsupported");
    for(cgltf_size i=0;i<raw->accessors_count;++i)if(raw->accessors[i].is_sparse)fail("Sparse accessors unsupported");
    for(cgltf_size i=0;i<raw->buffer_views_count;++i)if(raw->buffer_views[i].has_meshopt_compression)fail("Compressed buffers unsupported");
    std::uint64_t declared{};
    for(cgltf_size i=0;i<raw->buffers_count;++i) {
        auto& b=raw->buffers[i];
        if(!b.size)fail("Empty buffer unsupported");
        if(b.size>buffer_limit-declared)fail("Total buffers exceed " + std::to_string(buffer_limit >> 20) + " MiB"); declared+=b.size;
        if(b.uri && std::string(b.uri).starts_with("data:")) {
            embedded_buffer(options,b);
        } else if(b.uri) {
            // Read external resources ourselves: filesystem supports UTF-8 names and no network access occurs.
            auto p=external_path(base,b.uri); auto content=read(p,buffer_limit);
            if(content.size()!=b.size)fail("External buffer byteLength mismatch");
            b.data=std::malloc(content.size()); if(!b.data&&!content.empty())fail("Buffer allocation failed");
            std::memcpy(b.data,content.data(),content.size()); b.data_free_method=cgltf_data_free_method_memory_free;
            result.source_files.push_back({utf8(p),digest(content),content.size()});
        } else {
            if(i!=0||!raw->bin||b.size>raw->bin_size)fail("Missing binary buffer");
            b.data=const_cast<void*>(raw->bin);
        }
    }
    // Reject invalid byte ranges before cgltf_validate reads index values.
    for(cgltf_size i=0;i<raw->buffer_views_count;++i) {
        auto& v=raw->buffer_views[i];
        if(!v.buffer||v.offset>v.buffer->size||v.size>v.buffer->size-v.offset)fail("Invalid buffer view bounds");
    }
    for(cgltf_size i=0;i<raw->accessors_count;++i) {
        auto& a=raw->accessors[i]; auto size=cgltf_calc_size(a.type,a.component_type);
        if(!a.buffer_view||!size||!a.count||a.stride<size||a.offset>a.buffer_view->size||size>a.buffer_view->size-a.offset||
            a.count-1>(a.buffer_view->size-a.offset-size)/a.stride)fail("Invalid accessor bounds");
        const auto component=cgltf_component_size(a.component_type);
        if(!component||a.offset%component||a.buffer_view->offset%component||a.stride%component)fail("Misaligned accessor");
    }
    // cgltf checks every ancestor chain; bound depth first to avoid quadratic deep-chain work.
    validate_hierarchy(*raw);
    if(cgltf_validate(raw)!=cgltf_result_success)fail("glTF validation failed");
    for(cgltf_size i=0;i<raw->meshes_count;++i)for(cgltf_size j=0;j<raw->meshes[i].primitives_count;++j) {
        auto& p=raw->meshes[i].primitives[j];
        if(p.type!=cgltf_primitive_type_triangles||p.targets_count||p.has_draco_mesh_compression)fail("Only static uncompressed triangle primitives supported");
    }
    if(!raw->nodes_count||!raw->scenes_count)fail("No scene nodes");
    auto* scene=raw->scene?raw->scene:&raw->scenes[0];
    std::unordered_set<const cgltf_node*> visited;
    Matrix identity{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    std::array<double,9> normal_matrix{};
    bool tangents_everywhere=true;
    std::function<void(cgltf_node*,const Matrix&,std::size_t)> visit;
    visit=[&](cgltf_node* node,const Matrix& parent,std::size_t depth) {
        if(!node||depth>256||!visited.insert(node).second)fail("Scene cycle, duplicate node or excessive depth");
        if(node->skin||node->weights_count||node->has_mesh_gpu_instancing)fail("Skin, morph or GPU-instanced node unsupported");
        if(node->has_matrix&&(node->has_translation||node->has_rotation||node->has_scale))fail("Node mixes matrix and TRS transforms");
        if(node->has_rotation) {
            double norm{}; for(float v:node->rotation) { if(!std::isfinite(v))fail("Nonfinite rotation"); norm+=static_cast<double>(v)*v; }
            if(std::abs(norm-1.0)>1e-3)fail("Rotation quaternion is not normalized");
        }
        cgltf_float local[16]; cgltf_node_transform_local(node,local); Matrix lm{};
        for(int i=0;i<16;++i) { if(!std::isfinite(local[i]))fail("Nonfinite transform"); lm[i]=local[i]; }
        if(lm[3]!=0||lm[7]!=0||lm[11]!=0||lm[15]!=1)fail("Non-affine transform");
        auto world=multiply(parent,lm); for(auto v:world)if(!std::isfinite(v))fail("Transform overflow");
        if(node->mesh) {
            // Normalize columns before computing orientation to avoid determinant overflow.
            double basis[3][3]{};
            for(int c=0;c<3;++c) {
                const double scale=std::max({std::abs(world[c*4]),std::abs(world[c*4+1]),std::abs(world[c*4+2])});
                for(int r=0;r<3;++r)basis[c][r]=scale?world[c*4+r]/scale:0;
            }
            const double det=basis[0][0]*(basis[1][1]*basis[2][2]-basis[1][2]*basis[2][1])
                -basis[1][0]*(basis[0][1]*basis[2][2]-basis[0][2]*basis[2][1])
                +basis[2][0]*(basis[0][1]*basis[1][2]-basis[0][2]*basis[1][1]);
            result.has_mirrored_transforms |= det<0;
            if(rich) {
                // Normals transform by the inverse-transpose of the linear part: cofactor(A) / det(A).
                if(!std::isfinite(det)||std::abs(det)<1e-9)fail("Singular mesh-node transform; normals cannot be transformed");
                auto a=[&](int r,int c){ return world[c*4+r]; };
                const double full=a(0,0)*(a(1,1)*a(2,2)-a(1,2)*a(2,1))-a(0,1)*(a(1,0)*a(2,2)-a(1,2)*a(2,0))+a(0,2)*(a(1,0)*a(2,1)-a(1,1)*a(2,0));
                if(!std::isfinite(full)||full==0)fail("Singular or nonfinite mesh-node transform");
                for(int r=0;r<3;++r)for(int c=0;c<3;++c) {
                    const int r1=(r+1)%3,r2=(r+2)%3,c1=(c+1)%3,c2=(c+2)%3;
                    normal_matrix[r*3+c]=(a(r1,c1)*a(r2,c2)-a(r1,c2)*a(r2,c1))/full;
                    if(!std::isfinite(normal_matrix[r*3+c]))fail("Nonfinite normal transform");
                }
            }
        }
        if(node->mesh)for(cgltf_size pi=0;pi<node->mesh->primitives_count;++pi) {
            auto& p=node->mesh->primitives[pi]; cgltf_accessor *pos{},*uv{},*nrm{},*tan{};
            for(cgltf_size ai=0;ai<p.attributes_count;++ai) {
                auto& at=p.attributes[ai];
                if(at.type==cgltf_attribute_type_position&&at.index==0) { if(pos)fail("Duplicate POSITION"); pos=at.data; }
                if(at.type==cgltf_attribute_type_texcoord&&at.index==0) { if(uv)fail("Duplicate TEXCOORD_0"); uv=at.data; }
                if(at.type==cgltf_attribute_type_normal) { if(nrm)fail("Duplicate NORMAL"); nrm=at.data; }
                if(at.type==cgltf_attribute_type_tangent) { if(tan)fail("Duplicate TANGENT"); tan=at.data; }
            }
            if(!pos||pos->type!=cgltf_type_vec3||pos->component_type!=cgltf_component_type_r_32f||pos->normalized)fail("Invalid POSITION accessor");
            if(rich) {
                if(!nrm)fail("Primitive without NORMAL; normal-preserve import refuses missing or mixed normals");
                if(nrm->type!=cgltf_type_vec3||nrm->component_type!=cgltf_component_type_r_32f||nrm->normalized||nrm->count!=pos->count)fail("Invalid NORMAL accessor");
                if(tan&&(tan->type!=cgltf_type_vec4||tan->component_type!=cgltf_component_type_r_32f||tan->normalized||tan->count!=pos->count))fail("Invalid TANGENT accessor");
                if(!tan)tangents_everywhere=false;
            }
            else nrm=tan=nullptr;
            if(uv&&(uv->type!=cgltf_type_vec2||uv->count!=pos->count||!((uv->component_type==cgltf_component_type_r_32f&&!uv->normalized)||((uv->component_type==cgltf_component_type_r_8u||uv->component_type==cgltf_component_type_r_16u)&&uv->normalized))))fail("Invalid TEXCOORD_0 accessor");
            auto* ix=p.indices;
            if(ix&&(ix->type!=cgltf_type_scalar||ix->normalized||!(ix->component_type==cgltf_component_type_r_8u||ix->component_type==cgltf_component_type_r_16u||ix->component_type==cgltf_component_type_r_32u)))fail("Invalid index accessor");
            auto count=ix?ix->count:pos->count;
            if(count%3||count/3>triangle_limit-result.mesh.triangles.size())fail("Triangle count invalid or exceeds " + std::to_string(triangle_limit) + " triangles");
            for(cgltf_size i=0;i<count;i+=3) {
                std::array<Vec3,3> corner_normal{}; std::array<std::array<double,4>,3> corner_tangent{};
                Triangle tri; tri.material_domain=static_cast<std::uint32_t>(p.material?p.material-raw->materials:raw->materials_count);
                if(uv)tri.uv=std::array<Vec2,3>{};
                for(int k=0;k<3;++k) {
                    auto index=ix?cgltf_accessor_read_index(ix,i+k):i+k;
                    if(index>=pos->count)fail("Index outside POSITION");
                    float v[3]; if(!cgltf_accessor_read_float(pos,index,v,3))fail("POSITION read failed");
                    for(float x:v)if(!std::isfinite(x))fail("Nonfinite POSITION");
                    auto& dst=tri.positions[k];
                    dst={world[0]*v[0]+world[4]*v[1]+world[8]*v[2]+world[12],world[1]*v[0]+world[5]*v[1]+world[9]*v[2]+world[13],world[2]*v[0]+world[6]*v[1]+world[10]*v[2]+world[14]};
                    if(!std::isfinite(dst.x)||!std::isfinite(dst.y)||!std::isfinite(dst.z))fail("Position overflow");
                    if(uv) { float t[2]; if(!cgltf_accessor_read_float(uv,index,t,2)||!std::isfinite(t[0])||!std::isfinite(t[1]))fail("Invalid UV value"); (*tri.uv)[k]={t[0],t[1]}; }
                    if(nrm) {
                        float n[3]; if(!cgltf_accessor_read_float(nrm,index,n,3))fail("NORMAL read failed");
                        for(float x:n)if(!std::isfinite(x))fail("Nonfinite NORMAL");
                        const auto& m=normal_matrix;
                        corner_normal[k]=unit_or_fail(m[0]*n[0]+m[1]*n[1]+m[2]*n[2],m[3]*n[0]+m[4]*n[1]+m[5]*n[2],m[6]*n[0]+m[7]*n[1]+m[8]*n[2],"NORMAL");
                    }
                    if(tan) {
                        float t[4]; if(!cgltf_accessor_read_float(tan,index,t,4))fail("TANGENT read failed");
                        for(float x:t)if(!std::isfinite(x))fail("Nonfinite TANGENT");
                        const auto u=unit_or_fail(world[0]*t[0]+world[4]*t[1]+world[8]*t[2],world[1]*t[0]+world[5]*t[1]+world[9]*t[2],world[2]*t[0]+world[6]*t[1]+world[10]*t[2],"TANGENT");
                        corner_tangent[k]={u.x,u.y,u.z,static_cast<double>(t[3])};
                    }
                }
                result.mesh.triangles.push_back(tri);
                if(rich) { rich->corner_normals.push_back(corner_normal); if(tan)rich->corner_tangents.push_back(corner_tangent); }
            }
        }
        for(cgltf_size i=0;i<node->children_count;++i)visit(node->children[i],world,depth+1);
    };
    for(cgltf_size i=0;i<scene->nodes_count;++i)visit(scene->nodes[i],identity,0);
    if(result.mesh.triangles.empty())fail("Active scene has no mesh triangles");
    if(rich&&!tangents_everywhere)rich->corner_tangents.clear();
    result.limitations={"Only the default scene, or first scene when no default is declared, is inspected.","glTF coordinates and evaluated scene transforms are interpreted in metres.","Normals, tangents, material appearance and texture images are not inspected or loaded.","Animations, skins, morphs, GPU instancing, sparse/compressed data and required extensions are unsupported."};
    return result;
}

LoadedMesh load_gltf(const std::filesystem::path& input) { return load_impl(input,nullptr); }

RichStaticMesh load_gltf_with_normals(const std::filesystem::path& input) {
    RichStaticMesh rich;
    rich.loaded=load_impl(input,&rich);
    rich.loaded.limitations[2]="NORMAL is read per corner (inverse-transpose of the node transform, normalised) and TANGENT when every primitive has one; material appearance and texture images are not inspected or loaded.";
    return rich;
}

LoadedMesh load_gltf_udim(const std::filesystem::path& input) {
    auto loaded=load_gltf(input);
    for(auto& triangle:loaded.mesh.triangles)
        if(triangle.uv)for(auto& corner:*triangle.uv)corner.y=1.0-corner.y;
    return loaded;
}
}
