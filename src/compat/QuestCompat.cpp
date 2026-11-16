#include "compat/QuestCompat.hpp"

#include "VivifySerializedFile.hpp"
#include "VivifyTextureDecode.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <stdexcept>
#include <string_view>

namespace CustomModels::Compat {
namespace {

// ---------------------------------------------------------------------------
// Errors are thrown internally and turned into a Result at the API boundary.
// ---------------------------------------------------------------------------

struct Failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

[[noreturn]] void Fail(std::string const& message) {
    throw Failure(message);
}

// ---------------------------------------------------------------------------
// Byte reading/writing
// ---------------------------------------------------------------------------

class Reader {
   public:
    Reader(uint8_t const* data, size_t size, bool bigEndian = false) : _data(data), _size(size), _big(bigEndian) {}

    size_t pos() const { return _pos; }
    size_t size() const { return _size; }
    void seek(size_t pos) {
        if (pos > _size)
            Fail("seek past the end of the data");
        _pos = pos;
    }
    void skip(size_t count) { seek(_pos + count); }
    void align(size_t to, size_t base = 0) {
        size_t const rel = _pos - base;
        size_t const pad = (to - rel % to) % to;
        skip(pad);
    }
    void setBigEndian(bool big) { _big = big; }

    uint8_t const* take(size_t count) {
        if (count > _size - _pos)
            Fail("unexpected end of data");
        auto p = _data + _pos;
        _pos += count;
        return p;
    }
    uint64_t uint(size_t bytes) {
        auto p = take(bytes);
        uint64_t value = 0;
        for (size_t i = 0; i < bytes; i++) {
            size_t const shift = _big ? (bytes - 1 - i) * 8 : i * 8;
            value |= static_cast<uint64_t>(p[i]) << shift;
        }
        return value;
    }
    uint8_t u8() { return static_cast<uint8_t>(uint(1)); }
    uint16_t u16() { return static_cast<uint16_t>(uint(2)); }
    uint32_t u32() { return static_cast<uint32_t>(uint(4)); }
    uint64_t u64() { return uint(8); }
    int32_t i32() { return static_cast<int32_t>(u32()); }
    int64_t i64() { return static_cast<int64_t>(u64()); }
    std::string cstring(size_t limit = 4096) {
        std::string out;
        while (true) {
            if (out.size() > limit)
                Fail("unterminated string");
            char c = static_cast<char>(u8());
            if (c == 0)
                break;
            out.push_back(c);
        }
        return out;
    }

