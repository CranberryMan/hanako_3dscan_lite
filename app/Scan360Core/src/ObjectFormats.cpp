// 물체 모드: 다른 프로그램에서 여는 파일 형식들 (설명은 ObjectParts.h)
//   내보낼 물체(Prop)는 미터, Y가 위, 앞이 +Z인 오른손 좌표다. 형식마다 기대하는 단위와 위쪽이 달라 여기서 맞춘다.
//     GLB       미터, Y 위. 텍스처의 세로는 위에서 아래로 센다
//     FBX       센티미터, Y 위. 단위를 읽지 않는 프로그램도 센티미터로 여긴다
//     STL, 3MF  밀리미터, Z 위 (3D 프린터). 물체의 왼쪽 앞 아래를 원점에 둔다

#include "ObjectParts.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <numeric>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace scan360::objects {

using Eigen::Vector3f;

namespace {

template <class T>
void Put(std::string& out, const T& value) { out.append(reinterpret_cast<const char*>(&value), sizeof(value)); }

std::string Deflate(std::string_view data, int level, int window) {  // window: 15 = zlib, -15 = 머리글 없이 (ZIP)
    z_stream z{};
    if (deflateInit2(&z, level, Z_DEFLATED, window, 8, Z_DEFAULT_STRATEGY) != Z_OK) throw std::runtime_error("압축을 시작할 수 없음");
    std::string out(deflateBound(&z, static_cast<uLong>(data.size())), '\0');
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));
    z.avail_in = static_cast<uInt>(data.size());
    z.next_out = reinterpret_cast<Bytef*>(out.data());
    z.avail_out = static_cast<uInt>(out.size());
    const int code = deflate(&z, Z_FINISH);
    out.resize(z.total_out);
    deflateEnd(&z);
    if (code != Z_STREAM_END) throw std::runtime_error("압축하지 못함");
    return out;
}

// ---------- FBX (7.4 이진 형식) ----------
// 요소는 이름, 값들, 아래 요소들이고, 끝나는 자리를 파일의 처음부터 세어 적는다. 값마다 앞에 종류를 한 글자로 적는다
class Node {
    std::string name_, values_;
    uint32_t count_ = 0;
    std::vector<Node> kids_;

    std::string& Kind(char kind) {
        ++count_;
        return values_ += kind;
    }
    void Bytes(char kind, std::string_view v) {
        scan360::objects::Put(Kind(kind), static_cast<uint32_t>(v.size()));
        values_ += v;
    }
    template <class T>
    void Array(char kind, const std::vector<T>& v) {
        const std::string packed = Deflate({reinterpret_cast<const char*>(v.data()), v.size() * sizeof(T)}, 1, 15);
        Kind(kind);
        for (const size_t n : {v.size(), size_t{1}, packed.size()}) scan360::objects::Put(values_, static_cast<uint32_t>(n));  // 1 = 압축함
        values_ += packed;
    }
    void Put(int32_t v) { scan360::objects::Put(Kind('I'), v); }
    void Put(int64_t v) { scan360::objects::Put(Kind('L'), v); }
    void Put(double v) { scan360::objects::Put(Kind('D'), v); }
    void Put(std::string_view v) { Bytes('S', v); }
    void Put(const std::vector<double>& v) { Array('d', v); }
    void Put(const std::vector<int32_t>& v) { Array('i', v); }

public:
    template <class... Values>
    explicit Node(std::string name, const Values&... values) : name_(std::move(name)) { (Put(values), ...); }
    static Node Raw(std::string name, std::string_view data) {
        Node node(std::move(name));
        node.Bytes('R', data);
        return node;
    }
    Node& Add(Node kid) & {
        kids_.push_back(std::move(kid));
        return *this;
    }
    Node&& Add(Node kid) && { return std::move(Add(std::move(kid))); }
    template <class... Values>
    Node& Add(std::string name, const Values&... values) & { return Add(Node(std::move(name), values...)); }
    template <class... Values>
    Node&& Add(std::string name, const Values&... values) && { return std::move(Add(Node(std::move(name), values...))); }

