// Port of the parts of Minecraft Java 1.20.1 world generation that the Cosmic Horizons Moon and
// Mars use (NoiseBasedChunkGenerator, NoiseChunk, DensityFunctions, CubicSpline, Climate,
// BiomeManager, SurfaceSystem, SurfaceRules, OreFeature and the placement modifiers), plus the
// Cosmic Horizons crater density function, moon spikes and boiled-field bubbles (MoonCraterDensityFunction.java,
// MoonSpikesFeature.java, RandomlyOpenedBubblesFeature.java; CC BY-NC-SA 4.0, (c) GHO__ST).
#include "worldgen/Terrain.h"

#include "worldgen/Noise.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <numbers>
#include <optional>
#include <set>
#include <unordered_map>

namespace cosmos::worldgen {
namespace {
using json = nlohmann::json;

double lerp(double t, double a, double b) { return a + t * (b - a); }
double clampedMap(double value, double from, double to, double a, double b) {
    const double t = (value - from) / (to - from);
    return t < 0 ? a : t > 1 ? b : lerp(t, a, b);
}
// Mth.sin: Minecraft's table sine, which ore shapes use.
float tableSin(float value) {
    const int index = int(value * 10430.378f) & 0xffff;
    return float(std::sin(double(index) * std::numbers::pi * 2.0 / 65536.0));
}
std::string withNamespace(std::string name) { return name.find(':') == std::string::npos ? "minecraft:" + name : name; }
std::string blockName(json const& state) {
    std::string name = withNamespace(state.value("Name", "minecraft:air"));
    if (const auto it = state.find("Properties"); it != state.end() && it->is_object() && !it->empty()) {
        name += '[';
        bool first = true;
        for (const auto& [key, value] : it->items()) name += (first ? "" : ",") + key + "=" + value.get<std::string>(), first = false;
        name += ']';
    }
    return name;
}

// A density function tree, flattened into nodes.
struct Node {
    enum class Kind { Constant, Add, Mul, Min, Max, Clamp, Abs, Square, Cube, HalfNegative, QuarterNegative, Squeeze, Gradient, Noise, Spline, Cache2d, FlatCache, Interpolated, Pass, Crater } kind{};
    double a{}, b{}, c{}, d{}; // Constant value, clamp range, gradient (fromY, toY, fromValue, toValue), noise scales.
    int left = -1, right = -1;
    int noise = -1;
    int slot = -1; // FlatCache, Interpolated and Crater: per-chunk cache slot.
    int range = 0;
    struct Point {
        float location, value, derivative;
    };
    std::vector<Point> spline;

    static Node make(Kind kind, double a = 0, double b = 0, double c = 0, double d = 0) {
        Node node;
        node.kind = kind, node.a = a, node.b = b, node.c = c, node.d = d;
        return node;
    }
};

// Climate parameter: a point or a range, quantized like Climate.quantizeCoord.
struct Parameter {
    std::int64_t min, max;
    std::int64_t distance(std::int64_t value) const { return value > max ? value - max : (min > value ? min - value : 0); }
};
std::int64_t quantize(float value) { return std::int64_t(value * 10000.0f); }
Parameter parameter(json const& value) {
    if (value.is_array()) return {quantize(value[0].get<float>()), quantize(value[1].get<float>())};
    if (value.is_object()) return {quantize(value.value("min", 0.0f)), quantize(value.value("max", 0.0f))};
    const auto q = quantize(value.get<float>());
    return {q, q};
}

struct Anchor {
    enum class Kind { Absolute, AboveBottom, BelowTop } kind{};
    int value{};
};

// Surface rules: conditions and rules in one list of nodes.
struct Rule {
    enum class Kind { Sequence, Condition, Block, VerticalGradient, StoneDepth, AbovePreliminary, NoiseThreshold, YAbove, Biome, Not, Hole, Steep, Water } kind{};
    std::vector<int> children; // Sequence: rules. Condition: [condition, rule]. Not: [condition].
    std::uint16_t block{};
    Anchor low{}, high{};
    int random = -1; // Vertical gradient: random factory.
    int noise = -1;
    double min{}, max{};
    int offset{};
    bool ceiling{}, addSurfaceDepth{}, addStoneDepth{};
    int secondaryRange{};
    int multiplier{};
    std::vector<std::uint8_t> biomes;
};

struct HeightProvider {
    enum class Kind { Uniform, BiasedToBottom, Constant } kind{};
    Anchor min{}, max{};
    int inner = 1;
};

struct Placed {
    std::string name;
    enum class Kind { Ore, Spikes, Bubbles, Unknown } feature{};
    // Ore.
    int size{};
    float discard{};
    struct Target {
        std::vector<std::uint16_t> matches;
        std::uint16_t state;
    };
    std::vector<Target> targets;
    // Placement, in order.
    struct Step {
        enum class Kind { Count, InSquare, Height, Heightmap, Biome, RarityFilter } kind{};
        int count{};
        HeightProvider height{};
    };
    std::vector<Step> steps;
};
}

struct Terrain::Data {
    std::int64_t seed{};
    std::string dimension;
    std::vector<std::string> palette{"minecraft:air"};
    std::unordered_map<std::string, std::uint16_t> paletteIndex{{"minecraft:air", 0}};
    std::vector<std::string> biomeNames;

    std::vector<NoiseSettings> noiseSettings;
    std::vector<std::unique_ptr<NormalNoise>> noises;
    std::map<std::string, int> noiseByName;
    std::vector<Node> nodes;
    std::map<std::string, int> functionByName;
    int slots = 0;

    int minY{}, height{}, cellWidth{}, cellHeight{};
    int contextBottom{}, contextHeight{}; // WorldGenerationContext, for vertical anchors.
    std::uint16_t defaultBlock{}, defaultFluid{}, lava{};
    int seaLevel{};
    int finalDensity = -1, initialDensity = -1;
    int temperature = -1, humidity = -1, continents = -1, erosion = -1, depth = -1, weirdness = -1;

    struct BiomePoint {
        std::array<Parameter, 6> parameters;
        std::int64_t offset;
        std::uint8_t biome;
    };
    std::vector<BiomePoint> biomePoints;
    std::int64_t zoomSeed{};

    std::vector<Rule> rules;
    int surfaceRule = -1;
    std::vector<RandomFactory> randomFactories;
    std::optional<RandomFactory> random;
    int surfaceNoise = -1, secondaryNoise = -1;

    std::vector<Placed> features;
    std::vector<std::vector<int>> steps;                   // Feature indices per decoration step, in global order.
    std::vector<std::vector<std::vector<int>>> biomeLists; // Per biome, per step, in the biome's order.
    std::vector<std::set<int>> biomeFeatures;              // Per biome, all steps.
    std::map<std::string, std::vector<std::uint16_t>> tags;
    std::uint16_t spikeBlocks[2][3]{}, bubbleBlocks[3]{}, magma{}, basaltIronOre{};
    std::vector<std::uint16_t> bubbleSurface;

    std::filesystem::path root;
    std::vector<std::string>* problems{};

    std::uint16_t block(std::string const& name) {
        auto [it, added] = paletteIndex.try_emplace(name, std::uint16_t(palette.size()));
        if (added) palette.push_back(name);
        return it->second;
    }
    std::optional<json> read(std::filesystem::path const& relative) {
        std::ifstream in(root / relative, std::ios::binary);
        if (!in) {
            problems->push_back("missing " + relative.generic_string());
            return std::nullopt;
        }
        auto value = json::parse(in, nullptr, false, true);
        if (value.is_discarded()) {
            problems->push_back("invalid JSON in " + relative.generic_string());
            return std::nullopt;
        }
        return value;
    }
    static std::filesystem::path resource(std::string const& id, char const* folder) {
        const auto colon = id.find(':');
        return std::filesystem::path(folder) / (id.substr(colon == std::string::npos ? 0 : colon + 1) + ".json");
    }

    int noiseNamed(std::string id) {
        id = withNamespace(id);
        if (const auto it = noiseByName.find(id); it != noiseByName.end()) return it->second;
        NoiseSettings settings;
        if (id == "minecraft:surface") settings = {-6, {1, 1, 1}};
        else if (id == "minecraft:surface_secondary") settings = {-6, {1, 1, 0, 1}};
        else if (auto file = read(resource(id, "worldgen/noise"))) {
            settings.firstOctave = file->value("firstOctave", 0);
            for (const auto& amplitude : file->value("amplitudes", json::array())) settings.amplitudes.push_back(amplitude.get<double>());
        }
        if (settings.amplitudes.empty()) {
            problems->push_back("noise " + id + " has no octaves");
            settings.amplitudes = {0, 1};
        }
        const int index = int(noises.size());
        noises.push_back(std::make_unique<NormalNoise>(random->named(id), settings));
        noiseByName[id] = index;
        return index;
    }

