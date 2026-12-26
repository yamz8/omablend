#include "varysteps.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <vector>

#include "varynoise.h"

namespace vary {
namespace {

constexpr float toRadians = 3.14159265358979f / 180;

float held(float x) { return std::clamp(x, -float(most), float(most)); }
Changing held(const Changing &x) { return {held(x.v), held(x.s), held(x.t)}; }
// A number that changes `by` times as fast as x.
Changing along(float v, float by, const Changing &x) { return {v, by * x.s, by * x.t}; }
Changing scaled(const Changing &x, float by) { return {x.v * by, x.s * by, x.t * by}; }

float sine(float angle) {
    angle = std::clamp(angle, -float(farthest), float(farthest));
    return std::sin((angle - 360 * std::floor(angle / 360)) * toRadians);
}

class Machine {
public:
    Machine(const QVector<Step> &steps, const Inputs &inputs) : m_steps(steps), m_inputs(inputs) {}

    Changing v;
    bool missing = false;

    void run(Look *look, float *shares) {
        Changing share{1, 0, 0};
        const Step *const all = m_steps.constData();
        for (qsizetype i = 0; i < m_steps.size(); ++i) {
            const Step &step = all[i];
            const float a = step.a, b = step.b, c = step.c;
            // What is before it and after it in the same step.
            const int code = int(step.op), before = code / keepsBefore % 8, after = code / joinsAfter;
            if (before > 0)
                m_kept[before - 1] = v;
            switch (Op(code % keepsBefore)) {
            case Load: v = line(m_inputs[size_t(a)], b, c); break;
            case Line: v = line(v, b, c); break;
            case NoiseSame: v = line(noisy(scaled(m_inputs[X], a), scaled(m_inputs[Y], a), scaled(m_inputs[Z], a)), b, c); break;
            case NoiseRows: {
                Changing at[3];
                for (int k = 0; k < 3; ++k) {
                    const Step &row = all[++i];
                    const Changing &x = m_inputs[X], &y = m_inputs[Y], &z = m_inputs[Z];
                    at[k] = {x.v * row.op + y.v * row.a + z.v * row.b + row.c, x.s * row.op + y.s * row.a + z.s * row.b, x.t * row.op + y.t * row.a + z.t * row.b};
                }
                v = line(noisy(at[0], at[1], at[2]), b, c);
                break;
            }
            case NoiseOf:
            case RandomOf: {
                Changing at[3];
                const int code = int(a), count = code % 4;
                at[count - 1] = v;
                if (count > 1)
                    at[0] = m_kept[code / 4 % 8];
                if (count > 2)
                    at[1] = m_kept[code / 32];
                if (Op(int(step.op)) == NoiseOf) {
                    v = line(noisy(at[0], at[1], at[2]), b, c);
                } else {
                    const float place[3] = {at[0].v, at[1].v, at[2].v};
                    v = line({random(place), 0, 0}, b, c);
                }
                break;
            }
            case Keep: m_kept[int(a)] = v; break;
            case Within: v = v.v < b ? Changing{b, 0, 0} : v.v > c ? Changing{c, 0, 0} : v; break;
            case Smooth: v = smooth({b, 0, 0}, {c, 0, 0}, v); break;
            case SmoothKept: v = smooth(m_kept[int(b)], m_kept[int(c)], v); break;
            case Choose:
                if (m_kept[int(b)].v != 0)
                    v = m_kept[int(c)];
                break;
            case Share:
                share = v.v <= 0 ? Changing{0, 0, 0} : v.v >= 1 ? Changing{1, 0, 0} : v;
                if (shares)
                    *shares++ = share.v;
                break;
            case Whole:
                share = {1, 0, 0};
                if (shares)
                    *shares++ = 1;
                break;
            case Color: lay(look->color, a, b, c, share.v); break;
            case Ramp: {
                const Step *stops = all + i + 1;
                const int count = int(a);
                i += count;
                int next = 0;
                while (next < count && stops[next].op <= v.v)
                    ++next;
                const Step &low = stops[std::max(0, next - 1)], &high = stops[std::min(next, count - 1)];
                const float wide = high.op - low.op, on = wide > 0 ? (v.v - low.op) / wide : 0;
                lay(look->color, low.a + (high.a - low.a) * on, low.b + (high.b - low.b) * on, low.c + (high.c - low.c) * on, share.v);
                break;
            }
            case Painted: lay(look->color, m_inputs[size_t(a)].v, m_inputs[size_t(a) + 1].v, m_inputs[size_t(a) + 2].v, share.v); break;
            case Rough: look->roughness += (std::clamp(v.v, 0.0f, 1.0f) - look->roughness) * share.v; break;
            case Metal: look->metallic += (std::clamp(v.v, 0.0f, 1.0f) - look->metallic) * share.v; break;
            case Glow: look->emission += (std::clamp(v.v, 0.0f, 1000.0f) - look->emission) * share.v; break;
            case Bump: {
                Changing &h = look->height;
                h = held(Changing{h.v + v.v * share.v, h.s + v.s * share.v + v.v * share.s, h.t + v.t * share.v + v.v * share.t});
                break;
            }
            default:
                if (int(step.op) < None)
                    v = held(two(Op(int(step.op)), v, second(b, c)));
                else
                    v = held(one(Op(int(step.op)), v));
            }
            if (after > 0)
                v = held(two(after > kept ? Times : Plus, v, m_kept[(after - 1) % kept]));
        }
    }

private:
    static void lay(float *color, float r, float g, float b, float share) {
        color[0] += (r - color[0]) * share, color[1] += (g - color[1]) * share, color[2] += (b - color[2]) * share;
    }
    static Changing line(const Changing &x, float b, float c) { return held(Changing{x.v * b + c, x.s * b, x.t * b}); }
    Changing second(float b, float c) const {
        if (c < 0)
            return {b, 0, 0};
        return c < kept ? scaled(m_kept[int(c)], b) : scaled(m_inputs[size_t(c) - kept], b);
    }
    static Changing noisy(const Changing &x, const Changing &y, const Changing &z) {
        const float at[3] = {x.v, y.v, z.v};
        const Noise n = noise(at);
        return {n.value, n.slope[0] * x.s + n.slope[1] * y.s + n.slope[2] * z.s, n.slope[0] * x.t + n.slope[1] * y.t + n.slope[2] * z.t};
    }
    static Changing smooth(const Changing &from, const Changing &to, const Changing &x) {
        const float wide = to.v - from.v;
        if (std::abs(wide) < float(least))
            return {x.v >= to.v ? 1.0f : 0.0f, 0, 0};
        const float t = (x.v - from.v) / wide;
        if (t <= 0 || t >= 1)
            return {t <= 0 ? 0.0f : 1.0f, 0, 0};
        const float by = 6 * t * (1 - t) / wide;
        return {t * t * (3 - 2 * t), by * (x.s - from.s - t * (to.s - from.s)), by * (x.t - from.t - t * (to.t - from.t))};
    }
    Changing nothing() {
        missing = true;
        return {};
    }
    Changing quotient(const Changing &x, const Changing &y) {
        if (std::abs(y.v) < float(least))
            return nothing();
        const float q = held(x.v / y.v);
        return {q, (x.s - q * y.s) / y.v, (x.t - q * y.t) / y.v};
    }
    Changing remainder(const Changing &x, const Changing &y) {
        if (std::abs(y.v) < float(least))
            return nothing();
        const float q = x.v / y.v, whole = std::floor(q);
        if (std::abs(q) > float(farthest))
            return {};
        return {x.v - y.v * whole, x.s - y.s * whole, x.t - y.t * whole};
    }
    Changing raised(const Changing &x, const Changing &y) {
        const float p = power(x.v, y.v, &missing);
        if (std::abs(x.v) < float(least))
            return {p, y.v == 1 ? x.s : 0, y.v == 1 ? x.t : 0};
        const float byX = y.v * p / x.v, byY = x.v > 0 ? p * std::log(x.v) : 0;
        return {p, byX * x.s + byY * y.s, byX * x.t + byY * y.t};
    }
    static Changing angle(const Changing &x, const Changing &y) {
        const float around = x.v * x.v + y.v * y.v;
        if (around < float(least))
            return {around > 0 ? std::atan2(x.v, y.v) / toRadians : 0, 0, 0};
        return {std::atan2(x.v, y.v) / toRadians, (x.s * y.v - y.s * x.v) / (around * toRadians), (x.t * y.v - y.t * x.v) / (around * toRadians)};
    }
    static Changing whether(bool so) { return {so ? 1.0f : 0.0f, 0, 0}; }