    void Write(std::string& out, bool last) const {
        const size_t at = out.size();
        for (const size_t n : {size_t{0}, size_t{count_}, values_.size()}) scan360::objects::Put(out, static_cast<uint32_t>(n));
        out += static_cast<char>(name_.size());
        out += name_ + values_;
        for (const Node& kid : kids_) kid.Write(out, &kid == &kids_.back());
        if (!kids_.empty() || (!count_ && !last)) out.append(13, '\0');
        const auto end = static_cast<uint32_t>(out.size());
        std::memcpy(out.data() + at, &end, sizeof(end));
    }
};

// ---------- ZIP (3MF의 겉) ----------
std::string Zip(const std::vector<std::pair<std::string, std::string_view>>& files) {
    std::string out, index;
    for (const auto& [name, data] : files) {
        const bool store = name.ends_with(".png");  // 이미 눌러 놓은 것이라 그대로 담는다
        const std::string packed = store ? std::string() : Deflate(data, 6, -15);
        const std::string_view body = store ? data : std::string_view(packed);
        std::string head;
        for (const int v : {20, 0, store ? 0 : 8, 0, 0x21}) Put(head, static_cast<uint16_t>(v));  // 필요한 판, 표시, 방법, 시각, 날짜(1980-01-01)
        Put(head, static_cast<uint32_t>(crc32_z(0, reinterpret_cast<const Bytef*>(data.data()), data.size())));
        for (const size_t n : {body.size(), data.size()}) Put(head, static_cast<uint32_t>(n));
        Put(head, static_cast<uint16_t>(name.size()));
        Put(head, uint16_t{0});
        const auto at = static_cast<uint32_t>(out.size());
        out.append("PK\3\4", 4).append(head).append(name).append(body);
        index.append("PK\1\2", 4);
        Put(index, uint16_t{20});
        index += head;
        index.append(10, '\0');  // 덧붙인 글, 디스크, 속성
        Put(index, at);
        index += name;
    }
    const size_t at = out.size(), count = files.size();
    out += index;
    out.append("PK\5\6\0\0\0\0", 8);
    for (int k = 0; k < 2; ++k) Put(out, static_cast<uint16_t>(count));
    for (const size_t n : {index.size(), at}) Put(out, static_cast<uint32_t>(n));
    Put(out, uint16_t{0});
    return out;
}

std::string Escaped(const std::string& text) {
    std::string out;
    for (const char c : text) c == '&' ? out += "&amp;" : c == '<' ? out += "&lt;" : c == '>' ? out += "&gt;" : c == '"' ? out += "&quot;" : out += c;
    return out;
}

// 3D 프린터의 좌표: 밀리미터, Z가 위, 앞이 -Y, 왼쪽 앞 아래가 원점
Vector3f Printed(const Prop& prop, const Vector3f& p) {
    const Vector3f& low = prop.box.min();
    return Vector3f(p.x() - low.x(), prop.box.max().z() - p.z(), p.y() - low.y()) * 1000;
}
std::array<uint32_t, 3> PointsOf(const Prop& prop, size_t f) {
    return {prop.corners[prop.faces[f]].point, prop.corners[prop.faces[f + 1]].point, prop.corners[prop.faces[f + 2]].point};
}
bool Flat(const std::array<uint32_t, 3>& p) { return p[0] == p[1] || p[1] == p[2] || p[2] == p[0]; }

}  // namespace