    int add(Node node) {
        nodes.push_back(std::move(node));
        return int(nodes.size()) - 1;
    }
    int function(json const& value) {
        if (value.is_number()) return add(Node::make(Node::Kind::Constant, value.get<double>()));
        if (value.is_string()) {
            const auto id = withNamespace(value.get<std::string>());
            if (const auto it = functionByName.find(id); it != functionByName.end()) return it->second;
            const auto file = read(resource(id, "worldgen/density_function"));
            const int index = file ? function(*file) : add(Node::make(Node::Kind::Constant));
            functionByName[id] = index;
            return index;
        }
        const auto type = withNamespace(value.value("type", ""));
        const auto child = [&](char const* key) { return function(value.contains(key) ? value[key] : json(0)); };
        Node node;
        using K = Node::Kind;
        if (type == "minecraft:add" || type == "minecraft:mul" || type == "minecraft:min" || type == "minecraft:max") {
            node.kind = type == "minecraft:add" ? K::Add : type == "minecraft:mul" ? K::Mul : type == "minecraft:min" ? K::Min : K::Max;
            node.left = child("argument1"), node.right = child("argument2");
        } else if (type == "minecraft:clamp") {
            node = Node::make(K::Clamp, value.value("min", 0.0), value.value("max", 0.0));
            node.left = child("input");
        } else if (type == "minecraft:abs" || type == "minecraft:square" || type == "minecraft:cube" || type == "minecraft:half_negative" ||
                   type == "minecraft:quarter_negative" || type == "minecraft:squeeze") {
            node.kind = type == "minecraft:abs" ? K::Abs : type == "minecraft:square" ? K::Square : type == "minecraft:cube" ? K::Cube
                      : type == "minecraft:half_negative" ? K::HalfNegative : type == "minecraft:quarter_negative" ? K::QuarterNegative : K::Squeeze;
            node.left = child("argument");
        } else if (type == "minecraft:y_clamped_gradient") {
            node = Node::make(K::Gradient, value.value("from_y", 0.0), value.value("to_y", 1.0), value.value("from_value", 0.0), value.value("to_value", 0.0));
        } else if (type == "minecraft:noise") {
            node = Node::make(K::Noise, value.value("xz_scale", 1.0), value.value("y_scale", 1.0));
            node.noise = noiseNamed(value.value("noise", ""));
        } else if (type == "minecraft:spline") {
            node.kind = K::Spline;
            const auto& spline = value["spline"];
            node.left = function(spline["coordinate"]);
            for (const auto& point : spline["points"]) {
                if (!point["value"].is_number()) problems->push_back("nested splines are not supported");
                node.spline.push_back({point.value("location", 0.0f), point["value"].is_number() ? point["value"].get<float>() : 0.0f, point.value("derivative", 0.0f)});
            }
        } else if (type == "minecraft:cache_2d" || type == "minecraft:cache_once" || type == "minecraft:cache_all_in_cell" || type == "minecraft:blend_density") {
            node.kind = type == "minecraft:cache_2d" ? K::Cache2d : K::Pass;
            node.left = child("argument");
        } else if (type == "minecraft:flat_cache" || type == "minecraft:interpolated") {
            node.kind = type == "minecraft:flat_cache" ? K::FlatCache : K::Interpolated;
            node.left = child("argument");
            node.slot = slots++;
        } else if (type == "cosmos:moon_crater") {
            node = Node::make(K::Crater, double(value.value("threshold", 1.0f)));
            node.range = value.value("range", 1);
            node.left = child("input");
            node.slot = slots++;
        } else if (type == "minecraft:constant") {
            node = Node::make(K::Constant, value.value("argument", 0.0));
        } else {
            problems->push_back("unsupported density function " + type);
            node.kind = K::Constant;
        }
        return add(std::move(node));
    }

    Anchor anchor(json const& value) {
        if (value.contains("absolute")) return {Anchor::Kind::Absolute, value["absolute"].get<int>()};
        if (value.contains("above_bottom")) return {Anchor::Kind::AboveBottom, value["above_bottom"].get<int>()};
        if (value.contains("below_top")) return {Anchor::Kind::BelowTop, value["below_top"].get<int>()};
        problems->push_back("unknown vertical anchor");
        return {};
    }
    int resolve(Anchor anchor) const {
        switch (anchor.kind) {
        case Anchor::Kind::AboveBottom: return contextBottom + anchor.value;
        case Anchor::Kind::BelowTop: return contextHeight - 1 + contextBottom - anchor.value;
        default: return anchor.value;
        }
    }
    std::uint8_t biomeNamed(std::string const& name) {
        const auto it = std::find(biomeNames.begin(), biomeNames.end(), withNamespace(name));
        if (it != biomeNames.end()) return std::uint8_t(it - biomeNames.begin());
        biomeNames.push_back(withNamespace(name));
        return std::uint8_t(biomeNames.size() - 1);
    }

    int rule(json const& value) {
        const auto type = withNamespace(value.value("type", ""));
        Rule result;
        using K = Rule::Kind;
        if (type == "minecraft:sequence") {
            result.kind = K::Sequence;
            for (const auto& item : value["sequence"]) result.children.push_back(rule(item));
        } else if (type == "minecraft:condition") {
            result.kind = K::Condition;
            result.children = {rule(value["if_true"]), rule(value["then_run"])};
        } else if (type == "minecraft:block") {
            result.kind = K::Block;
            result.block = block(blockName(value["result_state"]));
        } else if (type == "minecraft:vertical_gradient") {
            result.kind = K::VerticalGradient;
            result.low = anchor(value["true_at_and_below"]), result.high = anchor(value["false_at_and_above"]);
            Random named = random->named(withNamespace(value.value("random_name", "")));
            randomFactories.emplace_back(named);
            result.random = int(randomFactories.size()) - 1;
        } else if (type == "minecraft:stone_depth") {
            result.kind = K::StoneDepth;
            result.offset = value.value("offset", 0), result.ceiling = value.value("surface_type", "floor") == "ceiling";
            result.addSurfaceDepth = value.value("add_surface_depth", false), result.secondaryRange = value.value("secondary_depth_range", 0);
        } else if (type == "minecraft:above_preliminary_surface") {
            result.kind = K::AbovePreliminary;
        } else if (type == "minecraft:noise_threshold") {
            result.kind = K::NoiseThreshold;
            result.noise = noiseNamed(value.value("noise", "")), result.min = value.value("min_threshold", 0.0), result.max = value.value("max_threshold", 0.0);
        } else if (type == "minecraft:y_above") {
            result.kind = K::YAbove;
            result.low = anchor(value["anchor"]), result.multiplier = value.value("surface_depth_multiplier", 0), result.addStoneDepth = value.value("add_stone_depth", false);
        } else if (type == "minecraft:biome") {
            result.kind = K::Biome;
            for (const auto& name : value["biome_is"]) result.biomes.push_back(biomeNamed(name.get<std::string>()));
        } else if (type == "minecraft:not") {
            result.kind = K::Not;
            result.children = {rule(value["invert"])};
        } else {
            problems->push_back("unsupported surface rule " + type);
            result.kind = K::Sequence;
        }
        rules.push_back(std::move(result));
        return int(rules.size()) - 1;
    }

    std::vector<std::uint16_t> blockList(std::string const& tag) {
        if (const auto it = tags.find(tag); it != tags.end()) return it->second;
        std::vector<std::uint16_t> list;
        const auto colon = tag.find(':');
        if (auto file = read(std::filesystem::path("tags/blocks") / (tag.substr(colon + 1) + ".json")))
            for (const auto& name : file->value("values", json::array())) list.push_back(block(withNamespace(name.get<std::string>())));
        return tags[tag] = list;
    }