    Changing two(Op op, const Changing &x, const Changing &w) {
        switch (op) {
        case Times: return {x.v * w.v, x.s * w.v + x.v * w.s, x.t * w.v + x.v * w.t};
        case Plus: return {x.v + w.v, x.s + w.s, x.t + w.t};
        case Minus: return {x.v - w.v, x.s - w.s, x.t - w.t};
        case From: return {w.v - x.v, w.s - x.s, w.t - x.t};
        case Over: return quotient(x, w);
        case Under: return quotient(w, x);
        case Least: return w.v < x.v ? w : x;
        case Most: return w.v > x.v ? w : x;
        case ToThe: return raised(x, w);
        case Of: return raised(w, x);
        case Rest: return remainder(x, w);
        case RestOf: return remainder(w, x);
        case Angle: return angle(x, w);
        case AngleOf: return angle(w, x);
        case Below: return whether(x.v < w.v);
        case BelowOrAt: return whether(x.v <= w.v);
        case Above: return whether(x.v > w.v);
        case AboveOrAt: return whether(x.v >= w.v);
        case Same: return whether(x.v == w.v);
        case Other: return whether(x.v != w.v);
        case Both: return whether(x.v != 0 && w.v != 0);
        case Either: return whether(x.v != 0 || w.v != 0);
        default: return x;
        }
    }
    Changing one(Op op, const Changing &x) {
        switch (op) {
        case None: return whether(x.v == 0);
        case Sine: return along(sine(x.v), sine(std::clamp(x.v, -float(farthest), float(farthest)) + 90) * toRadians, x);
        case Cosine: return along(sine(std::clamp(x.v, -float(farthest), float(farthest)) + 90), -sine(x.v) * toRadians, x);
        case Tangent: {
            const float under = sine(std::clamp(x.v, -float(farthest), float(farthest)) + 90);
            if (std::abs(under) < 1e-6f)
                return nothing();
            return along(sine(x.v) / under, toRadians / (under * under), x);
        }
        case ArcSine:
        case ArcCosine: {
            if (std::abs(x.v) > 1)
                return nothing();
            const float by = 1 / (toRadians * std::max(1e-3f, std::sqrt(1 - x.v * x.v)));
            return op == ArcSine ? along(std::asin(x.v) / toRadians, by, x) : along(std::acos(x.v) / toRadians, -by, x);
        }
        case ArcTangent: return along(std::atan(x.v) / toRadians, 1 / (toRadians * (1 + std::min(x.v * x.v, 1e30f))), x);
        case Root:
            if (x.v < 0)
                return nothing();
            return along(std::sqrt(x.v), x.v > float(least) ? 0.5f / std::sqrt(x.v) : 0, x);
        case Size: return x.v < 0 ? scaled(x, -1) : x;
        case Sign: return {x.v > 0 ? 1.0f : x.v < 0 ? -1.0f : 0.0f, 0, 0};
        case Floor: return {std::floor(x.v), 0, 0};
        case Ceiling: return {std::ceil(x.v), 0, 0};
        case Round: return {std::floor(x.v + 0.5f), 0, 0};
        case Exponent: {
            const float e = std::exp(std::clamp(x.v, -80.0f, 40.0f));
            return along(e, e, x);
        }
        case Logarithm:
            if (x.v < float(least))
                return nothing();
            return along(std::log(x.v), 1 / x.v, x);
        default: return x;
        }
    }

