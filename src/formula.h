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
    static bool read(const QString &text, Formula *formula, QString *why);

    // The names it uses, each once, in the order they come.
    const QStringList &names() const { return m_names; }
    bool uses(const QString &name) const { return m_names.contains(name); }
    bool isConstant() const { return m_names.isEmpty(); }

    // Its value where the name numbered i in names() is values[i].
    double value(const double *values = nullptr) const;

private:
    friend class FormulaReader;
    enum Op : quint8 {
        Number, Name, Negate, Not, Add, Subtract, Multiply, Divide, Modulo, Power,
        Less, LessEqual, More, MoreEqual, Equal, NotEqual, And, Or, Call
    };
    struct Step {
        Op op = Number;
        quint8 function = 0, arguments = 0;
        int name = 0;
        double number = 0;
    };
    // Each step takes what it needs off a stack and leaves one number.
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
