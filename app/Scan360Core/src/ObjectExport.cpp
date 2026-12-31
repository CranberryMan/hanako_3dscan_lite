// 물체 모드: 내보내기 (설명은 Objects.h)
//   크기를 실제 높이에 맞추고 바닥의 가운데를 원점에 두어, 고른 형식으로 쓴다 (GLB, FBX, STL, 3MF는 ObjectFormats.cpp).
//   방과 달리 물체 하나라서 Unity 편집기 없이 프리팹까지 직접 쓴다 (글 모양은 Unity 2022.3.22가 저장한 것을 따른다).

#include "ObjectParts.h"
#include "ReadBuffer.h"
#include "StageHistory.h"
#include "UnityArchive.h"
#include "scan360/Log.h"
#include "scan360/StringUtil.h"

#include <colmap/util/ply.h>

#include <Eigen/Dense>
#include <Eigen/Geometry>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <map>
#include <stdexcept>
#include <tuple>

namespace scan360 {

using namespace objects;
using Eigen::Vector3d;
using Eigen::Vector3f;

namespace objects {

Prop LoadProp(const fs::path& ply, const std::function<Eigen::Affine3d(const Eigen::AlignedBox3d&)>& place) {
    const auto source = colmap::ReadPlyMesh(ply);
    const auto& mesh = source.mesh;
    if (mesh.faces.empty() || source.face_uvs.size() != mesh.faces.size() * 6) throw std::runtime_error("텍스처를 입힌 메시가 없습니다. 먼저 [만들기]를 끝내세요.");
    std::vector<Vector3d> at;
    Eigen::AlignedBox3d box;
    for (const auto& v : mesh.vertices) at.emplace_back(v.x, v.y, v.z), box.extend(at.back());
    const Eigen::Affine3d to = place(box);
    std::vector<Vector3f> normals(at.size(), Vector3f::Zero()), points;
    for (const auto& p : at) points.push_back((to * p).cast<float>());
    for (const auto& f : mesh.faces) {
        const Vector3f n = (points[f.vertex_idx2] - points[f.vertex_idx1]).cross(points[f.vertex_idx3] - points[f.vertex_idx1]);
        for (const auto v : {f.vertex_idx1, f.vertex_idx2, f.vertex_idx3}) normals[v] += n;
    }
    Prop prop;
    std::vector<uint32_t> pointOf;  // 자리가 같은 점은 하나로
    std::map<std::tuple<float, float, float>, uint32_t> places;
    for (size_t i = 0; i < points.size(); ++i) {
        const auto [it, added] = places.try_emplace({mesh.vertices[i].x, mesh.vertices[i].y, mesh.vertices[i].z}, static_cast<uint32_t>(prop.points.size()));
        if (added) prop.points.push_back(points[i]);
        pointOf.push_back(it->second);
    }
    std::map<std::tuple<size_t, float, float>, uint32_t> known;
    for (size_t f = 0; f < mesh.faces.size(); ++f) {
        const size_t ids[] = {mesh.faces[f].vertex_idx1, mesh.faces[f].vertex_idx2, mesh.faces[f].vertex_idx3};
        for (int k = 0; k < 3; ++k) {
            const float u = source.face_uvs[f * 6 + 2 * k], v = source.face_uvs[f * 6 + 2 * k + 1];
            const auto [it, added] = known.try_emplace({ids[k], u, v}, static_cast<uint32_t>(prop.corners.size()));
            if (added) {
                const Vector3f n = normals[ids[k]];
                prop.corners.push_back({points[ids[k]], n.norm() > 0 ? Vector3f(n.normalized()) : Vector3f::UnitY(), u, v, pointOf[ids[k]]});
                prop.box.extend(points[ids[k]]);
            }
            prop.faces.push_back(it->second);
        }
    }
    return prop;
}

std::string PropObj(const Prop& prop, const std::string& name) {
    std::string out = "mtllib " + name + ".mtl\no " + name + "\n";
    out.reserve(prop.corners.size() * 110 + prop.faces.size() * 24);
    for (const auto& c : prop.corners) std::format_to(std::back_inserter(out), "v {:.6f} {:.6f} {:.6f}\n", c.at.x(), c.at.y(), c.at.z());
    for (const auto& c : prop.corners) std::format_to(std::back_inserter(out), "vt {:.6f} {:.6f}\n", c.u, c.v);
    for (const auto& c : prop.corners) std::format_to(std::back_inserter(out), "vn {:.4f} {:.4f} {:.4f}\n", c.normal.x(), c.normal.y(), c.normal.z());
    out += "usemtl " + name + "\n";
    for (size_t f = 0; f < prop.faces.size(); f += 3) {
        out += "f";
        for (int k = 0; k < 3; ++k) std::format_to(std::back_inserter(out), " {0}/{0}/{0}", prop.faces[f + k] + 1);
        out += "\n";
    }
    return out;
}
std::string PropMtl(const std::string& name) { return "newmtl " + name + "\nKa 1 1 1\nKd 1 1 1\nKs 0 0 0\nillum 1\nmap_Kd " + name + ".png\n"; }

void PadSheet(Prop& prop, cv::Mat& sheet) {
    const auto missing = [](int n) { return static_cast<int>(std::bit_ceil(static_cast<unsigned>(std::max(n, 4)))) - n; };
    const int right = missing(sheet.cols), below = missing(sheet.rows);
    const float wide = static_cast<float>(sheet.cols) / (sheet.cols + right), tall = static_cast<float>(sheet.rows) / (sheet.rows + below);
    for (Corner& c : prop.corners) c.u *= wide, c.v = 1 - (1 - c.v) * tall;
    cv::copyMakeBorder(sheet, sheet, 0, below, 0, right, cv::BORDER_REPLICATE);
}

}  // namespace objects

namespace {

// ---------- Unity 파일 ----------
std::string Hex(const void* data, size_t size) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out(size * 2, '0');
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; ++i) out[2 * i] = digits[p[i] >> 4], out[2 * i + 1] = digits[p[i] & 15];
    return out;
}
std::string Quoted(const std::string& name) { return Json(name).dump(-1, ' ', true); }  // 한글과 기호는 \\uXXXX로 적고 따옴표로 묶는다
std::string Vector(const Vector3f& v) { return std::format("{{x: {}, y: {}, z: {}}}", v.x(), v.y(), v.z()); }
constexpr const char* kHead = "%YAML 1.1\n%TAG !u! tag:unity3d.com,2011:\n";
constexpr const char* kOwner = "  m_ObjectHideFlags: 0\n  m_CorrespondingSourceObject: {fileID: 0}\n  m_PrefabInstance: {fileID: 0}\n  m_PrefabAsset: {fileID: 0}\n";

