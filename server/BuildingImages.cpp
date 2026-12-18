#include "BuildingImages.hpp"

#include <algorithm>
#include <cctype>
#include <system_error>
#include <unordered_map>

namespace building_images {

namespace {

constexpr std::string_view k_images_prefix = "/images/";

std::string lower_ascii(std::string value) {
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return value;
}

bool is_within_root(const std::filesystem::path& root,
                    const std::filesystem::path& candidate) {
    const std::string root_text = root.generic_string();
    const std::string candidate_text = candidate.generic_string();
    if (candidate_text == root_text) return true;
    if (candidate_text.size() <= root_text.size()) return false;
    if (candidate_text.compare(0, root_text.size(), root_text) != 0) return false;
    return candidate_text[root_text.size()] == '/';
}

std::string json_string_field(const nlohmann::json& config,
                              const std::string& key) {
    if (!config.is_object()) return {};
    auto it = config.find(key);
    if (it == config.end() || !it->is_string()) return {};
    return it->get<std::string>();
}

int json_max_level(const nlohmann::json& config) {
    if (!config.is_object()) return 1;
    auto it = config.find("max_level");
    if (it == config.end() || !it->is_number_integer()) return 1;
    try {
        const int max_level = it->get<int>();
        return max_level > 0 ? max_level : 1;
    } catch (...) {
        return 1;
    }
}

std::vector<std::optional<std::string>> authored_level_images(
    const nlohmann::json& config,
    int max_level) {
    std::vector<std::optional<std::string>> authored(
        static_cast<std::size_t>(max_level));
    if (!config.is_object()) return authored;
    auto it = config.find("level_images");
    if (it == config.end() || !it->is_array()) return authored;

    const std::size_t count =
        std::min<std::size_t>(it->size(), static_cast<std::size_t>(max_level));
    for (std::size_t i = 0; i < count; ++i) {
        const auto& entry = (*it)[i];
        if (!entry.is_string()) continue;
        const std::string path = entry.get<std::string>();
        if (!path.empty()) authored[i] = path;
    }
    return authored;
}

}  // namespace

std::optional<std::filesystem::path> served_image_disk_path(
    const std::string& served_path,
    const std::string& images_dir) {
    if (served_path.empty() || images_dir.empty()) return std::nullopt;
    if (served_path.rfind(k_images_prefix, 0) != 0) return std::nullopt;
    if (served_path.find('\0') != std::string::npos) return std::nullopt;
    if (served_path.find('\\') != std::string::npos) return std::nullopt;

    const std::string relative = served_path.substr(k_images_prefix.size());
    if (relative.empty() || relative.front() == '/') return std::nullopt;

    std::error_code error;
    const std::filesystem::path root_path =
        std::filesystem::weakly_canonical(std::filesystem::path(images_dir), error);
    if (error) return std::nullopt;
    const std::filesystem::path resolved =
        std::filesystem::weakly_canonical(root_path / relative, error);
    if (error || !is_within_root(root_path, resolved)) return std::nullopt;
    return resolved;
}

bool served_image_exists(const std::string& served_path,
                         const std::string& images_dir) {
    const auto disk_path = served_image_disk_path(served_path, images_dir);
    if (!disk_path) return false;
    std::error_code error;
    return std::filesystem::is_regular_file(*disk_path, error) && !error;
}

std::optional<std::string> find_construction_image(
    const std::string& completed_served_path,
    const std::function<bool(const std::string&)>& served_path_exists) {
    if (completed_served_path.empty() || !served_path_exists) return std::nullopt;

    const std::size_t slash = completed_served_path.find_last_of('/');
    const std::size_t dot = completed_served_path.find_last_of('.');
    const bool has_segment_extension =
        dot != std::string::npos && (slash == std::string::npos || dot > slash) &&
        dot + 1 < completed_served_path.size();

    const std::string stem = has_segment_extension
        ? completed_served_path.substr(0, dot)
        : completed_served_path;

    std::vector<std::string> extensions;
    std::string source_extension_lower;
    if (has_segment_extension) {
        const std::string source_extension = completed_served_path.substr(dot);
        extensions.push_back(source_extension);
        source_extension_lower = lower_ascii(source_extension);
    }

    for (const std::string_view extension : k_supported_image_extensions) {
        const std::string lower = lower_ascii(std::string(extension));
        if (!source_extension_lower.empty() && lower == source_extension_lower) {
            continue;
        }
        extensions.emplace_back(extension);
    }

    for (const std::string& extension : extensions) {
        const std::string candidate = stem + "-construction" + extension;
        if (served_path_exists(candidate)) return candidate;
    }
    return std::nullopt;
}

resolved_images resolve_building_images(
    const nlohmann::json& building_config,
    const std::function<bool(const std::string&)>& served_path_exists) {
    resolved_images resolved;
    const int max_level = json_max_level(building_config);
    const std::string baseline_image = json_string_field(building_config, "image");
    const auto authored = authored_level_images(building_config, max_level);

    // Completed image per level: explicit entry -> nearest lower explicit ->
    // baseline image.
    resolved.level_images.resize(static_cast<std::size_t>(max_level));
    std::string last_completed = baseline_image;
    for (int level = 1; level <= max_level; ++level) {
        const std::size_t index = static_cast<std::size_t>(level - 1);
        if (authored[index]) {
            last_completed = *authored[index];
        } else if (level == 1) {
            last_completed = baseline_image;
        }
        resolved.level_images[index] = last_completed;
    }
    resolved.image = resolved.level_images.front();

    // Construction image per level. Derived candidates are memoized per unique
    // completed path so fallback levels don't re-stat the same candidates.
    std::unordered_map<std::string, std::optional<std::string>> derived_cache;
    auto derive_construction = [&](const std::string& completed)
        -> std::optional<std::string> {
        if (completed.empty()) return std::nullopt;
        auto cache_it = derived_cache.find(completed);
        if (cache_it != derived_cache.end()) return cache_it->second;
        auto found = find_construction_image(completed, served_path_exists);
        derived_cache.emplace(completed, found);
        return found;
    };

    resolved.level_construction_images.resize(static_cast<std::size_t>(max_level));
    const std::string explicit_construction =
        json_string_field(building_config, "construction_image");
    if (!explicit_construction.empty()) {
        resolved.level_construction_images[0] = explicit_construction;
    } else {
        const auto derived = derive_construction(resolved.level_images[0]);
        resolved.level_construction_images[0] =
            derived ? *derived : resolved.level_images[0];
    }

    for (int level = 2; level <= max_level; ++level) {
        const std::size_t index = static_cast<std::size_t>(level - 1);
        const std::size_t previous = index - 1;
        if (resolved.level_images[index] == resolved.level_images[previous]) {
            resolved.level_construction_images[index] =
                resolved.level_construction_images[previous];
        } else {
            const auto derived = derive_construction(resolved.level_images[index]);
            resolved.level_construction_images[index] =
                derived ? *derived : resolved.level_construction_images[previous];
        }
    }
    resolved.construction_image = resolved.level_construction_images.front();
    return resolved;
}

void apply_resolved_images(nlohmann::json& client_building_config,
                           const resolved_images& resolved) {
    if (!client_building_config.is_object()) return;
    client_building_config["image"] = resolved.image;
    client_building_config["construction_image"] = resolved.construction_image;
    client_building_config["level_images"] = resolved.level_images;
    client_building_config["level_construction_images"] =
        resolved.level_construction_images;
}

void prepare_client_building_config(nlohmann::json& client_building_config,
                                    const std::string& images_dir) {
    if (!client_building_config.is_object()) return;
    const auto exists = [&images_dir](const std::string& served_path) {
        return served_image_exists(served_path, images_dir);
    };
    const auto resolved =
        resolve_building_images(client_building_config, exists);
    apply_resolved_images(client_building_config, resolved);
}

}  // namespace building_images
