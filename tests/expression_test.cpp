#include <cmath>
#include <iostream>
#include <jsonui/detail/UiExpr.hpp>
#include <limits>
using namespace jsonui;
using namespace jsonui::engine;
#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            std::cerr << __LINE__ << ": " #x "\n";                                                           \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (false)

int main() {
    json::Value result;
    std::string error;
    ExprEnv env;
    int binding = 7;
    env.binding = [&](const std::string& name, json::Value& out) {
        if (name != "#x")
            return false;
        out = json::Value(binding);
        return true;
    };
    CHECK(EvalExpression("(#x * 3 + 2)", env, result) && result.NumberOr() == 23);
    binding = 10;
    CHECK(EvalExpression("(#x * 3 + 2)", env, result) && result.NumberOr() == 32);
    CHECK(EvalExpression("(2 + 3 * 4 = 14 and not false)", env, result) && result.BoolOr());
    CHECK(EvalExpression("(true or false and false)", env, result) && result.IsBool() && !result.BoolOr());
    CHECK(EvalExpression("(true or (false and false))", env, result) && result.BoolOr());
    CHECK(EvalExpression("(not 2 = 1)", env, result) && !result.BoolOr());
    CHECK(EvalExpression("(+true)", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == 1);
    CHECK(EvalExpression("(+ '42')", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == 0);
    CHECK(EvalExpression("(+-2 * 3)", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == -6);
    CHECK(EvalExpression("(-2147483648)", env, result) && !result.IsInteger() &&
          result.NumberOr() == -2147483648.0);
    CHECK(EvalExpression("(-2147483647)", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == -2147483647);
    CHECK(EvalExpression("('banana' / 'an')", env, result) && result.NumberOr() == 2);
    CHECK(EvalExpression("('aaaaa' - 'aa')", env, result) && result.StringOrEmpty() == "a");
    CHECK(EvalExpression("(9 / 0)", env, result) && result.NumberOr() == 9);
    CHECK(EvalExpression("(2 * 'foo')", env, result) && result.NumberOr() == 2);
    CHECK(EvalExpression("('%.3s' * 'abcdef')", env, result) && result.StringOrEmpty() == "abc");
    CHECK(EvalExpression("('unused' * 'sample')", env, result) && result.StringOrEmpty() == "sample");
    CHECK(EvalExpression("('%. +2tail s' * 'sample')", env, result) && result.StringOrEmpty() == "sa");
    CHECK(EvalExpression("('%.-2s' * 'sample')", env, result) && result.StringOrEmpty() == "sample");
    CHECK(EvalExpression("('%.18446744073709551616s' * 'sample')", env, result) && result.StringOrEmpty() == "sample");
    CHECK(EvalExpression("('%.2s' * false)", env, result) && result.StringOrEmpty() == "fa");
    CHECK(EvalExpression("('%.2s' * 1234)", env, result) && result.IsString() && result.StringOrEmpty().empty());
    CHECK(EvalExpression("('%.1s' * '\xc3\xa9')", env, result) && result.StringOrEmpty() == "\xc3");
    const std::string embedded("a\0b", 3);
    env.variable = [&](const std::string&, json::Value& out) {
        out = json::Value(embedded);
        return true;
    };
    CHECK(EvalExpression("('%.3s' * $value)", env, result) && result.StringOrEmpty() == "a");
    CHECK(EvalExpression("($value = 'a')", env, result) && result.BoolOr());
    CHECK(EvalExpression("($value < 'aa')", env, result) && result.BoolOr());
    CHECK(EvalExpression("($value + 'c')", env, result) && result.StringOrEmpty() == "ac");
    CHECK(EvalExpression("($value / 'b')", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == 0);
    CHECK(EvalExpression("('batch22' - 2)", env, result) && result.StringOrEmpty() == "batch22");
    CHECK(EvalExpression("(5 - 'batch')", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == 5);
    CHECK(EvalExpression("(('v' + 9) - 'v')", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == 9);
    CHECK(EvalExpression("('%.2s' * '42 notes')", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == 42);
    CHECK(EvalExpression("('ye' + 's')", env, result) && result.IsBool() && result.BoolOr());
    CHECK(EvalExpression("(YES and not No)", env, result) && result.BoolOr());
    CHECK(EvalExpression("('no')", env, result) && result.IsString() && result.StringOrEmpty() == "no");
    CHECK(EvalExpression("(('1' + '2') * 2)", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == 24);
    CHECK(EvalExpression("(1e2 + .5)", env, result) && result.NumberOr() == 1.5);
    CHECK(EvalExpression("(1e-2)", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == -1);
    CHECK(EvalExpression("(.5e+1)", env, result) && !result.IsInteger() && result.NumberOr() == 1.5);
    CHECK(EvalExpression("(12pieces + 3)", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == 15);
    CHECK(EvalExpression("(report:ready)", env, result) && result.StringOrEmpty() == "report:ready");
    CHECK(EvalExpression("(.1e40)", env, result) && result.IsString() && result.StringOrEmpty() == ".1e40");
    const float samples[] = {0.0f,
                             -0.0f,
                             .0023f,
                             -.000023f,
                             std::numeric_limits<float>::min(),
                             std::numeric_limits<float>::denorm_min(),
                             -std::numeric_limits<float>::denorm_min(),
                             std::numeric_limits<float>::max()};
    for (float sample : samples) {
        const auto token = ExpressionNumberLiteral(json::Value(static_cast<double>(sample)));
        CHECK(EvalExpression("(" + token + ")", env, result) && result.IsNumber() && !result.IsInteger() &&
              result.NumberOr() == sample && std::signbit(result.NumberOr()) == std::signbit(sample));
    }
    CHECK(EvalExpression("('value ' + (5 + 2))", env, result) && result.StringOrEmpty() == "value 7");
    CHECK(EvalExpression("('value ' + 7.0)", env, result) && result.StringOrEmpty() == "value 7");
    CHECK(EvalExpression("(7e0 + ' values')", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == 7);
    CHECK(EvalExpression("('value ' + (.25 * 2))", env, result) && result.StringOrEmpty() == "value ");
    CHECK(EvalExpression("('value ' + (2147483647 + 1))", env, result) &&
          result.StringOrEmpty() == "value -2147483648");
    CHECK(EvalExpression("('value ' + 2147483648)", env, result) && result.StringOrEmpty() == "value ");
    CHECK(EvalExpression("(2147483647 * 2)", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == -2);
    CHECK(EvalExpression("(16777217 = 16777216)", env, result) && result.BoolOr());
    CHECK(EvalExpression("(16777217 > 16777216)", env, result) && !result.BoolOr());
    CHECK(EvalExpression("(('a' < 'b') and (true = -3))", env, result) && result.BoolOr());
    CHECK(EvalExpression("('not a number' = 0)", env, result) && !result.BoolOr());
    CHECK(EvalExpression("(.16777216e8 + 1)", env, result) && !result.IsInteger() && result.NumberOr() == 16777216);
    CHECK(EvalExpression("(7 / 3)", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == 2);
    CHECK(EvalExpression("(7.0 / 2)", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == 3);
    CHECK(EvalExpression("(.7e1 / 2)", env, result) && !result.IsInteger() && result.NumberOr() == 3.5);
    CHECK(EvalExpression("((2147483647 + 1) % -1)", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == 0);
    env.variable = [](const std::string&, json::Value& out) {
        out = json::Value(UINT64_MAX);
        return true;
    };
    CHECK(EvalExpression("($value + 1)", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == 0);
    CHECK(EvalExpression("('a\\'b' + 'c')", env, result) && result.StringOrEmpty() == "a'bc");
    CHECK(!EvalExpression(std::string(100, '(') + "1" + std::string(100, ')'), env, result));
    CHECK(!EvalExpression("(.1e39 * .1e39)", env, result));
    CHECK(!EvalExpression("(3 + )", env, result));
    for (int i = 0; i < 5000; ++i)
        CHECK(EvalExpression("(" + std::to_string(i) + "+#x)", env, result) && result.NumberOr() == i + binding);

    CHECK(EvalExpression("('#' + 'x')", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == binding);
    CHECK(EvalExpression("('#' + 'x' + '-suffix')", {}, result) && result.StringOrEmpty() == "#x-suffix");
    CHECK(EvalExpression("('#' + 'x' + 1)", env, result) && result.NumberOr() == 1);
    CHECK(EvalExpression("(('#' + 'x') + 1)", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == binding + 1);
    CHECK(EvalExpression("('icons/' + ('#' + 'x'))", env, result) && result.StringOrEmpty() == "icons/" + std::to_string(binding));
    CHECK(EvalExpression("('icons/' + ('#' + 'missing'))", env, result) && result.StringOrEmpty() == "icons/");
    CHECK(EvalExpression("('#x')", env, result) && result.IsString() && result.StringOrEmpty() == "#x");
    CHECK(EvalExpression("('#' + 'missing')", env, result) && result.IsNull());
    ExprEnv partial;
    partial.binding = [](const std::string& name, json::Value& out) {
        if (name == "#title")
            out = json::Value(std::string("timer;5"));
        return name == "#title";
    };
    CHECK(EvalExpression("(not (#title = #kept) and not ((#title - 'timer;') = #title))", partial, result) &&
          result.BoolOr());
    CHECK(!EvalExpression("(not (#kept = ''))", partial, result));
    CHECK(EvalExpression("('%.2s' * '#x-extra')", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == binding);
    CHECK(EvalExpression("('#x-extra' - '-extra')", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == binding);
    env.variable = [](const std::string&, json::Value& out) {
        out = json::Value("#x");
        return true;
    };
    CHECK(EvalExpression("($reference + 1)", env, result) && result.IntegerOr(std::numeric_limits<std::int64_t>::min()) == binding + 1);
    CHECK(json::Value::Parse("18446744073709551615", result, error));
    CHECK(result.IsInteger() && result.Dump() == "18446744073709551615");
    CHECK(result != json::Value(-1) && result.Text() == result.Dump());
    std::cout << "Expression checks passed\n";
}