    int placedFeature(std::string const& id) {
        for (std::size_t i = 0; i < features.size(); ++i)
            if (features[i].name == id) return int(i);
        Placed placed;
        placed.name = id;
        if (auto file = read(resource(id, "worldgen/placed_feature"))) {
            const auto configured = file->value("feature", "");
            if (auto feature = read(resource(configured, "worldgen/configured_feature"))) {
                const auto type = withNamespace(feature->value("type", ""));
                const auto& config = (*feature)["config"];
                if (type == "minecraft:ore") {
                    placed.feature = Placed::Kind::Ore;
                    placed.size = config.value("size", 0), placed.discard = config.value("discard_chance_on_air_exposure", 0.0f);
                    for (const auto& target : config["targets"]) {
                        const auto& test = target["target"];
                        Placed::Target entry{.matches = {}, .state = block(blockName(target["state"]))};
                        const auto kind = withNamespace(test.value("predicate_type", ""));
                        if (kind == "minecraft:blockstate_match" || kind == "minecraft:block_match")
                            entry.matches = {block(kind == "minecraft:block_match" ? withNamespace(test.value("block", "")) : blockName(test["block_state"]))};
                        else if (kind == "minecraft:tag_match") entry.matches = blockList(test.value("tag", ""));
                        else problems->push_back("unsupported ore target " + kind);
                        placed.targets.push_back(std::move(entry));
                    }
                } else if (type == "cosmos:moon_spikes") placed.feature = Placed::Kind::Spikes;
                else if (type == "cosmos:randomly_opened_bubbles") placed.feature = Placed::Kind::Bubbles;
                else problems->push_back("unsupported feature " + type);
            }
            for (const auto& step : (*file)["placement"]) {
                const auto type = withNamespace(step.value("type", ""));
                Placed::Step entry;
                if (type == "minecraft:count") entry = {Placed::Step::Kind::Count, step["count"].is_number() ? step["count"].get<int>() : 1};
                else if (type == "minecraft:in_square") entry.kind = Placed::Step::Kind::InSquare;
                else if (type == "minecraft:biome") entry.kind = Placed::Step::Kind::Biome;
                else if (type == "minecraft:heightmap") entry.kind = Placed::Step::Kind::Heightmap;
                else if (type == "minecraft:height_range") {
                    entry.kind = Placed::Step::Kind::Height;
                    const auto& height = step["height"];
                    const auto kind = withNamespace(height.value("type", "minecraft:uniform"));
                    const auto& range = height.contains("value") ? height["value"] : height;
                    entry.height = {kind == "minecraft:biased_to_bottom" ? HeightProvider::Kind::BiasedToBottom : HeightProvider::Kind::Uniform,
                                    anchor(range["min_inclusive"]), anchor(range["max_inclusive"]), range.value("inner", 1)};
                } else {
                    problems->push_back("unsupported placement " + type);
                    continue;
                }
                placed.steps.push_back(entry);
            }
        }
        features.push_back(std::move(placed));
        return int(features.size()) - 1;
    }

    void addFeature(std::size_t biome, std::size_t step, std::string const& id) {
        if (biome >= biomeLists.size()) return;
        auto& lists = biomeLists[biome];
        if (lists.size() <= step) lists.resize(step + 1);
        lists[step].push_back(placedFeature(withNamespace(id)));
    }

    // FeatureSorter.buildFeaturesPerStep: one order for every biome's features, which gives each
    // feature its random seed.
    void sortFeatures() {
        struct Key {
            int step, index;
            auto operator<=>(Key const&) const = default;
        };
        std::map<int, int> firstSeen;
        std::map<Key, std::set<Key>> graph;
        std::map<Key, int> featureOf;
        std::size_t stepCount = 0;
        for (const auto& lists : biomeLists) {
            stepCount = std::max(stepCount, lists.size());
            std::vector<Key> order;
            for (std::size_t step = 0; step < lists.size(); ++step)
                for (int feature : lists[step]) {
                    const auto seen = firstSeen.try_emplace(feature, int(firstSeen.size())).first->second;
                    const Key key{int(step), seen};
                    featureOf[key] = feature;
                    order.push_back(key);
                }
            for (std::size_t i = 0; i < order.size(); ++i) {
                auto& next = graph[order[i]];
                if (i + 1 < order.size()) next.insert(order[i + 1]);
            }
        }
        std::set<Key> done, path;
        std::vector<Key> sorted;
        const auto visit = [&](auto& self, Key key) -> bool {
            if (done.contains(key)) return false;
            if (path.contains(key)) return true;
            path.insert(key);
            if (const auto it = graph.find(key); it != graph.end())
                for (const auto& next : it->second)
                    if (self(self, next)) return true;
            path.erase(key);
            done.insert(key);
            sorted.push_back(key);
            return false;
        };
        for (const auto& [key, next] : graph)
            if (!done.contains(key) && visit(visit, key)) {
                problems->push_back("feature order has a cycle");
                break;
            }
        std::reverse(sorted.begin(), sorted.end());
        steps.assign(stepCount, {});
        for (const auto& key : sorted) steps[std::size_t(key.step)].push_back(featureOf[key]);
        biomeFeatures.assign(biomeNames.size(), {});
        for (std::size_t b = 0; b < biomeLists.size(); ++b)
            for (const auto& list : biomeLists[b]) biomeFeatures[b].insert(list.begin(), list.end());
    }
};

namespace {
// Everything worked out for one chunk: caches, as NoiseChunk keeps them.
class ChunkWork {
public:
    ChunkWork(Terrain::Data const& data, int chunkX, int chunkZ)
        : data(data), blockX(chunkX * 16), blockZ(chunkZ * 16), cells((data.height / data.cellHeight) + 1), slots(std::size_t(data.slots)),
          offsets(std::size_t(gridSize), {NAN, 0, 0}), noiseBiomes(std::size_t(gridSize), 255) {}

    double density(int node, int x, int y, int z) {
        const auto& n = data.nodes[std::size_t(node)];
        using K = Node::Kind;
        switch (n.kind) {
        case K::Constant: return n.a;
        case K::Add: return density(n.left, x, y, z) + density(n.right, x, y, z);
        case K::Mul: {
            const double first = density(n.left, x, y, z);
            return first == 0 ? 0 : first * density(n.right, x, y, z);
        }
        case K::Min: return std::min(density(n.left, x, y, z), density(n.right, x, y, z));
        case K::Max: return std::max(density(n.left, x, y, z), density(n.right, x, y, z));
        case K::Clamp: return std::clamp(density(n.left, x, y, z), n.a, n.b);
        case K::Abs: return std::abs(density(n.left, x, y, z));
        case K::Square: {
            const double v = density(n.left, x, y, z);
            return v * v;
        }
        case K::Cube: {
            const double v = density(n.left, x, y, z);
            return v * v * v;
        }
        case K::HalfNegative: {
            const double v = density(n.left, x, y, z);
            return v > 0 ? v : v * 0.5;
        }
        case K::QuarterNegative: {
            const double v = density(n.left, x, y, z);
            return v > 0 ? v : v * 0.25;
        }
        case K::Squeeze: {
            const double v = std::clamp(density(n.left, x, y, z), -1.0, 1.0);
            return v / 2 - v * v * v / 24;
        }
        case K::Gradient: return clampedMap(y, n.a, n.b, n.c, n.d);
        case K::Noise: return data.noises[std::size_t(n.noise)]->at(x * n.a, y * n.b, z * n.a);
        case K::Spline: return spline(n, float(density(n.left, x, y, z)));
        case K::Cache2d:
        case K::Pass: return density(n.left, x, y, z);
        case K::FlatCache: return flat(n, x, y, z);
        case K::Interpolated: return interpolated(n, x, y, z);
        case K::Crater: return crater(n, x, z);
        }
        return 0;
    }

    // Whether the density is above zero. Only the sign decides a block, so the second half of a
    // min or max is skipped when the first settles it.
    bool positive(int node, int x, int y, int z) {
        const auto& n = data.nodes[std::size_t(node)];
        if (n.kind == Node::Kind::Min) return positive(n.left, x, y, z) && positive(n.right, x, y, z);
        if (n.kind == Node::Kind::Max) return positive(n.left, x, y, z) || positive(n.right, x, y, z);
        return density(node, x, y, z) > 0;
    }

    // Climate at a 4-block cell, and the biome it picks (Climate.ParameterList.findValue).
    std::uint8_t noiseBiome(int quartX, int quartY, int quartZ) {
        const int cell = gridIndex(quartX, quartY, quartZ);
        if (cell >= 0 && noiseBiomes[std::size_t(cell)] != 255) return noiseBiomes[std::size_t(cell)];
        const int x = quartX * 4, y = quartY * 4, z = quartZ * 4;
        const auto sample = [&](int node) { return node < 0 ? std::int64_t(0) : quantize(float(density(node, x, y, z))); };
        const std::int64_t target[6] = {sample(data.temperature), sample(data.humidity), sample(data.continents), sample(data.erosion), sample(data.depth),
                                        sample(data.weirdness)};
        std::int64_t best = INT64_MAX;
        std::uint8_t biome = 0;
        for (const auto& point : data.biomePoints) {
            std::int64_t fitness = point.offset * point.offset;
            for (int i = 0; i < 6; ++i) {
                const auto d = point.parameters[std::size_t(i)].distance(target[i]);
                fitness += d * d;
            }
            if (fitness < best) best = fitness, biome = point.biome;
        }
        if (cell >= 0) noiseBiomes[std::size_t(cell)] = biome;
        return biome;
    }

