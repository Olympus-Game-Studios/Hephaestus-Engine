#include "CompiledMaterialShader.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

namespace Hephaestus {
namespace {

constexpr char kMagic[4] = {'H', 'E', 'M', 'S'};
constexpr char kProgramMagic[4] = {'H', 'E', 'M', 'P'};
constexpr std::uint32_t kProgramFileVersion = 1;
constexpr std::uint32_t kMaxTextures = 64;
constexpr std::uint32_t kMaxParameters = 4096;
constexpr std::uint32_t kMaxStringBytes = 4096;
constexpr std::uint32_t kMaxSpirvWords = 16u * 1024u * 1024u;

class Reader {
public:
    explicit Reader(const std::vector<char>& bytes) : m_bytes(bytes) {}

    bool U32(std::uint32_t& value) { return Raw(&value, sizeof(value)); }
    bool U64(std::uint64_t& value) { return Raw(&value, sizeof(value)); }
    bool Floats(float* values, size_t count) { return Raw(values, count * sizeof(float)); }
    bool String(std::string& value) {
        std::uint32_t size = 0;
        if (!U32(size) || size > kMaxStringBytes || Remaining() < size) return false;
        value.assign(m_bytes.data() + m_offset, size);
        m_offset += size;
        return true;
    }
    bool Words(std::vector<std::uint32_t>& value) {
        std::uint32_t count = 0;
        if (!U32(count) || count > kMaxSpirvWords || Remaining() / sizeof(std::uint32_t) < count) return false;
        value.resize(count);
        return Raw(value.data(), count * sizeof(std::uint32_t));
    }
    bool AtEnd() const { return m_offset == m_bytes.size(); }

private:
    size_t Remaining() const { return m_bytes.size() - m_offset; }
    bool Raw(void* out, size_t size) {
        if (Remaining() < size) return false;
        if (size > 0) std::memcpy(out, m_bytes.data() + m_offset, size);
        m_offset += size;
        return true;
    }

    const std::vector<char>& m_bytes;
    size_t m_offset = 0;
};

void PutU32(std::string& out, std::uint32_t value) { out.append(reinterpret_cast<const char*>(&value), sizeof(value)); }

void PutWords(std::string& out, const std::vector<std::uint32_t>& words) {
    PutU32(out, static_cast<std::uint32_t>(words.size()));
    out.append(reinterpret_cast<const char*>(words.data()), words.size() * sizeof(std::uint32_t));
}

// Written beside the target and renamed, so a reader never sees a half-written file.
bool WriteBytes(const std::filesystem::path& path, const std::string& bytes, std::string& outError) {
    const std::filesystem::path temporary = path.string() + ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out) {
            outError = "Could not write " + temporary.string();
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(temporary, path, ec);
    if (ec) {
        std::filesystem::remove(temporary, ec);
        outError = "Could not replace " + path.string();
        return false;
    }
    return true;
}

bool ReadBytes(const std::filesystem::path& path, std::vector<char>& out) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const std::streamoff size = in.tellg();
    if (size < 0) return false;
    out.resize(static_cast<std::size_t>(size));
    in.seekg(0);
    return static_cast<bool>(in.read(out.data(), size)); // one read: a character iterator costs milliseconds per file
}

// The program file of a bindings-only .hemshader: same interface and hashes, non-empty SPIR-V.
bool ReadProgram(const std::filesystem::path& path, CompiledMaterialShader& shader, std::string& outError) {
    std::vector<char> bytes;
    if (!ReadBytes(path, bytes)) {
        outError = "Missing cooked material program " + path.string() + " (repackage the game)";
        return false;
    }
    if (bytes.size() < sizeof(kProgramMagic) || std::memcmp(bytes.data(), kProgramMagic, sizeof(kProgramMagic)) != 0) {
        outError = path.string() + " is not a cooked material program";
        return false;
    }
    const std::vector<char> payload(bytes.begin() + sizeof(kProgramMagic), bytes.end());
    Reader reader(payload);
    std::uint32_t version = 0, interfaceVersion = 0;
    std::uint64_t sourceHash = 0, surfaceHash = 0;
    std::vector<std::uint32_t> spirv, spirvRayTraced;
    const bool ok = reader.U32(version) && version == kProgramFileVersion && reader.U32(interfaceVersion) &&
                    reader.U64(sourceHash) && reader.U64(surfaceHash) && reader.Words(spirv) &&
                    reader.Words(spirvRayTraced) && reader.AtEnd() && !spirv.empty();
    if (!ok) {
        outError = path.string() + " is malformed or from another engine version";
        return false;
    }
    if (interfaceVersion != shader.interfaceVersion || sourceHash != shader.sourceHash ||
        surfaceHash != shader.surfaceHash) {
        outError = path.string() + " is a different program than its material expects (stale cooked data)";
        return false;
    }
    shader.spirv = std::move(spirv);
    shader.spirvRayTraced = std::move(spirvRayTraced);
    return true;
}

} // namespace