   private:
    uint8_t const* _data;
    size_t _size;
    size_t _pos = 0;
    bool _big;
};

void PutBE(std::vector<uint8_t>& out, uint64_t value, size_t bytes) {
    for (size_t i = 0; i < bytes; i++)
        out.push_back(static_cast<uint8_t>(value >> ((bytes - 1 - i) * 8)));
}

void PutLE(std::vector<uint8_t>& out, uint64_t value, size_t bytes) {
    for (size_t i = 0; i < bytes; i++)
        out.push_back(static_cast<uint8_t>(value >> (i * 8)));
}

void PutCString(std::vector<uint8_t>& out, std::string const& value) {
    out.insert(out.end(), value.begin(), value.end());
    out.push_back(0);
}

std::string Lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

// ---------------------------------------------------------------------------
// UnityFS archive
// ---------------------------------------------------------------------------

constexpr uint32_t kCompressionMask = 0x3F;
constexpr uint32_t kBlocksInfoAtEnd = 0x80;
constexpr uint32_t kBlockInfoPaddingAtStart = 0x200;
constexpr uint32_t kBlocksAndDirectoryCombined = 0x40;
constexpr uint32_t kOutputBlockSize = 128 * 1024;

struct ArchiveNode {
    uint64_t offset = 0;
    uint64_t size = 0;
    uint32_t flags = 0;
    std::string path;
};

struct Archive {
    uint32_t version = 0;
    std::string unityVersion;
    std::string unityRevision;
    std::vector<ArchiveNode> nodes;
    std::vector<uint8_t> data;  // all nodes, uncompressed and concatenated
};

void Decompress(uint32_t compression, uint8_t const* src, size_t srcSize, uint8_t* dst, size_t dstSize) {
    switch (compression) {
        case 0:
            if (srcSize != dstSize)
                Fail("stored block has the wrong size");
            std::memcpy(dst, src, dstSize);
            return;
        case 2:
        case 3:
            if (SerializedFileParse::Lz4DecodeBlock(src, srcSize, dst, dstSize) != dstSize)
                Fail("LZ4 block failed to decompress");
            return;
        default:
            // The converter always writes stored blocks, so anything else
            // means this is not one of its outputs.
            Fail("archive uses compression " + std::to_string(compression) + ", which is not handled");
    }
}

Archive ReadArchive(std::vector<uint8_t> const& file) {
    Reader reader(file.data(), file.size(), true);
    if (reader.cstring(16) != "UnityFS")
        Fail("not a UnityFS archive");
    Archive archive;
    archive.version = reader.u32();
    archive.unityVersion = reader.cstring(64);
    archive.unityRevision = reader.cstring(64);
    reader.u64();  // total size
    uint32_t const compressedInfo = reader.u32();
    uint32_t const uncompressedInfo = reader.u32();
    uint32_t const flags = reader.u32();
    if (archive.version >= 7)
        reader.align(16);
    size_t const afterHeader = reader.pos();

    size_t infoOffset = afterHeader;
    size_t blocksStart = afterHeader + compressedInfo;
    if (flags & kBlocksInfoAtEnd) {
        if (file.size() < compressedInfo)
            Fail("blocks info out of range");
        infoOffset = file.size() - compressedInfo;
        blocksStart = afterHeader;
    }
    if (flags & kBlockInfoPaddingAtStart)
        blocksStart += (16 - blocksStart % 16) % 16;
    if (infoOffset + compressedInfo > file.size() || uncompressedInfo == 0 || uncompressedInfo > (64u << 20))
        Fail("blocks info out of range");

    std::vector<uint8_t> info(uncompressedInfo);
    Decompress(flags & kCompressionMask, file.data() + infoOffset, compressedInfo, info.data(), info.size());

    Reader table(info.data(), info.size(), true);
    table.skip(16);
    uint32_t const blockCount = table.u32();
    struct Block {
        uint32_t uncompressed, compressed;
        uint16_t flags;
    };
    std::vector<Block> blocks(blockCount);
    uint64_t total = 0;
    for (auto& block : blocks) {
        block.uncompressed = table.u32();
        block.compressed = table.u32();
        block.flags = table.u16();
        total += block.uncompressed;
    }
    if (total > (uint64_t(2) << 30))
        Fail("archive too large");
    uint32_t const nodeCount = table.u32();
    archive.nodes.resize(nodeCount);
    for (auto& node : archive.nodes) {
        node.offset = table.u64();
        node.size = table.u64();
        node.flags = table.u32();
        node.path = table.cstring();
    }

    archive.data.resize(static_cast<size_t>(total));
    size_t src = blocksStart, dst = 0;
    for (auto const& block : blocks) {
        if (src + block.compressed > file.size())
            Fail("storage block out of range");
        Decompress(block.flags & kCompressionMask, file.data() + src, block.compressed, archive.data.data() + dst, block.uncompressed);
        src += block.compressed;
        dst += block.uncompressed;
    }
    for (auto const& node : archive.nodes) {
        if (node.offset > archive.data.size() || archive.data.size() - node.offset < node.size)
            Fail("directory node out of range");
    }
    return archive;
}

// Same layout the Vivify converter writes: stored blocks, table up front,
// no padding flag.
std::vector<uint8_t> WriteArchiveHeader(Archive const& archive) {
    std::vector<uint8_t> info(16, 0);
    uint64_t remaining = archive.data.size();
    uint32_t const blockCount = static_cast<uint32_t>((remaining + kOutputBlockSize - 1) / kOutputBlockSize);
    PutBE(info, blockCount, 4);
    while (remaining > 0) {
        uint32_t const chunk = static_cast<uint32_t>(std::min<uint64_t>(remaining, kOutputBlockSize));
        PutBE(info, chunk, 4);
        PutBE(info, chunk, 4);
        PutBE(info, 0, 2);
        remaining -= chunk;
    }
    PutBE(info, archive.nodes.size(), 4);
    for (auto const& node : archive.nodes) {
        PutBE(info, node.offset, 8);
        PutBE(info, node.size, 8);
        PutBE(info, node.flags, 4);
        PutCString(info, node.path);
    }

    std::vector<uint8_t> out;
    PutCString(out, "UnityFS");
    // Unity 6 writes format 8; the game's Unity 2021 reads up to 7, and this
    // layout is the same in both
    uint32_t const version = std::min<uint32_t>(archive.version, 7);
    PutBE(out, version, 4);
    PutCString(out, archive.unityVersion);
    PutCString(out, archive.unityRevision);
    size_t const sizeField = out.size();
    PutBE(out, 0, 8);
    PutBE(out, info.size(), 4);
    PutBE(out, info.size(), 4);
    PutBE(out, kBlocksAndDirectoryCombined, 4);
    if (version >= 7) {
        while (out.size() % 16 != 0)
            out.push_back(0);
    }
    out.insert(out.end(), info.begin(), info.end());
    uint64_t const total = out.size() + archive.data.size();
    for (int i = 0; i < 8; i++)
        out[sizeField + i] = static_cast<uint8_t>(total >> (56 - 8 * i));
    return out;
}

// ---------------------------------------------------------------------------
// SerializedFile metadata: types (with type trees) and the object table
// ---------------------------------------------------------------------------

struct TypeNode {
    std::string type;
    std::string name;
    int level = 0;
    uint8_t flags = 0;
    int32_t byteSize = 0;
    uint32_t metaFlag = 0;
    std::vector<size_t> children;
};

struct SerializedType {
    int32_t classID = 0;
    std::vector<TypeNode> nodes;
};

struct ObjectEntry {
    int64_t pathID = 0;
    uint64_t start = 0;  // absolute within the SerializedFile
    uint32_t size = 0;
    int32_t classID = 0;
    SerializedType const* type = nullptr;
};

struct SerializedFile {
    uint32_t version = 0;
    bool bigEndian = false;
    std::vector<SerializedType> types;
    std::vector<ObjectEntry> objects;
};

// Unity's shared string table for type trees (strings with the high bit set
// are offsets into this). Only the part these classes can use is needed, but
// the table is small, so it is complete.
std::string_view CommonStrings() {
    static constexpr char table[] =
        "AABB\0AnimationClip\0AnimationCurve\0AnimationState\0Array\0Base\0BitField\0bitset\0bool\0char\0ColorRGBA\0"
        "Component\0data\0deque\0double\0dynamic_array\0FastPropertyName\0first\0float\0Font\0GameObject\0"
        "Generic Mono\0GradientNEW\0GUID\0GUIStyle\0int\0list\0long long\0map\0Matrix4x4f\0MdFour\0MonoBehaviour\0"
        "MonoScript\0m_ByteSize\0m_Curve\0m_EditorClassIdentifier\0m_EditorHideFlags\0m_Enabled\0"
        "m_ExtensionPtr\0m_GameObject\0m_Index\0m_IsArray\0m_IsStatic\0m_MetaFlag\0m_Name\0m_ObjectHideFlags\0"
        "m_PrefabInternal\0m_PrefabParentObject\0m_Script\0m_StaticEditorFlags\0m_Type\0m_Version\0Object\0"
        "pair\0PPtr<Component>\0PPtr<GameObject>\0PPtr<Material>\0PPtr<MonoBehaviour>\0PPtr<MonoScript>\0"
        "PPtr<Object>\0PPtr<Prefab>\0PPtr<Sprite>\0PPtr<TextAsset>\0PPtr<Texture>\0PPtr<Texture2D>\0"
        "PPtr<Transform>\0Prefab\0Quaternionf\0Rectf\0RectInt\0RectOffset\0second\0set\0short\0size\0SInt16\0"
        "SInt32\0SInt64\0SInt8\0staticvector\0string\0TextAsset\0TextMesh\0Texture\0Texture2D\0Transform\0"
        "TypelessData\0UInt16\0UInt32\0UInt64\0UInt8\0unsigned int\0unsigned long long\0unsigned short\0vector\0"
        "Vector2f\0Vector3f\0Vector4f\0m_ScriptingClassIdentifier\0Gradient\0Type*\0int2_storage\0"
        "int3_storage\0BoundsInt\0m_CorrespondingSourceObject\0m_PrefabInstance\0m_PrefabAsset\0"
        "FileSize\0Hash128\0RenderingLayerMask\0";
    return std::string_view(table, sizeof(table) - 1);
}

std::string StringAt(std::vector<uint8_t> const& buffer, uint32_t offset) {
    if (offset & 0x80000000u) {
        auto table = CommonStrings();
        size_t const at = offset & 0x7FFFFFFFu;
        if (at >= table.size())
            return "?";
        return std::string(table.substr(at, table.find('\0', at) - at));
    }
    if (offset >= buffer.size())
        return "?";
    auto begin = reinterpret_cast<char const*>(buffer.data()) + offset;
    return std::string(begin, strnlen(begin, buffer.size() - offset));
}

SerializedFile ReadSerializedFile(uint8_t const* data, size_t size) {
    SerializedFile file;
    Reader header(data, size, true);
    header.u32();  // metadata size
    uint64_t fileSize = header.u32();
    file.version = header.u32();
    uint64_t dataOffset = header.u32();
    if (file.version < 14 || file.version > 23)
        Fail("SerializedFile version " + std::to_string(file.version) + " is not handled");
    file.bigEndian = header.u8() != 0;
    header.skip(3);
    if (file.version >= 22) {
        header.u32();
        fileSize = header.u64();
        dataOffset = header.u64();
        header.u64();
    }
    if (fileSize > size || dataOffset > size)
        Fail("SerializedFile header out of range");

    Reader r(data, size, file.bigEndian);
    r.seek(header.pos());
    r.cstring(64);  // unity version
    r.i32();        // target platform
    bool const typeTree = r.u8() != 0;
    if (!typeTree)
        Fail("bundle was built without type trees");

    int32_t const typeCount = r.i32();
    if (typeCount < 0 || typeCount > 100000)
        Fail("implausible type count");
    file.types.resize(typeCount);
    for (auto& type : file.types) {
        type.classID = r.i32();
        if (file.version >= 16)
            r.u8();  // stripped
        if (file.version >= 17)
            r.u16();  // script type index
        if ((file.version < 16 && type.classID < 0) || (file.version >= 16 && type.classID == 114))
            r.skip(16);  // script id
        r.skip(16);      // old type hash

        int32_t const nodeCount = r.i32();
        int32_t const stringSize = r.i32();
        if (nodeCount < 0 || nodeCount > 1000000 || stringSize < 0)
            Fail("implausible type tree");
        size_t const nodeBytes = file.version >= 19 ? 32 : 24;
        struct RawNode {
            uint8_t level, flags;
            uint32_t typeOffset, nameOffset, metaFlag;
            int32_t byteSize;
        };
        std::vector<RawNode> raw(nodeCount);
        for (auto& node : raw) {
            size_t const start = r.pos();
            r.u16();  // version
            node.level = r.u8();
            node.flags = r.u8();
            node.typeOffset = r.u32();
            node.nameOffset = r.u32();
            node.byteSize = r.i32();
            r.i32();  // index
            node.metaFlag = r.u32();
            r.seek(start + nodeBytes);
        }
        auto stringData = r.take(stringSize);
        std::vector<uint8_t> strings(stringData, stringData + stringSize);

        type.nodes.resize(nodeCount);
        std::vector<size_t> stack;
        for (int32_t i = 0; i < nodeCount; i++) {
            auto& node = type.nodes[i];
            node.type = StringAt(strings, raw[i].typeOffset);
            node.name = StringAt(strings, raw[i].nameOffset);
            node.level = raw[i].level;
            node.flags = raw[i].flags;
            node.byteSize = raw[i].byteSize;
            node.metaFlag = raw[i].metaFlag;
            while (!stack.empty() && type.nodes[stack.back()].level >= node.level)
                stack.pop_back();
            if (!stack.empty())
                type.nodes[stack.back()].children.push_back(i);
            stack.push_back(i);
        }
        if (file.version >= 21) {
            int32_t const deps = r.i32();
            if (deps < 0)
                Fail("implausible type dependency count");
            r.skip(static_cast<size_t>(deps) * 4);
        }
    }

    int32_t const objectCount = r.i32();
    if (objectCount < 0 || objectCount > 10000000)
        Fail("implausible object count");
    file.objects.resize(objectCount);
    for (auto& object : file.objects) {
        r.align(4);
        object.pathID = r.i64();
        uint64_t const start = file.version >= 22 ? r.u64() : r.u32();
        object.size = r.u32();
        int32_t const typeIndex = r.i32();
        if (file.version < 16) {
            // older layouts match types by classID
            object.classID = r.u16();
            for (auto const& type : file.types) {
                if (type.classID == typeIndex) {
                    object.type = &type;
                    break;
                }
            }
        } else {
            if (typeIndex < 0 || typeIndex >= typeCount)
                Fail("object has an invalid type index");
            object.type = &file.types[typeIndex];
            object.classID = object.type->classID;
        }
        if (file.version < 17)
            r.u16();  // script type index
        if (file.version == 15 || file.version == 16)
            r.u8();  // stripped
        object.start = dataOffset + start;
        if (object.start > size || size - object.start < object.size)
            Fail("object body out of range");
    }
    return file;
}

// ---------------------------------------------------------------------------
// Type-tree values: read an object body into a tree, edit it, write it back.
// ---------------------------------------------------------------------------

constexpr uint32_t kAlignBytes = 0x4000;

struct Value {
    TypeNode const* node = nullptr;
    std::vector<uint8_t> bytes;    // primitive value, or the payload of a byte array/string
    std::vector<Value> elements;   // array elements (non-byte arrays)
    std::vector<Value> fields;     // struct members
    bool array = false;
    bool byteArray = false;        // string, TypelessData, vector<UInt8>/<char>

