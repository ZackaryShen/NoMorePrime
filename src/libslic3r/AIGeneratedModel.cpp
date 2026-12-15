#include "AIGeneratedModel.hpp"
#include "AIDesignChecks.hpp"
#include "AIPrintRisks.hpp"
#include "Orient.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <limits>
#include <locale>
#include <map>
#include <numeric>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace Slic3r::AIPrintAssistant {
namespace {
using json = nlohmann::json;

bool identifier_start(char ch) { return std::isalpha((unsigned char) ch) || ch == '_' || ch == '$'; }
bool identifier_char(char ch) { return std::isalnum((unsigned char) ch) || ch == '_' || ch == '$'; }

std::string one_line(const std::string& text)
{
    std::string result;
    for (char ch : text)
        result += (unsigned char) ch < 0x20 ? ' ' : ch;
    result.erase(0, result.find_first_not_of(' '));
    result.erase(result.find_last_not_of(' ') + 1);
    return result;
}

size_t characters(const std::string& text)
{
    return size_t(std::count_if(text.begin(), text.end(), [](char ch) { return (ch & 0xC0) != 0x80; }));
}

ModelObject& find_object(Model& model, const std::string& object_id)
{
    for (auto* object : model.objects)
        if (std::to_string(object->id().id) == object_id)
            return *object;
    throw std::runtime_error("The object no longer exists. Read get_model_context again.");
}

void replace_all(std::string& text, const std::string& from, const std::string& to)
{
    for (size_t at = 0; !from.empty() && (at = text.find(from, at)) != std::string::npos; at += to.size())
        text.replace(at, from.size(), to);
}

size_t skip_space(const std::string& text, size_t at)
{
    while (at < text.size() && std::isspace((unsigned char) text[at]))
        ++at;
    return at;
}

// What decides whether a stance stands and whether it needs supports. A small horizontal hole or a
// short ceiling prints without supports, so a little overhang does not count.
constexpr double ON_PLATE_MM        = 0.01;
constexpr double MIN_FLAT_MM2       = 4.;
constexpr double MIN_FLAT_SHARE     = 0.02; // of the box the part stands in, seen from above
constexpr double MIN_OVERHANG_MM2   = 25.;
constexpr double MIN_OVERHANG_SHARE = 0.02; // of the part's whole surface
constexpr double FLATTER_BY         = 2.;   // a stance must put this many times more on the plate to replace a slender one
} // namespace