size_t CountHoles(const Prop& prop) {
    std::unordered_map<uint64_t, uint32_t> edges;  // 모서리마다 닿은 면의 수
    edges.reserve(prop.faces.size());
    const auto key = [](uint32_t a, uint32_t b) { return static_cast<uint64_t>(std::min(a, b)) << 32 | std::max(a, b); };
    for (size_t f = 0; f < prop.faces.size(); f += 3) {
        const auto p = PointsOf(prop, f);
        if (Flat(p)) continue;
        for (int k = 0; k < 3; ++k) ++edges[key(p[k], p[(k + 1) % 3])];
    }
    // 한 면만 닿은 모서리가 구멍의 둘레다. 이어진 것끼리 하나로 센다
    std::vector<uint32_t> root(prop.points.size());
    std::iota(root.begin(), root.end(), 0u);
    const auto find = [&](uint32_t v) {
        while (root[v] != v) v = root[v] = root[root[v]];
        return v;
    };
    size_t holes = 0;
    std::vector<uint8_t> seen(root.size(), 0);
    for (const auto& [edge, count] : edges) {
        if (count != 1) continue;
        const auto a = static_cast<uint32_t>(edge >> 32), b = static_cast<uint32_t>(edge);
        for (const uint32_t v : {a, b}) holes += !std::exchange(seen[v], uint8_t{1});
        if (const uint32_t x = find(a), y = find(b); x != y) root[x] = y, --holes;
    }
    return holes;
}

std::string PropGlb(const Prop& prop, const std::string& name, std::string_view png) {
    const size_t count = prop.corners.size();
    std::string bin;
    Json views = Json::array();
    const auto close = [&](size_t from, int target) {
        Json view{{"buffer", 0}, {"byteOffset", from}, {"byteLength", bin.size() - from}};
        if (target) view["target"] = target;
        views.push_back(view);
        bin.resize((bin.size() + 3) / 4 * 4);
        return bin.size();
    };
    size_t at = 0;
    for (const auto& c : prop.corners) for (const float v : c.at) Put(bin, v);
    at = close(at, 34962);
    for (const auto& c : prop.corners) for (const float v : c.normal) Put(bin, v);
    at = close(at, 34962);
    for (const auto& c : prop.corners) Put(bin, c.u), Put(bin, 1 - c.v);
    at = close(at, 34962);
    bin.append(reinterpret_cast<const char*>(prop.faces.data()), prop.faces.size() * sizeof(uint32_t));
    at = close(at, 34963);
    bin += png;
    close(at, 0);

    const auto one = [](Json value) { return Json::array({std::move(value)}); };  // 하나만 든 목록
    const auto list = [](const Vector3f& v) { return Json::array({v.x(), v.y(), v.z()}); };
    const auto accessor = [](int view, int type, size_t size, const char* shape) { return Json{{"bufferView", view}, {"componentType", type}, {"count", size}, {"type", shape}}; };
    constexpr int real = 5126, whole = 5125;
    Json place = accessor(0, real, count, "VEC3");
    place["min"] = list(prop.box.min()), place["max"] = list(prop.box.max());
    const Json primitive{{"attributes", {{"POSITION", 0}, {"NORMAL", 1}, {"TEXCOORD_0", 2}}}, {"indices", 3}, {"material", 0}};
    const Json surface{{"baseColorTexture", {{"index", 0}}}, {"metallicFactor", 0}, {"roughnessFactor", 1}};
    const Json tree{
        {"asset", {{"version", "2.0"}, {"generator", "hanako_photogra"}}},
        {"scene", 0},
        {"scenes", one({{"nodes", one(0)}})},
        {"nodes", one({{"name", name}, {"mesh", 0}})},
        {"meshes", one({{"name", name}, {"primitives", one(primitive)}})},
        {"materials", one({{"name", name}, {"pbrMetallicRoughness", surface}})},
        {"textures", one({{"sampler", 0}, {"source", 0}})},
        {"samplers", one({{"magFilter", 9729}, {"minFilter", 9987}, {"wrapS", 33071}, {"wrapT", 33071}})},
        {"images", one({{"name", name}, {"mimeType", "image/png"}, {"bufferView", 4}})},
        {"accessors", Json::array({place, accessor(1, real, count, "VEC3"), accessor(2, real, count, "VEC2"), accessor(3, whole, prop.faces.size(), "SCALAR")})},
        {"bufferViews", views},
        {"buffers", one({{"byteLength", bin.size()}})},
    };
    std::string text = tree.dump();
    text.resize((text.size() + 3) / 4 * 4, ' ');
    std::string out = "glTF";
    for (const size_t n : {size_t{2}, 12 + 8 + text.size() + 8 + bin.size(), text.size()}) Put(out, static_cast<uint32_t>(n));
    out += "JSON" + text;
    Put(out, static_cast<uint32_t>(bin.size()));
    out.append("BIN\0", 4);
    return out += bin;
}