    Value* field(std::string_view name) {
        for (auto& f : fields) {
            if (f.node->name == name)
                return &f;
        }
        return nullptr;
    }
    std::string str() const { return std::string(bytes.begin(), bytes.end()); }
    void setStr(std::string const& value) { bytes.assign(value.begin(), value.end()); }
    int64_t integer(bool big) const {
        uint64_t v = 0;
        for (size_t i = 0; i < bytes.size(); i++)
            v |= static_cast<uint64_t>(bytes[i]) << ((big ? bytes.size() - 1 - i : i) * 8);
        if (bytes.size() < 8 && (node->type[0] == 'S' || node->type == "int" || node->type == "short") &&
            (v >> (bytes.size() * 8 - 1)) & 1)
            v |= ~uint64_t(0) << (bytes.size() * 8);
        return static_cast<int64_t>(v);
    }
    void setInteger(int64_t value, bool big) {
        for (size_t i = 0; i < bytes.size(); i++)
            bytes[big ? bytes.size() - 1 - i : i] = static_cast<uint8_t>(static_cast<uint64_t>(value) >> (i * 8));
    }
};

class TreeIO {
   public:
    TreeIO(SerializedType const& type, bool big) : _type(type), _big(big) {}

    Value Read(uint8_t const* data, size_t size) {
        Reader reader(data, size, _big);
        Value value = ReadNode(reader, 0);
        if (reader.pos() != size)
            Fail("object body did not match its type tree (" + _type.nodes[0].type + ")");
        return value;
    }