std::vector<std::string> parse_part_names(const json& given)
{
    json value = given;
    // An array written as its own text, as some models send arrays, means the same.
    if (value.is_string()) {
        auto decoded = json::parse(value.get_ref<const std::string&>(), nullptr, false);
        if (decoded.is_array())
            value = std::move(decoded);
    }
    if (!value.is_array() || value.empty() || value.size() > MAX_MODEL_PARTS)
        throw std::runtime_error("parts is a list of 1 to " + std::to_string(MAX_MODEL_PARTS) + " part names.");
    std::vector<std::string> names;
    for (const auto& item : value) {
        if (!item.is_string())
            throw std::runtime_error("Every part name is a string.");
        const auto& name  = item.get_ref<const std::string&>();
        const bool  plain = std::all_of(name.begin(), name.end(),
                                        [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_'; });
        if (name.empty() || name.size() > 32 || !plain || name == "all")
            throw std::runtime_error("A part name is 1 to 32 characters of a-z, 0-9 and _, and is not \"all\": " + one_line(name).substr(0, 40));
        if (std::find(names.begin(), names.end(), name) != names.end())
            throw std::runtime_error("The part name " + name + " is given twice.");
        names.push_back(name);
    }
    return names;
}

std::string part_program(const std::string& code, const std::string& part)
{
    // Comments are whitespace even between the selector, '=' and the literal.
    // Preserve all of them and the line numbers in the per-part program.
    const auto next_token = [&](size_t at) {
        while ((at = skip_space(code, at)) < code.size()) {
            if (code.compare(at, 2, "//") == 0)
                at = code.find('\n', at + 2);
            else if (code.compare(at, 2, "/*") == 0) {
                const auto end = code.find("*/", at + 2);
                at = end == std::string::npos ? code.size() : end + 2;
            } else
                break;
        }
        return at;
    };
    // A module parameter called part is not the top-level selector.
    int depth = 0;
    for (size_t i = 0; (i = next_token(i)) < code.size();) {
        const char ch = code[i];
        if (ch == '"') {
            for (++i; i < code.size() && code[i] != '"'; i += code[i] == '\\' ? 2 : 1)
                ;
            ++i;
        } else if (ch == '{' || ch == '(' || ch == '[') {
            ++depth;
            ++i;
        } else if (ch == '}' || ch == ')' || ch == ']') {
            --depth;
            ++i;
        } else if (identifier_start(ch)) {
            size_t end = i;
            while (end < code.size() && identifier_char(code[end]))
                ++end;
            if (depth == 0 && code.compare(i, end - i, "part") == 0) {
                size_t at = next_token(end);
                if (at < code.size() && code[at] == '=' && (at + 1 >= code.size() || code[at + 1] != '=')) {
                    at = next_token(at + 1);
                    if (at < code.size() && code[at] == '"') {
                        size_t close = at + 1;
                        while (close < code.size() && code[close] != '"')
                            close += code[close] == '\\' ? 2 : 1;
                        if (close < code.size())
                            return code.substr(0, at + 1) + part + code.substr(close);
                    }
                }
            }
            i = end;
        } else
            ++i;
    }
    throw std::runtime_error("With parts, the program must say part = \"all\"; at its top level, and draw only the part named "
                             "when part holds one of the names. Nothing was built.");
}

namespace {
double dimension_mm(const std::string& field)
{
    std::istringstream number(field);
    number.imbue(std::locale::classic());
    double value = 0.;
    return number >> value && number.eof() && value > 0. && value <= 2000. ? value : 0.;
}

double unique_measure(const std::string& text, const std::regex& pattern)
{
    std::sregex_iterator match(text.begin(), text.end(), pattern), end;
    if (match == end)
        return 0.;
    const double mm = dimension_mm((*match)[1].str());
    return ++match == end ? mm : 0.;
}

// A list must have one shared, explicit mm suffix. A count, angle, part
// number or the first number of a longer list must never become a band.
std::vector<double> ordered_mm(const std::string& text, const std::regex& label)
{
    std::sregex_iterator match(text.begin(), text.end(), label), end;
    if (match == end)
        return {};
    auto at = (*match)[0].second;
    if (++match != end)
        return {};
    static const std::regex element(R"([ \t]{0,6}([0-9]{1,4}(?:\.[0-9]{1,6})?)[ \t]{0,6}(mm\b|, ?and |,|/|and ))");
    std::vector<double> out;
    while (out.size() < 12) {
        std::smatch entry;
        if (!std::regex_search(at, text.end(), entry, element, std::regex_constants::match_continuous))
            break;
        const double mm = dimension_mm(entry[1].str());
        if (!mm)
            break;
        out.push_back(mm);
        if (entry[2] == "mm")
            return out.size() >= 2 ? out : std::vector<double>{};
        at = entry[0].second;
    }
    return {};
}

void replace_all_units(std::string& s, const std::string& token, const std::string& value)
{
    for (size_t pos = 0; (pos = s.find(token, pos)) != std::string::npos; pos += value.size())
        s.replace(pos, token.size(), value);
}
} // namespace

json design_profile_target(const std::string& prompt)
{
    if (prompt.empty() || prompt.size() > 8000)
        return json::object();
    std::string s = prompt;
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
    const auto has = [&](const char* word) { return s.find(word) != std::string::npos; };
    static const std::regex uncertain(
        R"(\b(not|instead|except|approximately|about|either|or|tapered|conical|horizontal|reversed)\b|[0-9] {0,4}(to|-)[ ]{0,4}[0-9])");
    static const std::regex explicit_axis(R"(\b(?:along|parallel to|axis of|axis[:=])\s{0,3}[+-]?[xyz]\b|\b[xyz][ -]axis\b|沿[ ]?[xyz])");
    if (std::regex_search(s, uncertain) || std::regex_search(s, explicit_axis) || has("大约") || has("或者") || has("替换"))
        return json::object();

    replace_all_units(s, "毫米", " mm ");
    replace_all_units(s, "、", ",");
    replace_all_units(s, "，", ",");
    replace_all_units(s, "：", ":");
    if ((has("step") || has("stair") || has("台阶") || has("台階")) && !has("hole") && !has("slot") &&
        !has("pocket") && !has("chamfer") && !has("groove") && !has("fillet")) {
        // Absolute tread heights, never a sequence of incremental rises.
        static const std::regex heights(R"((?:\bheights? (?:of |are )?|\bheights?[:=]|高度依次为|高度分别为|高度为|高度:|高度依次為))");
        static const std::regex lengths(R"((?:\b(?:lengths|runs) (?:of |are )?|\b(?:lengths|runs)[:=]|长度依次为|长度分别为|长度:))");
        static const std::regex equal(
            R"((?:\beach (?:step |tread |run )?length |每段长|每段長|每级长|每階長)\s{0,4}([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm\b)");
        static const std::regex long_run(
            R"(\beach (?:step |tread |run )?(?:is )?([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm (?:long|in length)\b)");
        auto levels = ordered_mm(s, heights);
        auto runs = ordered_mm(s, lengths);
        const double prefix = unique_measure(s, equal), suffix = unique_measure(s, long_run);
        if (prefix && suffix)
            return json::object();
        const double common = std::max(prefix, suffix);
        if (common > 0. && runs.empty())
            runs.assign(levels.size(), common);
        else if (common > 0.)
            return json::object();
        if (!levels.empty() && levels.size() == runs.size() &&
            std::adjacent_find(levels.begin(), levels.end()) == levels.end() &&
            std::accumulate(runs.begin(), runs.end(), 0.) <= 2000.)
            return {{"kind", "steps"}, {"axis", "x"}, {"up", "z"}, {"lengths_mm", runs}, {"heights_mm", levels}};
    }

    if (has("shaft") || has("roller") || has("阶梯轴")) {
        static const std::regex diameters(R"((?:\bdiameters (?:of |are )?|\bdiameters[:=]|直径依次为|直径分别为|直径:))");
        static const std::regex lengths(R"((?:\blengths (?:of |are )?|\blengths[:=]|长度依次为|长度分别为|长度:))");
        const auto diam = ordered_mm(s, diameters);
        const auto runs = ordered_mm(s, lengths);
        if (!diam.empty() && diam.size() == runs.size() && std::adjacent_find(diam.begin(), diam.end()) == diam.end() &&
            std::accumulate(runs.begin(), runs.end(), 0.) <= 2000.)
            return {{"kind", "shaft"}, {"axis", "z"}, {"lengths_mm", runs}, {"diameters_mm", diam}};
    }
    if ((has("bushing") || has("bush ") || has("sleeve")) && has("flange") && !has("along x") &&
        !has("top") && !has("double") && !has("upper") && !has("two flange")) {
        static const std::regex flange(R"(\bflange (?:od|outside diameter|diameter)[:=]? {0,5}([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm\b)");
        static const std::regex thick(R"(\bthickness[:=]? {0,5}([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm\b)");
        static const std::regex body(R"(\b(?:barrel|sleeve|body) (?:od|outside diameter|diameter)[:=]? {0,5}([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm\b)");
        static const std::regex total(R"(\b(?:overall|total) (?:length|height)[:=]? {0,5}([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm\b)");
        const double a = unique_measure(s, flange), b = unique_measure(s, body);
        const double h = unique_measure(s, thick), z = unique_measure(s, total);
        if (a > b && b > 0. && h > 0. && z > h && !has("wall thickness"))
            return {{"kind", "shaft"}, {"axis", "z"}, {"lengths_mm", {h, z-h}}, {"diameters_mm", {a,b}}};
    }

    if (has("clip") && has("cable") && !has("along x") && !has("opens toward -")) {
        static const std::regex cable(R"((?:^|[ \t,])([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm (?:diameter )?cable\b)");
        static const std::regex gap(R"((?:^|[ \t,])([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm (?:opening|gap|mouth)\b)");
        static const std::regex wall(R"((?:^|[ \t,])([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm wall\b)");
        const double d = unique_measure(s, cable), w = unique_measure(s, gap), t = unique_measure(s, wall);
        if (d > w && w > 0. && t > 0.)
            return {{"kind", "clip"}, {"axis", "z"}, {"along", "y"}, {"diameter_mm", d}, {"width_mm", w}, {"wall_mm", t}};
    }
    return json::object();
}

namespace {
std::string measurement_text(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
    replace_all_units(text, "毫米", " mm ");
    return text;
}

// The model sometimes uses the cut axis as the axis of a width measurement.
// Only reconcile a gap that is redundant with one unique, co-centered through
// window. A blind pocket, a square or a different station is ambiguous.
void reconcile_probes(GenerateModelRequest& request, const std::string& text, double inner, double outer)
{
    if (!request.design.is_object())
        return;
    auto& p = request.design.at("parts").at(0);
    if (!p.contains("features"))
        return;
    auto& features = p.at("features");
    const auto full_span = [&](const json& f) {
        const auto axis = f.at("axis").get<std::string>()[0] - 'x';
        return !f.contains("length_mm") || (p.contains("size_mm") && p.at("size_mm").at(axis) == f.at("length_mm"));
    };
    const bool drilling = text.find("through hole") != std::string::npos || text.find("through bore") != std::string::npos ||
                          text.find("贯穿孔") != std::string::npos || text.find("通孔") != std::string::npos;
    for (size_t i = 0; i < features.size(); ++i) {
        auto& f = features[i];
        const auto record = [&](const std::string& reason) {
            request.measurement_sources["corrected_probes"].push_back({{"feature", i}, {"reason", reason}, {"original", f}});
        };
        if (f.at("kind") == "gap" && f.contains("center_mm")) {
            int matches = 0;
            std::string axis;
            for (const auto& cut : features) {
                if (cut.at("kind") != "window" || cut.contains("depth_mm") || cut.at("axis") != f.at("axis") ||
                    !cut.contains("center_mm") || cut.at("center_mm") != f.at("center_mm"))
                    continue;
                const int normal = cut.at("axis").get<std::string>()[0] - 'x';
                const int along = cut.at("along").get<std::string>()[0] - 'x';
                for (bool length : {true, false})
                    if (cut.at(length ? "length_mm" : "width_mm") == f.at("width_mm")) {
                        ++matches;
                        axis = std::string(1, char('x' + (length ? along : 3 - normal - along)));
                    }
            }
            if (matches == 1) {
                record("Measure across the matching through window, not down its empty axis.");
                f["axis"] = axis;
            }
        }
        if (f.at("kind") != "cylinder" || !full_span(f))
            continue;

        // A full-length exterior cylinder cannot simultaneously be an equal
        // coaxial through hole. Keep both diameter checks and their tolerances.
        bool duplicate = false;
        if (drilling && f.contains("center_mm") && p.contains("holes"))
            for (const auto& h : p.at("holes"))
                duplicate |= h.at("axis") == f.at("axis") && h.at("diameter_mm") == f.at("diameter_mm") &&
                             h.at("center_mm") == f.at("center_mm");
        const bool concentric = inner > 0. && outer > inner && f.at("axis") == "z" && f.at("diameter_mm") == inner &&
                                !f.contains("center_mm");
        if (duplicate || concentric) {
            record(duplicate ? "Identical through hole and outside-diameter probe." : "Explicit through bore inside the requested OD.");
            f["kind"] = "bore";
            f.erase("length_mm"); // A through probe checks the entire axis. The envelope remains locked.
        }
    }
}

void cap_bound_tolerance(json& target, const std::string& text)
{
    if (text.find("tolerance") == std::string::npos && text.find("公差") == std::string::npos &&
        text.find("+/-") == std::string::npos && text.find("±") == std::string::npos && target.value("tolerance_mm", 0.) > 0.1)
        target.erase("tolerance_mm");
}
} // namespace

json design_measurement_hints(const std::string& prompt)
{
    json hints = json::object();
    if (prompt.empty() || prompt.size() > 8000)
        return hints;
    const auto s = measurement_text(prompt);
    auto has = [&](const char* word) { return s.find(word) != std::string::npos; };
    if (has("clip") && has("cable")) {
        const auto f = design_profile_target(prompt);
        static const std::regex width(R"((?:^|[ \t,])([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm (?:axial length|axial width|wide)\b)");
        const double w = unique_measure(s, width);
        if (w > 0. && f.value("kind", "") == "clip" && !has("mounting") && !has("hole") && !has("screw")) {
            hints["orca_cable_clip"] = {{"d", f.at("diameter_mm")}, {"wall", f.at("wall_mm")}, {"width", w}, {"gap", f.at("width_mm")}};
            hints["check"] = "The module already includes a flat foot. Use the clip profile. Set size_mm to [0,0,width] unless outer sizes were requested.";
        }
    }
    if (has("t-slot") || has("t slot") || has("t型槽") || has("t 型槽") || has("t 形槽") || has("t形槽"))
        hints["channel"] = "An open stepped groove is not a window. Use gap checks across the walls at each level, away from shoulders. Preserve the floor.";
    if (has("d-shaped") || has("d shaped") || has("d-bore") || has("d 形") || has("d形") || has("d 型") || has("d型"))
        hints["profile"] = "A flattened bore is neither rectangular nor fully circular. Probe the two central spans as gaps along perpendicular axes. Report the unverified arc and chord.";
    if ((has("notch") || has("缺口")) && (has("disc") || has("disk") || has("圆盘")))
        hints["blank"] = "The original disk diameter is not necessarily the final bounding width after rim cuts. Preserve the blank diameter. Calculate the finished bounds.";
    return hints;
}

namespace {
// Extract only unambiguous through profiles. Never guess a probe location
// or equate a slot's long direction with the axis of its cut.
json through_openings(const std::string& text)
{
    static const std::regex unsupported(
        R"(\b(?:about|approximately|roughly|not|instead|between|either|or|tolerance|at least|at most|up to|minimum|maximum|)"
        R"(inclined|angled|slanted|horizontal|sideways|blind|tapered|conical|open-ended|notch|edge slots?)\b|±|\+/-|至少|约|最多|不要|倾斜|水平|盲孔)");
    if (std::regex_search(text, unsupported))
        return {};
    static const std::regex round(
        R"(\b(?:(one|two|three|four|five|six|seven|eight|[1-8]) )?(?:vertical )?(?:round |circular )?)"
        R"(([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,3}mm (?:diameter )?(?:vertical )?(?:through[- ](?:holes?|bores?)|(?:holes?|bores?) through)\b)");
    static const std::regex cut(
        R"(\b(?:(one|two|three|four|five|six|seven|eight|[1-8]) )?(?:vertical )?(obround|round-ended|rectangular) )"
        R"((?:vertical )?(?:through[- ](?:slots?|windows?|openings?|cutouts?)|(?:slots?|windows?|openings?|cutouts?) through)\b)");
    static const std::regex width(R"((?:^|[ ,])([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,3}mm wide\b)");
    static const std::regex length(R"((?:^|[ ,])([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,3}mm long\b)");
    static const std::regex direction(R"(^ (?:along|parallel to) (?:the )?[+-]?([xyz])\b)");
    const auto count = [](const std::string& token) {
        static const std::array<std::string, 8> numbers{"one", "two", "three", "four", "five", "six", "seven", "eight"};
        if (token.empty())
            return 1;
        if (token.size() == 1)
            return token[0] - '0';
        return int(std::find(numbers.begin(), numbers.end(), token) - numbers.begin()) + 1;
    };
    json targets = json::object();
    const auto vertical = [](const std::smatch& m) {
        static const std::regex vertically(R"(^ vertically\b)");
        return m.str().find("vertical ") != std::string::npos || std::regex_search(m.suffix().str(), vertically);
    };
    const auto add = [&](const std::string& axis, const char* kind, double w, double l, int n) {
        if (axis.empty() || w <= 0. || l < w)
            return true;
        // A single profile per axis keeps mesh work bounded and prevents
        // counting one opening for two different requested groups.
        if (targets.contains(axis))
            return false;
        targets[axis] = {{"kind", kind}, {"width_mm", w}, {"length_mm", l}, {"minimum_count", n}};
        return true;
    };
    const std::sregex_iterator end;
    for (std::sregex_iterator it(text.begin(), text.end(), round); it != end; ++it) {
        const auto& m = *it;
        if (m.position() && std::string(".-+/").find(text[m.position() - 1]) != std::string::npos)
            return {};
        const auto tail = m.suffix().str().substr(0, 40);
        std::smatch label;
        std::string axis = vertical(m) ? "z" : "";
        if (std::regex_search(tail, label, direction)) {
            if (!axis.empty() && axis != label[1].str())
                return {};
            axis = label[1];
        }
        const double d = dimension_mm(m[2]);
        if (!add(axis, "round", d, d, count(m[1])))
            return {};
    }

    std::sregex_iterator slots(text.begin(), text.end(), cut);
    if (slots != end) {
        const auto m = *slots;
        // Dimensions must follow the cut, not the blank. Only cross a
        // sentence boundary for an explicit "each slot" or "each is".
        std::string detail = m.suffix().str().substr(0, 240);
        static const std::regex each(R"(^[^.;\n]{0,150}\. +each (?:slot |window |opening |cutout |is ))");
        std::smatch delim;
        if (std::regex_search(detail, delim, each))
            detail.erase(0, delim.length());
        static const std::regex section(R"(\.(?: |$)|[;\n]|\b(?:plate|base|body|bar|rib|boss|tab|block)\b)");
        if (std::regex_search(detail, delim, section))
            detail.resize(delim.position());
        if (++slots == end && vertical(m) && detail.find("center to center") == std::string::npos &&
            !add("z", m[2] == "rectangular" ? "window" : "slot", unique_measure(detail, width),
                 unique_measure(detail, length), count(m[1])))
            return {};
    }
    static const std::regex round_cn(
        R"((?:垂直|竖直|沿 ?z ?(?:轴|方向)?)(?:的)?(?:直径|孔径)(?:为)? ?([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,3}mm {0,3}(?:的)?(?:圆形|安装)?通孔)");
    const double d = unique_measure(text, round_cn);
    if (!add("z", "round", d, d, 1))
        return {};
    return targets;
}
} // namespace

// This only selects modeling advice and the last projection of an enabled
// review sheet. It never authorizes generation, sharing or relaxed checks.
bool creative_design(const std::string& prompt)
{
    if (prompt.empty() || prompt.size() > 8000)
        return false;
    static const std::regex subject(
        R"(\b(?:toys?|figurines?|miniatures?|sculptures?|mascots?|statues?|ornaments?|decorations?|decorative|)"
        R"(silhouettes?|whimsical|cartoon|playful|stylized|stylised|planters?|flower ?pots?|succulent pots?|vases?|)"
        R"(jouets?|ornements?|jardinières?|pots? de fleurs?|décorati(?:f|ve)|)"
        R"(juguetes?|figuras?|siluetas?|adornos?|macetas?|jarrones?|decorativ[ao])\b|)"
        R"(玩具|手办|手辦|摆件|擺件|雕塑|公仔|装饰|裝飾|剪影|挂饰|掛飾|花盆|花瓶|卡通|像素风|像素風|灯塔|燈塔|创意造型|創意造型)");
    return std::regex_search(measurement_text(prompt), subject);
}

// Only a labelled, straight body with applied relief has a second set of
// extents. A round pot, tapered wall or unspecified local section is ambiguous.
static json decorated_body(const std::string& text)
{
    static const std::regex relief(R"(\b(?:raised|embossed|applied|relief|protruding)\b|凸起|浮雕|凸紋|凸纹)");
    static const std::regex ambiguous(
        R"(\b(?:round|cylindrical|tapered|conical|either|instead|approximately|about|or|not|maximum|at most|at least|tolerance)\b|)"
        R"(锥形|錐形|圆形主体|圓形主體|或者|改为|改為|公差|约|約|不超过|不超過|±|\+/-)");
    if (!std::regex_search(text, relief) || std::regex_search(text, ambiguous))
        return {};
    static const std::regex square(
        R"((?:(?:盆身|盒身|箱身|主体|主體)(?:外)?(?:边长|邊長)(?:为|為)?|\bsquare body (?:side|width)(?: of| is)?)[:= ]{0,4})"
        R"(([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,4}mm\b)");
    static const std::regex box(
        R"((?:\b(?:body|box itself)(?: dimensions| size)?(?: is| of| measures)?|(?:盆身|盒身|箱身|主体|主體)(?:外)?尺寸(?:为|為)?)[:= ]{0,4})"
        R"(([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,4}(?:mm {0,4})?(?:by|x|×) {0,4})"
        R"(([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,4}(?:mm {0,4})?(?:by|x|×) {0,4})"
        R"(([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,4}mm\b)");
    const double side = unique_measure(text, square);
    std::sregex_iterator match(text.begin(), text.end(), box), end;
    if (match == end)
        return side > 0. ? json::array({side, side, 0.}) : json();
    if (std::regex_search(text, square))
        return {};
    const auto first = *match;
    const double x = dimension_mm(first[1]), y = dimension_mm(first[2]), z = dimension_mm(first[3]);
    return ++match == end && x > 0. && y > 0. && z > 0. ? json::array({x,y,z}) : json();
}

// Supplement structured targets only for narrow, unambiguous forms. Never
// derive dimensions from the generated program or from a model's explanation.
json source_design_contract(const std::string& prompt, const std::vector<std::string>& parts)
{
    if (prompt.empty() || prompt.size() > 8000)
        throw std::runtime_error("Expected a design request of up to 8000 bytes.");
    const auto text = measurement_text(prompt);
    json design = {{"parts", json::array()}};
    if (parts.empty())
        design["parts"].push_back({{"part", ""}});
    else
        for (const auto& name : parts)
            design["parts"].push_back({{"part", name}});
    const auto has = [&](const char* term) { return text.find(term) != std::string::npos; };
    const bool optional = has("if possible") || has("prefer") || has("ideally") || has("尽量") || has("最好");
    if (!optional && (has("without supports") || has("no supports") || has("support-free") || has("support free") ||
                      has("免支撑") || has("无需支撑") || has("不需要支撑")))
        design["support_free"] = true;
    if (!parts.empty() || has("approximately") || has("about ") || has("at most") || has("at least") ||
        has("maximum ") || has("instead") || has("not ") || has("tolerance") || has("±") || has("+/-") ||
        has("约") || has("公差") || has("不超过"))
        return design;

    if (const auto body = decorated_body(text); !body.is_null()) {
        auto& part = design["parts"][0];
        part["body_size_mm"] = body;
        // A separate height remains a finished dimension when the relief
        // is on the side walls. Do not borrow the height of a tile or band.
        static const std::regex height(
            R"((?:外边长|外邊長) {0,4}[0-9]{1,4}(?:\.[0-9]{1,6})? {0,4}mm {0,4}(?:，|,) {0,4}(?:总高|總高|高) {0,4})"
            R"(([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,4}mm\b)");
        if (const double z = unique_measure(text, height); z > 0. && body[2] == 0. && (has("侧面") || has("側面")))
            part["size_mm"] = {0., 0., z};
    }

    // Accept a single explicitly labelled overall XYZ triple. A blank, a
    // local section, or the first three numbers in the request are not an envelope.
    static const std::regex overall(
        R"((?:\boverall (?:dimensions|size)|\bbounding box|外形尺寸|整体尺寸|总尺寸)(?: are| is| of|为)?[ :=]{0,5})"
        R"(([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,4}(?:mm {0,4})?(?:by|x|×) {0,4})"
        R"(([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,4}(?:mm {0,4})?(?:by|x|×) {0,4})"
        R"(([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,4}mm\b)");
    std::sregex_iterator match(text.begin(), text.end(), overall), end;
    if (match != end) {
        const auto first = *match;
        const double x = dimension_mm(first[1]), y = dimension_mm(first[2]), z = dimension_mm(first[3]);
        if (++match == end && x > 0 && y > 0 && z > 0 && !has("before cutting") && !has("before detents"))
            design["parts"][0]["size_mm"] = {x, y, z};
    } else {
        // Keep these labels in one uninterrupted phrase. A separate slot
        // depth or rib height elsewhere in the request is not a body extent.
        static const std::regex envelope(
            R"((?:^|[ ,])([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,4}mm wide[, ]{1,4})"
            R"(([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,4}mm deep[, ]{1,4}(?:and )?)"
            R"(([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,4}mm (?:high|tall)\b)");
        std::sregex_iterator seq(text.begin(), text.end(), envelope);
        if (seq != end) {
            const auto first = *seq;
            const double x = dimension_mm(first[1]), y = dimension_mm(first[2]), z = dimension_mm(first[3]);
            if (++seq == end && x > 0 && y > 0 && z > 0 && (has("stand") || has("overall") || has("envelope")))
                design["parts"][0]["size_mm"] = {x, y, z};
        }
    }
    return design;
}

void bind_design_dimensions(GenerateModelRequest& request, const std::string& prompt)
{
    if (!request.object_id.empty())
        return;
    // Keep the actual resolution with the saved source. Do not rewrite an
    // existing model on edit, or override deliberately coarse polygons.
    const auto set_resolution = [](std::string& code) {
        static const std::string defaults = "\n$fa=4; $fs=0.2;\n";
        if (code.size() + defaults.size() <= MAX_OPENSCAD_CODE_BYTES &&
            (code.find("cylinder") != std::string::npos || code.find("circle") != std::string::npos) &&
            code.find("$fa") == std::string::npos && code.find("$fs") == std::string::npos)
            code += defaults;
    };
    set_resolution(request.code);
    set_resolution(request.alternative_code);
    if (prompt.empty() || prompt.size() > 8000)
        return;

    const std::string text = measurement_text(prompt);
    const auto has = [&](const char* word) { return text.find(word) != std::string::npos; };
    // These flags originate only in the current user turn. Never use a generated
    // requirements list as evidence that the user specified a constraint.
    auto& sources = request.measurement_sources;
    sources["new_design"] = true;
    if (creative_design(prompt))
        sources["creative"] = true;
    if (request.design.is_object() && request.design.value("support_free", false) &&
        !has("support") && !has("支撑") && !has("支撐") && !has("stütz") && !has("soporte") && !has("поддерж"))
        sources["suggested_support_free"] = true;
    if (!request.parts.empty()) {
        // Record only explicitly per-side gaps. Do not equate diametral
        // clearance, press fits or an unspecified general tolerance with a gap.
        if (request.parts.size() == 2 && !request.design.contains("assembly") &&
            !has("about ") && !has("not ") && !has("instead") && !has("approximately") && !has("tolerance") &&
            !has("±") && !has("+/-") && !has("interference") && !has("press fit")) {
            static const std::regex gap(
                R"(\b(?:gap|clearance)(?: of| is)?[ =:]{1,4}([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,3}mm (?:on |per )?(?:each |every )?side\b)");
            static const std::regex suffix(
                R"((?:^|[ ,])([0-9]{1,4}(?:\.[0-9]{1,6})?) {0,3}mm (?:gap|clearance) (?:per |on each |each )side\b)");
            const double a = unique_measure(text, gap), b = unique_measure(text, suffix);
            const auto part = [&](const char* name) {
                return std::find(request.parts.begin(), request.parts.end(), name) != request.parts.end();
            };
            const std::string body = part("box") ? "box" : part("case") ? "case" : part("body") ? "body" : "";
            const std::string lid  = part("lid") ? "lid" : part("cover") ? "cover" : part("cap") ? "cap" : "";
            if (!body.empty() && !lid.empty() && ((a > 0.) != (b > 0.)))
                sources["wall_clearance"] = {{"body", body}, {"lid", lid}, {"per_side_mm", std::max(a, b)}};
        }
        return;
    }
    // A tool may copy the requested body dimensions into the finished
    // envelope. Reclassify only exact matches supported by the user prompt.
    // Saved designs and separately stated overall limits stay strict.
    if (const auto targets = source_design_contract(prompt, {}).at("parts").at(0); targets.contains("body_size_mm")) {
        const auto& body = targets.at("body_size_mm");
        if (request.design.is_null())
            request.design = {{"parts", json::array({{{"part", ""}}})}};
        auto& part = request.design.at("parts").at(0);
        const bool labelled = part.contains("body_size_mm");
        static const std::regex finished(
            R"(\b(?:overall|finished|including|bounding box|envelope|maximum|limit|fit within|at most)\b|)"
            R"(外形|外廓|包围盒|包圍盒|整体尺寸|整體尺寸|总宽|總寬|总尺寸|總尺寸|含装饰|含裝飾|最大|不超过|不超過)");
        const bool reclassify = !labelled && part.contains("size_mm") && !std::regex_search(text, finished);
        if (!labelled)
            part["body_size_mm"] = body;
        for (size_t i = 0; i < 3; ++i) {
            if (body[i] == 0.)
                continue;
            part["body_size_mm"][i] = body[i];
            if (reclassify && part["size_mm"][i] == body[i])
                part["size_mm"][i] = 0.;
        }
        // Carry explicit finished dimensions into tool-driven requests even
        // when their generated specification omitted an axis.
        if (targets.contains("size_mm")) {
            if (!part.contains("size_mm"))
                part["size_mm"] = targets["size_mm"];
            for (size_t i = 0; i < 3; ++i)
                if (targets["size_mm"][i] > 0.)
                    part["size_mm"][i] = targets["size_mm"][i];
        }
        sources["body_size_mm"] = body;
    }
    if (const auto openings = through_openings(text); !openings.empty())
        sources["through_openings"] = openings;
    if (!has("overall") && !has("bounding box") && !has("envelope") && !has("外形尺寸") && !has("包围盒")) {
        // A stock diameter before machining and a swept local cross section
        // need not equal the finished object's axis-aligned extents.
        if (has("original diameter") || has("blank diameter") || has("毛坯直径"))
            sources["blank_diameter"] = true;
        if ((has("twist") || has("扭转")) && (has("section") || has("截面")))
            sources["twisted_section"] = true;
    }
    // A named slot width is a user constraint even if the model picked
    // an unusable probe. Match the complete value with its own unit. Never
    // extract an unrelated envelope width or infer a new probe position.
    if (request.design.is_object() && request.design.at("parts").at(0).contains("features")) {
        static const std::regex named_width(
            R"((?:\b(?:gap|opening|slot|channel|groove) (?:width )?(?:of |is |[=:] ?)?|(?:槽宽|间隙宽|开口宽)(?:度)?(?:为|是|=)?)[ \t]{0,4}([0-9]{1,4}(?:\.[0-9]{1,6})?)[ \t]{0,4}mm\b)");
        static const std::regex wide_gap(
            R"((?:^|[ \t,])([0-9]{1,4}(?:\.[0-9]{1,6})?)[ \t]{0,4}mm[- ](?:wide[- ])?(?:gap|opening|slot|channel|groove)\b)");
        const auto& features = request.design.at("parts").at(0).at("features");
        for (const auto* pattern : {&named_width, &wide_gap})
            for (std::sregex_iterator it(text.begin(), text.end(), *pattern), end; it != end; ++it) {
                const double width = dimension_mm((*it)[1].str());
                for (size_t i = 0; i < features.size(); ++i)
                    if (features[i].at("kind") == "gap" && features[i].at("width_mm") == width)
                        sources["requested_gap_widths"][std::to_string(i)] = width;
            }
    }
    static const std::regex metric_fastener(R"(\bm[0-9])");
    if (!has("screw") && !has("clearance") && !has("螺") && !has("间隙") && !has("vis ") &&
        !std::regex_search(text, metric_fastener))
        sources["no_fastener_specified"] = true;
    const bool simple_round = (has("spacer") || has("standoff") || has("washer") || has("cylindrical body")) &&
        !has("shaft") && !has("section") && !has("horizontal") && !has("along x") && !has("along y") && !has("hex");
    static const std::regex through(R"((?:^|[ \t,])([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm (?:diameter )?through (?:hole|bore)\b)");
    static const std::regex od(R"(\b(?:od|outside diameter|outer diameter)\s{0,6}(?:of |is |[=:] ?)?([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm\b)");
    static const std::regex suffix(R"((?:^|[ \t,])([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm (?:od|outside diameter|outer diameter)\b)");
    const double a = simple_round ? unique_measure(text, od) : 0.;
    const double b = simple_round ? unique_measure(text, suffix) : 0.;
    const double outside = (a > 0.) != (b > 0.) ? std::max(a, b) : 0.;
    static const std::regex ambiguous(
        R"(\b(not|instead|except|approximately|about|between|either|or|tapered|conical|stepped|flanged)\b|[0-9] {0,4}(to|-)[ ]{0,4}[0-9])");
    const bool uncertain = std::regex_search(text, ambiguous);
    const bool coaxial = outside > 0. && !uncertain && !has("offset") && !has("off-center") && !has("off-centre") &&
                         !has("eccentric") && !has("parallel to") && !has("counterbore") && !has("countersink") &&
                         !has("cross") && !has("angle") && !has("additional") && !has("second") && !has("flat");
    const double inside = coaxial ? unique_measure(text, through) : 0.;
    if (!uncertain)
        reconcile_probes(request, text, inside, outside);
    // A pin explicitly shared by both ears must engage both, even when a
    // supplied station happens to be inside only one ear. Different axes or
    // centerlines make the mapping ambiguous, so leave those declarations alone.
    const bool shared_pin = (has("both ears") || has("two ears")) && (has("common") || has("coaxial") || has("through both")) &&
                            (has("pin hole") || has("pin bore") || has("pin through") || has("pin-hole"));
    if (shared_pin && request.design.is_object() && !has("not ") && !has("instead")) {
        auto& part = request.design.at("parts").at(0);
        std::vector<json*> bores;
        if (part.contains("holes"))
            for (auto& h : part.at("holes"))
                bores.push_back(&h);
        if (part.contains("features"))
            for (auto& f : part.at("features"))
                if (f.at("kind") == "bore")
                    bores.push_back(&f);
        const auto same_line = [&](const json* candidate) {
            const auto& first = *bores.front();
            if (candidate == &first)
                return true;
            if (candidate->at("axis") != first.at("axis") || !candidate->contains("center_mm") || !first.contains("center_mm"))
                return false;
            const int axis = first.at("axis").get<std::string>()[0] - 'x';
            for (int j : {(axis + 1) % 3, (axis + 2) % 3})
                if (first.at("center_mm").at(j) != candidate->at("center_mm").at(j))
                    return false;
            return true;
        };
        if (!bores.empty() && std::all_of(bores.begin(), bores.end(), same_line)) {
            for (auto* bore : bores)
                (*bore)["paired"] = true;
            request.measurement_sources["from_prompt"].push_back({{"kind", "bore"}, {"paired", true}});
        }
    }
    const auto profile = design_profile_target(prompt);
    if (!profile.empty()) {
        if (request.design.is_null())
            request.design = {{"parts", json::array({{{"part", ""}}})}};
        auto& features = request.design.at("parts").at(0)["features"];
        if (features.is_null())
            features = json::array();
        auto it = std::find_if(features.begin(), features.end(), [&](const json& f) {
            return f.at("kind") == profile.at("kind");
        });
        if (it != features.end()) {
            // Program coordinates can be rotated. Keep the provider's frame
            // while locking the dimensions that were explicit in the request.
            for (const char* key : {"lengths_mm", "heights_mm", "diameters_mm", "diameter_mm", "width_mm", "wall_mm"})
                if (profile.contains(key))
                    (*it)[key] = profile.at(key);
        } else if (features.size() < MAX_DESIGN_FEATURES) {
            features.push_back(profile);
            it = features.end() - 1;
        } else
            throw std::runtime_error("Include the requested profile within the eight functional checks for this part.");
        cap_bound_tolerance(*it, text);
        request.measurement_sources["from_prompt"].push_back(*it);
    }

    if (uncertain)
        return;

    // Avoid interpreting a partial number, multiple candidate values or an
    // implicit unit as an exact constraint. Use a locale-independent decimal.
    auto single = [&](const std::regex& pattern) { return unique_measure(text, pattern); };
    auto bind = [&](const char* kind, const char* axis, const char* key, double mm, double depth = 0.) {
        if (mm <= 0.)
            return;
        if (request.design.is_null())
            request.design = {{"parts", json::array({{{"part", ""}}})}};
        auto& part = request.design.at("parts").at(0);
        auto& features = part["features"];
        if (features.is_null())
            features = json::array();
        json* target = nullptr;
        for (auto& f : features) {
            // A cable opening on X and a cradle on Y are independent targets.
            if (f.at("kind") != kind || f.at("axis") != axis)
                continue;
            if (target)
                return; // Several local sections or pockets need explicit mapping.
            target = &f;
        }
        if (!target) {
            if (features.size() >= MAX_DESIGN_FEATURES)
                return;
            features.push_back({{"kind", kind}, {"axis", axis}});
            target = &features.back();
        }
        (*target)[key] = mm;
        cap_bound_tolerance(*target, text);
        if (target->at("kind") == "cylinder")
            target->erase("length_mm"); // Full outside diameter, not just a local band.
        if (depth > 0.) {
            target->erase("center_mm"); // Centered on the upper face of the part.
            (*target)["side"] = "max";
            (*target)["depth_mm"] = depth;
        }
        request.measurement_sources["from_prompt"].push_back(*target);
    };
    bind("cylinder", "z", "diameter_mm", outside);
    if (inside > 0. && outside > inside) {
        auto& part = request.design.at("parts").at(0);
        if (!part.contains("holes") || part.at("holes").empty())
            bind("bore", "z", "diameter_mm", inside);
        else if (part.at("holes").size() == 1 && part.at("holes").at(0).at("axis") == "z") {
            auto& hole = part.at("holes").at(0);
            hole["diameter_mm"] = inside;
            if (part.contains("features"))
                for (auto& f : part.at("features"))
                    if (f.at("kind") == "bore" && f.at("axis") == hole.at("axis") && f.contains("center_mm") &&
                        f.at("center_mm") == hole.at("center_mm")) {
                        f["diameter_mm"] = inside;
                        cap_bound_tolerance(f, text);
                    }
            if (!has("tolerance") && !has("公差") && !has("+/-") && !has("±"))
                hole["tolerance_mm"] = std::min({0.1, hole.value("tolerance_mm", 0.1), part.value("tolerance_mm", 0.2)});
            request.measurement_sources["from_prompt"].push_back({{"kind", "bore"}, {"diameter_mm", inside}});
        }
    }
    if ((has("from the top") || has("from top")) && !has("off-center") && !has("off-centre") &&
        !has("square pocket") && !has("rectangular pocket")) {
        static const std::regex pocket(R"(\bcent(?:ered|red)\s{1,4}([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm (?:diameter )?blind (?:pocket|bore|hole)\b)");
        static const std::regex depth(R"((?:^|[ \t,])([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm deep\b)");
        if (const double mm = single(depth); mm > 0.)
            bind("pocket", "z", "diameter_mm", single(pocket), mm);
    }
    if (has("cradle") && has("front stop")) {
        static const std::regex gap(R"((?:^|[ \t,])([0-9]{1,4}(?:\.[0-9]{1,6})?)\s{0,4}mm (?:deep )?cradle\b)");
        bind("gap", "y", "width_mm", single(gap));
    }
}

static json design_schema()
{
    const json notes = {{"type", "array"}, {"maxItems", 12}, {"items", {{"type", "string"}, {"maxLength", 180}}}};
    return {{"type", "object"}, {"additionalProperties", false},
            {"description", "Measurable contract in the original code frame before auto-orientation. Use part='' for a single solid. "
                            "Keep requirements, assumptions and derived dimensions distinct. Include every part."},
            {"properties", {{"requirements", notes}, {"assumptions", notes}, {"derived", notes},
                            {"assembly", design_assembly_schema()},
                            {"parts", {{"type", "array"}, {"minItems", 1}, {"maxItems", int(MAX_MODEL_PARTS)}, {"items", design_part_schema()}}},
                            {"support_free", {{"type", "boolean"}}},
                            {"verify_slice", {{"type", "boolean"}}}}},
            {"required", {"parts"}}};
}

void validate_design(const json& design, const std::vector<std::string>& parts)
{
    if (design.is_null())
        return; // older designs did not record a contract
    if (!design.is_object() || !design.contains("parts") || !design.at("parts").is_array() ||
        design.at("parts").size() != std::max<size_t>(1, parts.size()))
        throw std::runtime_error("Provide one design.parts entry per part. For a single solid use part=''.");
    for (auto it = design.begin(); it != design.end(); ++it) {
        const auto& key = it.key();
        if (key == "parts")
            continue;
        if (key == "assembly") {
            const auto poses = design_assembly_poses(parse_design_assembly_spec(*it));
            if (poses.size() != parts.size() || std::any_of(parts.begin(), parts.end(), [&](const auto& p) { return poses.count(p) != 1; }))
                throw std::runtime_error("Provide one assembly placement per named part, in program coordinates.");
            continue;
        }
        if (key == "requirements" || key == "assumptions" || key == "derived") {
            if (!it->is_array() || it->size() > 12)
                throw std::runtime_error("Use up to twelve design notes per category.");
            for (const auto& note : *it)
                if (!note.is_string() || characters(note.get<std::string>()) > 180)
                    throw std::runtime_error("A design note must be at most 180 characters.");
        } else if ((key != "support_free" && key != "verify_slice") || !it->is_boolean())
            throw std::runtime_error("Unknown or invalid design field: " + key);
    }
    std::set<std::string> expected(parts.begin(), parts.end());
    if (expected.empty())
        expected.insert("");
    for (const auto& part : design.at("parts"))
        if (!expected.erase(parse_design_part_spec(part).part))
            throw std::runtime_error("Each design target must name one unique generated part.");
}

json generate_model_schema()
{
    return {{"type", "object"},
            {"properties",
             {{"design", design_schema()},
              {"alternative_code", {{"type", "string"}, {"maxLength", int(MAX_OPENSCAD_CODE_BYTES)},
                   {"description", "Optional second complete solution for a difficult new design. Same part names and design constraints. "
                                   "Only the better passing solution is imported. Omit for routine parts and changes."}}},
              {"name", {{"type", "string"}, {"maxLength", 64}, {"description", "Short object name shown in the object list."}}},
              {"code",
               {{"type", "string"},
                {"maxLength", int(MAX_OPENSCAD_CODE_BYTES)},
                {"description", "Complete OpenSCAD program in millimetres. Z = 0 is the plate and +Z the print direction: draw the "
                                "solid lying as it should print, with its largest flat face on Z = 0. Define all except the built-in "
                                "orca_ modules inline. With parts, the program says part = \"all\"; at its top level and draws only the "
                                "part named when part holds one of the names, each lying as it prints; with \"all\" it may draw "
                                "them assembled."}}},
              {"object_id",
               {{"type", "string"},
                {"maxLength", 32},
                {"description", "Empty for a new object, or the ID of an object made by generate_model to rebuild it in place. For a "
                                "design in parts, the ID of any of its objects rebuilds them all."}}},
              {"parts",
               {{"type", "array"},
                {"maxItems", int(MAX_MODEL_PARTS)},
                {"items", {{"type", "string"}, {"maxLength", 32}}},
                {"description", "Leave out for one solid. For a design printed in several parts: their names, of a-z, 0-9 and _. The "
                                "application builds the program once for each name, with part set to it, and puts each part on "
                                "the plate as an object of its own."}}}}},
            {"required", {"name", "code", "object_id"}},
            {"additionalProperties", false}};
}

GenerateModelRequest parse_generate_model(const json& arguments)
{
    if (!arguments.is_object())
        throw std::runtime_error("Tool arguments must be an object.");
    for (auto it = arguments.begin(); it != arguments.end(); ++it)
        if (it.key() != "name" && it.key() != "code" && it.key() != "object_id" && it.key() != "parts" && it.key() != "design" &&
            it.key() != "alternative_code")
            throw std::runtime_error("Unexpected generate_model argument.");
    for (const char* key : {"name", "code", "object_id"})
        if (!arguments.contains(key) || !arguments[key].is_string())
            throw std::runtime_error(std::string("generate_model requires ") + key + " as a string.");
    GenerateModelRequest request{one_line(arguments["name"].get<std::string>()), arguments["code"].get<std::string>(),
                                 arguments["object_id"].get<std::string>()};
    if (request.name.empty() || characters(request.name) > 64)
        throw std::runtime_error("The generate_model name must be 1 to 64 characters.");
    if (request.object_id.size() > 20 ||
        !std::all_of(request.object_id.begin(), request.object_id.end(), [](char ch) { return std::isdigit((unsigned char) ch); }))
        throw std::runtime_error("object_id must be empty or an object ID from get_model_context.");
    check_openscad_code(request.code);
    // Nothing, null and an empty list all mean one solid.
    if (const auto parts = arguments.find("parts"); parts != arguments.end() && !parts->is_null() && !(parts->is_array() && parts->empty())) {
        request.parts = parse_part_names(*parts);
        // Fails here, before OpenSCAD runs, when the program cannot be told which part to draw.
        part_program(request.code, request.parts.front());
    }
    if (arguments.contains("design"))
        request.design = arguments.at("design");
    validate_design(request.design, request.parts);
    if (arguments.contains("alternative_code")) {
        request.alternative_code = arguments.at("alternative_code").get<std::string>();
        if (!request.object_id.empty() || !request.design.is_object() || request.alternative_code == request.code)
            throw std::runtime_error("Alternative programs require a new design, a shared design specification and two distinct solutions.");
        check_openscad_code(request.alternative_code);
        if (!request.parts.empty())
            part_program(request.alternative_code, request.parts.front());
    }
    return request;
}

json edit_model_code_schema()
{
    return {{"type", "object"},
            {"properties",
             {{"design", design_schema()},
              {"object_id", {{"type", "string"}, {"maxLength", 32}, {"description", "ID of an object made by generate_model."}}},
              {"edits",
               {{"type", "array"},
                {"minItems", 1},
                {"maxItems", int(MAX_CODE_EDITS)},
                {"items",
                 {{"type", "object"},
                  {"properties",
                   {{"old",
                     {{"type", "string"},
                      {"description", "Text exactly as it is in the current code, with enough around it to occur only once."}}},
                    {"new", {{"type", "string"}, {"description", "What takes its place; empty removes it."}}}}},
                  {"required", {"old", "new"}},
                  {"additionalProperties", false}}}}},
              {"name", {{"type", "string"}, {"maxLength", 64}, {"description", "A new object name; leave out to keep the name."}}},
              {"parts",
               {{"type", "array"},
                {"maxItems", int(MAX_MODEL_PARTS)},
                {"items", {{"type", "string"}, {"maxLength", 32}}},
                {"description", "Only for a design in parts, and only when the edits add or remove a part: all the part names as "
                                "they are after the edits. Leave out to keep the parts as they are."}}}}},
            {"required", {"object_id", "edits"}},
            {"additionalProperties", false}};
}

EditModelRequest parse_edit_model_code(const json& arguments)
{
    if (!arguments.is_object())
        throw std::runtime_error("Tool arguments must be an object.");
    std::optional<std::vector<std::string>> request_parts;
    for (auto it = arguments.begin(); it != arguments.end(); ++it)
        if (it.key() != "object_id" && it.key() != "edits" && it.key() != "name" && it.key() != "parts" && it.key() != "design")
            throw std::runtime_error("Unexpected edit_model_code argument.");
    if (const auto parts = arguments.find("parts"); parts != arguments.end() && !parts->is_null() && !(parts->is_array() && parts->empty()))
        request_parts = parse_part_names(*parts);
    if (!arguments.contains("object_id") || !arguments["object_id"].is_string())
        throw std::runtime_error("edit_model_code requires object_id as a string.");
    EditModelRequest request;
    if (arguments.contains("design"))
        request.design = arguments.at("design");
    request.parts     = std::move(request_parts);
    request.object_id = arguments["object_id"].get<std::string>();
    if (request.object_id.empty() || request.object_id.size() > 20 ||
        !std::all_of(request.object_id.begin(), request.object_id.end(), [](char ch) { return std::isdigit((unsigned char) ch); }))
        throw std::runtime_error("object_id must be the ID of an object made by generate_model.");
    if (arguments.contains("name") && !arguments["name"].is_null()) {
        if (!arguments["name"].is_string())
            throw std::runtime_error("The edit_model_code name must be a string.");
        request.name = one_line(arguments["name"].get<std::string>());
        if (characters(request.name) > 64)
            throw std::runtime_error("The edit_model_code name must be at most 64 characters.");
    }
    // An array written as its own text, as some models send arrays, means the same.
    json edits = arguments.value("edits", json());
    if (edits.is_string()) {
        auto decoded = json::parse(edits.get_ref<const std::string&>(), nullptr, false);
        if (decoded.is_array())
            edits = std::move(decoded);
    }
    if (!edits.is_array() || edits.empty() || edits.size() > MAX_CODE_EDITS)
        throw std::runtime_error("edit_model_code needs 1 to " + std::to_string(MAX_CODE_EDITS) + " edits, each with old and new.");
    for (const auto& edit : edits) {
        if (!edit.is_object() || edit.size() != 2 || !edit.contains("old") || !edit.contains("new") || !edit["old"].is_string() ||
            !edit["new"].is_string())
            throw std::runtime_error("Each edit has old and new, both strings, and nothing else.");
        request.edits.push_back({edit["old"].get<std::string>(), edit["new"].get<std::string>()});
    }
    return request;
}

std::string apply_code_edits(std::string code, const std::vector<CodeEdit>& edits)
{
    replace_all(code, "\r\n", "\n");
    size_t number = 0;
    for (auto edit : edits) {
        const auto which = "Edit " + std::to_string(++number) + ": ";
        replace_all(edit.old_text, "\r\n", "\n");
        replace_all(edit.new_text, "\r\n", "\n");
        if (edit.old_text.empty())
            throw std::runtime_error(which + "old is empty. Nothing was changed.");
        if (edit.old_text == edit.new_text)
            throw std::runtime_error(which + "old and new are the same. Nothing was changed.");
        size_t count = 0, first = std::string::npos;
        for (size_t at = code.find(edit.old_text); at != std::string::npos; at = code.find(edit.old_text, at + 1)) {
            if (count++ == 0)
                first = at;
        }
        if (count == 0)
            throw std::runtime_error(which + "its old text is not in the code. Nothing was changed. The code may differ from what you "
                                             "remember, down to spaces and line breaks: read it with get_model_source.");
        if (count > 1)
            throw std::runtime_error(which + "its old text occurs " + std::to_string(count) +
                                     " times in the code. Nothing was changed. Add text around it so that it occurs once.");
        code.replace(first, edit.old_text.size(), edit.new_text);
    }
    return code;
}

void check_openscad_code(const std::string& code)
{
    if (code.empty() || code.size() > MAX_OPENSCAD_CODE_BYTES)
        throw std::runtime_error("The OpenSCAD code must be 1 to 65536 bytes.");
    if (code.find('\0') != std::string::npos)
        throw std::runtime_error("The OpenSCAD code contains a NUL character.");
    // Words that read files. Legacy linear_extrude and rotate_extrude take file=.
    static const std::set<std::string> blocked = {"import",     "import_dxf", "import_off", "import_stl",         "include",
                                                  "use",        "surface",    "file",       "dxf_linear_extrude", "dxf_rotate_extrude",
                                                  "dxf_dim",    "dxf_cross"};
    // Comments and string literals are skipped the way OpenSCAD's lexer skips them.
    for (size_t i = 0; i < code.size();) {
        const char ch = code[i];
        if (ch == '/' && i + 1 < code.size() && code[i + 1] == '/') {
            i = code.find('\n', i);
            if (i == std::string::npos)
                break;
        } else if (ch == '/' && i + 1 < code.size() && code[i + 1] == '*') {
            // OpenSCAD reports an unterminated comment itself.
            const auto end = code.find("*/", i + 2);
            i              = end == std::string::npos ? code.size() : end + 2;
        } else if (ch == '"') {
            for (++i; i < code.size() && code[i] != '"'; i += code[i] == '\\' ? 2 : 1)
                ;
            ++i;
        } else if (identifier_start(ch)) {
            size_t end = i;
            while (end < code.size() && identifier_char(code[end]))
                ++end;
            const auto word = code.substr(i, end - i);
            if (blocked.count(word))
                throw std::runtime_error("The OpenSCAD code uses '" + word +
                                         "', which reads files. Write every shape, module and function inline instead of importing "
                                         "or including files.");
            i = end;
        } else
            ++i;
    }
}

namespace {
// Read only two literal arrays. JSON is a deliberately small common subset:
// expressions, ranges, selectors and nonliteral argument lists stay with OpenSCAD.
std::optional<std::string> literal_polyhedron(const std::string& args)
{
    size_t pos = 0;
    auto take = [&](const std::string& token) {
        pos = skip_space(args, pos);
        if (args.compare(pos, token.size(), token) != 0)
            return false;
        pos += token.size();
        return true;
    };
    auto array = [&]() -> json {
        const size_t start = skip_space(args, pos);
        if (!take("["))
            return {};
        int depth = 1;
        while (pos < args.size()) {
            const char c = args[pos++];
            if (c == '[' && ++depth > 2)
                break;
            if (c == ']' && --depth == 0)
                return json::parse(args.substr(start, pos - start), nullptr, false);
        }
        return {};
    };
    if (!take("(") || (take("points") && !take("=")))
        return {};
    const auto points = array();
    if (!take(",") || (take("faces") && !take("=")))
        return {};
    const auto faces = array();
    if (!take(")") || skip_space(args, pos) != args.size() || !points.is_array() || !faces.is_array() ||
        points.size() < 4 || points.size() > 256 || faces.empty() || faces.size() > 512)
        return {};

    std::vector<Vec3d> vertices;
    for (const auto& p : points) {
        if (!p.is_array() || p.size() != 3 || !p[0].is_number() || !p[1].is_number() || !p[2].is_number())
            return {};
        const Vec3d v(p[0].get<double>(), p[1].get<double>(), p[2].get<double>());
        if (!v.allFinite() || v.norm() > 1e5)
            return {};
        for (const auto& other : vertices)
            if ((other - v).norm() < 1e-6) // OpenSCAD may weld repeated positions.
                return {};
        vertices.push_back(v);
    }

    struct Edge { int uses = 0, balance = 0; };
    std::map<std::pair<size_t, size_t>, Edge> edges;
    bool reversed = false;
    for (const auto& face : faces) {
        if (!face.is_array() || face.size() < 3 || face.size() > vertices.size())
            return {};
        std::vector<bool> used(vertices.size(), false);
        std::vector<size_t> indices;
        for (const auto& v : face) {
            if (!v.is_number_unsigned() || v.get<json::number_unsigned_t>() >= vertices.size())
                return {};
            const size_t i = v.get<size_t>();
            if (used[i])
                return {};
            used[i] = true;
            indices.push_back(i);
        }
        const Vec3d& origin = vertices[indices.front()];
        Vec3d normal = Vec3d::Zero();
        double scale = 0.;
        size_t a = indices.back();
        for (size_t b : indices) {
            auto& edge = edges[std::minmax(a, b)];
            if (++edge.uses > 2)
                return {}; // Ambiguous touching shells.
            edge.balance += a < b ? 1 : -1;
            scale += (vertices[b] - origin).squaredNorm();
            normal += (vertices[a] - origin).cross(vertices[b] - origin);
            a = b;
        }

        // OpenSCAD wants clockwise exterior faces. A right-handed normal
        // pointing strictly away from every other point proves the opposite.
        // An internal cavity has surrounding points on both sides of its plane.
        if (normal.norm() < 1e-8 + 1e-9 * scale)
            return {};
        normal.normalize();
        bool outside = true, behind = false;
        for (size_t i = 0; i < vertices.size(); ++i) {
            const double d = normal.dot(vertices[i] - origin);
            if (used[i] ? std::abs(d) > 1e-7 : (d != 0. && d >= -1e-6))
                outside = false;
            behind |= d < -1e-6;
        }
        reversed |= outside && behind;
    }
    for (const auto& [key, edge] : edges) {
        if (edge.uses == 2 && !edge.balance)
            continue;
        const auto label = "polyhedron edge [" + std::to_string(key.first) + "," + std::to_string(key.second) + "]";
        if (edge.uses == 1) {
            // A longer edge may be split across multiple collinear segments.
            const Vec3d axis = (vertices[key.second] - vertices[key.first]).normalized();
            for (size_t i = 0; i < vertices.size(); ++i)
                if (i != key.first && i != key.second && (vertices[i] - vertices[key.first]).cross(axis).norm() < 1e-6)
                    return {};
            return label + " occurs only once. Close the shell so every edge is shared by two faces.";
        }
        return label + " runs in the same direction in both faces. Reverse one traversal so the directions oppose each other.";
    }
    if (reversed)
        return "A polyhedron exterior face is wound backwards. Order the exterior faces clockwise as seen from outside.";
    return {};
}
} // namespace

std::optional<std::string> openscad_geometry_issue(const std::string& code)
{
    if (code.size() > MAX_OPENSCAD_CODE_BYTES || code.find("polyhedron") == std::string::npos)
        return {};
    std::string text = code;
    for (size_t i = 0; i < text.size();) {
        const size_t start = i;
        if (text.compare(i, 2, "//") == 0)
            i = std::min(text.find('\n', i), text.size());
        else if (text.compare(i, 2, "/*") == 0) {
            i = text.find("*/", i + 2);
            if (i == std::string::npos)
                return {};
            i += 2;
        } else if (text[i] == '"') {
            for (++i; i < text.size() && text[i] != '"'; i += text[i] == '\\' ? 2 : 1)
                ;
            if (i >= text.size())
                return {};
            ++i;
        } else if (text[i++] == '!' && (i == text.size() || text[i] != '='))
            return {}; // A root modifier can disable other statements. A != comparison cannot.
        else
            continue;
        std::fill(text.begin() + start, text.begin() + i, text[start] == '"' ? '?' : ' ');
    }

    // Only top-level statements and direct zero-argument helpers are eligible.
    // Unknown wrappers, control flow and parameterized helpers have no proven reachability.
    std::vector<std::string> scope(1);
    std::set<std::string> declared, invoked;
    std::map<std::string, std::string> issues;
    for (size_t start = 0, end; (end = text.find_first_of("{};", start)) != std::string::npos; start = end + 1) {
        size_t pos = skip_space(text, start);
        auto word = [&]() {
            const size_t first = pos;
            while (pos < end && identifier_char(text[pos]))
                ++pos;
            const auto token = text.substr(first, pos - first);
            pos = skip_space(text, pos);
            return token;
        };
        auto name = word();
        const bool module = name == "module";
        if (module)
            name = word();
        if (scope.size() > 64 || name.size() > 128)
            return {};
        const bool csg = name == "union" || name == "difference" || name == "intersection" || name == "hull";
        if (module && (scope.size() != 1 || name.empty() || csg || name == "polyhedron" || !declared.insert(name).second))
            return {};
        const size_t close = pos < end && text[pos] == '(' ? skip_space(text, pos + 1) : end;
        const bool empty_call = close < end && text[close] == ')' && skip_space(text, close + 1) == end;
        if (text[end] == '{') {
            const auto child = empty_call && module ? name : empty_call && csg ? scope.back() : "?";
            scope.push_back(child);
        } else if (text[end] == '}') {
            if (scope.size() == 1)
                return {};
            scope.pop_back();
        } else if (!module && scope.back() != "?" && name == "polyhedron") {
            if (auto issue = literal_polyhedron(text.substr(pos, end - pos)))
                issues.emplace(scope.back(), *issue);
        } else if (!module && scope.back().empty() && empty_call)
            invoked.insert(name);
    }
    if (scope.size() == 1)
        for (const auto& [owner, issue] : issues)
            if (owner.empty() || invoked.count(owner))
                return issue;
    return {};
}

std::string openscad_messages(const std::string& log, const std::string& directory)
{
    std::string text = log;
    // OpenSCAD prints file names with forward slashes on every platform.
    auto folder = directory;
    std::replace(folder.begin(), folder.end(), '\\', '/');
    while (!folder.empty() && folder.back() == '/')
        folder.pop_back();
    if (!folder.empty()) {
        replace_all(text, folder + "/", "");
        auto native = folder;
        std::replace(native.begin(), native.end(), '/', '\\');
        replace_all(text, native + "\\", "");
    }
    std::istringstream       lines(text);
    std::vector<std::string> kept;
    size_t                   bytes = 0, omitted = 0;
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        // Notes about OpenSCAD's own installation say nothing about the code, and they came with every result.
        if (line.empty() || line.rfind("Fontconfig", 0) == 0 || line.rfind("Could not initialize localization", 0) == 0)
            continue;
        if (kept.size() >= 60 || bytes + line.size() > 6000) {
            ++omitted;
            continue;
        }
        bytes += line.size() + 1;
        kept.push_back(std::move(line));
    }
    std::string result;
    for (const auto& line : kept)
        result += line + "\n";
    if (omitted)
        result += "... " + std::to_string(omitted) + " more lines\n";
    return result;
}

namespace {
// Model copies preserve IDs, instances, painting and shared immutable meshes.
// ModelObject::assign_copy omits these two collections.
Model copy_for_generation(const Model& model)
{
    Model copy = model;
    for (size_t i = 0; i < model.objects.size(); ++i) {
        copy.objects[i]->cut_connectors = model.objects[i]->cut_connectors;
        copy.objects[i]->volume_ids     = model.objects[i]->volume_ids;
    }
    return copy;
}

Model affected_objects(const Model& model, const std::set<std::string>& ids)
{
    Model copy = copy_for_generation(model);
    for (size_t i = copy.objects.size(); i-- > 0;)
        if (!ids.count(std::to_string(copy.objects[i]->id().id)))
            copy.delete_object(i);
    return copy;
}

std::string generated_state(const Model& model, const std::set<std::string>& ids)
{
    const Model affected = affected_objects(model, ids);
    return capture_model_tool_context(affected, {}, {}, MixedFilamentManager{}).id;
}
} // namespace

GeneratedDiscard::GeneratedDiscard(const Model& before, const json& parts)
{
    for (const auto& part : parts)
        if (part.at("status") != "unchanged")
            m_affected.insert(part.at("object_id").get<std::string>());
    for (size_t i = 0; i < before.objects.size(); ++i)
        if (m_affected.count(std::to_string(before.objects[i]->id().id)))
            m_positions.push_back(i);
    if (!m_positions.empty())
        m_before = affected_objects(before, m_affected);
}

void GeneratedDiscard::remember_result(const Model& after)
{
    m_expected = generated_state(after, m_affected);
}

std::optional<PreparedModelEdit> GeneratedDiscard::prepare(const Model& current) const
{
    if (m_expected.empty() || generated_state(current, m_affected) != m_expected)
        return std::nullopt;

    // Keep unrelated edits and unchanged parts. Restore the original IDs so
    // native Undo and older generated cards still refer to the same objects.
    Model combined = copy_for_generation(current);
    for (size_t i = combined.objects.size(); i-- > 0;)
        if (m_affected.count(std::to_string(combined.objects[i]->id().id)))
            combined.delete_object(i);
    Model saved = copy_for_generation(m_before);
    combined.objects.reserve(combined.objects.size() + saved.objects.size());
    for (size_t i = 0; i < m_positions.size(); ++i) {
        const auto position = std::min(m_positions[i], combined.objects.size());
        combined.objects.insert(combined.objects.begin() + position, saved.objects.front());
        saved.objects.erase(saved.objects.begin());
    }
    PreparedModelEdit edit;
    // Transfer ownership and reparent all objects, including the restored ones.
    edit.model.replace_objects(std::move(combined));
    edit.model_changed = true;
    return edit;
}

PreparedModelEdit prepare_generated_parts(const Model&                    original,
                                          std::vector<GeneratedPart>      built,
                                          const GenerateModelRequest&     request,
                                          const std::vector<PlacedPart>&  existing,
                                          const std::optional<PlateRoom>& room,
                                          double                          support_angle_deg)
{
    if (built.empty())
        throw std::runtime_error("OpenSCAD produced no geometry.");
    PreparedModelEdit edit;
    edit.model         = copy_for_generation(original);
    edit.model_changed = true;
    edit.result        = {{"operation", "generate_model"}};
    auto tenth = [](double value) { return std::round(value * 10.) / 10.; };
    struct Fresh
    {
        size_t       index;
        ModelObject* object;
        Vec2d        size;
    };
    std::vector<Fresh> fresh;
    json               items = json::array();
    for (size_t i = 0; i < built.size(); ++i) {
        auto&             part = built[i];
        const std::string who  = part.part.empty() ? "The model" : "The part " + part.part;
        if (part.mesh.empty())
            throw std::runtime_error(part.part.empty() ? "OpenSCAD produced no geometry." :
                                                         who + " has no geometry: the program draws nothing when part is \"" + part.part + "\".");
        if (part.mesh.facets_count() > MAX_GENERATED_TRIANGLES)
            throw std::runtime_error(who + " has " + std::to_string(part.mesh.facets_count()) +
                                     " triangles, more than 1,000,000. Lower $fn or simplify the design.");
        if (const auto size = part.mesh.bounding_box().size(); !size.allFinite() || size.maxCoeff() > 2000.)
            throw std::runtime_error(who + " is larger than 2 metres. OpenSCAD units are millimetres.");
        json item = json::object();
        if (!part.part.empty())
            item["part"] = part.part;
        if (!part.as_is) {
            const auto way = part.way ? *part.way : best_orientation(part.mesh.its, support_angle_deg);
            if (way.turned) {
                Transform3d turn = Transform3d::Identity();
                turn.linear()    = way.rotation;
                part.mesh.transform(turn);
                // The direction of the program's own space that points up now.
                const Vec3d up = way.rotation.transpose() * Vec3d::UnitZ();
                auto        hundredth = [](double value) { return std::round(value * 100.) / 100. + 0.; };
                item["turned"] = {{"reason", way.reason}, {"program_up", {hundredth(up.x()), hundredth(up.y()), hundredth(up.z())}}};
            }
            item["flat_on_plate_mm2"] = tenth(way.chosen.flat_area);
        }
        const auto box = part.mesh.bounding_box();
        // A version that is put back stands as it stood, to the last digit.
        if (!part.as_is)
            part.mesh.translate(-float(box.center().x()), -float(box.center().y()), -float(box.min.z()));
        item["size_mm"]   = {tenth(box.size().x()), tenth(box.size().y()), tenth(box.size().z())};
        item["triangles"] = part.mesh.facets_count();
        const auto        placed = std::find_if(existing.begin(), existing.end(), [&](const PlacedPart& other) { return other.part == part.part; });
        const std::string name   = part.part.empty() ? request.name : request.name + " - " + part.part;
        ModelObject*      object = nullptr;
        ModelVolume*      volume = nullptr;
        if (placed == existing.end()) {
            if (!room || !room->plate.min.allFinite() || !room->plate.max.allFinite())
                throw std::runtime_error("Select a build plate before generating a model.");
            object       = edit.model.add_object();
            object->name = name;
            volume       = object->add_volume(std::move(part.mesh), ModelVolumeType::MODEL_PART, false);
            object->add_instance();
            fresh.push_back({i, object, Vec2d(box.size().x(), box.size().y())});
            item["status"] = "added";
        } else {
            object = &find_object(edit.model, placed->object_id);
            for (auto* candidate : object->volumes)
                if (std::to_string(candidate->id().id) == placed->volume_id)
                    volume = candidate;
            if (!volume)
                throw std::runtime_error("The generated part no longer exists. Read get_model_context again.");
            if (mesh_fingerprint(volume->mesh().its) == mesh_fingerprint(part.mesh.its)) {
                // The same solid as before: it keeps its painting and everything else.
                item["status"]    = "unchanged";
                item["object_id"] = std::to_string(object->id().id);
                item["volume_id"] = std::to_string(volume->id().id);
                items.push_back(std::move(item));
                continue;
            }
            volume->set_mesh(std::move(part.mesh));
            // A volume made from a mesh works out its hull itself; one given a new mesh does not.
            // The hull of a dense round part takes seconds, so it is worked out once.
            volume->calculate_convex_hull();
            // A new ID makes the scene rebuild the part. Painting described the old mesh.
            volume->set_new_unique_id();
            volume->supported_facets.reset();
            volume->seam_facets.reset();
            volume->mmu_segmentation_facets.reset();
            volume->fuzzy_skin_facets.reset();
            item["status"] = "rebuilt";
        }
        volume->name = name;
        object->invalidate_bounding_box();
        object->ensure_on_bed();
        item["object_id"] = std::to_string(object->id().id);
        item["volume_id"] = std::to_string(volume->id().id);
        items.push_back(std::move(item));
    }
    // What the design no longer has leaves the plate with it.
    for (const auto& old : existing)
        if (std::none_of(built.begin(), built.end(), [&](const GeneratedPart& part) { return part.part == old.part; })) {
            edit.model.delete_object(find_object(edit.model, old.object_id).id());
            items.push_back({{"part", old.part}, {"object_id", old.object_id}, {"status", "removed"}});
        }
    if (!fresh.empty()) {
        std::vector<Vec2d> sizes;
        for (const auto& added : fresh)
            sizes.push_back(added.size);
        // Use the surviving instances at their new sizes. Fresh objects still stand at
        // the origin and will be reserved one by one by free_places.
        auto taken = room->taken;
        for (const auto* object : edit.model.objects) {
            if (std::any_of(fresh.begin(), fresh.end(), [&](const Fresh& added) { return added.object == object; }))
                continue;
            for (size_t i = 0; i < object->instances.size(); ++i) {
                const auto box = object->instance_bounding_box(i);
                const BoundingBoxf footprint(Vec2d(box.min.x(), box.min.y()), Vec2d(box.max.x(), box.max.y()));
                if (footprint.overlap(room->plate))
                    taken.push_back(footprint);
            }
        }
        const auto places = free_places(room->plate, std::move(taken), sizes);
        for (size_t i = 0; i < fresh.size(); ++i) {
            fresh[i].object->instances.front()->set_offset(Vec3d(places[i].centre.x(), places[i].centre.y(), 0.));
            fresh[i].object->invalidate_bounding_box();
            fresh[i].object->ensure_on_bed();
            if (!places[i].clear)
                items[fresh[i].index]["placed"] = "No free place of its size is left on the plate: it stands at the centre, over what is there.";
        }
    }
    edit.result["object_id"] = items.front().value("object_id", std::string());
    edit.result["volume_id"] = items.front().value("volume_id", std::string());
    edit.result["parts"]     = std::move(items);
    return edit;
}

PreparedModelEdit prepare_generated_model(const Model&                original,
                                          TriangleMesh                mesh,
                                          const GenerateModelRequest& request,
                                          const std::string&          volume_id,
                                          const std::optional<Vec3d>& plate_center)
{
    std::vector<GeneratedPart> built(1);
    built.front().mesh = std::move(mesh);
    std::vector<PlacedPart> existing;
    if (!request.object_id.empty())
        existing.push_back({std::string(), request.object_id, volume_id});
    std::optional<PlateRoom> room;
    if (plate_center && plate_center->allFinite()) {
        // Room without end and nothing in it: the centre.
        const Vec2d centre(plate_center->x(), plate_center->y()), reach(1e4, 1e4);
        room.emplace();
        room->plate = BoundingBoxf(centre - reach, centre + reach);
    }
    return prepare_generated_parts(original, std::move(built), request, existing, room, 30.);
}

std::uint64_t mesh_fingerprint(const indexed_triangle_set& mesh)
{
    // FNV-1a over the raw vertex and index data.
    std::uint64_t hash = 14695981039346656037ull;
    auto          feed = [&](const void* data, size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < size; ++i)
            hash = (hash ^ bytes[i]) * 1099511628211ull;
    };
    feed(mesh.vertices.data(), mesh.vertices.size() * sizeof(stl_vertex));
    feed(mesh.indices.data(), mesh.indices.size() * sizeof(stl_triangle_vertex_indices));
    return hash;
}

