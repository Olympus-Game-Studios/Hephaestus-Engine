#pragma once
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

enum class AssetType {
    Unknown = 0,
    Folder,
    Scene,
    Texture,
    StaticMesh,
    Material,
    Script,
    Audio,
    Prefab,
    Shader,
    Font,
    Text,
    UILayout,
    InputMap,
    Character,
    Kit,

    Blueprint = Prefab  // Legacy alias
};

struct AssetFingerprint {
    uint64_t sizeBytes = 0;
    uint64_t lastWriteTime = 0;
    std::string contentHash;
};

inline const char* ToString(AssetType type) {
    switch (type) {
        case AssetType::Folder: return "Folder";
        case AssetType::Scene: return "Scene";
        case AssetType::Texture: return "Texture";
        case AssetType::StaticMesh: return "StaticMesh";
        case AssetType::Material: return "Material";
        case AssetType::Script: return "Script";
        case AssetType::Audio: return "Audio";
        case AssetType::Prefab: return "Prefab";
        case AssetType::Shader: return "Shader";
        case AssetType::Font: return "Font";
        case AssetType::Text: return "Text";
        case AssetType::UILayout: return "UILayout";
        case AssetType::InputMap: return "InputMap";
        case AssetType::Character: return "Character";
        case AssetType::Kit: return "Kit";
        default: return "Unknown";
    }
}

inline AssetType AssetTypeFromString(const std::string& value) {
    if (value == "Folder") return AssetType::Folder;
    if (value == "Scene") return AssetType::Scene;
    if (value == "Texture") return AssetType::Texture;
    if (value == "StaticMesh") return AssetType::StaticMesh;
    if (value == "Material") return AssetType::Material;
    if (value == "Script") return AssetType::Script;
    if (value == "Audio") return AssetType::Audio;
    if (value == "Prefab") return AssetType::Prefab;
    if (value == "Blueprint") return AssetType::Prefab;
    if (value == "Shader") return AssetType::Shader;
    if (value == "Font") return AssetType::Font;
    if (value == "Text") return AssetType::Text;
    if (value == "UILayout") return AssetType::UILayout;
    if (value == "InputMap") return AssetType::InputMap;
    if (value == "Character") return AssetType::Character;
    if (value == "Kit") return AssetType::Kit;
    return AssetType::Unknown;
}

/// Native Hephaestus files are written with a canonical ".he" extension. Files from older projects with a legacy
/// extension of the same schema are still read and edited, as the same type; the project upgrade renames them.
struct NativeExtensionAlias {
    const char* canonical;
    const char* legacy;
};
inline constexpr NativeExtensionAlias kNativeExtensionAliases[] = {
    {".hescene", ".hpscene"},         {".heprefab", ".hpprefab"}, {".heprefab", ".hpblueprint"},
    {".hematerial", ".hpmat"},        {".hecharacter", ".hpcharacter"}, {".hekit", ".hpkit"},
    {".heinput", ".hpinput"},         {".heplugin", ".hpplugin"},
};

