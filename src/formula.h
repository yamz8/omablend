#pragma once

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

// A number worked out from others: "steps * rise", "if(index % 2, 0.1, 0)",
// "0.2 + random(index) * 0.1". Recipes (see recipe.h) take one wherever they
// take a number.
//
// It has + - * / % ^, brackets, comparisons (< <= > >= == !=), "and", "or"
// and "not", names, and the functions of formulaFunctions(). Angles are in
// degrees, as everywhere in Omablend. What is true is 1 and what isn't is 0;
// anything but 0 counts as true. random() and noise() depend on what they are
// given and nothing else, so the same formula gives the same number each time.
//
// A division by zero, or a root of a negative number, gives no number, and
// value() says so by returning one that isn't finite.
class Formula {
public:
    static constexpr int maxLength = 2000, maxDepth = 64;

    Formula() = default;
    explicit Formula(double number);
    // Reads it, or returns false with why: a plain sentence naming the place.
    // `measures` are functions of one plain number that only who asks for them has,
    // such as edge(0.05) in a material that varies (vary.h): each such call is a name
    // in names(), as measureName() writes it.
    static bool read(const QString &text, Formula *formula, QString *why, const QStringList &measures = {});
    static QString measureName(const QString &measure, double number);

    // The names it uses, each once, in the order they come.
    const QStringList &names() const { return m_names; }
    bool uses(const QString &name) const { return m_names.contains(name); }
    bool isConstant() const { return m_names.isEmpty(); }

    // Its value where the name numbered i in names() is values[i].
    double value(const double *values = nullptr) const;
    // Its value by the rules of materials (see varysteps.h), which always give a
    // number: what has none, a division by zero or the root of a negative one, is
    // 0 there and sets *missing, nothing is larger than 1e15, and random() and
    // noise() are the materials' own.
    double materialValue(const double *values, bool *missing = nullptr) const;

    enum Op : quint8 {
        Number, Name, Negate, Not, Add, Subtract, Multiply, Divide, Modulo, Power,
        Less, LessEqual, More, MoreEqual, Equal, NotEqual, And, Or, Call
    };
    enum Function : quint8 {
        Sin, Cos, Tan, Asin, Acos, Atan, Sqrt, Abs, Sign, Floor, Ceil, Round, Exp, Log, Min, Max, Clamp, Mix, Smooth, If, Random, Noise
    };
    struct Step {
        Op op = Number;
        quint8 function = 0, arguments = 0;
        int name = 0;
        double number = 0;
    };
    // Each step takes what it needs off a stack and leaves one number.
    const QVector<Step> &steps() const { return m_steps; }
    // One of steps that name nothing.
    static Formula ofSteps(const QVector<Step> &steps);

private:
    friend class FormulaReader;
    QVector<Step> m_steps;
    QStringList m_names;
    int m_deepest = 1;
};

struct FormulaFunction {
    const char *name;
    int least, most; // How many arguments it takes.
    const char *about;
};
const QVector<FormulaFunction> &formulaFunctions();

// Whether a word may name something in a formula: letters, digits and _,
// not starting with a digit, and none of the words formulas have themselves.
bool isFormulaName(const QString &word);