std::filesystem::path CompiledMaterialShaderPath(const std::filesystem::path& materialPath) {
    std::filesystem::path path = materialPath;
    path.replace_extension(".hemshader");
    return path;
}

bool WriteCompiledMaterialShader(const std::filesystem::path& path, const CompiledMaterialShader& shader,
                                 std::string& outError) {
    std::string bytes(kMagic, sizeof(kMagic));
    PutU32(bytes, shader.interfaceVersion);
    bytes.append(reinterpret_cast<const char*>(&shader.sourceHash), sizeof(shader.sourceHash));
    PutU32(bytes, static_cast<std::uint32_t>(shader.textures.size()));
    for (const CompiledMaterialShader::Texture& texture : shader.textures) {
        PutU32(bytes, texture.linear ? 1u : 0u);
        PutU32(bytes, static_cast<std::uint32_t>(texture.path.size()));
        bytes += texture.path;
    }
    if (shader.interfaceVersion >= 2) {
        bytes.append(reinterpret_cast<const char*>(&shader.surfaceHash), sizeof(shader.surfaceHash));
        PutU32(bytes, static_cast<std::uint32_t>(shader.parameters.size()));
        for (const CompiledMaterialShader::Parameter& parameter : shader.parameters) {
            PutU32(bytes, parameter.node);
            PutU32(bytes, parameter.components);
            bytes.append(reinterpret_cast<const char*>(parameter.value.data()), sizeof(parameter.value));
        }
    }
    PutWords(bytes, shader.spirv);
    PutWords(bytes, shader.spirvRayTraced);
    return WriteBytes(path, bytes, outError);
}

bool ReadCompiledMaterialProgram(const std::filesystem::path& path, CompiledMaterialShader& shader,
                                 std::string& outError) {
    return ReadProgram(path, shader, outError);
}

std::string CompiledMaterialProgramFileName(const CompiledMaterialShader& shader) {
    char name[64];
    std::snprintf(name, sizeof(name), "%016llx-%016llx.hemprogram", static_cast<unsigned long long>(shader.sourceHash),
                  static_cast<unsigned long long>(shader.surfaceHash));
    return name;
}

bool WriteCompiledMaterialProgram(const std::filesystem::path& path, const CompiledMaterialShader& shader,
                                  std::string& outError) {
    if (shader.spirv.empty()) {
        outError = "A cooked program needs its SPIR-V";
        return false;
    }
    std::string bytes(kProgramMagic, sizeof(kProgramMagic));
    PutU32(bytes, kProgramFileVersion);
    PutU32(bytes, shader.interfaceVersion);
    bytes.append(reinterpret_cast<const char*>(&shader.sourceHash), sizeof(shader.sourceHash));
    bytes.append(reinterpret_cast<const char*>(&shader.surfaceHash), sizeof(shader.surfaceHash));
    PutWords(bytes, shader.spirv);
    PutWords(bytes, shader.spirvRayTraced);
    return WriteBytes(path, bytes, outError);
}