PrintStance print_stance(const indexed_triangle_set& mesh, const Matrix3d& rotation, double support_angle_deg)
{
    PrintStance stance;
    if (mesh.vertices.empty() || mesh.indices.empty())
        return stance;
    std::vector<Vec3d> points;
    points.reserve(mesh.vertices.size());
    Vec3d lo = Vec3d::Constant(std::numeric_limits<double>::max()), hi = Vec3d::Constant(std::numeric_limits<double>::lowest());
    for (const auto& vertex : mesh.vertices) {
        points.push_back(rotation * vertex.cast<double>());
        lo = lo.cwiseMin(points.back());
        hi = hi.cwiseMax(points.back());
    }
    stance.height = hi.z() - lo.z();
    // A face whose normal is within the support angle of straight down hangs too far out.
    const double leaning = std::cos(std::clamp(support_angle_deg, 1., 89.) * PI / 180.);
    double       surface = 0.;
    for (const auto& face : mesh.indices) {
        const Vec3d &a = points[face[0]], &b = points[face[1]], &c = points[face[2]];
        const Vec3d  cross = (b - a).cross(c - a);
        const double twice = cross.norm();
        if (twice <= 0.)
            continue;
        const double area = twice / 2., down = -cross.z() / twice;
        surface += area;
        if (std::max({a.z(), b.z(), c.z()}) - lo.z() <= ON_PLATE_MM) {
            if (down > 0.999)
                stance.flat_area += area;
        } else if (down > leaning + 1e-6)
            stance.overhang_area += area;
    }
    stance.flat     = stance.flat_area >= std::max(MIN_FLAT_MM2, MIN_FLAT_SHARE * (hi.x() - lo.x()) * (hi.y() - lo.y()));
    stance.supports = stance.overhang_area > std::max(MIN_OVERHANG_MM2, MIN_OVERHANG_SHARE * surface);
    stance.slender  = stance.height > SLENDER_HEIGHTS * std::min(hi.x() - lo.x(), hi.y() - lo.y());
    return stance;
}