    const QVector<Step> &m_steps;
    const Inputs &m_inputs;
    Changing m_kept[kept];
};

// A formula as a tree, to write its steps from.
struct Node {
    Formula::Op op = Formula::Number;
    int function = 0;
    double number = 0;
    int input = 0;
    std::vector<std::unique_ptr<Node>> of;

    bool is(double value) const { return op == Formula::Number && number == value; }
    bool isNumber() const { return op == Formula::Number; }
    bool calls(Formula::Function one) const { return op == Formula::Call && function == one; }
};
using Tree = std::unique_ptr<Node>;

Tree numbered(double value) {
    auto node = std::make_unique<Node>();
    node->number = value;
    return node;
}

// The formula's steps leave one tree. What has no names in it is worked out here,
// by the same rules.
Tree treeOf(const Formula &formula, const QVector<int> &inputs) {
    std::vector<Tree> stack;
    for (const Formula::Step &step : formula.steps()) {
        auto node = std::make_unique<Node>();
        node->op = step.op, node->function = step.function, node->number = step.number;
        if (step.op == Formula::Name)
            node->input = inputs.value(step.name);
        const size_t takes = step.op == Formula::Number || step.op == Formula::Name ? 0 : step.op == Formula::Call ? step.arguments
            : step.op == Formula::Negate || step.op == Formula::Not                 ? 1
                                                                                    : 2;
        for (size_t i = stack.size() - takes; i < stack.size(); ++i)
            node->of.push_back(std::move(stack[i]));
        stack.resize(stack.size() - takes);
        stack.push_back(std::move(node));
    }
    return stack.empty() ? numbered(0) : std::move(stack.back());
}

class Writer {
public:
    explicit Writer(QVector<Step> *steps) : m_steps(*steps) {}