inline std::string LowerExtension(const std::filesystem::path& path) {
    std::string ext = path.extension().string();
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

/// The canonical extension of a native file's extension (".hpscene" -> ".hescene"); others unchanged (lowercase).
inline std::string CanonicalNativeExtension(const std::filesystem::path& pathOrExtension) {
    const std::filesystem::path p = pathOrExtension;
    std::string ext = p.has_extension() ? LowerExtension(p) : LowerExtension(std::filesystem::path("x" + p.string()));
    for (const auto& alias : kNativeExtensionAliases) {
        if (ext == alias.legacy) return alias.canonical;
    }
    return ext;
}

inline bool IsLegacyNativeExtension(const std::filesystem::path& path) {
    const std::string ext = LowerExtension(path);
    for (const auto& alias : kNativeExtensionAliases) {
        if (ext == alias.legacy) return true;
    }
    return false;
}

/// Whether `path` is a native file of the kind whose canonical extension is `canonical` (legacy aliases included).
inline bool HasNativeExtension(const std::filesystem::path& path, const char* canonical) {
    return CanonicalNativeExtension(path) == canonical;
}

/// File-name patterns for a native kind, canonical first: "*.hescene *.hpscene" (file dialogs, directory listings).
inline std::string NativeFilePatterns(const char* canonical) {
    std::string patterns = std::string("*") + canonical;
    for (const auto& alias : kNativeExtensionAliases) {
        if (std::string(alias.canonical) == canonical) patterns += std::string(" *") + alias.legacy;
    }
    return patterns;
}

/// `path` with its legacy native extension replaced by the canonical one.
inline std::filesystem::path CanonicalNativePath(const std::filesystem::path& path) {
    std::filesystem::path out = path;
    if (IsLegacyNativeExtension(path)) out.replace_extension(CanonicalNativeExtension(path));
    return out;
}

/// A native file named by an older or newer spelling: `path` when it exists, else the same file under the other
/// extensions of its kind (a script asking for "X.hpprefab" after the project upgrade, or for "X.heprefab" in a project
/// not yet upgraded), else `path` unchanged. Each fallback is logged once, so code still naming old files can be found.
inline std::filesystem::path ResolveNativeAssetPath(const std::filesystem::path& path) {
    std::error_code ec;
    if (path.empty() || std::filesystem::exists(path, ec)) return path;
    const std::string canonical = CanonicalNativeExtension(path);
    std::vector<std::string> candidates;
    if (canonical != LowerExtension(path)) candidates.push_back(canonical);
    for (const auto& alias : kNativeExtensionAliases) {
        if (canonical == alias.canonical && LowerExtension(path) != alias.legacy) candidates.push_back(alias.legacy);
    }
    for (const std::string& ext : candidates) {
        std::filesystem::path candidate = path;
        candidate.replace_extension(ext);
        if (!std::filesystem::exists(candidate, ec)) continue;
        static std::mutex mutex;
        static std::set<std::string> logged;
        std::lock_guard<std::mutex> lock(mutex);
        if (logged.insert(path.generic_string()).second) {
            std::cerr << "[Assets] " << path.generic_string() << " not found; using " << candidate.filename().generic_string()
                      << " (update the path that names it)\n";
        }
        return candidate;
    }
    return path;
}

/// Script extensions added at runtime by scripting-language plugins.
inline std::unordered_map<std::string, AssetType>& PluginScriptExtensions() {
    static std::unordered_map<std::string, AssetType> extensions;
    return extensions;
}

/// Makes files with a plugin language's extension show up as Script assets.
/// The extension must be lowercase and start with a dot.
inline void RegisterScriptAssetExtension(const std::string& extension) {
    PluginScriptExtensions()[extension] = AssetType::Script;
}

/**
 * @brief Determine asset type from file extension.
 */
inline AssetType AssetTypeFromExtension(const std::string& extension) {
    static const std::unordered_map<std::string, AssetType> extensionMap = {
        // Scenes
        {".hescene", AssetType::Scene},
        {".scene", AssetType::Scene},
        
        // Meshes
        {".fbx", AssetType::StaticMesh},
        {".obj", AssetType::StaticMesh},
        {".gltf", AssetType::StaticMesh},
        {".glb", AssetType::StaticMesh},
        {".dae", AssetType::StaticMesh},
        {".hemesh", AssetType::StaticMesh},
        
        // Textures
        {".png", AssetType::Texture},
        {".jpg", AssetType::Texture},
        {".jpeg", AssetType::Texture},
        {".tga", AssetType::Texture},
        {".dds", AssetType::Texture},
        {".hdr", AssetType::Texture},
        {".bmp", AssetType::Texture},
        {".exr", AssetType::Texture},
        {".hetexture", AssetType::Texture},
        
        // Materials
        {".hematerial", AssetType::Material},
        {".material", AssetType::Material},
        {".mat", AssetType::Material},
        
        // Scripts
        {".lua", AssetType::Script},
        {".py", AssetType::Script},
        {".cs", AssetType::Script},
        {".cpp", AssetType::Script},
        {".h", AssetType::Script},
        {".hpp", AssetType::Script},
        
        // Audio
        {".wav", AssetType::Audio},
        {".ogg", AssetType::Audio},
        {".mp3", AssetType::Audio},
        {".flac", AssetType::Audio},
        
        // Characters
        {".hecharacter", AssetType::Character},
        {".hekit", AssetType::Kit},

        // Prefabs (and legacy blueprint extensions)
        {".heprefab", AssetType::Prefab},
        {".blueprint", AssetType::Prefab},
        
        // Shaders
        {".vert", AssetType::Shader},
        {".frag", AssetType::Shader},
        {".glsl", AssetType::Shader},
        {".hlsl", AssetType::Shader},
        {".spv", AssetType::Shader},
        
        // Fonts
        {".ttf", AssetType::Font},
        {".otf", AssetType::Font},
        
        // UI Layouts
        {".hui", AssetType::UILayout},
        {".heinput", AssetType::InputMap},

        // Text
        {".txt", AssetType::Text},
        {".md", AssetType::Text},
        {".json", AssetType::Text},
        {".xml", AssetType::Text},
        {".yaml", AssetType::Text},
        {".yml", AssetType::Text},
        {".ini", AssetType::Text},
        {".cfg", AssetType::Text}
    };
    
    // Lowercase, and legacy native extensions as their canonical ones
    const std::string ext = CanonicalNativeExtension(extension);
    
    auto it = extensionMap.find(ext);
    if (it != extensionMap.end()) {
        return it->second;
    }
    const auto plugin = PluginScriptExtensions().find(ext);
    return plugin != PluginScriptExtensions().end() ? plugin->second : AssetType::Unknown;
}
