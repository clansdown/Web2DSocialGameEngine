#include "TowerDefenseSpawn.hpp"

#include <cmath>
#include <iostream>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
    if (condition) return;
    std::cerr << "td_spawn_selector_test: FAIL: " << message << std::endl;
    ++failures;
}

bool near(double a, double b, double epsilon = 0.01) {
    return std::fabs(a - b) <= epsilon;
}

json make_map() {
    json paths = json::array();
    paths.push_back({
        {"id", "p1"},
        {"waypoints", json::array({
            {{"x", 0.0}, {"y", 0.0}},
            {{"x", 0.1}, {"y", 0.0}}
        })}
    });
    paths.push_back({
        {"id", "p2"},
        {"waypoints", json::array({
            {{"x", 0.0}, {"y", 0.0}},
            {{"x", 0.2}, {"y", 0.0}}
        })}
    });
    paths.push_back({
        {"id", "p3"},
        {"waypoints", json::array({
            {{"x", 0.0}, {"y", 0.0}},
            {{"x", 0.1}, {"y", 0.0}},
            {{"x", 0.1}, {"y", 0.1}}
        })}
    });
    return {
        {"spawn_points", json::array({
            {{"id", "sp1"}, {"x", 0.0}, {"y", 0.0},
             {"target_path_id", "p1"}, {"priority", 0}},
            {{"id", "sp2"}, {"x", 0.0}, {"y", 0.0},
             {"target_path_id", "p2"}, {"priority", 100}},
            {{"id", "sp3"}, {"x", 0.0}, {"y", 0.0},
             {"target_path_id", "p3"}, {"priority", 0}}
        })},
        {"paths", paths}
    };
}

void test_context_lengths() {
    const td_spawn_context context = build_td_spawn_context(make_map());
    check(context.spawn_points.size() == 3, "context keeps 3 spawn points");
    check(context.path_lengths_px.size() == 3, "context has 3 path lengths");
    check(context.path_lengths_px[0] && near(*context.path_lengths_px[0], 140.0),
          "p1 board-space length is 140");
    check(context.path_lengths_px[1] && near(*context.path_lengths_px[1], 280.0),
          "p2 board-space length is 280");
    check(context.path_lengths_px[2] && near(*context.path_lengths_px[2], 218.0),
          "p3 board-space length is 140 + 78");
}

void test_missing_geometry() {
    json map = make_map();
    map["spawn_points"][0]["target_path_id"] = "missing";
    map["spawn_points"][1].erase("target_path_id");
    map["spawn_points"][2]["target_path_id"] = "p_empty";
    map["paths"].push_back({{"id", "p_empty"}, {"waypoints", json::array()}});
    const td_spawn_context context = build_td_spawn_context(map);
    for (const auto& length : context.path_lengths_px) {
        check(!length.has_value(), "unusable path gives no length");
    }
}

void test_parse_selectors() {
    check(parse_td_spawn_point_selector(json::object())->kind ==
              td_spawn_point_selector_kind::automatic,
          "absent spawn_point is automatic");
    const auto numeric = parse_td_spawn_point_selector({{"spawn_point", 2}});
    check(numeric && numeric->kind == td_spawn_point_selector_kind::numeric_index &&
              numeric->one_based_index == 2,
          "positive integer parses as numeric selector");
    check(parse_td_spawn_point_selector({{"spawn_point", 0}}) == std::nullopt,
          "zero is rejected");
    check(parse_td_spawn_point_selector({{"spawn_point", -1}}) == std::nullopt,
          "negative is rejected");
    check(parse_td_spawn_point_selector({{"spawn_point", 1.5}}) == std::nullopt,
          "float is rejected");
    check(parse_td_spawn_point_selector({{"spawn_point", true}}) == std::nullopt,
          "boolean is rejected");
    check(parse_td_spawn_point_selector({{"spawn_point", "nearest"}}) == std::nullopt,
          "unknown string is rejected");
    const auto named = parse_td_spawn_point_selector({{"spawn_point", "longest"}});
    check(named && named->kind == td_spawn_point_selector_kind::longest,
          "longest parses as named selector");
    check(parse_td_spawn_point_selector(
              {{"spawn_point", "first"}, {"spawn_point_mode", "each"}}) ==
              std::nullopt,
          "selector plus each is rejected");
}