    // BiomeManager.getBiome: the noise biome of a nearby cell, picked with a seeded jitter.
    std::uint8_t biome(int x, int y, int z) {
        const auto key = std::tuple(x, y, z);
        if (lastBiome && std::get<0>(*lastBiome) == key) return std::get<1>(*lastBiome);
        const int i = x - 2, j = y - 2, k = z - 2;
        const int cellX = i >> 2, cellY = j >> 2, cellZ = k >> 2;
        const double fx = (i & 3) / 4.0, fy = (j & 3) / 4.0, fz = (k & 3) / 4.0;
        int best = 0;
        double bestDistance = INFINITY;
        for (int corner = 0; corner < 8; ++corner) {
            const bool ox = corner & 4, oy = corner & 2, oz = corner & 1;
            const double distance = fiddled(cellX + ox, cellY + oy, cellZ + oz, ox ? fx - 1 : fx, oy ? fy - 1 : fy, oz ? fz - 1 : fz);
            if (distance < bestDistance) bestDistance = distance, best = corner;
        }
        // The chunk's biome storage clamps cells to the dimension.
        const int quartY = std::clamp(cellY + bool(best & 2), TerrainChunk::minY / 4, (TerrainChunk::minY + TerrainChunk::height) / 4 - 1);
        const auto result = noiseBiome(cellX + bool(best & 4), quartY, cellZ + bool(best & 1));
        lastBiome = {key, result};
        return result;
    }

    int preliminarySurface(int x, int z) {
        const auto key = std::pair(x, z);
        if (const auto it = preliminary.find(key); it != preliminary.end()) return it->second;
        int level = INT32_MAX;
        const int qx = (x >> 2) << 2, qz = (z >> 2) << 2;
        for (int y = data.minY + data.height; y >= data.minY; y -= data.cellHeight)
            if (density(data.initialDensity, qx, y, qz) > 0.390625) {
                level = y;
                break;
            }
        return preliminary[key] = level;
    }

private:
    static std::int64_t lcg(std::int64_t seed, std::int64_t add) {
        return std::int64_t(std::uint64_t(seed) * (std::uint64_t(seed) * 6364136223846793005u + 1442695040888963407u) + std::uint64_t(add));
    }
    // The cells around the chunk that biome lookups touch, for the caches below.
    static constexpr int gridSide = 6, gridHeight = 98, gridSize = gridSide * gridSide * gridHeight;
    int gridIndex(int cellX, int cellY, int cellZ) const {
        const int x = cellX - (blockX >> 2) + 1, y = cellY + 17, z = cellZ - (blockZ >> 2) + 1;
        if (x < 0 || x >= gridSide || y < 0 || y >= gridHeight || z < 0 || z >= gridSide) return -1;
        return (y * gridSide + z) * gridSide + x;
    }
    double fiddled(int x, int y, int z, double dx, double dy, double dz) {
        const int cell = gridIndex(x, y, z);
        const auto offset = cell >= 0 && !std::isnan(offsets[std::size_t(cell)][0]) ? offsets[std::size_t(cell)] : cellOffset(x, y, z);
        if (cell >= 0) offsets[std::size_t(cell)] = offset;
        return (dz + offset[2]) * (dz + offset[2]) + (dy + offset[1]) * (dy + offset[1]) + (dx + offset[0]) * (dx + offset[0]);
    }
    std::array<double, 3> cellOffset(int x, int y, int z) const {
        std::int64_t seed = lcg(data.zoomSeed, x);
        seed = lcg(seed, y), seed = lcg(seed, z), seed = lcg(seed, x), seed = lcg(seed, y), seed = lcg(seed, z);
        const auto fiddle = [](std::int64_t value) { return ((double(((value >> 24) % 1024 + 1024) % 1024) / 1024.0) - 0.5) * 0.9; };
        const double ax = fiddle(seed);
        seed = lcg(seed, data.zoomSeed);
        const double ay = fiddle(seed);
        seed = lcg(seed, data.zoomSeed);
        const double az = fiddle(seed);
        return {ax, ay, az};
    }

    static double spline(Node const& n, float at) {
        const auto& p = n.spline;
        if (p.empty()) return 0;
        int i = -1;
        for (int k = 0; k < int(p.size()); ++k)
            if (at >= p[std::size_t(k)].location) i = k;
        const auto extend = [&](Node::Point const& point) { return point.derivative == 0 ? point.value : point.value + point.derivative * (at - point.location); };
        if (i < 0) return extend(p.front());
        if (i == int(p.size()) - 1) return extend(p.back());
        const auto& a = p[std::size_t(i)];
        const auto& b = p[std::size_t(i + 1)];
        const float t = (at - a.location) / (b.location - a.location);
        const float span = b.location - a.location;
        const float u = a.derivative * span - (b.value - a.value), v = -b.derivative * span + (b.value - a.value);
        return float(a.value + t * (b.value - a.value)) + t * (1.0f - t) * float(u + t * (v - u));
    }

    // FlatCache: values at the 4-block corners of the chunk, y = 0.
    double flat(Node const& n, int x, int y, int z) {
        const int qx = (x >> 2) - blockX / 4, qz = (z >> 2) - blockZ / 4;
        if (qx < 0 || qx > 4 || qz < 0 || qz > 4) return density(n.left, x, y, z);
        auto& slot = slots[std::size_t(n.slot)];
        if (slot.empty()) slot.assign(25, NAN);
        auto& value = slot[std::size_t(qz * 5 + qx)];
        if (std::isnan(value)) value = density(n.left, (x >> 2) << 2, 0, (z >> 2) << 2);
        return value;
    }

    // Cosmic Horizons' crater function: 1 at a crater center, falling to 0 at range cells away.
    double crater(Node const& n, int x, int z) {
        const auto hit = [&](int sx, int sz) { return density(n.left, sx, 0, sz) >= n.a; };
        const int r = n.range;
        const bool aligned = (x & 3) == 0 && (z & 3) == 0;
        const int qx = x >> 2, qz = z >> 2;
        const int ox = blockX / 4 - r, oz = blockZ / 4 - r, side = 5 + 2 * r;
        auto& slot = slots[std::size_t(n.slot)];
        const bool cached = aligned && qx - r >= ox && qz - r >= oz && qx + r < ox + side && qz + r < oz + side;
        if (cached && slot.empty()) {
            slot.resize(std::size_t(side * side));
            for (int i = 0; i < side; ++i)
                for (int k = 0; k < side; ++k) slot[std::size_t(k * side + i)] = hit((ox + i) * 4, (oz + k) * 4) ? 1 : 0;
        }
        int nearest = INT32_MAX;
        for (int dx = -r; dx <= r; ++dx)
            for (int dz = -r; dz <= r; ++dz) {
                const int d = dx * dx + dz * dz;
                if (d > r * r || d >= nearest) continue;
                const bool found = cached ? slot[std::size_t((qz + dz - oz) * side + (qx + dx - ox))] != 0 : hit(x + dx * 4, z + dz * 4);
                if (found) nearest = d;
            }
        return nearest == INT32_MAX ? 0 : 1 - double(nearest) / double(r * r);
    }

    double interpolated(Node const& n, int x, int y, int z) {
        const int lx = x - blockX, lz = z - blockZ;
        if (lx < 0 || lx > 15 || lz < 0 || lz > 15 || y < data.minY || y >= data.minY + data.height) return density(n.left, x, y, z);
        const int w = data.cellWidth, h = data.cellHeight, across = 16 / w + 1;
        auto& slot = slots[std::size_t(n.slot)];
        if (slot.empty()) slot.assign(std::size_t(across * across * cells), NAN);
        const auto corner = [&](int cx, int cy, int cz) {
            auto& value = slot[std::size_t((cy * across + cz) * across + cx)];
            if (std::isnan(value)) value = density(n.left, blockX + cx * w, data.minY + cy * h, blockZ + cz * w);
            return value;
        };
        const int cx = lx / w, cz = lz / w, cy = (y - data.minY) / h;
        const double fx = double(lx % w) / w, fy = double((y - data.minY) % h) / h, fz = double(lz % w) / w;
        // NoiseInterpolator: along y first, then x, then z.
        const auto plane = [&](int z) {
            return lerp(fx, lerp(fy, corner(cx, cy, z), corner(cx, cy + 1, z)), lerp(fy, corner(cx + 1, cy, z), corner(cx + 1, cy + 1, z)));
        };
        return lerp(fz, plane(cz), plane(cz + 1));
    }

