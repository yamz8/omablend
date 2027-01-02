#include "formula.h"

#include "varynoise.h"

#include <QVarLengthArray>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace {
constexpr double pi = 3.14159265358979323846;

double degrees(double radians) { return radians * 180 / pi; }

// The sine of degrees, exact at every quarter turn, so that a step turned by
// 90 degrees lies square and not a billionth off.
double sine(double angle) {
    if (!std::isfinite(angle))
        return std::numeric_limits<double>::quiet_NaN();
    const double turn = std::fmod(angle, 360);
    const double quarters = turn / 90;
    if (quarters == std::floor(quarters)) {
        static const double at[4] = {0, 1, 0, -1};
        return at[(int(quarters) + 4) % 4];
    }
    return std::sin(turn * pi / 180);
}
double cosine(double angle) { return sine(angle + 90); }

// Numbers mixed until nothing of their pattern is left.
quint64 mixed(quint64 x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}
double hashed(const double *values, int count) {
    quint64 all = 0x9e3779b97f4a7c15ull;
    for (int i = 0; i < count; ++i) {
        const double value = values[i] == 0 ? 0 : values[i]; // -0 is 0.
        quint64 bits;
        std::memcpy(&bits, &value, sizeof bits);
        all = mixed(all + 0x9e3779b97f4a7c15ull + bits);
    }
    return double(all >> 11) * 0x1.0p-53;
}

// Smooth noise from -1 to 1: a random number at each whole place, blended.
double noise(const double *at, int count) {
    double low[3] = {0, 0, 0}, part[3] = {0, 0, 0};
    for (int i = 0; i < count; ++i) {
        if (!std::isfinite(at[i]))
            return std::numeric_limits<double>::quiet_NaN();
        low[i] = std::floor(at[i]);
        const double t = at[i] - low[i];
        part[i] = t * t * t * (t * (t * 6 - 15) + 10);
    }
    double sum = 0;
    for (int corner = 0; corner < 1 << count; ++corner) {
        double place[3] = {0, 0, 0}, weight = 1;
        for (int i = 0; i < count; ++i) {
            const bool high = corner >> i & 1;
            place[i] = low[i] + high;
            weight *= high ? part[i] : 1 - part[i];
        }
        sum += weight * hashed(place, 3);
    }
    return sum * 2 - 1;
}

double call(int function, const double *a, int count) {
    switch (Formula::Function(function)) {
    case Formula::Sin: return sine(a[0]);
    case Formula::Cos: return cosine(a[0]);
    case Formula::Tan: return sine(a[0]) / cosine(a[0]);
    case Formula::Asin: return degrees(std::asin(a[0]));
    case Formula::Acos: return degrees(std::acos(a[0]));
    case Formula::Atan: return degrees(count == 2 ? std::atan2(a[0], a[1]) : std::atan(a[0]));
    case Formula::Sqrt: return std::sqrt(a[0]);
    case Formula::Abs: return std::abs(a[0]);
    case Formula::Sign: return a[0] > 0 ? 1 : a[0] < 0 ? -1 : a[0];
    case Formula::Floor: return std::floor(a[0]);
    case Formula::Ceil: return std::ceil(a[0]);
    case Formula::Round: return std::floor(a[0] + 0.5);
    case Formula::Exp: return std::exp(a[0]);
    case Formula::Log: return std::log(a[0]);
    case Formula::Min: return *std::min_element(a, a + count);
    case Formula::Max: return *std::max_element(a, a + count);
    case Formula::Clamp: return std::max(a[1], std::min(a[2], a[0]));
    case Formula::Mix: return a[0] + (a[1] - a[0]) * a[2];
    case Formula::Smooth: {
        const double t = a[1] == a[0] ? (a[2] >= a[1] ? 1 : 0) : std::max(0.0, std::min(1.0, (a[2] - a[0]) / (a[1] - a[0])));
        return t * t * (3 - 2 * t);
    }
    case Formula::If: return a[0] != 0 ? a[1] : a[2];
    case Formula::Random: return hashed(a, count);
    case Formula::Noise: return noise(a, count);
    }
    return 0;
}

bool isLetter(QChar c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool isDigit(QChar c) { return c >= '0' && c <= '9'; }
} // namespace