    std::vector<uint8_t> Write(Value const& value) {
        std::vector<uint8_t> out;
        WriteNode(out, value);
        return out;
    }

   private:
    SerializedType const& _type;
    bool _big;

    bool IsArrayNode(TypeNode const& node) const { return (node.flags & 1) != 0 || node.type == "Array"; }

    // a container whose first child is an Array (vector, string, map, ...)
    bool IsContainer(TypeNode const& node) const {
        return !node.children.empty() && IsArrayNode(_type.nodes[node.children[0]]);
    }

    Value ReadNode(Reader& r, size_t index) {
        auto const& node = _type.nodes[index];
        Value value;
        value.node = &node;
        bool align = (node.metaFlag & kAlignBytes) != 0;

        if (node.type == "TypelessData") {
            value.byteArray = true;
            uint32_t const count = r.u32();
            auto p = r.take(count);
            value.bytes.assign(p, p + count);
        } else if (IsContainer(node)) {
            auto const& arrayNode = _type.nodes[node.children[0]];
            if (arrayNode.metaFlag & kAlignBytes)
                align = true;
            ReadArray(r, arrayNode, value);
        } else if (node.children.empty()) {
            if (node.byteSize <= 0 || node.byteSize > 8)
                Fail("unsupported primitive " + node.type);
            auto p = r.take(node.byteSize);
            value.bytes.assign(p, p + node.byteSize);
        } else {
            for (size_t child : node.children)
                value.fields.push_back(ReadNode(r, child));
        }
        if (align)
            r.align(4);
        return value;
    }