std::string PropFbx(const Prop& prop, const std::string& name, std::string_view png) {
    std::vector<double> points, normals, places;
    std::vector<int32_t> faces, corners;
    std::vector<Vector3f> facing(prop.points.size(), Vector3f::UnitY());
    for (const auto& p : prop.points) for (const float v : p) points.push_back(v * 100.0);
    for (const auto& c : prop.corners) facing[c.point] = c.normal, places.insert(places.end(), {c.u, c.v});
    for (const auto& n : facing) for (const float v : n) normals.push_back(v);
    for (size_t k = 0; k < prop.faces.size(); ++k) {
        const auto p = static_cast<int32_t>(prop.corners[prop.faces[k]].point);
        faces.push_back(k % 3 == 2 ? ~p : p);  // 면의 끝은 뒤집어 적는다
        corners.push_back(static_cast<int32_t>(prop.faces[k]));
    }
    std::vector<int32_t> facingAt(faces);
    for (auto& p : facingAt) p = p < 0 ? ~p : p;

    const std::string picture = name + ".png", creator = "hanako_photogra";
    const auto named = [](const std::string& what, const char* kind) { return what + std::string("\0\1", 2) + kind; };
    const auto number = [](const char* key, int32_t v) { return Node("P", key, "int", "Integer", "", v); };
    const auto real = [](const char* key, double v) { return Node("P", key, "Number", "", "A", v); };
    const auto color = [](const char* key, double v) { return Node("P", key, "Color", "", "A", v, v, v); };
    enum : int64_t { Shape = 1'000'001, Model, Material, Texture, Video };

    std::vector<Node> root;
    root.push_back(Node("FBXHeaderExtension").Add("FBXHeaderVersion", 1003).Add("FBXVersion", 7400).Add("EncryptionType", 0).Add("Creator", creator));
    // 이 셋은 서로 맞물린 값이다. 시각을 바꾸면 FileId와 꼬리의 표식도 새로 계산해야 해서 늘 같은 값을 쓴다
    root.push_back(Node::Raw("FileId", "\x28\xb3\x2a\xeb\xb6\x24\xcc\xc2\xbf\xc8\xb0\x2a\xa9\x2b\xfc\xf1"));
    root.emplace_back("CreationTime", "1970-01-01 10:00:00:000");
    root.emplace_back("Creator", creator);
    root.push_back(Node("GlobalSettings").Add("Version", 1000).Add(Node("Properties70")
        .Add(number("UpAxis", 1)).Add(number("UpAxisSign", 1)).Add(number("FrontAxis", 2)).Add(number("FrontAxisSign", 1)).Add(number("CoordAxis", 0)).Add(number("CoordAxisSign", 1))
        .Add(number("OriginalUpAxis", 1)).Add(number("OriginalUpAxisSign", 1))
        .Add("P", "UnitScaleFactor", "double", "Number", "", 1.0).Add("P", "OriginalUnitScaleFactor", "double", "Number", "", 1.0)));
    root.push_back(Node("Documents").Add("Count", 1).Add(Node("Document", int64_t{1'000'000}, "Scene", "Scene").Add("RootNode", int64_t{0})));
    root.emplace_back("References");
    Node kinds("Definitions");
    kinds.Add("Version", 100).Add("Count", 6);
    for (const char* kind : {"GlobalSettings", "Geometry", "Model", "Material", "Texture", "Video"}) kinds.Add(Node("ObjectType", kind).Add("Count", 1));
    root.push_back(std::move(kinds));

    const auto layer = [](const char* kind, const char* title, const char* mapping) {
        return Node(kind, 0).Add("Version", 101).Add("Name", title).Add("MappingInformationType", mapping).Add("ReferenceInformationType", "IndexToDirect");
    };
    Node layers("Layer", 0);
    layers.Add("Version", 100);
    for (const char* kind : {"LayerElementNormal", "LayerElementUV", "LayerElementMaterial"}) layers.Add(Node("LayerElement").Add("Type", kind).Add("TypedIndex", 0));
    root.push_back(Node("Objects")
        .Add(Node("Geometry", int64_t{Shape}, named(name, "Geometry"), "Mesh").Add("GeometryVersion", 124).Add("Vertices", points).Add("PolygonVertexIndex", faces)
            .Add(layer("LayerElementNormal", "", "ByPolygonVertex").Add("Normals", normals).Add("NormalsIndex", facingAt))
            .Add(layer("LayerElementUV", "UVMap", "ByPolygonVertex").Add("UV", places).Add("UVIndex", corners))
            .Add(layer("LayerElementMaterial", "", "AllSame").Add("Materials", std::vector<int32_t>{0}))
            .Add(std::move(layers)))
        .Add(Node("Model", int64_t{Model}, named(name, "Model"), "Mesh").Add("Version", 232).Add(Node("Properties70")
            .Add("P", "DefaultAttributeIndex", "int", "Integer", "", 0).Add("P", "InheritType", "enum", "", "", 1)))
        .Add(Node("Material", int64_t{Material}, named(name, "Material"), "").Add("Version", 102).Add("ShadingModel", "Phong").Add("MultiLayer", 0).Add(Node("Properties70")
            .Add(color("DiffuseColor", 1)).Add(real("DiffuseFactor", 1)).Add(color("AmbientColor", 0)).Add(color("EmissiveColor", 0)).Add(color("SpecularColor", 0)).Add(real("SpecularFactor", 0))
            .Add(real("Shininess", 0)).Add(real("ShininessExponent", 0)).Add(real("ReflectionFactor", 0))))
        .Add(Node("Texture", int64_t{Texture}, named(name, "Texture"), "").Add("Type", "TextureVideoClip").Add("Version", 202).Add("TextureName", named(name, "Texture"))
            .Add("Media", named(name, "Video")).Add("FileName", picture).Add("RelativeFilename", picture)
            .Add(Node("Properties70").Add("P", "WrapModeU", "enum", "", "", 1).Add("P", "WrapModeV", "enum", "", "", 1).Add("P", "UseMaterial", "bool", "", "", 1)))
        .Add(Node("Video", int64_t{Video}, named(name, "Video"), "Clip").Add("Type", "Clip").Add(Node("Properties70").Add("P", "Path", "KString", "Url", "", picture))
            .Add("UseMipMap", 0).Add("Filename", picture).Add("RelativeFilename", picture).Add(Node::Raw("Content", png))));
    root.push_back(Node("Connections")
        .Add("C", "OO", int64_t{Model}, int64_t{0}).Add("C", "OO", int64_t{Shape}, int64_t{Model}).Add("C", "OO", int64_t{Material}, int64_t{Model})
        .Add("C", "OP", int64_t{Texture}, int64_t{Material}, "DiffuseColor").Add("C", "OO", int64_t{Video}, int64_t{Texture}));

    std::string out("Kaydara FBX Binary  \0\x1a\0", 23);
    Put(out, uint32_t{7400});
    for (const Node& node : root) node.Write(out, false);
    out.append(13, '\0');
    out += "\xfa\xbc\xab\x09\xd0\xc8\xd4\x66\xb1\x76\xfb\x83\x1c\xf7\x26\x7e";
    out.append(4, '\0');
    out.append(16 - out.size() % 16, '\0');
    Put(out, uint32_t{7400});
    out.append(120, '\0');
    return out += "\xf8\x5a\x8c\x6a\xde\xf5\xd9\x7e\xec\xe9\x0c\xe3\x75\x8f\x29\x0b";
}