const QVector<FormulaFunction> &formulaFunctions() {
    // In the order of Function.
    static const QVector<FormulaFunction> all{
        {"sin", 1, 1, "sin(degrees)"},
        {"cos", 1, 1, "cos(degrees)"},
        {"tan", 1, 1, "tan(degrees)"},
        {"asin", 1, 1, "the angle whose sine it is, in degrees"},
        {"acos", 1, 1, "the angle whose cosine it is, in degrees"},
        {"atan", 1, 2, "atan(slope), or atan(y, x), also written atan2(y, x), for the angle toward a place, in degrees"},
        {"sqrt", 1, 1, "the square root"},
        {"abs", 1, 1, "without its sign"},
        {"sign", 1, 1, "-1, 0 or 1"},
        {"floor", 1, 1, "the whole number below"},
        {"ceil", 1, 1, "the whole number above"},
        {"round", 1, 1, "the nearest whole number"},
        {"exp", 1, 1, "e to the power"},
        {"log", 1, 1, "the natural logarithm"},
        {"min", 1, 8, "the least of up to 8"},
        {"max", 1, 8, "the greatest of up to 8"},
        {"clamp", 3, 3, "clamp(value, least, most)"},
        {"mix", 3, 3, "mix(a, b, t): a at t = 0, b at t = 1"},
        {"smooth", 3, 3, "smooth(from, to, value): 0 to 1, easing in and out between the two"},
        {"if", 3, 3, "if(condition, then, else)"},
        {"random", 1, 3, "random(index) or random(index, seed): 0 to 1, always the same for the same numbers"},
        {"noise", 1, 3, "noise(x, y, z): -1 to 1, changing smoothly"},
    };
    return all;
}

bool isFormulaName(const QString &word) {
    if (word.isEmpty() || !isLetter(word[0]) || !std::all_of(word.cbegin(), word.cend(), [](QChar c) { return isLetter(c) || isDigit(c); }))
        return false;
    if (word == "and" || word == "or" || word == "not" || word == "pi")
        return false;
    return std::none_of(formulaFunctions().cbegin(), formulaFunctions().cend(), [&](const FormulaFunction &f) { return word == QLatin1String(f.name); });
}

// Reads by precedence, loosest first: or, and, not, comparisons, sums,
// products, signs, powers.
class FormulaReader {
public:
    FormulaReader(const QString &text, Formula *formula, const QStringList &measures) : m_text(text), m_formula(*formula), m_measures(measures) {}

    bool read(QString *why) {
        if (m_text.size() > Formula::maxLength)
            fail(QString("it is longer than %1 characters").arg(Formula::maxLength));
        else if (skip(), m_at == m_text.size())
            fail("it is empty");
        else if (either(); m_why.isEmpty() && m_at < m_text.size())
            fail(QString("%1 isn't expected").arg(here()));
        if (!m_why.isEmpty())
            *why = m_why;
        return m_why.isEmpty();
    }

private:
    using Op = Formula::Op;

    void skip() {
        while (m_at < m_text.size() && m_text[m_at].isSpace())
            ++m_at;
    }
    QString here() const {
        return m_at < m_text.size() ? QString("\"%1\" at character %2").arg(m_text.mid(m_at, 12)).arg(m_at + 1) : QString("the end");
    }
    void fail(const QString &why) {
        if (m_why.isEmpty())
            m_why = why;
    }
    bool take(const char *symbol) {
        skip();
        const QLatin1String wanted(symbol);
        if (!m_why.isEmpty() || !QStringView(m_text).mid(m_at).startsWith(wanted))
            return false;
        // A word is taken whole: "order" doesn't start with "or".
        const qsizetype end = m_at + wanted.size();
        if (isLetter(QLatin1Char(symbol[0])) && end < m_text.size() && (isLetter(m_text[end]) || isDigit(m_text[end])))
            return false;
        m_at = end;
        skip();
        return true;
    }
    void add(Op op, int takes) {
        Formula::Step step;
        step.op = op;
        put(step, takes);
    }
    void put(const Formula::Step &step, int takes) {
        m_formula.m_steps << step;
        m_height += 1 - takes;
        m_formula.m_deepest = std::max(m_formula.m_deepest, m_height);
    }
    // Brackets within brackets are read by functions within functions.
    struct Deeper {
        FormulaReader &reader;
        explicit Deeper(FormulaReader &r) : reader(r) {
            if (++reader.m_depth > Formula::maxDepth)
                reader.fail("too much of it is nested");
        }
        ~Deeper() { --reader.m_depth; }
    };