    Terrain::Data const& data;
    int blockX, blockZ, cells;
    std::vector<std::vector<double>> slots;
    std::vector<std::array<double, 3>> offsets;
    std::vector<std::uint8_t> noiseBiomes;
    std::map<std::pair<int, int>, int> preliminary;
    std::optional<std::pair<std::tuple<int, int, int>, std::uint8_t>> lastBiome;
};

// Blocks of one chunk being generated, plus columns borrowed from neighbors.
struct Blocks {
    int chunkX, chunkZ;
    std::vector<std::uint16_t>& blocks;
    bool inside(int x, int y, int z) const {
        return (x >> 4) == chunkX && (z >> 4) == chunkZ && y >= TerrainChunk::minY && y < TerrainChunk::minY + TerrainChunk::height;
    }
    std::uint16_t get(int x, int y, int z) const { return inside(x, y, z) ? blocks[index(x, y, z)] : 0; }
    void set(int x, int y, int z, std::uint16_t block) {
        if (inside(x, y, z)) blocks[index(x, y, z)] = block;
    }
    static std::size_t index(int x, int y, int z) { return std::size_t(((y - TerrainChunk::minY) * 16 + (z & 15)) * 16 + (x & 15)); }
};

class Generator {
public:
    Generator(Terrain::Data const& data, int chunkX, int chunkZ) : data(data), chunkX(chunkX), chunkZ(chunkZ), work(data, chunkX, chunkZ) {}

    // Noise and surface for the whole chunk (or the given columns only).
    void terrain(std::vector<std::uint16_t>& blocks, int onlyX = -1, int onlyZ = -1) {
        blocks.assign(std::size_t(16 * 16 * TerrainChunk::height), 0);
        const int bx = chunkX * 16, bz = chunkZ * 16;
        const int bottom = std::max(data.minY, TerrainChunk::minY), top = std::min(data.minY + data.height, TerrainChunk::minY + TerrainChunk::height);
        for (int z = 0; z < 16; ++z)
            for (int x = 0; x < 16; ++x) {
                if (onlyX >= 0 && (x != onlyX || z != onlyZ)) continue;
                for (int y = bottom; y < top; ++y) {
                    std::uint16_t block = data.defaultBlock;
                    if (!work.positive(data.finalDensity, bx + x, y, bz + z)) block = y < std::min(-54, data.seaLevel) ? data.lava : (y < data.seaLevel ? data.defaultFluid : 0);
                    blocks[Blocks::index(x, y, z)] = block;
                }
                surface(blocks, x, z);
            }
    }

    std::uint8_t biome(int x, int y, int z) { return work.biome(x, y, z); }
    std::uint8_t noiseBiome(int qx, int qy, int qz) { return work.noiseBiome(qx, qy, qz); }

private:
    struct Context {
        int x, y, z;
        int stoneAbove, stoneBelow, waterHeight;
        int surfaceDepth;
        double secondary;
        int minSurface;
        std::vector<std::int8_t> noiseChecks; // Per rule: -1 not yet tested.
        std::optional<std::uint8_t> biome;
    };

    void surface(std::vector<std::uint16_t>& blocks, int lx, int lz) {
        const int x = chunkX * 16 + lx, z = chunkZ * 16 + lz;
        Context c{};
        c.x = x, c.z = z;
        c.noiseChecks.assign(data.rules.size(), -1);
        c.surfaceDepth = int(data.noises[std::size_t(data.surfaceNoise)]->at(x, 0, z) * 2.75 + 3.0 + data.random->at(x, 0, z).nextDouble() * 0.25);
        // Preliminary surface, bilinear between the 16-block grid (SurfaceRules.Context.getMinSurfaceLevel).
        const int cx = x >> 4, cz = z >> 4;
        const double c00 = work.preliminarySurface(cx * 16, cz * 16), c10 = work.preliminarySurface(cx * 16 + 16, cz * 16);
        const double c01 = work.preliminarySurface(cx * 16, cz * 16 + 16), c11 = work.preliminarySurface(cx * 16 + 16, cz * 16 + 16);
        const double fx = float(x & 15) / 16.0f, fz = float(z & 15) / 16.0f;
        const double level = lerp(fz, lerp(fx, c00, c10), lerp(fx, c01, c11));
        c.minSurface = int(std::clamp<std::int64_t>(std::int64_t(std::floor(level)) + c.surfaceDepth - 8, INT32_MIN, INT32_MAX));

        int top = TerrainChunk::minY - 1;
        for (int y = TerrainChunk::minY + TerrainChunk::height - 1; y >= TerrainChunk::minY; --y)
            if (blocks[Blocks::index(lx, y, lz)] != 0) {
                top = y;
                break;
            }
        const auto isStone = [&](std::uint16_t b) { return b != 0 && b != data.defaultFluid && b != data.lava; };
        int stoneAbove = 0, waterHeight = INT32_MIN, stoneBottom = INT32_MAX;
        for (int y = std::min(top + 1, TerrainChunk::minY + TerrainChunk::height - 1); y >= TerrainChunk::minY; --y) {
            const auto block = blocks[Blocks::index(lx, y, lz)];
            if (block == 0) {
                stoneAbove = 0, waterHeight = INT32_MIN;
                continue;
            }
            if (!isStone(block)) {
                if (waterHeight == INT32_MIN) waterHeight = y + 1;
                continue;
            }
            if (stoneBottom >= y) {
                stoneBottom = -2097152;
                for (int below = y - 1; below >= TerrainChunk::minY - 1; --below)
                    if (below < TerrainChunk::minY || !isStone(blocks[Blocks::index(lx, below, lz)])) {
                        stoneBottom = below + 1;
                        break;
                    }
            }
            ++stoneAbove;
            c.y = y, c.stoneAbove = stoneAbove, c.stoneBelow = y - stoneBottom + 1, c.waterHeight = waterHeight;
            c.biome.reset();
            if (block != data.defaultBlock) continue;
            if (const auto result = apply(data.surfaceRule, c)) blocks[Blocks::index(lx, y, lz)] = *result;
        }
    }

    std::optional<std::uint16_t> apply(int index, Context& c) {
        const auto& r = data.rules[std::size_t(index)];
        switch (r.kind) {
        case Rule::Kind::Sequence:
            for (int child : r.children)
                if (const auto result = apply(child, c)) return result;
            return std::nullopt;
        case Rule::Kind::Condition: return test(r.children[0], c) ? apply(r.children[1], c) : std::nullopt;
        case Rule::Kind::Block: return r.block;
        default: return std::nullopt;
        }
    }

    bool test(int index, Context& c) {
        const auto& r = data.rules[std::size_t(index)];
        switch (r.kind) {
        case Rule::Kind::VerticalGradient: {
            const int low = data.resolve(r.low), high = data.resolve(r.high);
            if (c.y <= low) return true;
            if (c.y >= high) return false;
            const double chance = clampedMap(c.y, low, high, 1.0, 0.0);
            return data.randomFactories[std::size_t(r.random)].at(c.x, c.y, c.z).nextFloat() < chance;
        }
        case Rule::Kind::StoneDepth: {
            const int depth = r.ceiling ? c.stoneBelow : c.stoneAbove;
            const int secondary = r.secondaryRange == 0 ? 0 : int((secondaryNoise(c) + 1) / 2 * r.secondaryRange);
            return depth <= 1 + r.offset + (r.addSurfaceDepth ? c.surfaceDepth : 0) + secondary;
        }
        case Rule::Kind::AbovePreliminary: return c.y >= c.minSurface;
        case Rule::Kind::NoiseThreshold: {
            auto& known = c.noiseChecks[std::size_t(index)];
            if (known < 0) {
                const double value = data.noises[std::size_t(r.noise)]->at(c.x, 0, c.z);
                known = value >= r.min && value <= r.max;
            }
            return known;
        }
        case Rule::Kind::YAbove: return c.y + (r.addStoneDepth ? c.stoneAbove : 0) >= data.resolve(r.low) + c.surfaceDepth * r.multiplier;
        case Rule::Kind::Biome: {
            if (!c.biome) c.biome = work.biome(c.x, c.y, c.z);
            return std::find(r.biomes.begin(), r.biomes.end(), *c.biome) != r.biomes.end();
        }
        case Rule::Kind::Not: return !test(r.children[0], c);
        default: return false;
        }
    }
    double secondaryNoise(Context const& c) const { return data.noises[std::size_t(data.secondaryNoise)]->at(c.x, 0, c.z); }