std::string PropStl(const Prop& prop) {
    std::string out(80, '\0');
    std::memcpy(out.data(), "hanako_photogra", 15);
    Put(out, uint32_t{0});
    uint32_t count = 0;
    for (size_t f = 0; f < prop.faces.size(); f += 3) {
        const auto p = PointsOf(prop, f);
        if (Flat(p)) continue;
        const Vector3f a = Printed(prop, prop.points[p[0]]), b = Printed(prop, prop.points[p[1]]), c = Printed(prop, prop.points[p[2]]);
        const Vector3f n = (b - a).cross(c - a).stableNormalized();
        for (const auto& v : {n, a, b, c}) for (const float x : v) Put(out, x);
        Put(out, uint16_t{0});
        ++count;
    }
    std::memcpy(out.data() + 80, &count, sizeof(count));
    return out;
}

std::string Prop3mf(const Prop& prop, const std::string& name, std::string_view png) {
    std::string model = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<model unit=\"millimeter\" xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\" xmlns:m=\"http://schemas.microsoft.com/3dmanufacturing/material/2015/02\">\n"
        "<metadata name=\"Title\">" + Escaped(name) + "</metadata>\n<metadata name=\"Application\">hanako_photogra</metadata>\n<resources>\n"
        "<m:texture2d id=\"1\" path=\"/3D/Textures/texture.png\" contenttype=\"image/png\" tilestyleu=\"clamp\" tilestylev=\"clamp\"/>\n<m:texture2dgroup id=\"2\" texid=\"1\">\n";
    const auto add = [&]<class... Values>(std::format_string<Values...> form, Values&&... values) { std::format_to(std::back_inserter(model), form, std::forward<Values>(values)...); };
    for (const auto& c : prop.corners) add("<m:tex2coord u=\"{:.6f}\" v=\"{:.6f}\"/>\n", c.u, c.v);
    model += "</m:texture2dgroup>\n<object id=\"3\" name=\"" + Escaped(name) + "\" type=\"model\" pid=\"2\" pindex=\"0\">\n<mesh>\n<vertices>\n";
    for (const auto& p : prop.points) {
        const Vector3f v = Printed(prop, p);
        add("<vertex x=\"{:.5f}\" y=\"{:.5f}\" z=\"{:.5f}\"/>\n", v.x(), v.y(), v.z());
    }
    model += "</vertices>\n<triangles>\n";
    for (size_t f = 0; f < prop.faces.size(); f += 3) {
        const auto p = PointsOf(prop, f);
        if (!Flat(p)) add("<triangle v1=\"{}\" v2=\"{}\" v3=\"{}\" pid=\"2\" p1=\"{}\" p2=\"{}\" p3=\"{}\"/>\n", p[0], p[1], p[2], prop.faces[f], prop.faces[f + 1], prop.faces[f + 2]);
    }
    model += "</triangles>\n</mesh>\n</object>\n</resources>\n<build>\n<item objectid=\"3\"/>\n</build>\n</model>\n";

    const std::string links = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n<Relationship Id=\"rel0\" Target=\"";
    const std::string kinds = "\" Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/", end = "\"/>\n</Relationships>\n";
    const std::string types = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">\n"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>\n"
        "<Default Extension=\"model\" ContentType=\"application/vnd.ms-package.3dmanufacturing-3dmodel+xml\"/>\n<Default Extension=\"png\" ContentType=\"image/png\"/>\n</Types>\n";
    const std::string start = links + "/3D/3dmodel.model" + kinds + "3dmodel" + end, uses = links + "/3D/Textures/texture.png" + kinds + "3dtexture" + end;
    return Zip({{"[Content_Types].xml", types}, {"_rels/.rels", start}, {"3D/3dmodel.model", model}, {"3D/_rels/3dmodel.model.rels", uses}, {"3D/Textures/texture.png", png}});
}

}  // namespace scan360::objects