void test_resolution() {
    const td_spawn_context context = build_td_spawn_context(make_map());
    check(resolve_td_spawn_selector_index(
              context, {td_spawn_point_selector_kind::numeric_index, 1}) == 0,
          "numeric 1 resolves to index 0");
    check(resolve_td_spawn_selector_index(
              context, {td_spawn_point_selector_kind::numeric_index, 99}) == 2,
          "numeric above count clamps to last");
    check(resolve_td_spawn_selector_index(
              context, {td_spawn_point_selector_kind::first, 0}) == 0,
          "first resolves to index 0");
    check(resolve_td_spawn_selector_index(
              context, {td_spawn_point_selector_kind::last, 0}) == 2,
          "last resolves to last index");
    check(resolve_td_spawn_selector_index(
              context, {td_spawn_point_selector_kind::shortest, 0}) == 0,
          "shortest resolves to p1");
    check(resolve_td_spawn_selector_index(
              context, {td_spawn_point_selector_kind::longest, 0}) == 1,
          "longest resolves to p2");

    td_spawn_context tied;
    tied.spawn_points = json::array({json::object(), json::object(), json::object()});
    tied.path_lengths_px = {100.0, 100.0, 100.0};
    check(resolve_td_spawn_selector_index(
              tied, {td_spawn_point_selector_kind::shortest, 0}) == 0,
          "shortest tie picks lowest index");
    check(resolve_td_spawn_selector_index(
              tied, {td_spawn_point_selector_kind::longest, 0}) == 0,
          "longest tie picks lowest index");

    td_spawn_context no_paths;
    no_paths.spawn_points = json::array({json::object(), json::object()});
    no_paths.path_lengths_px = {std::nullopt, std::nullopt};
    check(resolve_td_spawn_selector_index(
              no_paths, {td_spawn_point_selector_kind::shortest, 0}) == 0,
          "shortest falls back to first");
    check(resolve_td_spawn_selector_index(
              no_paths, {td_spawn_point_selector_kind::longest, 0}) == 1,
          "longest falls back to last");

    td_spawn_context empty;
    check(resolve_td_spawn_selector_index(
              empty, {td_spawn_point_selector_kind::first, 0}) == -1,
          "empty map resolves -1");
}

void test_allocator() {
    const td_spawn_context context = build_td_spawn_context(make_map());
    std::mt19937 rng(1234);

    td_spawn_point_allocator pinned_allocator;
    td_spawn_point_allocator_init(pinned_allocator, context);
    const auto pinned = assign_td_group_spawn_points(
        pinned_allocator,
        {td_spawn_point_selector_kind::numeric_index, 2},
        false, rng);
    check(pinned && pinned->size() == 1 && (*pinned)[0] == 1,
          "pinned group emits on its resolved point");
    check(pinned_allocator.use_counts[1] == 1,
          "pinned group increments the chosen use count");

    const auto automatic = assign_td_group_spawn_points(
        pinned_allocator, {}, false, rng);
    check(automatic && automatic->size() == 1 && (*automatic)[0] != 1,
          "automatic single picks a current minimum, not the pinned point");

    td_spawn_point_allocator each_allocator;
    td_spawn_point_allocator_init(each_allocator, context);
    const auto each = assign_td_group_spawn_points(
        each_allocator, {}, true, rng);
    check(each && *each == std::vector<int>({0, 1, 2}),
          "each emits every point in array order");
    check(each_allocator.use_counts == std::vector<int>({1, 1, 1}),
          "each increments every use count");

    check(assign_td_group_spawn_points(
              each_allocator,
              {td_spawn_point_selector_kind::first, 0},
              true, rng) == std::nullopt,
          "assign rejects selector plus each");

    td_spawn_point_allocator priority_allocator;
    td_spawn_point_allocator_init(priority_allocator, context);
    std::mt19937 priority_rng(5);
    const int priority_pick =
        td_alloc_spawn_point_single_index(priority_allocator, priority_rng);
    check(priority_pick == 1,
          "priority weight breaks a least-used tie");

    td_spawn_context empty;
    td_spawn_point_allocator empty_allocator;
    td_spawn_point_allocator_init(empty_allocator, empty);
    const auto no_points = assign_td_group_spawn_points(
        empty_allocator,
        {td_spawn_point_selector_kind::first, 0},
        false, rng);
    check(no_points && no_points->empty(),
          "no map points yields an empty assignment");
}

}  // namespace

int main() {
    test_context_lengths();
    test_missing_geometry();
    test_parse_selectors();
    test_resolution();
    test_allocator();
    if (failures > 0) {
        std::cerr << "td_spawn_selector_test: " << failures
                  << " failure(s)" << std::endl;
        return 1;
    }
    std::cout << "td_spawn_selector_test: all checks passed" << std::endl;
    return 0;
}