    Terrain::Data const& data;
    int chunkX, chunkZ;
    ChunkWork work;
};

// Decorates the chunk: features of it and its eight neighbors, clipped to it.
class Decorator {
public:
    Decorator(Terrain::Data const& data, int chunkX, int chunkZ, std::vector<std::uint16_t>& blocks)
        : data(data), out{chunkX, chunkZ, blocks}, here(data, chunkX, chunkZ) {}

    void run() {
        for (int nx = -1; nx <= 1; ++nx)
            for (int nz = -1; nz <= 1; ++nz) decorate(out.chunkX + nx, out.chunkZ + nz);
    }

private:
    Generator& generatorFor(int x, int z) {
        const auto key = std::pair(x >> 4, z >> 4);
        auto it = neighbors.find(key);
        if (it == neighbors.end()) it = neighbors.emplace(key, std::make_unique<Generator>(data, key.first, key.second)).first;
        return *it->second;
    }
    std::uint8_t biomeAt(int x, int y, int z) { return generatorFor(x, z).biome(x, y, z); }

    // Top of a column, with the block under it. Columns outside the chunk are generated on their own.
    std::pair<int, std::uint16_t> column(int x, int z) {
        const auto read = [&](auto get) {
            for (int y = TerrainChunk::minY + TerrainChunk::height - 1; y >= TerrainChunk::minY; --y)
                if (const auto block = get(y); block != 0) return std::pair(y + 1, block);
            return std::pair(TerrainChunk::minY, std::uint16_t(0));
        };
        if ((x >> 4) == out.chunkX && (z >> 4) == out.chunkZ) return read([&](int y) { return out.get(x, y, z); });
        const auto key = std::pair(x, z);
        if (const auto it = columns.find(key); it != columns.end()) return it->second;
        generatorFor(x, z).terrain(scratch, x & 15, z & 15);
        return columns[key] = read([&](int y) { return scratch[Blocks::index(x & 15, y, z & 15)]; });
    }

    void decorate(int chunkX, int chunkZ) {
        FeatureRandom random(0);
        const auto decoration = random.setDecorationSeed(data.seed, chunkX * 16, chunkZ * 16);
        for (int step = 0; step < int(data.steps.size()); ++step) {
            const auto& list = data.steps[std::size_t(step)];
            for (int index = 0; index < int(list.size()); ++index) {
                random.setFeatureSeed(decoration, index, step);
                place(data.features[std::size_t(list[std::size_t(index)])], list[std::size_t(index)], step, random, chunkX * 16, TerrainChunk::minY, chunkZ * 16);
            }
        }
    }

    // Runs the placement steps depth first, as the Java streams do.
    void place(Placed const& feature, int id, int step, FeatureRandom& random, int x, int y, int z, std::size_t from = 0) {
        if (from == feature.steps.size()) {
            run(feature, random, x, y, z);
            return;
        }
        const auto& s = feature.steps[from];
        switch (s.kind) {
        case Placed::Step::Kind::Count:
            for (int i = 0; i < s.count; ++i) place(feature, id, step, random, x, y, z, from + 1);
            return;
        case Placed::Step::Kind::InSquare: {
            const int px = random.below(16) + x, pz = random.below(16) + z;
            place(feature, id, step, random, px, y, pz, from + 1);
            return;
        }
        case Placed::Step::Kind::Height: {
            const int low = data.resolve(s.height.min), high = data.resolve(s.height.max);
            int py = low;
            if (s.height.kind == HeightProvider::Kind::BiasedToBottom) {
                if (high - low - s.height.inner + 1 > 0) py = random.below(random.below(high - low - s.height.inner + 1) + s.height.inner) + low;
            } else if (low <= high) py = random.between(low, high);
            place(feature, id, step, random, x, py, z, from + 1);
            return;
        }
        case Placed::Step::Kind::Heightmap: {
            // Bubbles draw from their own random, so one out of reach can be left out.
            constexpr int reach = 13;
            if (feature.feature == Placed::Kind::Bubbles && (x + reach < out.chunkX * 16 || x - reach > out.chunkX * 16 + 15 || z + reach < out.chunkZ * 16 ||
                                                             z - reach > out.chunkZ * 16 + 15))
                return;
            const int top = column(x, z).first;
            if (top > TerrainChunk::minY) place(feature, id, step, random, x, top, z, from + 1);
            return;
        }
        case Placed::Step::Kind::Biome: {
            const auto biome = biomeAt(x, y, z);
            if (biome < data.biomeFeatures.size() && data.biomeFeatures[biome].contains(id)) place(feature, id, step, random, x, y, z, from + 1);
            return;
        }
        default: return;
        }
    }

    void run(Placed const& f, FeatureRandom& random, int x, int y, int z) {
        if (f.feature == Placed::Kind::Ore) ore(f, random, x, y, z);
        else if (f.feature == Placed::Kind::Spikes) spikes(x, y, z);
        else if (f.feature == Placed::Kind::Bubbles) bubbles(x, z);
    }

    void ore(Placed const& f, FeatureRandom& random, int x, int y, int z) {
        const float angle = random.nextFloat() * std::numbers::pi_v<float>;
        const float spread = float(f.size) / 8.0f;
        const int extra = int(std::ceil((float(f.size) / 16.0f * 2.0f + 1.0f) / 2.0f));
        const double x0 = x + std::sin(double(angle)) * spread, x1 = x - std::sin(double(angle)) * spread;
        const double z0 = z + std::cos(double(angle)) * spread, z1 = z - std::cos(double(angle)) * spread;
        const double y0 = y + random.below(3) - 2, y1 = y + random.below(3) - 2;
        const int minX = x - int(std::ceil(spread)) - extra, minY = y - 2 - extra, minZ = z - int(std::ceil(spread)) - extra;
        const int width = 2 * (int(std::ceil(spread)) + extra), height = 2 * (2 + extra);
        // The game also skips ores above the ocean-floor height map everywhere in the box; every
        // ore here is underground, so that check is left out.
        const int n = f.size;
        std::vector<double> balls(std::size_t(n) * 4);
        for (int k = 0; k < n; ++k) {
            const float t = float(k) / float(n);
            const double size = random.nextDouble() * n / 16.0;
            const double radius = (double(tableSin(std::numbers::pi_v<float> * t) + 1.0f) * size + 1.0) / 2.0;
            balls[std::size_t(k) * 4] = lerp(t, x0, x1), balls[std::size_t(k) * 4 + 1] = lerp(t, y0, y1), balls[std::size_t(k) * 4 + 2] = lerp(t, z0, z1);
            balls[std::size_t(k) * 4 + 3] = radius;
        }
        for (int k = 0; k < n - 1; ++k) {
            if (balls[std::size_t(k) * 4 + 3] <= 0) continue;
            for (int m = k + 1; m < n; ++m) {
                if (balls[std::size_t(m) * 4 + 3] <= 0) continue;
                const double dx = balls[std::size_t(k) * 4] - balls[std::size_t(m) * 4], dy = balls[std::size_t(k) * 4 + 1] - balls[std::size_t(m) * 4 + 1];
                const double dz = balls[std::size_t(k) * 4 + 2] - balls[std::size_t(m) * 4 + 2], dr = balls[std::size_t(k) * 4 + 3] - balls[std::size_t(m) * 4 + 3];
                if (dr * dr > dx * dx + dy * dy + dz * dz) {
                    if (dr > 0) balls[std::size_t(m) * 4 + 3] = -1;
                    else balls[std::size_t(k) * 4 + 3] = -1;
                }
            }
        }
        const int chunkX = out.chunkX * 16, chunkZ = out.chunkZ * 16;
        if (minX > chunkX + 15 || minX + width + 1 < chunkX || minZ > chunkZ + 15 || minZ + width + 1 < chunkZ) return; // Out of reach; the random draws are done.
        std::vector<bool> done(std::size_t((width + 1) * (height + 1) * (width + 1)));
        for (int k = 0; k < n; ++k) {
            const double r = balls[std::size_t(k) * 4 + 3];
            if (r < 0) continue;
            const double cx = balls[std::size_t(k) * 4], cy = balls[std::size_t(k) * 4 + 1], cz = balls[std::size_t(k) * 4 + 2];
            const int ax = std::max(int(std::floor(cx - r)), minX), ay = std::max(int(std::floor(cy - r)), minY), az = std::max(int(std::floor(cz - r)), minZ);
            const int bx = std::max(int(std::floor(cx + r)), ax), by = std::max(int(std::floor(cy + r)), ay), bz = std::max(int(std::floor(cz + r)), az);
            for (int px = ax; px <= bx; ++px) {
                const double u = (px + 0.5 - cx) / r;
                if (u * u >= 1) continue;
                for (int py = ay; py <= by; ++py) {
                    const double v = (py + 0.5 - cy) / r;
                    if (u * u + v * v >= 1) continue;
                    for (int pz = az; pz <= bz; ++pz) {
                        const double w = (pz + 0.5 - cz) / r;
                        if (u * u + v * v + w * w >= 1 || py < TerrainChunk::minY || py >= TerrainChunk::minY + TerrainChunk::height) continue;
                        const auto bit = std::size_t(px - minX + (py - minY) * width + (pz - minZ) * width * height);
                        if (bit >= done.size()) done.resize(bit + 1);
                        if (done[bit]) continue;
                        done[bit] = true;
                        if (!out.inside(px, py, pz)) continue;
                        const auto current = out.get(px, py, pz);
                        for (const auto& target : f.targets)
                            if (std::find(target.matches.begin(), target.matches.end(), current) != target.matches.end()) {
                                // A discard chance above 0 would also need the air check; none of the ores use one.
                                if (f.discard <= 0 || random.nextFloat() >= f.discard) out.set(px, py, pz, target.state);
                                break;
                            }
                    }
                }
            }
        }
    }

