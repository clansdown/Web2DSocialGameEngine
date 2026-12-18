#include "BuildingImages.hpp"

#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace {

using building_images::find_construction_image;
using building_images::resolve_building_images;
using building_images::resolved_images;

int failures = 0;

void check(bool condition, const std::string& message) {
    if (condition) return;
    std::cerr << "building_images_test: FAIL: " << message << std::endl;
    ++failures;
}

std::function<bool(const std::string&)> exists_in(
    const std::set<std::string>& paths) {
    return [paths](const std::string& path) {
        return paths.find(path) != paths.end();
    };
}

void test_level_images_and_extension_independent_construction() {
    const nlohmann::json config = {
        {"max_level", 5},
        {"image", "/images/manor/buildings/foo.png"},
        {"level_images", {
            nullptr,
            "/images/manor/buildings/bar.png",
            "/images/manor/buildings/baz.webp"
        }}
    };
    const auto exists = exists_in({
        "/images/manor/buildings/foo-construction.webp",
        "/images/manor/buildings/baz-construction.png"
    });

    const resolved_images resolved = resolve_building_images(config, exists);
    check(resolved.image == "/images/manor/buildings/foo.png",
          "null level 1 falls back to baseline image");
    check(resolved.level_images == std::vector<std::string>({
              "/images/manor/buildings/foo.png",
              "/images/manor/buildings/bar.png",
              "/images/manor/buildings/baz.webp",
              "/images/manor/buildings/baz.webp",
              "/images/manor/buildings/baz.webp"
          }),
          "explicit level images and nearest-lower fallback");
    check(resolved.level_construction_images == std::vector<std::string>({
              "/images/manor/buildings/foo-construction.webp",
              "/images/manor/buildings/foo-construction.webp",
              "/images/manor/buildings/baz-construction.png",
              "/images/manor/buildings/baz-construction.png",
              "/images/manor/buildings/baz-construction.png"
          }),
          "construction candidates are extension-independent and inherit previous level");
    check(resolved.construction_image == "/images/manor/buildings/foo-construction.webp",
          "baseline construction_image mirrors level 1 resolution");
}

void test_extension_precedence() {
    const std::function<bool(const std::string&)> both_png_webp = exists_in({
        "/images/b/foo-construction.png",
        "/images/b/foo-construction.webp"
    });
    check(find_construction_image("/images/b/foo.webp", both_png_webp) ==
              "/images/b/foo-construction.webp",
          "same extension wins over fixed priority");
    check(find_construction_image("/images/b/foo.png", both_png_webp) ==
              "/images/b/foo-construction.png",
          "same extension .png wins");
    check(find_construction_image("/images/b/foo.avif", both_png_webp) ==
              "/images/b/foo-construction.png",
          "fixed priority prefers png over webp for a non-matching source");

    const std::function<bool(const std::string&)> jpg_avif = exists_in({
        "/images/b/foo-construction.jpg",
        "/images/b/foo-construction.avif"
    });
    check(find_construction_image("/images/b/foo.png", jpg_avif) ==
              "/images/b/foo-construction.jpg",
          "fixed priority prefers jpg over avif");

    const std::function<bool(const std::string&)> none = exists_in({});
    check(!find_construction_image("/images/b/foo.png", none).has_value(),
          "missing candidates return nullopt");
}

void test_explicit_construction_and_distinct_level_art() {
    const nlohmann::json config = {
        {"max_level", 4},
        {"image", "/images/b/foo.png"},
        {"construction_image", "/images/b/custom.png"},
        {"level_images", {
            "/images/b/foo.png",
            "/images/b/bar.png",
            "/images/b/baz.png"
        }}
    };
    const auto exists = exists_in({
        "/images/b/foo-construction.png",
        "/images/b/bar-construction.webp"
    });

    const resolved_images resolved = resolve_building_images(config, exists);
    check(resolved.level_construction_images[0] == "/images/b/custom.png",
          "explicit construction_image wins at level 1");
    check(resolved.level_construction_images[1] == "/images/b/bar-construction.webp",
          "distinct higher-level completed art detects derived construction art first");
    check(resolved.level_construction_images[2] == "/images/b/bar-construction.webp",
          "missing distinct level construction falls back to previous construction");
    check(resolved.level_construction_images[3] == "/images/b/bar-construction.webp",
          "inherited completed art inherits its construction image");
}