    void either() {
        const Deeper deeper(*this);
        if (!m_why.isEmpty())
            return;
        both();
        while (take("or") || take("||"))
            both(), add(Formula::Or, 2);
    }
    void both() {
        unless();
        while (take("and") || take("&&"))
            unless(), add(Formula::And, 2);
    }
    void unless() {
        int nots = 0;
        while (take("not"))
            ++nots;
        compared();
        while (nots-- > 0)
            add(Formula::Not, 1);
    }
    void compared() {
        sum();
        static const struct {
            const char *symbol;
            Op op;
        } all[] = {{"<=", Formula::LessEqual}, {">=", Formula::MoreEqual}, {"==", Formula::Equal},
                   {"!=", Formula::NotEqual},  {"<", Formula::Less},       {">", Formula::More}};
        for (const auto &one : all)
            if (take(one.symbol)) {
                sum();
                add(one.op, 2);
                skip();
                if (m_at < m_text.size() && QString("<>=!").contains(m_text[m_at]))
                    fail(QString("compare two at a time and join them with \"and\"; %1 isn't expected").arg(here()));
                return;
            }
        skip();
        if (m_why.isEmpty() && m_at < m_text.size() && m_text[m_at] == '=')
            fail(QString("whether two are equal is asked with ==, not = (character %1)").arg(m_at + 1));
    }
    void sum() {
        product();
        for (;;) {
            if (take("+"))
                product(), add(Formula::Add, 2);
            else if (take("-"))
                product(), add(Formula::Subtract, 2);
            else
                return;
        }
    }
    void product() {
        sign();
        for (;;) {
            if (take("*"))
                sign(), add(Formula::Multiply, 2);
            else if (take("/"))
                sign(), add(Formula::Divide, 2);
            else if (take("%"))
                sign(), add(Formula::Modulo, 2);
            else
                return;
        }
    }
    void sign() {
        bool negative = false;
        for (;;) {
            if (take("-"))
                negative = !negative;
            else if (!take("+"))
                break;
        }
        power();
        if (negative)
            add(Formula::Negate, 1);
    }
    // -2^2 is -4, 2^-1 is a half, and 2^3^2 is 2^9, as in mathematics.
    void power() {
        one();
        if (take("^")) {
            const Deeper deeper(*this);
            if (m_why.isEmpty())
                sign();
            add(Formula::Power, 2);
        }
    }
    void one() {
        skip();
        if (!m_why.isEmpty())
            return;
        if (take("(")) {
            either();
            if (m_why.isEmpty() && !take(")"))
                fail(QString("a bracket isn't closed: \")\" is expected and not %1").arg(here()));
            return;
        }
        if (m_at < m_text.size() && (isDigit(m_text[m_at]) || m_text[m_at] == '.'))
            return number();
        if (m_at < m_text.size() && isLetter(m_text[m_at]))
            return word();
        fail(QString("a number or a name is expected and not %1").arg(here()));
    }
    void number() {
        const qsizetype start = m_at;
        const auto digits = [&] {
            while (m_at < m_text.size() && isDigit(m_text[m_at]))
                ++m_at;
        };
        digits();
        if (m_at < m_text.size() && m_text[m_at] == '.')
            ++m_at, digits();
        if (m_at < m_text.size() && (m_text[m_at] == 'e' || m_text[m_at] == 'E')) {
            const qsizetype back = m_at++;
            if (m_at < m_text.size() && (m_text[m_at] == '+' || m_text[m_at] == '-'))
                ++m_at;
            if (m_at < m_text.size() && isDigit(m_text[m_at]))
                digits();
            else
                m_at = back;
        }
        const QString written = m_text.mid(start, m_at - start);
        bool ok = false;
        Formula::Step step;
        step.number = written.toDouble(&ok);
        if (!ok || !std::isfinite(step.number))
            return fail(QString("\"%1\" at character %2 isn't a number").arg(written).arg(start + 1));
        if (m_at < m_text.size() && isLetter(m_text[m_at]))
            return fail(QString("\"%1\" needs a sign between the number and the name, such as *").arg(m_text.mid(start, m_at - start + 8)));
        put(step, 0);
    }
    // A measure's call, past its bracket: what is in it is worked out now.
    void measured(const QString &measure) {
        const qsizetype first = m_formula.m_steps.size();
        either();
        if (!m_why.isEmpty())
            return;
        const QVector<Formula::Step> steps = m_formula.m_steps.mid(first);
        const bool plain = std::none_of(steps.cbegin(), steps.cend(), [](const Formula::Step &step) { return step.op == Formula::Name; });
        const double number = plain ? Formula::ofSteps(steps).value() : 0;
        if (!plain || !take(")") || !(number > 0) || !std::isfinite(number))
            return fail(QString("%1 takes one plain number above 0, the same everywhere: how far it reaches, in scene units, like %1(0.05)").arg(measure));
        m_formula.m_steps.resize(first);
        --m_height;
        name(Formula::measureName(measure, number));
    }
    void name(const QString &name) {
        Formula::Step step;
        step.op = Formula::Name;
        step.name = int(m_formula.m_names.indexOf(name));
        if (step.name < 0) {
            step.name = int(m_formula.m_names.size());
            m_formula.m_names << name;
        }
        put(step, 0);
    }
    void word() {
        const qsizetype start = m_at;
        while (m_at < m_text.size() && (isLetter(m_text[m_at]) || isDigit(m_text[m_at])))
            ++m_at;
        const QString name = m_text.mid(start, m_at - start);
        const QVector<FormulaFunction> &functions = formulaFunctions();
        const auto called = [&](const QString &wanted) {
            return std::find_if(functions.cbegin(), functions.cend(), [&](const FormulaFunction &f) { return wanted == QLatin1String(f.name); });
        };
        auto function = called(name);
        if (take("(")) {
            // What nearly every other language calls atan(y, x). Without a bracket it is a name like any other.
            if (name == "atan2" && !m_measures.contains(name))
                function = called("atan");
            if (m_measures.contains(name))
                return measured(name);
            if (function == functions.cend()) {
                QStringList known = m_measures;
                for (const FormulaFunction &f : functions)
                    known << f.name;
                return fail(QString("there is no function \"%1\"; there are %2").arg(name, known.join(", ")));
            }
            int count = 0;
            if (!take(")")) {
                do {
                    either();
                    ++count;
                } while (m_why.isEmpty() && take(","));
                if (m_why.isEmpty() && !take(")"))
                    return fail(QString("%1's bracket isn't closed: \")\" or \",\" is expected and not %2").arg(name, here()));
            }
            if (!m_why.isEmpty())
                return;
            if (count < function->least || count > function->most)
                return fail(QString("%1 takes %2 and is given %3: %4")
                                .arg(name, function->least == function->most ? QString::number(function->least)
                                                                             : QString("%1 to %2").arg(function->least).arg(function->most))
                                .arg(count).arg(QLatin1String(function->about)));
            Formula::Step step;
            step.op = Formula::Call;
            step.function = quint8(function - functions.cbegin());
            step.arguments = quint8(count);
            put(step, count);
            return;
        }
        if (function != functions.cend())
            return fail(QString("%1 is a function and needs brackets: %2").arg(name, QLatin1String(function->about)));
        Formula::Step step;
        if (name == "pi") {
            step.number = pi;
        } else if (!isFormulaName(name)) {
            return fail(QString("\"%1\" at character %2 isn't expected").arg(name).arg(start + 1));
        } else {
            return this->name(name);
        }
        put(step, 0);
    }