    // Leaves what the node comes to in v, using only the places from this one on.
    void write(const Node &node, int free) {
        switch (node.op) {
        case Formula::Number:
            put({Line, 0, 0, held(float(std::clamp(node.number, -most, most)))});
            return;
        case Formula::Name: put({Load, float(node.input), 1, 0}, true); return;
        case Formula::Negate: write(*node.of[0], free), line(-1, 0); return;
        case Formula::Not: write(*node.of[0], free), put({None, 0, 0, 0}); return;
        case Formula::Call: call(node, free); return;
        default: two(node.op, *node.of[0], *node.of[1], free);
        }
    }
    bool fits() const { return m_fits; }

private:
    // One that makes v anew may be followed by a line, which becomes part of it.
    void put(const Step &step, bool line = false) {
        m_line = line ? int(m_steps.size()) : -1;
        m_steps << step;
    }
    void line(double by, double plus) {
        if (m_line >= 0) {
            Step &last = m_steps[m_line];
            const double b = last.b * by, c = last.c * by + plus;
            // A number the steps would hold short of the largest isn't put
            // together with one that brings it back.
            if (std::abs(b) <= farthest && std::abs(c) <= farthest && (b == 0 || std::abs(b) >= 1 / farthest)) {
                last.b = float(b), last.c = float(c);
                return;
            }
        }
        put({Line, 0, float(by), float(plus)}, true);
    }
    int place(int free) {
        if (free >= kept)
            m_fits = false;
        return std::min(free, kept - 1);
    }
    void keep(int at) { put({Keep, float(at), 0, 0}); }

    // How many places a node needs at the least.
    static int needs(const Node &node) {
        int most = 0, others = 0;
        for (const Tree &one : node.of)
            if (!one->isNumber()) {
                const int need = needs(*one);
                if (need == most && others > 0)
                    ++most;
                else
                    most = std::max(most, need);
                most = std::max(most, others > 0 ? 1 : 0);
                ++others;
            }
        return most;
    }
    // One that is an input as it is, or times a number.
    static std::optional<std::pair<int, double>> plainInput(const Node &node) {
        if (node.op == Formula::Name)
            return std::pair(node.input, 1.0);
        if (node.op == Formula::Multiply)
            for (int i = 0; i < 2; ++i)
                if (node.of[size_t(i)]->op == Formula::Name && node.of[size_t(1 - i)]->isNumber()
                    && std::abs(node.of[size_t(1 - i)]->number) <= farthest)
                    return std::pair(node.of[size_t(i)]->input, node.of[size_t(1 - i)]->number);
        return {};
    }