    // Moon spikes: small basalt spikes on cave floors and ceilings. Cosmic Horizons draws them
    // from the world's own random; here each cluster has its own, so chunks agree on it.
    void spikes(int x, int y, int z) {
        if (x + 3 < out.chunkX * 16 || x - 3 > out.chunkX * 16 + 15 || z + 3 < out.chunkZ * 16 || z - 3 > out.chunkZ * 16 + 15) return;
        Random random(std::int64_t(positionSeed(x, y, z) ^ std::uint64_t(data.seed)));
        const int count = 3 + random.below(3), radius = 2 + random.below(2);
        std::set<std::tuple<int, int, int>> used;
        for (int i = 0; i < count; ++i) {
            const int px = x + random.below(radius * 2 + 1) - radius, pz = z + random.below(radius * 2 + 1) - radius;
            spike(random, px, y, pz, used, true);
            spike(random, px, y, pz, used, false);
        }
    }
    void spike(Random& random, int x, int y, int z, std::set<std::tuple<int, int, int>>& used, bool floor) {
        // Columns outside the chunk are left to the neighbor, which places the same cluster.
        // Cosmic Horizons draws the height after its checks; drawing it first keeps the stream the
        // same in every chunk that places this cluster.
        const int height = 1 + random.below(2);
        if ((x >> 4) != out.chunkX || (z >> 4) != out.chunkZ) return;
        const int step = floor ? -1 : 1;
        int base = y;
        while (base > TerrainChunk::minY && base < TerrainChunk::minY + TerrainChunk::height - 1 && out.get(x, base, z) == 0) base += step;
        const int start = base - step;
        const auto isSpike = [&](std::uint16_t b) {
            for (const auto& row : data.spikeBlocks)
                for (auto s : row)
                    if (b == s) return true;
            return false;
        };
        if (out.get(x, start, z) != 0 || used.contains({x, start, z}) || isSpike(out.get(x, base, z))) return;
        for (int i = 0; i < height; ++i)
            if (out.get(x, start - step * i, z) != 0 || used.contains({x, start - step * i, z})) return;
        const auto& set = data.spikeBlocks[floor ? 0 : 1]; // single, lower, upper
        if (height == 1) out.set(x, start, z, set[0]), used.insert({x, start, z});
        else if (floor) out.set(x, start, z, set[1]), out.set(x, start + 1, z, set[2]), used.insert({x, start, z}), used.insert({x, start + 1, z});
        else out.set(x, start, z, set[2]), out.set(x, start - 1, z, set[1]), used.insert({x, start, z}), used.insert({x, start - 1, z});
    }

    // Boiled-field bubbles. Cosmic Horizons draws them from the feature's random; here each bubble
    // has its own, so the chunks it crosses all draw the same one.
    void bubbles(int x, int z) {
        Random random(std::int64_t(positionSeed(x, 0, z) ^ std::uint64_t(data.seed)));
        const int pick = random.below(3);
        const auto block = data.bubbleBlocks[pick == 1 ? 1 : pick == 2 ? 2 : 0];
        const auto [surfaceY, below] = column(x, z);
        if (std::find(data.bubbleSurface.begin(), data.bubbleSurface.end(), below) == data.bubbleSurface.end()) return;
        const int radius = 4 + random.below(3);
        for (int dx = -radius; dx <= radius; ++dx)
            for (int dy = -radius; dy <= radius; ++dy)
                for (int dz = -radius; dz <= radius; ++dz)
                    if (dx * dx + dy * dy + dz * dz <= radius * radius) {
                        const auto b = out.get(x + dx, surfaceY + dy, z + dz);
                        if (b == data.bubbleBlocks[0] || b == data.bubbleBlocks[1] || b == data.bubbleBlocks[2]) return;
                    }
        const int opening = random.below(2);
        for (int dx = -radius; dx <= radius; ++dx)
            for (int dz = -radius; dz <= radius; ++dz)
                for (int dy = -radius; dy <= radius; ++dy) {
                    const double distance = std::sqrt(double(dx * dx + dy * dy + dz * dz));
                    if (!((distance <= radius && distance >= radius - 1.2) || (distance <= radius && dy == 0))) continue;
                    if (dy >= radius - opening) continue;
                    const int ground = random.below(15);
                    std::uint16_t placed = block;
                    if (distance <= radius - 1.2 && dy <= 0 && ground >= 13)
                        placed = ground == 14 && block == data.bubbleBlocks[1] ? data.basaltIronOre : data.magma;
                    out.set(x + dx, surfaceY + dy, z + dz, placed);
                }
        for (int dx = -radius * 2; dx <= radius * 2; ++dx)
            for (int dz = -radius * 2; dz <= radius * 2; ++dz)
                for (int dy = -radius * 2; dy <= radius / 2; ++dy) {
                    const double distance = std::sqrt(double(dx * dx + dy * dy + dz * dz));
                    const float fade = random.nextFloat() * float(radius);
                    if (distance >= radius && distance - fade < 4 && out.get(x + dx, surfaceY + dy, z + dz) != 0) out.set(x + dx, surfaceY + dy, z + dz, block);
                }
    }