// Unity는 왼손 좌표라서 X를 뒤집고, 면을 도는 방향도 거꾸로 한다 (OBJ를 가져올 때와 같다)
std::string UnityMesh(const Prop& prop, const std::string& name) {
    std::vector<float> data;
    data.reserve(prop.corners.size() * 8);
    for (const auto& c : prop.corners) data.insert(data.end(), {-c.at.x(), c.at.y(), c.at.z(), -c.normal.x(), c.normal.y(), c.normal.z(), c.u, c.v});
    std::vector<uint32_t> order(prop.faces);
    for (size_t f = 0; f < order.size(); f += 3) std::swap(order[f + 1], order[f + 2]);
    Vector3f middle = prop.box.center();
    middle.x() = -middle.x();
    const std::string box = "    m_Center: " + Vector(middle) + "\n    m_Extent: " + Vector(prop.box.sizes() / 2) + "\n";
    std::string out = std::string(kHead) + "--- !u!43 &4300000\nMesh:\n" + kOwner + "  m_Name: " + Quoted(name) + "\n  serializedVersion: 11\n  m_SubMeshes:\n  - serializedVersion: 2\n    firstByte: 0\n" +
        std::format("    indexCount: {}\n    topology: 0\n    baseVertex: 0\n    firstVertex: 0\n    vertexCount: {}\n    localAABB:\n", order.size(), prop.corners.size()) +
        "      m_Center: " + Vector(middle) + "\n      m_Extent: " + Vector(prop.box.sizes() / 2) + "\n" +
        "  m_Shapes:\n    vertices: []\n    shapes: []\n    channels: []\n    fullWeights: []\n  m_BindPose: []\n  m_BoneNameHashes: \n  m_RootBoneNameHash: 0\n  m_BonesAABB: []\n"
        "  m_VariableBoneCountWeights:\n    m_Data: \n  m_MeshCompression: 0\n  m_IsReadable: 1\n  m_KeepVertices: 0\n  m_KeepIndices: 0\n  m_IndexFormat: 1\n  m_IndexBuffer: ";
    out += Hex(order.data(), order.size() * 4);
    out += std::format("\n  m_VertexData:\n    serializedVersion: 3\n    m_VertexCount: {}\n    m_Channels:\n", prop.corners.size());
    for (int k = 0; k < 14; ++k)  // 0 자리, 1 방향, 4 텍스처의 자리. 나머지는 비운다
        out += std::format("    - stream: 0\n      offset: {}\n      format: 0\n      dimension: {}\n", k == 1 ? 12 : k == 4 ? 24 : 0, k < 2 ? 3 : k == 4 ? 2 : 0);
    out += std::format("    m_DataSize: {}\n    _typelessdata: ", data.size() * 4);
    out += Hex(data.data(), data.size() * 4);
    out += "\n  m_LocalAABB:\n" + box + "  m_MeshUsageFlags: 0\n  m_CookingOptions: 30\n  m_BakedConvexCollisionMesh: \n  m_BakedTriangleCollisionMesh: \n  m_MeshMetrics[0]: 1\n"
           "  m_MeshMetrics[1]: 1\n  m_MeshOptimizationFlags: 1\n  m_StreamData:\n    serializedVersion: 2\n    offset: 0\n    size: 0\n    path: \n";
    return out;
}