    const QString m_text;
    Formula &m_formula;
    const QStringList m_measures;
    QString m_why;
    qsizetype m_at = 0;
    int m_height = 0, m_depth = 0;
};

Formula::Formula(double number) {
    Step step;
    step.number = number;
    m_steps << step;
}

Formula Formula::ofSteps(const QVector<Step> &steps) {
    Formula made;
    made.m_steps = steps;
    made.m_deepest = int(steps.size());
    return made;
}

QString Formula::measureName(const QString &measure, double number) { return QString("%1(%2)").arg(measure, QString::number(number, 'g', 9)); }

bool Formula::read(const QString &text, Formula *formula, QString *why, const QStringList &measures) {
    Formula made;
    if (!FormulaReader(text, &made, measures).read(why))
        return false;
    *formula = made;
    return true;
}

double Formula::value(const double *values) const {
    QVarLengthArray<double, 32> stack(m_deepest + 1);
    double *top = stack.data(); // Where the next number goes.
    for (const Step &step : m_steps) {
        switch (step.op) {
        case Number: *top++ = step.number; continue;
        case Name: *top++ = values[step.name]; continue;
        case Negate: top[-1] = -top[-1]; continue;
        case Not: top[-1] = top[-1] == 0; continue;
        case Call:
            top -= step.arguments;
            *top = call(step.function, top, step.arguments);
            ++top;
            continue;
        default: break;
        }
        const double b = *--top;
        double &a = top[-1];
        switch (step.op) {
        case Add: a += b; break;
        case Subtract: a -= b; break;
        case Multiply: a *= b; break;
        case Divide: a /= b; break;
        // Of the sign of b, so that index % 3 counts round below 0 as well.
        case Modulo: a = b == 0 ? std::numeric_limits<double>::quiet_NaN() : a - b * std::floor(a / b); break;
        case Power: a = std::pow(a, b); break;
        case Less: a = a < b; break;
        case LessEqual: a = a <= b; break;
        case More: a = a > b; break;
        case MoreEqual: a = a >= b; break;
        case Equal: a = a == b; break;
        case NotEqual: a = a != b; break;
        case And: a = a != 0 && b != 0; break;
        case Or: a = a != 0 || b != 0; break;
        default: break;
        }
    }
    return m_steps.isEmpty() ? 0 : top[-1];
}