PrintOrientation best_orientation(const indexed_triangle_set& mesh, double support_angle_deg, bool automatic, const std::function<bool()>& stop)
{
    PrintOrientation result;
    result.written = result.chosen = print_stance(mesh, Matrix3d::Identity(), support_angle_deg);
    // As its program wrote it, it stands firmly and needs no supports: there is nothing to gain.
    if (mesh.indices.empty() || (result.written.flat && !result.written.supports && !result.written.slender))
        return result;
    std::vector<Matrix3d> candidates;
    for (const auto& [axis, angle] : {std::pair{Vec3d::UnitX(), PI / 2.}, std::pair{Vec3d::UnitX(), -PI / 2.}, std::pair{Vec3d::UnitY(), PI / 2.},
                                      std::pair{Vec3d::UnitY(), -PI / 2.}, std::pair{Vec3d::UnitX(), PI}})
        candidates.push_back(Eigen::AngleAxisd(angle, axis).toRotationMatrix());
    if (automatic)
        try {
            // What the slicer's own auto-orient makes of it, which also finds faces that lie along no axis.
            orientation::OrientMeshs items(1);
            items.front().mesh            = TriangleMesh(mesh);
            items.front().rotation_matrix = Matrix3d::Identity();
            orientation::OrientParams params;
            params.progressind   = [](unsigned, std::string) {};
            params.stopcondition = [&] { return stop && stop(); };
            orientation::orient(items, {}, params);
            // Only a true rotation: anything else would bend or mirror the part.
            const Matrix3d& found = items.front().rotation_matrix;
            if (found.allFinite() && (found * found.transpose() - Matrix3d::Identity()).norm() < 1e-6 && found.determinant() > 0.)
                candidates.push_back(found);
        } catch (const std::exception&) {
            // The axis directions remain.
        }
    // Standing comes first, then no supports, then standing firmly, then the larger face on the plate,
    // then the lower part.
    auto better = [](const PrintStance& a, const PrintStance& b) {
        if (a.flat != b.flat)
            return a.flat;
        if (a.supports != b.supports)
            return !a.supports;
        if (a.slender != b.slender)
            return !a.slender;
        if (std::abs(a.flat_area - b.flat_area) > 0.01 * std::max(a.flat_area, b.flat_area))
            return a.flat_area > b.flat_area;
        return a.height < b.height - 1e-6;
    };
    std::optional<PrintStance> best;
    Matrix3d                   rotation = Matrix3d::Identity();
    for (const auto& candidate : candidates) {
        const auto stance = print_stance(mesh, candidate, support_angle_deg);
        if (!best || better(stance, *best)) {
            best     = stance;
            rotation = candidate;
        }
    }
    const auto& written = result.written;
    if (!best || !best->flat)
        return result;
    if (!written.flat && (!best->supports || written.supports))
        result.reason = "no_flat_face";
    else if (written.flat && written.supports && !best->supports)
        result.reason = "needs_supports";
    else if (written.flat && !written.supports && written.slender && !best->supports && !best->slender &&
             best->flat_area >= FLATTER_BY * written.flat_area)
        result.reason = "tall_and_narrow";
    else
        return result;
    result.turned   = true;
    result.rotation = rotation;
    result.chosen   = *best;
    return result;
}