    // The step for v and w in that order, and for the two the other way round.
    static std::pair<Op, Op> stepsFor(Formula::Op op) {
        switch (op) {
        case Formula::Add: return {Plus, Plus};
        case Formula::Subtract: return {Minus, From};
        case Formula::Multiply: return {Times, Times};
        case Formula::Divide: return {Over, Under};
        case Formula::Modulo: return {Rest, RestOf};
        case Formula::Power: return {ToThe, Of};
        case Formula::Less: return {Below, Above};
        case Formula::LessEqual: return {BelowOrAt, AboveOrAt};
        case Formula::More: return {Above, Below};
        case Formula::MoreEqual: return {AboveOrAt, BelowOrAt};
        case Formula::Equal: return {Same, Same};
        case Formula::NotEqual: return {Other, Other};
        case Formula::And: return {Both, Both};
        default: return {Either, Either};
        }
    }
    void two(Formula::Op op, const Node &a, const Node &b, int free) {
        const bool lines = op == Formula::Add || op == Formula::Subtract || op == Formula::Multiply;
        if (lines && b.isNumber()) {
            write(a, free);
            if (op == Formula::Multiply)
                line(b.number, 0);
            else
                line(1, op == Formula::Add ? b.number : -b.number);
            return;
        }
        if (lines && a.isNumber()) {
            write(b, free);
            if (op == Formula::Multiply)
                line(a.number, 0);
            else
                line(op == Formula::Add ? 1 : -1, a.number);
            return;
        }
        pair(stepsFor(op), a, b, free);
    }
    void pair(std::pair<Op, Op> ops, const Node &a, const Node &b, int free) {
        if (b.isNumber()) {
            write(a, free);
            put({float(ops.first), 0, held(float(std::clamp(b.number, -most, most))), -1});
        } else if (a.isNumber()) {
            write(b, free);
            put({float(ops.second), 0, held(float(std::clamp(a.number, -most, most))), -1});
        } else if (const auto input = plainInput(b)) {
            write(a, free);
            put({float(ops.first), 0, float(input->second), float(kept + input->first)});
        } else if (const auto input = plainInput(a)) {
            write(b, free);
            put({float(ops.second), 0, float(input->second), float(kept + input->first)});
        } else {
            // First the one that needs more places, while they are all free.
            const bool swapped = needs(b) > needs(a);
            write(swapped ? b : a, free);
            const int at = place(free);
            keep(at);
            write(swapped ? a : b, free + 1);
            put({float(swapped ? ops.first : ops.second), 0, 1, float(at)});
        }
    }

    // The shares of x, y, z and 1 that make it, where it is such a sum.
    static std::optional<std::array<double, 4>> sum(const Node &node) {
        using Row = std::array<double, 4>;
        const auto of = [&](size_t i) { return sum(*node.of[i]); };
        switch (node.op) {
        case Formula::Number: return Row{0, 0, 0, node.number};
        case Formula::Name: {
            if (node.input > Z)
                return {};
            Row row{0, 0, 0, 0};
            row[size_t(node.input)] = 1;
            return row;
        }
        case Formula::Negate:
            if (auto row = of(0)) {
                for (double &one : *row)
                    one = -one;
                return row;
            }
            return {};
        case Formula::Add:
        case Formula::Subtract: {
            auto a = of(0);
            const auto b = of(1);
            if (!a || !b)
                return {};
            for (size_t i = 0; i < 4; ++i)
                (*a)[i] += op(node) * (*b)[i];
            return a;
        }
        case Formula::Multiply:
        case Formula::Divide: {
            const bool over = node.op == Formula::Divide;
            const size_t with = node.of[1]->isNumber() ? 1 : 0;
            if (!node.of[with]->isNumber() || (over && with == 0))
                return {};
            const double number = node.of[with]->number;
            if (over && std::abs(number) < least)
                return {};
            auto row = of(1 - with);
            if (row)
                for (double &one : *row)
                    one = over ? one / number : one * number;
            return row;
        }
        default: return {};
        }
    }
    static double op(const Node &node) { return node.op == Formula::Subtract ? -1 : 1; }