double Formula::materialValue(const double *values, bool *missing) const {
    QVarLengthArray<double, 32> stack(m_deepest + 1);
    double *top = stack.data();
    bool none = false;
    const auto nothing = [&] {
        none = true;
        return 0.0;
    };
    const auto held = [](double x) { return std::clamp(x, -vary::most, vary::most); };
    const auto over = [&](double a, double b) { return std::abs(b) < vary::least ? nothing() : a / b; };
    const auto turned = [](double angle) { return sine(std::clamp(angle, -vary::farthest, vary::farthest)); };
    for (const Step &step : m_steps) {
        switch (step.op) {
        case Number: *top++ = held(step.number); continue;
        case Name: *top++ = held(values[step.name]); continue;
        case Negate: top[-1] = -top[-1]; continue;
        case Not: top[-1] = top[-1] == 0; continue;
        case Call: {
            top -= step.arguments;
            const double *a = top;
            double made = 0;
            switch (Function(step.function)) {
            case Sin: made = turned(a[0]); break;
            case Cos: made = turned(std::clamp(a[0], -vary::farthest, vary::farthest) + 90); break;
            case Tan: made = over(turned(a[0]), turned(std::clamp(a[0], -vary::farthest, vary::farthest) + 90)); break;
            case Asin: made = std::abs(a[0]) > 1 ? nothing() : call(Asin, a, 1); break;
            case Acos: made = std::abs(a[0]) > 1 ? nothing() : call(Acos, a, 1); break;
            case Sqrt: made = a[0] < 0 ? nothing() : std::sqrt(a[0]); break;
            case Log: made = a[0] < vary::least ? nothing() : std::log(a[0]); break;
            case Exp: made = std::exp(std::min(a[0], 40.0)); break;
            case Random:
            case Noise: {
                float at[3] = {0, 0, 0};
                for (int i = 0; i < step.arguments; ++i)
                    at[i] = float(a[i]);
                made = Function(step.function) == Noise ? vary::noise(at).value : vary::random(at);
                break;
            }
            case Mix: {
                // As its steps do it, which hold each number they come to.
                const double apart = held(a[1] - a[0]);
                made = a[0] + held(apart * a[2]);
                break;
            }
            default: made = call(step.function, a, step.arguments);
            }
            *top++ = held(made);
            continue;
        }
        default: break;
        }
        const double b = *--top;
        double &a = top[-1];
        switch (step.op) {
        case Add: a = held(a + b); break;
        case Subtract: a = held(a - b); break;
        case Multiply: a = held(a * b); break;
        case Divide: a = held(over(a, b)); break;
        case Modulo: a = std::abs(b) < vary::least ? nothing() : std::abs(a / b) > vary::farthest ? 0 : a - b * std::floor(a / b); break;
        case Power: a = held(vary::power(a, b, &none)); break;
        case Less: a = a < b; break;
        case LessEqual: a = a <= b; break;
        case More: a = a > b; break;
        case MoreEqual: a = a >= b; break;
        case Equal: a = a == b; break;
        case NotEqual: a = a != b; break;
        case And: a = a != 0 && b != 0; break;
        case Or: a = a != 0 || b != 0; break;
        default: break;
        }
    }
    if (missing && none)
        *missing = true;
    return m_steps.isEmpty() ? 0 : top[-1];
}