bool ReadCompiledMaterialShader(const std::filesystem::path& path, CompiledMaterialShader& outShader,
                                std::string& outError, const std::filesystem::path& programDirectory) {
    std::vector<char> bytes;
    if (!ReadBytes(path, bytes)) {
        outError = "Missing " + path.string();
        return false;
    }
    if (bytes.size() < sizeof(kMagic) || std::memcmp(bytes.data(), kMagic, sizeof(kMagic)) != 0) {
        outError = path.string() + " is not a compiled material shader";
        return false;
    }
    const std::vector<char> payload(bytes.begin() + sizeof(kMagic), bytes.end());
    Reader reader(payload);
    CompiledMaterialShader shader;
    std::uint32_t textureCount = 0;
    if (!reader.U32(shader.interfaceVersion)) {
        outError = path.string() + " is truncated";
        return false;
    }
    if (shader.interfaceVersion < kOldestMaterialShaderInterfaceVersion ||
        shader.interfaceVersion > kMaterialShaderInterfaceVersion) {
        outError = path.string() + " was compiled for another engine version";
        return false;
    }
    bool ok = reader.U64(shader.sourceHash) && reader.U32(textureCount) && textureCount <= kMaxTextures;
    for (std::uint32_t i = 0; ok && i < textureCount; ++i) {
        std::uint32_t flags = 0;
        CompiledMaterialShader::Texture& texture = shader.textures.emplace_back();
        ok = reader.U32(flags) && reader.String(texture.path);
        texture.linear = (flags & 1u) != 0;
    }
    std::uint32_t parameterCount = 0;
    if (ok && shader.interfaceVersion >= 2) {
        ok = reader.U64(shader.surfaceHash) && reader.U32(parameterCount) && parameterCount <= kMaxParameters;
    }
    for (std::uint32_t i = 0; ok && i < parameterCount; ++i) {
        CompiledMaterialShader::Parameter& parameter = shader.parameters.emplace_back();
        ok = reader.U32(parameter.node) && reader.U32(parameter.components) && parameter.components >= 1 &&
             parameter.components <= 4 && reader.Floats(parameter.value.data(), parameter.value.size());
    }
    ok = ok && reader.Words(shader.spirv) && reader.Words(shader.spirvRayTraced) && reader.AtEnd();
    // No SPIR-V: a cooked package's bindings, whose program is stored once for every material using it.
    const bool separateProgram = ok && shader.spirv.empty() && shader.spirvRayTraced.empty();
    if (!ok || (shader.spirv.empty() && !separateProgram) || (separateProgram && shader.interfaceVersion < 2)) {
        // Another engine branch numbered its own, differently laid out format 2: its files end up here.
        outError = path.string() + " is malformed or was compiled by an incompatible engine build; the editor compiles it "
                                   "again when the project opens or its material is saved";
        return false;
    }
    if (separateProgram) {
        if (programDirectory.empty()) {
            outError = path.string() + " stores its program separately (a cooked package) and no program folder "
                                       "was given";
            return false;
        }
        if (!ReadProgram(programDirectory / CompiledMaterialProgramFileName(shader), shader, outError)) return false;
    }
    outShader = std::move(shader);
    return true;
}

std::optional<std::uint32_t> CompiledMaterialShaderInterfaceVersion(const std::filesystem::path& path) {
    char header[sizeof(kMagic) + sizeof(std::uint32_t)];
    std::ifstream in(path, std::ios::binary);
    if (!in.read(header, sizeof(header)) || std::memcmp(header, kMagic, sizeof(kMagic)) != 0) return std::nullopt;
    std::uint32_t version = 0;
    std::memcpy(&version, header + sizeof(kMagic), sizeof(version));
    return version;
}

std::uint64_t MaterialProgramKey(const CompiledMaterialShader& shader) {
    return (shader.sourceHash * 0x9e3779b97f4a7c15ull) ^ shader.surfaceHash ^
           (std::uint64_t(shader.interfaceVersion) << 56);
}

std::uint64_t HashMaterialShaderSource(const std::string& source) {
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned char ch : source) {
        hash ^= ch;
        hash *= 1099511628211ull;
    }
    return hash;
}

} // namespace Hephaestus