    void chance(const Node &node, int free) {
        const bool noise = node.calls(Formula::Noise);
        if (noise) {
            std::array<std::array<double, 4>, 3> rows{};
            bool sums = true;
            for (size_t i = 0; i < node.of.size() && sums; ++i) {
                const auto row = sum(*node.of[i]);
                sums = row && std::all_of(row->begin(), row->end(), [](double x) { return std::abs(x) <= farthest; });
                if (sums)
                    rows[i] = *row;
            }
            if (sums) {
                const double same = rows[0][0];
                bool even = true;
                for (size_t i = 0; i < 3; ++i)
                    for (size_t k = 0; k < 4; ++k)
                        even = even && rows[i][k] == (i == k ? same : 0);
                if (even) {
                    put({NoiseSame, float(same), 1, 0}, true);
                    return;
                }
                const int at = int(m_steps.size());
                put({NoiseRows, 0, 1, 0});
                for (const auto &row : rows)
                    m_steps << Step{float(row[0]), float(row[1]), float(row[2]), float(row[3])};
                m_line = at;
                return;
            }
        }
        const int count = int(node.of.size());
        int places[2] = {0, 0};
        for (int i = 0; i + 1 < count; ++i) {
            write(*node.of[size_t(i)], free + i);
            places[i] = place(free + i);
            keep(places[i]);
        }
        write(*node.of.back(), free + count - 1);
        put({float(noise ? NoiseOf : RandomOf), float(count + 4 * places[0] + 32 * places[1]), 1, 0}, true);
    }

    void call(const Node &node, int free) {
        const auto simple = [&](Op op) {
            write(*node.of[0], free);
            put({float(op), 0, 0, 0});
        };
        const auto &of = node.of;
        switch (Formula::Function(node.function)) {
        case Formula::Sin: return simple(Sine);
        case Formula::Cos: return simple(Cosine);
        case Formula::Tan: return simple(Tangent);
        case Formula::Asin: return simple(ArcSine);
        case Formula::Acos: return simple(ArcCosine);
        case Formula::Atan:
            if (of.size() == 1)
                return simple(ArcTangent);
            return pair({Angle, AngleOf}, *of[0], *of[1], free);
        case Formula::Sqrt: return simple(Root);
        case Formula::Abs: return simple(Size);
        case Formula::Sign: return simple(vary::Sign);
        case Formula::Floor: return simple(vary::Floor);
        case Formula::Ceil: return simple(Ceiling);
        case Formula::Round: return simple(vary::Round);
        case Formula::Exp: return simple(Exponent);
        case Formula::Log: return simple(Logarithm);
        case Formula::Min:
        case Formula::Max: {
            // What so far is the least is kept while the next is worked out.
            const Op op = node.function == Formula::Min ? Least : Most;
            write(*of[0], free);
            for (size_t i = 1; i < of.size(); ++i)
                with(op, *of[i], free);
            return;
        }
        case Formula::Clamp:
            write(*of[0], free);
            if (of[1]->isNumber() && of[2]->isNumber() && of[1]->number <= of[2]->number) {
                put({Within, 0, held(float(std::clamp(of[1]->number, -most, most))), held(float(std::clamp(of[2]->number, -most, most)))});
                return;
            }
            with(Least, *of[2], free);
            with(Most, *of[1], free);
            return;
        case Formula::Mix: {
            const Node &a = *of[0], &b = *of[1], &t = *of[2];
            if (a.isNumber() && b.isNumber()) {
                write(t, free);
                line(b.number - a.number, a.number);
                return;
            }
            write(a, free);
            const int first = place(free), second = place(free + 1);
            keep(first);
            if (b.isNumber())
                put({From, 0, held(float(std::clamp(b.number, -most, most))), -1});
            else
                write(b, free + 1), put({Minus, 0, 1, float(first)});
            keep(second);
            write(t, free + 2);
            put({Times, 0, 1, float(second)});
            put({Plus, 0, 1, float(first)});
            return;
        }
        case Formula::Smooth:
            if (of[0]->isNumber() && of[1]->isNumber()) {
                write(*of[2], free);
                put({vary::Smooth, 0, held(float(std::clamp(of[0]->number, -most, most))), held(float(std::clamp(of[1]->number, -most, most)))});
                return;
            }
            write(*of[0], free), keep(place(free));
            write(*of[1], free + 1), keep(place(free + 1));
            write(*of[2], free + 2);
            put({SmoothKept, 0, float(place(free)), float(place(free + 1))});
            return;
        case Formula::If:
            write(*of[0], free), keep(place(free));
            write(*of[1], free + 1), keep(place(free + 1));
            write(*of[2], free + 2);
            put({Choose, 0, float(place(free)), float(place(free + 1))});
            return;
        case Formula::Random:
        case Formula::Noise: return chance(node, free);
        }
    }
    // v with one more number, by a step that takes the two either way round.
    void with(Op op, const Node &other, int free) {
        if (other.isNumber()) {
            put({float(op), 0, held(float(std::clamp(other.number, -most, most))), -1});
        } else if (const auto input = plainInput(other)) {
            put({float(op), 0, float(input->second), float(kept + input->first)});
        } else {
            const int at = place(free);
            keep(at);
            write(other, free + 1);
            put({float(op), 0, 1, float(at)});
        }
    }

