#pragma once
// Resolves fiefdom building artwork for the client.
//
// Completed art may be declared per level (`level_images`). Construction art
// is derived automatically from a completed image path by appending
// `-construction` before the extension, probing supported image extensions
// independently of the completed image's extension. An explicit
// `construction_image` remains the baseline/level-1 override and fallback.
//
// `resolve_building_images` is pure (takes an existence predicate) so it can
// be unit tested without touching the filesystem; `prepare_client_building_config`
// wires it to the server's mounted content image root.

#include <array>
#include <filesystem>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace building_images {

inline constexpr std::array<std::string_view, 5> k_supported_image_extensions = {
    ".png", ".webp", ".jpg", ".jpeg", ".avif"
};

struct resolved_images {
    std::string image;
    std::string construction_image;
    std::vector<std::string> level_images;
    std::vector<std::string> level_construction_images;
};

// Map a served /images/... path safely into the content image root.
// Returns nullopt for non-/images/ paths, traversal, NUL/backslash, or paths
// escaping images_dir.
std::optional<std::filesystem::path> served_image_disk_path(
    const std::string& served_path,
    const std::string& images_dir);

// True when served_path maps to an existing regular image file under images_dir.
bool served_image_exists(
    const std::string& served_path,
    const std::string& images_dir);

// First existing <stem>-construction.<ext> candidate in precedence order:
// the completed image's own extension first, then k_supported_image_extensions.
std::optional<std::string> find_construction_image(
    const std::string& completed_served_path,
    const std::function<bool(const std::string&)>& served_path_exists);

// Pure resolution of all four client response fields from a building config.
resolved_images resolve_building_images(
    const nlohmann::json& building_config,
    const std::function<bool(const std::string&)>& served_path_exists);

// Write resolved fields into a copied client-config object.
void apply_resolved_images(
    nlohmann::json& client_building_config,
    const resolved_images& resolved);

// Resolve using images_dir and apply the fields in place.
void prepare_client_building_config(
    nlohmann::json& client_building_config,
    const std::string& images_dir);

}  // namespace building_images