std::vector<FreePlace> free_places(const BoundingBoxf& plate, std::vector<BoundingBoxf> taken, const std::vector<Vec2d>& sizes, double gap)
{
    std::vector<FreePlace> places;
    const Vec2d            centre = (plate.min + plate.max) / 2.;
    const double           step   = 5.;
    for (const Vec2d& size : sizes) {
        FreePlace   place{centre, false};
        const Vec2d half = size / 2.;
        // The places on a grid at which the box is wholly on the plate, ring by ring outwards from the
        // centre; the nearest clear one wins, and no ring further out than it is looked at.
        const int nx = int(std::floor(((plate.max.x() - plate.min.x()) / 2. - half.x()) / step));
        const int ny = int(std::floor(((plate.max.y() - plate.min.y()) / 2. - half.y()) / step));
        double    nearest = std::numeric_limits<double>::max();
        for (int ring = 0; ring <= std::max(nx, ny) && double(ring) * step < std::sqrt(nearest); ++ring)
            for (int ix = -ring; ix <= ring; ++ix)
                for (int iy = -ring; iy <= ring; ++iy) {
                    if (std::max(std::abs(ix), std::abs(iy)) != ring || std::abs(ix) > nx || std::abs(iy) > ny)
                        continue;
                    const Vec2d  at   = centre + Vec2d(ix * step, iy * step);
                    const double away = (at - centre).squaredNorm();
                    if (away >= nearest)
                        continue;
                    const BoundingBoxf box(at - half - Vec2d(gap, gap), at + half + Vec2d(gap, gap));
                    if (std::none_of(taken.begin(), taken.end(), [&](const BoundingBoxf& other) { return box.overlap(other); })) {
                        nearest = away;
                        place   = {at, true};
                    }
                }
        taken.emplace_back(Vec2d(place.centre - half), Vec2d(place.centre + half));
        places.push_back(place);
    }
    return places;
}

void GeneratedModels::record(const ModelVolume& volume, std::string name, std::string code)
{
    Source source;
    source.name = std::move(name);
    source.code = std::move(code);
    record(volume, std::move(source));
}

void GeneratedModels::record(const ModelVolume& volume, Source source)
{
    m_entries.push_back({volume.id().id, mesh_fingerprint(volume.mesh().its), std::move(source)});
}

const GeneratedModels::Source* GeneratedModels::find(const ModelVolume& volume) const
{
    std::optional<std::uint64_t> mesh;
    for (auto it = m_entries.rbegin(); it != m_entries.rend(); ++it) {
        if (it->volume_id != volume.id().id)
            continue;
        if (!mesh)
            mesh = mesh_fingerprint(volume.mesh().its);
        if (it->mesh == *mesh)
            return &it->source;
    }
    return nullptr;
}

} // namespace Slic3r::AIPrintAssistant