    Terrain::Data const& data;
    Blocks out;
    Generator here;
    std::map<std::pair<int, int>, std::unique_ptr<Generator>> neighbors;
    std::map<std::pair<int, int>, std::pair<int, std::uint16_t>> columns;
    std::vector<std::uint16_t> scratch;
};
}

Terrain::Terrain(std::unique_ptr<Data> data) : data(std::move(data)) {}
Terrain::~Terrain() = default;

std::shared_ptr<Terrain const> Terrain::load(std::filesystem::path const& root, std::string const& dimension, std::int64_t seed, std::vector<std::string>& problems) {
    auto d = std::make_unique<Data>();
    d->root = root, d->problems = &problems, d->seed = seed, d->dimension = dimension;
    const auto before = problems.size();
    const auto file = d->read(Data::resource(dimension, "dimension"));
    if (!file) return nullptr;
    const auto& generator = (*file)["generator"];
    const auto& settings = generator["settings"];
    if (withNamespace(generator.value("type", "")) != "minecraft:noise" || !settings.is_object()) {
        problems.push_back(dimension + " does not use a noise generator");
        return nullptr;
    }
    Random base(seed);
    d->random.emplace(base);
    d->minY = settings["noise"].value("min_y", -64), d->height = settings["noise"].value("height", 384);
    d->cellWidth = settings["noise"].value("size_horizontal", 1) * 4, d->cellHeight = settings["noise"].value("size_vertical", 1) * 4;
    d->contextBottom = std::max(TerrainChunk::minY, d->minY), d->contextHeight = std::min(TerrainChunk::height, d->height);
    // NoiseSettings.clampToHeightAccessor: the noise range is cut to the dimension's.
    const int top = std::min(d->minY + d->height, TerrainChunk::minY + TerrainChunk::height);
    d->minY = std::max(d->minY, TerrainChunk::minY), d->height = top - d->minY;
    d->defaultBlock = d->block(blockName(settings["default_block"]));
    d->defaultFluid = d->block(blockName(settings["default_fluid"]));
    d->lava = d->block("minecraft:lava");
    d->seaLevel = settings.value("sea_level", 63);

    const auto& router = settings["noise_router"];
    const auto optional = [&](char const* key) { return router.contains(key) && !(router[key].is_number() && router[key].get<double>() == 0) ? d->function(router[key]) : -1; };
    d->finalDensity = d->function(router["final_density"]);
    d->initialDensity = d->function(router["initial_density_without_jaggedness"]);
    d->temperature = optional("temperature"), d->humidity = optional("vegetation"), d->continents = optional("continents");
    d->erosion = optional("erosion"), d->depth = optional("depth"), d->weirdness = optional("ridges");

    const auto& source = generator["biome_source"];
    for (const auto& entry : source.value("biomes", json::array())) {
        const auto& p = entry["parameters"];
        Data::BiomePoint point{.parameters = {parameter(p["temperature"]), parameter(p["humidity"]), parameter(p["continentalness"]), parameter(p["erosion"]),
                                              parameter(p["depth"]), parameter(p["weirdness"])},
                               .offset = quantize(p.value("offset", 0.0f)),
                               .biome = d->biomeNamed(entry.value("biome", ""))};
        d->biomePoints.push_back(point);
    }
    const std::size_t sourceBiomes = d->biomeNames.size();
    if (d->biomePoints.empty()) {
        problems.push_back(dimension + " has no multi-noise biomes");
        return nullptr;
    }
    // BiomeManager.obfuscateSeed: the first 8 bytes of SHA-256 of the seed, little endian.
    {
        std::uint8_t message[64]{};
        for (int i = 0; i < 8; ++i) message[i] = std::uint8_t(std::uint64_t(seed) >> (8 * i));
        message[8] = 0x80, message[63] = 64;
        static constexpr std::uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74,
            0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d,
            0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e,
            0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
            0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        std::uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        std::uint32_t w[64];
        const auto rotr = [](std::uint32_t v, int n) { return (v >> n) | (v << (32 - n)); };
        for (int i = 0; i < 16; ++i) w[i] = std::uint32_t(message[i * 4]) << 24 | std::uint32_t(message[i * 4 + 1]) << 16 | std::uint32_t(message[i * 4 + 2]) << 8 | message[i * 4 + 3];
        for (int i = 16; i < 64; ++i) {
            const auto s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a[8];
        std::copy(h, h + 8, a);
        for (int i = 0; i < 64; ++i) {
            const auto s1 = rotr(a[4], 6) ^ rotr(a[4], 11) ^ rotr(a[4], 25), ch = (a[4] & a[5]) ^ (~a[4] & a[6]);
            const auto t1 = a[7] + s1 + ch + k[i] + w[i];
            const auto s0 = rotr(a[0], 2) ^ rotr(a[0], 13) ^ rotr(a[0], 22), maj = (a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]);
            const auto t2 = s0 + maj;
            for (int j = 7; j > 0; --j) a[j] = a[j - 1];
            a[4] += t1, a[0] = t1 + t2;
        }
        for (int i = 0; i < 8; ++i) h[i] += a[i];
        std::uint64_t zoom = 0;
        for (int i = 7; i >= 0; --i) zoom = zoom << 8 | (h[i / 4] >> (24 - 8 * (i % 4)) & 0xff);
        d->zoomSeed = std::int64_t(zoom);
    }

    d->surfaceNoise = d->noiseNamed("minecraft:surface");
    d->secondaryNoise = d->noiseNamed("minecraft:surface_secondary");
    d->surfaceRule = d->rule(settings["surface_rule"]);

    // Features: from each biome's file, then the Forge biome modifiers appended to its steps.
    d->biomeLists.resize(sourceBiomes);
    for (std::size_t b = 0; b < sourceBiomes; ++b) {
        if (auto biome = d->read(Data::resource(d->biomeNames[b], "worldgen/biome"))) {
            const auto& steps = (*biome)["features"];
            for (std::size_t step = 0; step < steps.size(); ++step) {
                d->biomeLists[b].resize(std::max(d->biomeLists[b].size(), step + 1));
                for (const auto& id : steps[step]) d->addFeature(b, step, id.get<std::string>());
            }
        }
    }
    const auto planet = dimension.substr(dimension.find(':') + 1);
    std::vector<std::filesystem::path> modifiers;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(root / "forge" / "biome_modifier" / planet, error)) modifiers.push_back(entry.path());
    std::sort(modifiers.begin(), modifiers.end());
    static const std::map<std::string, std::size_t> stepNames = {{"raw_generation", 0}, {"lakes", 1}, {"local_modifications", 2}, {"underground_structures", 3},
                                                                 {"surface_structures", 4}, {"strongholds", 5}, {"underground_ores", 6}, {"underground_decoration", 7},
                                                                 {"fluid_springs", 8}, {"vegetal_decoration", 9}, {"top_layer_modification", 10}};
    for (const auto& path : modifiers) {
        auto modifier = d->read(std::filesystem::relative(path, root));
        if (!modifier || modifier->value("type", "") != "forge:add_features") continue;
        const auto tag = modifier->value("biomes", "");
        std::vector<std::string> biomes;
        if (tag.starts_with("#")) {
            const auto id = tag.substr(1);
            if (auto list = d->read(std::filesystem::path("tags/worldgen/biome") / (id.substr(id.find(':') + 1) + ".json")))
                for (const auto& name : list->value("values", json::array())) biomes.push_back(name.get<std::string>());
        } else biomes.push_back(tag);
        const auto step = stepNames.find(modifier->value("step", ""));
        if (step == stepNames.end()) {
            problems.push_back("unknown decoration step in " + path.filename().string());
            continue;
        }
        const auto& added = (*modifier)["features"];
        for (const auto& biome : biomes) {
            const auto it = std::find(d->biomeNames.begin(), d->biomeNames.begin() + std::ptrdiff_t(sourceBiomes), withNamespace(biome));
            if (it == d->biomeNames.begin() + std::ptrdiff_t(sourceBiomes)) continue;
            for (const auto& id : added.is_array() ? added : json::array({added}))
                d->addFeature(std::size_t(it - d->biomeNames.begin()), step->second, id.get<std::string>());
        }
    }
    d->sortFeatures();
    const char* parts[3] = {"single", "lower", "upper"};
    for (int facing = 0; facing < 2; ++facing)
        for (int part = 0; part < 3; ++part)
            d->spikeBlocks[facing][part] = d->block(std::string("cosmos:basalt_spike[facing=") + (facing == 0 ? "up" : "down") + ",part=" + parts[part] + "]");
    d->bubbleBlocks[0] = d->block("minecraft:blackstone"), d->bubbleBlocks[1] = d->block("cosmos:crushed_basalt"), d->bubbleBlocks[2] = d->block("minecraft:smooth_basalt");
    d->magma = d->block("minecraft:magma_block"), d->basaltIronOre = d->block("cosmos:basalt_iron_ore");
    d->bubbleSurface = d->blockList("cosmos:moon_boiled_fields_surface_blocks");
    d->problems = nullptr;
    if (problems.size() > before) {
        for (auto i = before; i < problems.size(); ++i) problems[i] = dimension + ": " + problems[i];
    }
    return std::shared_ptr<Terrain const>(new Terrain(std::move(d)));
}

TerrainChunk Terrain::generate(int chunkX, int chunkZ) const {
    TerrainChunk chunk;
    Generator generator(*data, chunkX, chunkZ);
    generator.terrain(chunk.blocks);
    Decorator(*data, chunkX, chunkZ, chunk.blocks).run();
    chunk.biomes.resize(std::size_t(TerrainChunk::height / 4 * 16));
    for (int qy = 0; qy < TerrainChunk::height / 4; ++qy)
        for (int qz = 0; qz < 4; ++qz)
            for (int qx = 0; qx < 4; ++qx)
                chunk.biomes[std::size_t((qy * 4 + qz) * 4 + qx)] = generator.noiseBiome(chunkX * 4 + qx, TerrainChunk::minY / 4 + qy, chunkZ * 4 + qz);
    return chunk;
}

std::vector<std::string> const& Terrain::palette() const { return data->palette; }
std::vector<std::string> const& Terrain::biomeNames() const { return data->biomeNames; }
int Terrain::generationBottom() const { return data->minY; }

std::string Terrain::biomeAt(int x, int y, int z) const {
    const auto index = ChunkWork(*data, x >> 4, z >> 4).biome(x, y, z);
    return index < data->biomeNames.size() ? data->biomeNames[index] : std::string();
}

int Terrain::surfaceHeight(int x, int z) const {
    std::vector<std::uint16_t> blocks;
    Generator(*data, x >> 4, z >> 4).terrain(blocks, x & 15, z & 15);
    for (int y = TerrainChunk::minY + TerrainChunk::height - 1; y >= TerrainChunk::minY; --y)
        if (blocks[Blocks::index(x & 15, y, z & 15)] != 0) return y;
    return TerrainChunk::minY;
}
}