    void ReadArray(Reader& r, TypeNode const& arrayNode, Value& value) {
        value.array = true;
        if (arrayNode.children.size() < 2)
            Fail("malformed array node");
        int32_t const count = r.i32();
        if (count < 0 || static_cast<size_t>(count) > r.size())
            Fail("implausible array size");
        auto const& element = _type.nodes[arrayNode.children[1]];
        if (element.children.empty() && element.byteSize == 1) {
            value.byteArray = true;
            auto p = r.take(count);
            value.bytes.assign(p, p + count);
            return;
        }
        value.elements.reserve(count);
        for (int32_t i = 0; i < count; i++)
            value.elements.push_back(ReadNode(r, arrayNode.children[1]));
    }

    static void Align(std::vector<uint8_t>& out) {
        while (out.size() % 4 != 0)
            out.push_back(0);
    }

    void WriteNode(std::vector<uint8_t>& out, Value const& value) {
        auto const& node = *value.node;
        bool align = (node.metaFlag & kAlignBytes) != 0;
        if (node.type == "TypelessData") {
            (_big ? PutBE : PutLE)(out, value.bytes.size(), 4);
            out.insert(out.end(), value.bytes.begin(), value.bytes.end());
        } else if (IsContainer(node)) {
            auto const& arrayNode = _type.nodes[node.children[0]];
            if (arrayNode.metaFlag & kAlignBytes)
                align = true;
            if (value.byteArray) {
                (_big ? PutBE : PutLE)(out, value.bytes.size(), 4);
                out.insert(out.end(), value.bytes.begin(), value.bytes.end());
            } else {
                (_big ? PutBE : PutLE)(out, value.elements.size(), 4);
                for (auto const& element : value.elements)
                    WriteNode(out, element);
            }
        } else if (node.children.empty()) {
            out.insert(out.end(), value.bytes.begin(), value.bytes.end());
        } else {
            for (auto const& field : value.fields)
                WriteNode(out, field);
        }
        if (align)
            Align(out);
    }
};

// ---------------------------------------------------------------------------
// Texture decoding
// ---------------------------------------------------------------------------

constexpr int32_t kTextureFormatRGBA32 = 4;

std::vector<uint8_t> Downscale(std::vector<uint8_t> const& src, int sw, int sh, int dw, int dh) {
    std::vector<uint8_t> dst(static_cast<size_t>(dw) * dh * 4);
    for (int dy = 0; dy < dh; dy++) {
        int const sy0 = dy * sh / dh;
        int const sy1 = std::max(sy0 + 1, (dy + 1) * sh / dh);
        for (int dx = 0; dx < dw; dx++) {
            int const sx0 = dx * sw / dw;
            int const sx1 = std::max(sx0 + 1, (dx + 1) * sw / dw);
            uint32_t sum[4] = {0, 0, 0, 0}, n = 0;
            for (int sy = sy0; sy < sy1; sy++) {
                for (int sx = sx0; sx < sx1; sx++) {
                    size_t const i = (static_cast<size_t>(sy) * sw + sx) * 4;
                    for (int c = 0; c < 4; c++)
                        sum[c] += src[i + c];
                    n++;
                }
            }
            size_t const o = (static_cast<size_t>(dy) * dw + dx) * 4;
            for (int c = 0; c < 4; c++)
                dst[o + c] = static_cast<uint8_t>(sum[c] / n);
        }
    }
    return dst;
}

struct DecodedTexture {
    int width = 0;
    int height = 0;
    int mips = 1;
    std::vector<uint8_t> data;  // RGBA32, full mip chain
};

bool DecodeTexture(int32_t unityFormat, std::vector<uint8_t> const& raw, int width, int height, int mipCount, int maxSize,
                   DecodedTexture& out) {
    auto format = Vivify::TextureDecode::FromUnityTextureFormat(unityFormat);
    if (format == Vivify::TextureDecode::Format::Unsupported)
        return false;
    std::vector<uint8_t> decoded;
    // decode the top level only; the chain is rebuilt after any downscale
    if (!Vivify::TextureDecode::DecodeToRgba32(format, raw.data(), raw.size(), width, height, 1, decoded))
        return false;
    decoded.resize(static_cast<size_t>(width) * height * 4);

    int w = width, h = height;
    if (std::max(w, h) > maxSize) {
        double const scale = static_cast<double>(maxSize) / std::max(w, h);
        int const nw = std::max(1, static_cast<int>(w * scale));
        int const nh = std::max(1, static_cast<int>(h * scale));
        decoded = Downscale(decoded, w, h, nw, nh);
        w = nw;
        h = nh;
    }

    out.width = w;
    out.height = h;
    out.data = decoded;
    out.mips = 1;
    if (mipCount > 1) {
        std::vector<uint8_t> level = std::move(decoded);
        int lw = w, lh = h;
        while (lw > 1 || lh > 1) {
            int const nw = std::max(1, lw / 2), nh = std::max(1, lh / 2);
            level = Downscale(level, lw, lh, nw, nh);
            out.data.insert(out.data.end(), level.begin(), level.end());
            lw = nw;
            lh = nh;
            out.mips++;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// The pass
// ---------------------------------------------------------------------------

struct Context {
    Archive& archive;
    Options const& options;
    Result& result;
};

ArchiveNode const* FindNode(Archive const& archive, std::string const& streamPath) {
    // "archive:/CAB-xxx/CAB-xxx.resS" -> node "CAB-xxx.resS"
    auto name = streamPath;
    if (auto slash = name.find_last_of('/'); slash != std::string::npos)
        name = name.substr(slash + 1);
    for (auto const& node : archive.nodes) {
        if (node.path == name || node.path == streamPath)
            return &node;
    }
    return nullptr;
}

std::string Stem(std::string const& path) {
    auto name = path;
    if (auto slash = name.find_last_of('/'); slash != std::string::npos)
        name = name.substr(slash + 1);
    if (auto dot = name.find_last_of('.'); dot != std::string::npos)
        name.resize(dot);
    return name;
}

bool EditTexture(Context& ctx, SerializedFile const& file, Value& texture) {
    bool const big = file.bigEndian;
    auto format = texture.field("m_TextureFormat");
    auto width = texture.field("m_Width");
    auto height = texture.field("m_Height");
    auto image = texture.field("image data");
    auto complete = texture.field("m_CompleteImageSize");
    if (!format || !width || !height || !image || !complete)
        return false;
    int32_t const unityFormat = static_cast<int32_t>(format->integer(big));
    if (!SerializedFileParse::TextureFormatNeedsDecodingOnQuest(unityFormat))
        return false;
    if (Vivify::TextureDecode::FromUnityTextureFormat(unityFormat) == Vivify::TextureDecode::Format::Unsupported) {
        ctx.result.texturesSkipped++;
        return false;
    }

    auto mipField = texture.field("m_MipCount");
    int const mipCount = mipField ? static_cast<int>(mipField->integer(big)) : 1;
    int const w = static_cast<int>(width->integer(big));
    int const h = static_cast<int>(height->integer(big));
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
        ctx.result.texturesSkipped++;
        return false;
    }

    std::vector<uint8_t> raw = image->bytes;
    auto stream = texture.field("m_StreamData");
    Value* streamOffset = nullptr;
    Value* streamSize = nullptr;
    Value* streamPath = nullptr;
    if (stream) {
        streamOffset = stream->field("offset");
        streamSize = stream->field("size");
        streamPath = stream->field("path");
    }
    if (raw.empty() && streamSize && streamOffset && streamPath && streamSize->integer(big) > 0) {
        auto node = FindNode(ctx.archive, streamPath->str());
        uint64_t const offset = static_cast<uint64_t>(streamOffset->integer(big));
        uint64_t const size = static_cast<uint64_t>(streamSize->integer(big));
        if (!node || offset > node->size || node->size - offset < size) {
            ctx.result.texturesSkipped++;
            return false;
        }
        auto begin = ctx.archive.data.begin() + node->offset + offset;
        raw.assign(begin, begin + size);
    }
    if (raw.empty()) {
        ctx.result.texturesSkipped++;
        return false;
    }

    DecodedTexture decoded;
    if (!DecodeTexture(unityFormat, raw, w, h, mipCount, ctx.options.maxTextureSize, decoded)) {
        ctx.result.texturesSkipped++;
        return false;
    }

    width->setInteger(decoded.width, big);
    height->setInteger(decoded.height, big);
    format->setInteger(kTextureFormatRGBA32, big);
    complete->setInteger(static_cast<int64_t>(decoded.data.size()), big);
    if (mipField)
        mipField->setInteger(decoded.mips, big);
    if (auto stripped = texture.field("m_MipsStripped"))
        stripped->setInteger(0, big);
    // the CPU copy is no longer needed once the data is in a GPU format
    if (auto readable = texture.field("m_IsReadable"))
        readable->setInteger(0, big);
    image->bytes = std::move(decoded.data);
    if (streamOffset)
        streamOffset->setInteger(0, big);
    if (streamSize)
        streamSize->setInteger(0, big);
    if (streamPath)
        streamPath->setStr("");
    ctx.result.texturesDecoded++;
    return true;
}

void ProcessSerializedFile(Context& ctx, ArchiveNode& node, std::vector<std::pair<size_t, std::vector<uint8_t>>>& replacements) {
    uint8_t const* data = ctx.archive.data.data() + node.offset;
    size_t const size = static_cast<size_t>(node.size);
    SerializedFile file = ReadSerializedFile(data, size);

    std::vector<SerializedFileParse::ObjectEdit> edits;
    std::set<int64_t> rootIDs;
    std::string const wanted = Lower(ctx.options.rootPrefabName);

    // AssetBundle: rename the root prefab's container entry
    for (auto const& object : file.objects) {
        if (object.classID != 142 || !object.type || wanted.empty())
            continue;
        TreeIO io(*object.type, file.bigEndian);
        Value bundle = io.Read(data + object.start, object.size);
        auto container = bundle.field("m_Container");
        if (!container)
            continue;

        // pick the entry: a known PC name, else the bundle's only prefab
        std::vector<Value*> prefabs;
        Value* chosen = nullptr;
        for (auto& pair : container->elements) {
            auto key = pair.fields.empty() ? nullptr : &pair.fields[0];
            if (!key)
                continue;
            auto lower = Lower(key->str());
            if (lower.size() < 7 || lower.compare(lower.size() - 7, 7, ".prefab") != 0)
                continue;
            prefabs.push_back(&pair);
            auto stem = Stem(lower);
            if (stem == wanted)
                chosen = &pair;
            if (!chosen && std::find(ctx.options.rootPrefabCandidates.begin(), ctx.options.rootPrefabCandidates.end(), stem) !=
                               ctx.options.rootPrefabCandidates.end())
                chosen = &pair;
        }
        if (!chosen && prefabs.size() == 1)
            chosen = prefabs[0];
        if (!chosen)
            continue;

        int64_t rootID = 0;
        if (chosen->fields.size() >= 2) {
            if (auto asset = chosen->fields[1].field("asset")) {
                if (auto pathID = asset->field("m_PathID"))
                    rootID = pathID->integer(file.bigEndian);
            }
        }
        if (rootID != 0)
            rootIDs.insert(rootID);

        auto& key = chosen->fields[0];
        auto const original = key.str();
        if (Stem(Lower(original)) == wanted)
            continue;  // already right
        // every entry for this asset is renamed (a prefab can be listed twice)
        for (auto& pair : container->elements) {
            if (pair.fields.size() < 2)
                continue;
            int64_t id = 0;
            if (auto asset = pair.fields[1].field("asset"))
                if (auto pathID = asset->field("m_PathID"))
                    id = pathID->integer(file.bigEndian);
            auto& entryKey = pair.fields[0];
            if (entryKey.str() != original && !(rootID != 0 && id == rootID && Lower(entryKey.str()).ends_with(".prefab")))
                continue;
            auto path = entryKey.str();
            auto slash = path.find_last_of('/');
            std::string directory = slash == std::string::npos ? "" : path.substr(0, slash + 1);
            entryKey.setStr(Lower(directory + ctx.options.rootPrefabName + ".prefab"));
            ctx.result.containerEntriesRenamed++;
        }
        // Unity reads the container into a sorted map; keep it sorted
        std::stable_sort(container->elements.begin(), container->elements.end(),
                         [](Value const& a, Value const& b) { return a.fields[0].bytes < b.fields[0].bytes; });
        edits.push_back({object.pathID, io.Write(bundle)});
    }

    // Transforms: which GameObject each belongs to, and its parent
    auto pptrID = [&](Value* pptr) -> int64_t {
        if (!pptr)
            return 0;
        auto id = pptr->field("m_PathID");
        return id ? id->integer(file.bigEndian) : 0;
    };
    std::map<int64_t, int64_t> transformOf;  // GameObject -> Transform
    std::map<int64_t, int64_t> fatherOf;     // Transform -> parent Transform
    for (auto const& object : file.objects) {
        if ((object.classID != 4 && object.classID != 224) || !object.type)
            continue;
        TreeIO io(*object.type, file.bigEndian);
        Value transform = io.Read(data + object.start, object.size);
        transformOf[pptrID(transform.field("m_GameObject"))] = object.pathID;
        fatherOf[object.pathID] = pptrID(transform.field("m_Father"));
    }
    std::map<std::string, int64_t> gameObjectByName;  // by final name

    // GameObjects: renames
    std::set<std::string> found;
    for (auto const& object : file.objects) {
        if (!object.type ||
            std::find(ctx.options.renameClassIDs.begin(), ctx.options.renameClassIDs.end(), object.classID) == ctx.options.renameClassIDs.end())
            continue;
        TreeIO io(*object.type, file.bigEndian);
        Value gameObject = io.Read(data + object.start, object.size);
        auto name = gameObject.field("m_Name");
        if (!name)
            continue;
        std::string current = name->str();
        std::string target;
        if (rootIDs.contains(object.pathID) && !ctx.options.rootPrefabName.empty() && current != ctx.options.rootPrefabName)
            target = ctx.options.rootPrefabName;
        else if (auto it = ctx.options.gameObjectRenames.find(current); it != ctx.options.gameObjectRenames.end()) {
            target = it->second;
            found.insert(current);
        }
        for (auto const& [from, to] : ctx.options.gameObjectRenames) {
            if (current == to)
                found.insert(from);  // already has the wanted name
        }
        gameObjectByName.emplace(target.empty() ? current : target, object.pathID);
        if (target.empty() || target == current)
            continue;
        name->setStr(target);
        edits.push_back({object.pathID, io.Write(gameObject)});
        ctx.result.gameObjectsRenamed++;
    }
    for (auto const& [from, _] : ctx.options.gameObjectRenames) {
        if (!found.contains(from))
            ctx.result.missing.push_back(from);
    }
    if (rootIDs.size() == 1) {
        ctx.result.rootFound = true;
        auto const rootTransform = transformOf.contains(*rootIDs.begin()) ? transformOf[*rootIDs.begin()] : 0;
        bool onRoot = rootTransform != 0;
        for (auto const& [_, to] : ctx.options.gameObjectRenames) {
            auto it = gameObjectByName.find(to);
            if (it == gameObjectByName.end() || !transformOf.contains(it->second) || fatherOf[transformOf[it->second]] != rootTransform)
                onRoot = false;
        }
        ctx.result.partsOnRoot = onRoot;
    }

    // Textures
    if (ctx.options.decodeTextures) {
        for (auto const& object : file.objects) {
            if (object.classID != 28 || !object.type)
                continue;
            TreeIO io(*object.type, file.bigEndian);
            Value texture = io.Read(data + object.start, object.size);
            if (EditTexture(ctx, file, texture))
                edits.push_back({object.pathID, io.Write(texture)});
        }
    }

    if (edits.empty())
        return;
    auto rewritten = SerializedFileParse::RewriteSerializedFile(data, size, edits);
    if (!rewritten.ok)
        Fail("could not rewrite " + node.path + ": " + rewritten.message);
    replacements.emplace_back(&node - ctx.archive.nodes.data(), std::move(rewritten.data));
}

bool LooksLikeSerializedFile(ArchiveNode const& node) {
    // resource streams (.resS / .resource) are raw data
    auto lower = Lower(node.path);
    if (lower.ends_with(".ress") || lower.ends_with(".resource"))
        return false;
    return node.size >= 20 && (node.flags & 4) != 0;
}

}  // namespace

Options OptionsForOriginalMod(std::string const& kind) {
    Options options;
    if (kind == "saber") {
        // loaded as a legacy saber (_CustomSaber), which is what a PC saber is
        options.rootPrefabName = "_CustomSaber";
        options.rootPrefabCandidates = {"_customsaber", "_whacker"};
    } else if (kind == "note") {
        // loaded as a legacy note (_CustomBloq), whose parts sit on the root
        options.rootPrefabName = "_CustomBloq";
        options.rootPrefabCandidates = {"_customnote", "_custombloq", "_cyoob"};
        options.gameObjectRenames = {
            {"NoteLeft", "LeftArrow"},
            {"NoteRight", "RightArrow"},
            {"NoteDotLeft", "LeftDot"},
            {"NoteDotRight", "RightDot"},
        };
    }
    return options;
}

Result MakeQuestCompatible(std::string const& path, Options const& options) {
    Result result;
    try {
        std::vector<uint8_t> file;
        {
            std::ifstream in(path, std::ios::binary);
            if (!in)
                Fail("could not open " + path);
            in.seekg(0, std::ios::end);
            auto const size = static_cast<size_t>(in.tellg());
            in.seekg(0);
            file.resize(size);
            if (!in.read(reinterpret_cast<char*>(file.data()), size))
                Fail("could not read " + path);
        }
        Archive archive = ReadArchive(file);
        file.clear();
        file.shrink_to_fit();

        Context ctx{archive, options, result};
        std::vector<std::pair<size_t, std::vector<uint8_t>>> replacements;
        bool const edits = !options.rootPrefabName.empty() || !options.gameObjectRenames.empty() || options.decodeTextures;
        if (edits) {
            for (auto& node : archive.nodes) {
                if (LooksLikeSerializedFile(node))
                    ProcessSerializedFile(ctx, node, replacements);
            }
        }
        // a Unity 6 archive (format 8) is rewritten as format 7 even with
        // nothing else to change
        result.archiveDowngraded = archive.version > 7;

        if (!replacements.empty() || result.archiveDowngraded) {
            // Rebuild the data area with the rewritten files. Nodes keep their
            // order; each starts 16-aligned like Unity lays them out.
            std::vector<uint8_t> data;
            for (size_t i = 0; i < archive.nodes.size(); i++) {
                auto& node = archive.nodes[i];
                while (data.size() % 16 != 0)
                    data.push_back(0);
                auto it = std::find_if(replacements.begin(), replacements.end(), [i](auto const& r) { return r.first == i; });
                uint64_t const offset = data.size();
                if (it != replacements.end()) {
                    data.insert(data.end(), it->second.begin(), it->second.end());
                    node.size = it->second.size();
                } else {
                    auto begin = archive.data.begin() + node.offset;
                    data.insert(data.end(), begin, begin + node.size);
                }
                node.offset = offset;
            }
            archive.data = std::move(data);

            auto header = WriteArchiveHeader(archive);
            std::string const temporary = path + ".compat";
            {
                std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<char const*>(header.data()), header.size());
                out.write(reinterpret_cast<char const*>(archive.data.data()), archive.data.size());
                if (!out.good()) {
                    std::error_code ec;
                    out.close();
                    std::filesystem::remove(temporary, ec);
                    Fail("could not write the compatible bundle");
                }
            }
            std::error_code ec;
            std::filesystem::rename(temporary, path, ec);
            if (ec) {
                std::filesystem::remove(temporary, ec);
                Fail("could not replace the bundle: " + ec.message());
            }
        }

        result.ok = true;
        result.message = std::string(result.archiveDowngraded ? "Unity 6 archive rewritten as format 7, " : "") +
                         std::to_string(result.texturesDecoded) + " texture(s) decoded, " + std::to_string(result.gameObjectsRenamed) +
                         " object(s) and " + std::to_string(result.containerEntriesRenamed) + " container entr(y/ies) renamed";
    } catch (std::exception const& e) {
        result.ok = false;
        result.message = e.what();
    }
    return result;
}

}  // namespace CustomModels::Compat

namespace CustomModels::Compat {

bool NormalizeArchive(std::string const& path, std::string& message) {
    std::ifstream in(path, std::ios::binary);
    char head[12] = {};
    if (!in.read(head, sizeof(head)) || std::memcmp(head, "UnityFS", 8) != 0)
        return false;
    uint32_t const version = (uint8_t(head[8]) << 24) | (uint8_t(head[9]) << 16) | (uint8_t(head[10]) << 8) | uint8_t(head[11]);
    in.close();
    if (version <= 7)
        return false;
    Options options;
    options.decodeTextures = false;
    auto result = MakeQuestCompatible(path, options);
    message = result.message;
    return result.ok && result.archiveDowngraded;
}

}  // namespace CustomModels::Compat