std::string UnityMaterial(const std::string& name, const std::string& texture) {
    return std::string(kHead) + "--- !u!21 &2100000\nMaterial:\n  serializedVersion: 8\n" + kOwner + "  m_Name: " + Quoted(name) +
        "\n  m_Shader: {fileID: 46, guid: 0000000000000000f000000000000000, type: 0}\n  m_Parent: {fileID: 0}\n  m_ModifiedSerializedProperties: 0\n  m_ValidKeywords: []\n"
        "  m_InvalidKeywords: []\n  m_LightmapFlags: 4\n  m_EnableInstancingVariants: 1\n  m_DoubleSidedGI: 0\n  m_CustomRenderQueue: -1\n  stringTagMap: {}\n  disabledShaderPasses: []\n"
        "  m_LockedProperties: \n  m_SavedProperties:\n    serializedVersion: 3\n    m_TexEnvs:\n    - _MainTex:\n        m_Texture: {fileID: 2800000, guid: " + texture +
        ", type: 3}\n        m_Scale: {x: 1, y: 1}\n        m_Offset: {x: 0, y: 0}\n    m_Ints: []\n    m_Floats:\n    - _Glossiness: 0.1\n    - _Metallic: 0\n    - _Mode: 0\n    - _SrcBlend: 1\n"
        "    - _DstBlend: 0\n    - _ZWrite: 1\n    m_Colors:\n    - _Color: {r: 1, g: 1, b: 1, a: 1}\n  m_BuildTextureStacks: []\n";
}

std::string UnityPrefab(const Prop& prop, const std::string& name, const std::string& mesh, const std::string& material) {
    const std::string own = std::string(kOwner) + "  m_GameObject: {fileID: 1000}\n";
    Vector3f middle = prop.box.center();
    middle.x() = -middle.x();
    return std::string(kHead) + "--- !u!1 &1000\nGameObject:\n" + kOwner + "  serializedVersion: 6\n  m_Component:\n  - component: {fileID: 4000}\n  - component: {fileID: 33000}\n"
        "  - component: {fileID: 23000}\n  - component: {fileID: 65000}\n  m_Layer: 0\n  m_Name: " + Quoted(name) + "\n  m_TagString: Untagged\n  m_Icon: {fileID: 0}\n  m_NavMeshLayer: 0\n"
        "  m_StaticEditorFlags: 0\n  m_IsActive: 1\n--- !u!4 &4000\nTransform:\n" + own + "  serializedVersion: 2\n  m_LocalRotation: {x: 0, y: 0, z: 0, w: 1}\n"
        "  m_LocalPosition: {x: 0, y: 0, z: 0}\n  m_LocalScale: {x: 1, y: 1, z: 1}\n  m_ConstrainProportionsScale: 0\n  m_Children: []\n  m_Father: {fileID: 0}\n"
        "  m_LocalEulerAnglesHint: {x: 0, y: 0, z: 0}\n--- !u!33 &33000\nMeshFilter:\n" + own + "  m_Mesh: {fileID: 4300000, guid: " + mesh + ", type: 2}\n--- !u!23 &23000\nMeshRenderer:\n" + own +
        "  m_Enabled: 1\n  m_CastShadows: 1\n  m_ReceiveShadows: 1\n  m_DynamicOccludee: 1\n  m_MotionVectors: 1\n  m_LightProbeUsage: 1\n  m_ReflectionProbeUsage: 1\n"
        "  m_RenderingLayerMask: 1\n  m_Materials:\n  - {fileID: 2100000, guid: " + material + ", type: 2}\n  m_ReceiveGI: 2\n--- !u!65 &65000\nBoxCollider:\n" + own +
        "  m_Material: {fileID: 0}\n  m_IsTrigger: 0\n  m_Enabled: 1\n  serializedVersion: 3\n  m_Size: " + Vector(prop.box.sizes()) + "\n  m_Center: " + Vector(middle) + "\n";
}