    QVector<Step> &m_steps;
    int m_line = -1;
    bool m_fits = true;
};

// What has no names in it is a number, worked out by the rules of materials.
void fold(Node *node) {
    for (const Tree &one : node->of)
        fold(one.get());
    if (node->of.empty() || !std::all_of(node->of.cbegin(), node->of.cend(), [](const Tree &one) { return one->isNumber(); }))
        return;
    QVector<Formula::Step> steps;
    for (const Tree &one : node->of) {
        Formula::Step step;
        step.number = one->number;
        steps << step;
    }
    Formula::Step last;
    last.op = node->op, last.function = quint8(node->function), last.arguments = quint8(node->of.size());
    steps << last;
    bool missing = false;
    const double value = Formula::ofSteps(steps).materialValue(nullptr, &missing);
    // Left as it is, so that the place it is worked out at can say so.
    if (missing)
        return;
    node->op = Formula::Number, node->number = value;
    node->of.clear();
}

} // namespace

void run(const QVector<Step> &steps, const Inputs &inputs, Look *look, float *shares, bool *missing) {
    Machine machine(steps, inputs);
    machine.run(look, shares);
    if (missing)
        *missing = *missing || machine.missing;
}

Changing number(const QVector<Step> &steps, const Inputs &inputs, bool *missing) {
    Machine machine(steps, inputs);
    machine.run(nullptr, nullptr);
    if (missing)
        *missing = *missing || machine.missing;
    return machine.v;
}

namespace {
// "What there is so far, plus or times a noise" is what most formulas are made
// of, in three steps: keep it, the noise, the two together. They go into one, as
// it is how many steps there are that takes the graphics card its time.
void join(QVector<Step> *steps, qsizetype from) {
    QVector<Step> made = steps->mid(0, from);
    for (qsizetype i = from; i < steps->size();) {
        Step step = steps->at(i);
        const auto isLeaf = [&](qsizetype at) {
            const int op = at < steps->size() ? int(steps->at(at).op) : -1;
            return op == Load || op == NoiseSame || op == NoiseRows;
        };
        int code = 0;
        if (int(step.op) == Keep && isLeaf(i + 1)) {
            const int place = int(step.a);
            step = steps->at(++i);
            const qsizetype next = i + (int(step.op) == NoiseRows ? 4 : 1);
            code = keepsBefore * (place + 1);
            if (next < steps->size()) {
                const Step &last = steps->at(next);
                if ((int(last.op) == Plus || int(last.op) == Times) && last.b == 1 && last.c == float(place))
                    code += joinsAfter * (place + 1 + (int(last.op) == Times ? kept : 0));
            }
        }
        const int op = int(step.op), rows = op == NoiseRows ? 3 : 0;
        step.op = float(op + code);
        made << step;
        for (int k = 0; k < rows; ++k)
            made << steps->at(++i);
        i += code >= joinsAfter ? 2 : 1;
    }
    *steps = made;
}
} // namespace

bool addSteps(const Formula &formula, const QVector<int> &inputs, QVector<Step> *steps) {
    const Tree tree = treeOf(formula, inputs);
    fold(tree.get());
    Writer writer(steps);
    const qsizetype from = steps->size();
    writer.write(*tree, 0);
    join(steps, from);
    return writer.fits();
}

float costOf(const QVector<Step> &steps) {
    float cost = 0;
    for (qsizetype i = 0; i < steps.size(); ++i) {
        const Op op = Op(int(steps[i].op) % keepsBefore);
        cost += 1;
        if (op == NoiseSame || op == NoiseRows)
            cost += 1.5f;
        if (op == NoiseOf)
            cost += 4;
        if (op == NoiseRows)
            i += 3, cost += 0.5f;
        if (op == Ramp) {
            const int stops = int(steps[i].a);
            i += stops, cost += 0.5f * float(stops);
        }
    }
    return cost;
}

} // namespace vary