void test_explicit_construction_without_level_images() {
    const nlohmann::json config = {
        {"max_level", 3},
        {"image", "/images/b/foo.png"},
        {"construction_image", "/images/b/custom.png"}
    };
    const auto exists = exists_in({
        "/images/b/foo-construction.png"
    });
    const resolved_images resolved = resolve_building_images(config, exists);
    check(resolved.level_images == std::vector<std::string>({
              "/images/b/foo.png", "/images/b/foo.png", "/images/b/foo.png"
          }),
          "no level_images repeats the baseline completed image");
    check(resolved.level_construction_images == std::vector<std::string>({
              "/images/b/custom.png", "/images/b/custom.png", "/images/b/custom.png"
          }),
          "explicit construction image covers all inherited levels");
}

void test_degenerate_configs() {
    const auto exists = exists_in({});
    const resolved_images empty = resolve_building_images(nlohmann::json::object(), exists);
    check(empty.image.empty() && empty.construction_image.empty(),
          "missing image/construction fields resolve to empty strings");
    check(empty.level_images == std::vector<std::string>({""}),
          "default max_level 1 yields one empty resolved level entry");
    check(empty.level_construction_images == std::vector<std::string>({""}),
          "default max_level 1 yields one empty construction entry");

    const nlohmann::json config = {
        {"max_level", 2},
        {"image", "/images/b/foo.png"},
        {"level_images", {"/images/b/foo.png", ""}}
    };
    const resolved_images resolved = resolve_building_images(config, exists);
    check(resolved.level_images == std::vector<std::string>({
              "/images/b/foo.png", "/images/b/foo.png"
          }),
          "empty level_images string is treated as absent");

    const nlohmann::json overlong = {
        {"max_level", 2},
        {"image", "/images/b/foo.png"},
        {"level_images", {
            "/images/b/foo.png",
            "/images/b/bar.png",
            "/images/b/baz.png"
        }}
    };
    const resolved_images clamped = resolve_building_images(overlong, exists);
    check(clamped.level_images.size() == 2 &&
              clamped.level_images[1] == "/images/b/bar.png",
          "authored entries beyond max_level are ignored");
}

void test_filesystem_path_mapping() {
    const std::filesystem::path work =
        std::filesystem::temp_directory_path() / "building_images_test_fixture";
    std::error_code error;
    std::filesystem::remove_all(work, error);
    const std::filesystem::path images_dir = work / "images";
    const std::filesystem::path building_dir =
        images_dir / "manor" / "buildings";
    std::filesystem::create_directories(building_dir, error);
    {
        std::ofstream file(building_dir / "foo.png", std::ios::binary);
        file << "png";
    }
    {
        std::ofstream outside(work / "outside.png", std::ios::binary);
        outside << "png";
    }

    const std::string images_dir_text = images_dir.string();
    check(building_images::served_image_exists(
              "/images/manor/buildings/foo.png", images_dir_text),
          "served /images path maps to an existing file");
    check(!building_images::served_image_exists(
              "/images/manor/buildings/missing.png", images_dir_text),
          "missing file is not reported as existing");
    check(!building_images::served_image_exists(
              "/images/../outside.png", images_dir_text),
          "traversal escaping images_dir is rejected");
    check(!building_images::served_image_exists(
              "/api/avatar/1.png", images_dir_text),
          "non-/images path is rejected");
    check(!building_images::served_image_exists(
              "/images/manor\\buildings\\foo.png", images_dir_text),
          "backslash path is rejected");

    const nlohmann::json config = {
        {"max_level", 2},
        {"image", "/images/manor/buildings/foo.png"},
        {"level_images", {
            "/images/manor/buildings/foo.png",
            "/images/manor/buildings/foo.png"
        }}
    };
    nlohmann::json client_config = config;
    building_images::prepare_client_building_config(client_config, images_dir_text);
    check(client_config["image"] == "/images/manor/buildings/foo.png",
          "prepared client config preserves baseline image");
    check(client_config["level_images"].is_array() &&
              client_config["level_images"].size() == 2,
          "prepared client config contains dense level_images");
    check(client_config["level_construction_images"] ==
              nlohmann::json::array({"/images/manor/buildings/foo.png",
                                     "/images/manor/buildings/foo.png"}),
          "missing derived construction falls back to completed image");

    std::filesystem::remove_all(work, error);
}

}  // namespace

int main() {
    test_level_images_and_extension_independent_construction();
    test_extension_precedence();
    test_explicit_construction_and_distinct_level_art();
    test_explicit_construction_without_level_images();
    test_degenerate_configs();
    test_filesystem_path_mapping();

    if (failures != 0) {
        std::cerr << "building_images_test: " << failures << " failure(s)" << std::endl;
        return 1;
    }
    std::cout << "building_images_test: PASS" << std::endl;
    return 0;
}