std::string Meta(const std::string& guid, const std::string& importer) { return "fileFormatVersion: 2\nguid: " + guid + "\n" + importer; }
std::string NativeMeta(const std::string& guid, int main) { return Meta(guid, std::format("NativeFormatImporter:\n  externalObjects: {{}}\n  mainObjectFileID: {}\n  userData: \n", main)); }

}  // namespace

std::string ExportObject(const Project& project, const ObjectExportOptions& options, Progress& progress) {
    const fs::path dir = project.Dir(), textured = dir / "07_texture";
    if (!(options.heightCm > 0 && options.heightCm <= 100'000)) throw std::runtime_error("물체의 실제 높이를 넣어 주세요.");
    if (!fs::exists(textured / "textured.ply") || !fs::exists(textured / "texture.png")) throw std::runtime_error("텍스처를 입힌 메시가 없습니다. 먼저 [만들기]를 끝내세요.");
    std::string name = options.name.empty() ? WideToUtf8(dir.filename().wstring()) : options.name;
    std::ranges::replace(name, ' ', '_');  // Unity는 OBJ 안의 mtllib 이름을 빈칸에서 끊어 읽는다
    if (const auto w = Utf8ToWide(name); w.empty() || w.size() > 80 || w.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos || w.front() == L'.' || w.back() == L'.')
        throw std::runtime_error("파일 이름으로 쓸 수 없는 이름: " + name);
    if (options.formats.empty()) throw std::runtime_error("내보낼 파일 형식을 하나 이상 고르세요.");
    for (const auto& f : options.formats)
        if (f != "unity" && f != "obj" && f != "glb" && f != "fbx" && f != "stl" && f != "3mf") throw std::runtime_error("알 수 없는 파일 형식: " + f);
    const auto has = [&](const char* format) { return std::ranges::count(options.formats, format) > 0; };
    ApplyObjectEdits(project, progress);

    progress.Report("export", 0, "메시 읽는 중", true);
    Prop prop = LoadProp(textured / "textured.ply", [&](const Eigen::AlignedBox3d& box) {  // 바닥의 가운데가 원점
        return Eigen::Affine3d(kStanding) * Eigen::Scaling(options.heightCm / 100 / box.sizes().z()) * Eigen::Translation3d(-Foot(box));
    });
    cv::Mat sheet = ReadPicture(textured / "texture.png", cv::IMREAD_COLOR);
    PadSheet(prop, sheet);
    const Vector3f size = prop.box.sizes();

    const fs::path root = options.dest.empty() ? dir / "08_export" : options.dest;
    fs::create_directories(root);
    const fs::path out = history::Unique(root / Utf8ToWide(name)), part = out.wstring() + L".partial";
    struct Unfinished {
        fs::path dir;
        ~Unfinished() {
            if (!dir.empty()) history::Discard(dir);
        }
    } unfinished{part};
    fs::create_directories(part);
    std::vector<std::string> files;
    const auto file = [&](const std::string& ext) {
        files.push_back(name + ext);
        return part / Utf8ToWide(files.back());
    };
    const auto write = [&](const std::string& ext, std::string_view content) {
        std::ofstream f(file(ext), std::ios::binary);
        f << content;
        f.close();
        if (!f) throw std::runtime_error("파일을 저장하지 못했습니다. 디스크 공간을 확인하세요.");
    };
    double done = 0;
    const auto start = [&](const char* format, const char* title) {  // 고르지 않은 형식이면 거짓
        if (!has(format)) return false;
        progress.ThrowIfCancelled();
        progress.Report("export", 0.2 + 0.8 * done++ / static_cast<double>(options.formats.size()), std::format("{} 쓰는 중", title), true);
        return true;
    };
    std::vector<uint8_t> pixels;
    progress.Report("export", 0.1, "텍스처 준비 중", true);
    if (!cv::imencode(".png", sheet, pixels)) throw std::runtime_error("텍스처를 저장하지 못함");
    const std::string_view png(reinterpret_cast<const char*>(pixels.data()), pixels.size());

    if (start("unity", "Unity 패키지")) {
        const std::string stem = "Assets/hanako_photogra/" + name + "/" + name;
        const auto id = [&](const char* ext) { return UnityArchive::Guid(stem + ext); };
        UnityArchive package(file(".unitypackage"));
        package.Add(stem + ".png", png, Meta(id(".png"), "TextureImporter:\n  serializedVersion: 12\n  mipmaps:\n    mipMapMode: 0\n    enableMipMap: 1\n    sRGBTexture: 1\n  streamingMipmaps: 1\n"
            "  nPOTScale: 0\n  textureSettings:\n    serializedVersion: 2\n    filterMode: 1\n    aniso: 4\n    mipBias: 0\n    wrapU: 1\n    wrapV: 1\n    wrapW: 1\n  textureType: 0\n  textureShape: 1\n"
            "  platformSettings:\n  - serializedVersion: 3\n    buildTarget: DefaultTexturePlatform\n    maxTextureSize: " + std::to_string(std::max(sheet.cols, sheet.rows)) + "\n    resizeAlgorithm: 0\n    textureFormat: -1\n    textureCompression: 1\n"
            "    compressionQuality: 50\n    crunchedCompression: 0\n    overridden: 0\n  userData: \n"));
        package.Add(stem + ".asset", UnityMesh(prop, name), NativeMeta(id(".asset"), 4300000));
        package.Add(stem + ".mat", UnityMaterial(name, id(".png")), NativeMeta(id(".mat"), 2100000));
        package.Add(stem + ".prefab", UnityPrefab(prop, name, id(".asset"), id(".mat")), Meta(id(".prefab"), "PrefabImporter:\n  externalObjects: {}\n  userData: \n"));
        package.Close();
    }
    if (start("obj", "OBJ")) write(".obj", PropObj(prop, name)), write(".mtl", PropMtl(name));
    if (start("glb", "GLB")) write(".glb", PropGlb(prop, name, png));
    if (start("fbx", "FBX")) write(".fbx", PropFbx(prop, name, png));
    if (has("obj") || has("fbx")) write(".png", png);
    if (start("stl", "STL")) write(".stl", PropStl(prop));
    if (start("3mf", "3MF")) write(".3mf", Prop3mf(prop, name, png));
    progress.ThrowIfCancelled();
    fs::rename(part, out);
    unfinished.dir.clear();

    Json summary{{"dest", WideToUtf8(out.wstring())}, {"root", WideToUtf8(options.dest.wstring())}, {"name", name}, {"size", {size.x(), size.y(), size.z()}},
                 {"faces", prop.faces.size() / 3}, {"vertices", prop.corners.size()}, {"texture", {sheet.cols, sheet.rows}}, {"heightCm", options.heightCm},
                 {"formats", options.formats}, {"files", files}, {"updated", NowMs()}};
    if (has("stl") || has("3mf")) summary["holes"] = CountHoles(prop);
    history::Save(textured / "export.json", summary.dump(1));
    Log::Info(std::format("[물체] 내보냄: {:.1f}×{:.1f}×{:.1f}cm, {}면 → {}", size.x() * 100, size.y() * 100, size.z() * 100, prop.faces.size() / 3, WideToUtf8(out.wstring())));
    return summary.dump();
}

}  // namespace scan360
