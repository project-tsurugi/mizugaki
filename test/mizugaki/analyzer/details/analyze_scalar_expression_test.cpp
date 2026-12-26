#include <mizugaki/analyzer/details/analyze_scalar_expression.h>

#include <gtest/gtest.h>

#include <takatori/value/primitive.h>
#include <takatori/type/primitive.h>

#include <takatori/scalar/binary.h>
#include <takatori/scalar/cast.h>
#include <takatori/scalar/unary.h>

#include <mizugaki/ast/type/simple.h>
#include <mizugaki/ast/type/character_string.h>

#include <mizugaki/ast/literal/boolean.h>
#include <mizugaki/ast/literal/special.h>

#include <mizugaki/ast/scalar/binary_expression.h>
#include <mizugaki/ast/scalar/cast_expression.h>
#include <mizugaki/ast/scalar/host_parameter_reference.h>
#include <mizugaki/ast/scalar/unary_expression.h>
#include <mizugaki/ast/scalar/placeholder_reference.h>

#include "test_parent.h"

namespace mizugaki::analyzer::details {

using namespace ::mizugaki::analyzer::testing;

class analyze_scalar_expression_test : public test_parent {
protected:
    query_scope query {};
    name_scope scope { query };

    void invalid(ast::scalar::expression const& expression) {
        auto r = analyze_scalar_expression(
                context(),
                expression,
                scope,
                {});
        EXPECT_FALSE(r) << diagnostics();
        EXPECT_NE(count_error(), 0);
    }

    void invalid(sql_analyzer_code code, ast::scalar::expression const& expression) {
        invalid(expression);
        EXPECT_TRUE(find_error(code));
    }

    ast::scalar::literal_expression erroneous_expression() {
        return literal(string("INVALID"));
    }

    ast::type::character_string erroneous_type() {
        return ast::type::character_string { ast::type::kind::character_varying, 0 };
    }
};

TEST_F(analyze_scalar_expression_test, literal_expression) {
    auto r = analyze_scalar_expression(
            context(),
            literal(number("1")),
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_EQ(*r, immediate(1));
}

TEST_F(analyze_scalar_expression_test, variable_reference) {
    auto&& ctxt = context();
    auto c0 = vd("x", ttype::int8 {});
    query_scope query {};
    name_scope scope { query };
    auto&& rinfo = scope.add({});
    rinfo.add({ {}, c0, "x" });

    auto r = analyze_scalar_expression(
            ctxt,
            vref(id("x")),
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_EQ(*r, vref(c0));
}

TEST_F(analyze_scalar_expression_test, variable_reference_not_found) {
    auto c0 = vdesc();
    query_scope query {};
    name_scope scope { query };

    auto r = analyze_scalar_expression(
            context(),
            vref(id("x")),
            scope,
            {});
    EXPECT_FALSE(r) << diagnostics();
    EXPECT_TRUE(
            find_error(sql_analyzer_code::variable_not_found) ||
            find_error(sql_analyzer_code::symbol_not_found));
}

TEST_F(analyze_scalar_expression_test, host_parameter_reference_value_with_colon) {
    options_.host_parameter_declaration_starts_with_colon() = true;
    auto c0 = vdesc();
    placeholders_.add(":x", { ttype::int8 {}, tvalue::int8 { 1 } });

    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::host_parameter_reference { id(":x") },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_EQ(*r, immediate(1));
}

TEST_F(analyze_scalar_expression_test, host_parameter_reference_variable_with_colon) {
    options_.host_parameter_declaration_starts_with_colon() = true;
    auto decl = host_parameters_.add({ ":x", ttype::int4 {} });
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::host_parameter_reference { id(":x") },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_EQ(*r, vref(::yugawara::binding::factory {}(decl)));
}

TEST_F(analyze_scalar_expression_test, host_parameter_reference_value_without_colon) {
    options_.host_parameter_declaration_starts_with_colon() = false;
    auto c0 = vdesc();
    placeholders_.add("x", { ttype::int8 {}, tvalue::int8 { 1 } });

    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::host_parameter_reference { id(":x") },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_EQ(*r, immediate(1));
}

TEST_F(analyze_scalar_expression_test, host_parameter_reference_variable_without_colon) {
    options_.host_parameter_declaration_starts_with_colon() = false;
    auto decl = host_parameters_.add({ "x", ttype::int4 {} });
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::host_parameter_reference { id(":x") },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_EQ(*r, vref(::yugawara::binding::factory {}(decl)));
}

TEST_F(analyze_scalar_expression_test, host_parameter_not_found) {
    invalid(diagnostic_code::variable_not_found, ast::scalar::host_parameter_reference { id("x") });
}

TEST_F(analyze_scalar_expression_test, cast_expression) {
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::cast_expression {
                    ast::scalar::cast_operator::cast,
                    literal(number("1")),
                    ast::type::simple { ast::type::kind::tiny_integer },
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_EQ(*r, (tscalar::cast {
            ttype::int1 {},
            tscalar::cast::loss_policy_type::ignore,
            immediate(1),
    }));
}

TEST_F(analyze_scalar_expression_test, cast_expression_region) {
    auto region = add_comment("CAST(1 AS TINYINT)");
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::cast_expression {
                    ast::scalar::cast_operator::cast,
                    ast::scalar::literal_expression { number("1"), region(5, 1) },
                    ast::type::simple { ast::type::kind::tiny_integer, region(10, 7) },
                    region,
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    // the cast node covers the whole CAST expression, not only its operand
    auto&& expr = r.release();
    auto&& r_region = expr->region();
    ASSERT_TRUE(r_region.first());
    ASSERT_TRUE(r_region.last());
    EXPECT_EQ(*r_region.first(), region.begin);
    EXPECT_EQ(*r_region.last(), region.end);
}

TEST_F(analyze_scalar_expression_test, cast_expression_invalid_operand) {
    invalid(ast::scalar::cast_expression {
            ast::scalar::cast_operator::cast,
            erroneous_expression(),
            ast::type::character_string { ast::type::kind::character_varying },
    });
}

TEST_F(analyze_scalar_expression_test, cast_expression_invalid_type) {
    invalid(ast::scalar::cast_expression {
            ast::scalar::cast_operator::cast,
            literal(string("'x'")),
            erroneous_type(),
    });
}

TEST_F(analyze_scalar_expression_test, cast_expression_treat) {
    invalid(sql_analyzer_code::unsupported_feature, ast::scalar::cast_expression {
            ast::scalar::cast_operator::treat,
            literal(string("'x'")),
            ast::type::character_string { ast::type::kind::character_varying },
    });
}

TEST_F(analyze_scalar_expression_test, cast_expression_generalize) {
    invalid(sql_analyzer_code::unsupported_feature, ast::scalar::cast_expression {
            ast::scalar::cast_operator::generalize,
            literal(string("'x'")),
            ast::type::character_string { ast::type::kind::character_varying },
    });
}

TEST_F(analyze_scalar_expression_test, unary_expression_plus) {
    auto from = ast::scalar::unary_operator::plus;
    auto to = tscalar::unary_operator::plus;
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::unary_expression {
                    from,
                    literal(number("1")),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_EQ(*r, (tscalar::unary {
            to,
            immediate(1),
    }));
}

TEST_F(analyze_scalar_expression_test, unary_expression_minus) {
    auto from = ast::scalar::unary_operator::minus;
    auto to = tscalar::unary_operator::sign_inversion;
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::unary_expression {
                    from,
                    literal(number("1")),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_EQ(*r, (tscalar::unary {
            to,
            immediate(1),
    }));
}

TEST_F(analyze_scalar_expression_test, unary_expression_not) {
    auto from = ast::scalar::unary_operator::not_;
    auto to = tscalar::unary_operator::conditional_not;
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::unary_expression {
                    from,
                    literal(ast::literal::boolean { true }),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_EQ(*r, (tscalar::unary {
            to,
            immediate_bool(true),
    }));
}

TEST_F(analyze_scalar_expression_test, unary_expression_invalid_operand) {
    invalid(ast::scalar::unary_expression {
            ast::scalar::unary_operator::plus,
            erroneous_expression(),
    });
}

TEST_F(analyze_scalar_expression_test, binary_expression_plus) {
    auto from = ast::scalar::binary_operator::plus;
    auto to = tscalar::binary_operator::add;
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::binary_expression {
                    literal(number("1")),
                    from,
                    literal(number("2")),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_EQ(*r, (tscalar::binary {
            to,
            immediate(1),
            immediate(2),
    }));
}

TEST_F(analyze_scalar_expression_test, binary_expression_minus) {
    auto from = ast::scalar::binary_operator::minus;
    auto to = tscalar::binary_operator::subtract;
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::binary_expression {
                    literal(number("1")),
                    from,
                    literal(number("2")),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_EQ(*r, (tscalar::binary {
            to,
            immediate(1),
            immediate(2),
    }));
}

TEST_F(analyze_scalar_expression_test, binary_expression_asterisk) {
    auto from = ast::scalar::binary_operator::asterisk;
    auto to = tscalar::binary_operator::multiply;
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::binary_expression {
                    literal(number("1")),
                    from,
                    literal(number("2")),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_EQ(*r, (tscalar::binary {
            to,
            immediate(1),
            immediate(2),
    }));
}

TEST_F(analyze_scalar_expression_test, binary_expression_solidus) {
    auto from = ast::scalar::binary_operator::solidus;
    auto to = tscalar::binary_operator::divide;
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::binary_expression {
                    literal(number("1")),
                    from,
                    literal(number("2")),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_EQ(*r, (tscalar::binary {
            to,
            immediate(1),
            immediate(2),
    }));
}

TEST_F(analyze_scalar_expression_test, binary_expression_percent) {
    auto from = ast::scalar::binary_operator::percent;
    auto to = tscalar::binary_operator::remainder;
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::binary_expression {
                    literal(number("1")),
                    from,
                    literal(number("2")),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_EQ(*r, (tscalar::binary {
            to,
            immediate(1),
            immediate(2),
    }));
}

TEST_F(analyze_scalar_expression_test, binary_expression_concatenation) {
    auto from = ast::scalar::binary_operator::concatenation;
    auto to = tscalar::binary_operator::concat;
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::binary_expression {
                    literal(string("'a'")),
                    from,
                    literal(string("'b'")),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_EQ(*r, (tscalar::binary {
            to,
            immediate("a"),
            immediate("b"),
    }));
}

TEST_F(analyze_scalar_expression_test, binary_expression_and) {
    auto from = ast::scalar::binary_operator::and_;
    auto to = tscalar::binary_operator::conditional_and;
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::binary_expression {
                    literal(ast::literal::boolean { true }),
                    from,
                    literal(ast::literal::boolean { false }),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_EQ(*r, (tscalar::binary {
            to,
            immediate_bool(true),
            immediate_bool(false),
    }));
}

TEST_F(analyze_scalar_expression_test, binary_expression_or) {
    auto from = ast::scalar::binary_operator::or_;
    auto to = tscalar::binary_operator::conditional_or;
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::binary_expression {
                    literal(ast::literal::boolean { true }),
                    from,
                    literal(ast::literal::boolean { false }),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_EQ(*r, (tscalar::binary {
            to,
            immediate_bool(true),
            immediate_bool(false),
    }));
}

TEST_F(analyze_scalar_expression_test, binary_expression_is_null) {
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::binary_expression {
                    literal(ast::literal::boolean { true }),
                    ast::scalar::binary_operator::is,
                    literal(ast::literal::null {}),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_EQ(*r, (tscalar::unary {
            tscalar::unary_operator::is_null,
            immediate_bool(true),
    }));
}

TEST_F(analyze_scalar_expression_test, binary_expression_is_true) {
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::binary_expression {
                    literal(ast::literal::boolean { true }),
                    ast::scalar::binary_operator::is,
                    literal(ast::literal::boolean { true }),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_EQ(*r, (tscalar::unary {
            tscalar::unary_operator::is_true,
            immediate_bool(true),
    }));
}

TEST_F(analyze_scalar_expression_test, binary_expression_is_false) {
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::binary_expression {
                    literal(ast::literal::boolean { true }),
                    ast::scalar::binary_operator::is,
                    literal(ast::literal::boolean { false }),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_EQ(*r, (tscalar::unary {
            tscalar::unary_operator::is_false,
            immediate_bool(true),
    }));
}

TEST_F(analyze_scalar_expression_test, binary_expression_is_unknown) {
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::binary_expression {
                    literal(ast::literal::boolean { true }),
                    ast::scalar::binary_operator::is,
                    literal(ast::literal::boolean { ast::literal::boolean_kind::unknown }),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_EQ(*r, (tscalar::unary {
            tscalar::unary_operator::is_unknown,
            immediate_bool(true),
    }));
}

TEST_F(analyze_scalar_expression_test, binary_expression_is_invalid) {
    invalid(diagnostic_code::malformed_syntax, ast::scalar::binary_expression {
            literal(ast::literal::boolean { true }),
            ast::scalar::binary_operator::is,
            literal(string("'INVALID'")),
    });
}

TEST_F(analyze_scalar_expression_test, binary_expression_is_not_null) {
    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::binary_expression {
                    literal(ast::literal::boolean { true }),
                    ast::scalar::binary_operator::is_not,
                    literal(ast::literal::null {}),
            },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();

    EXPECT_EQ(*r, (tscalar::unary {
            tscalar::unary_operator::conditional_not,
            tscalar::unary {
                    tscalar::unary_operator::is_null,
                    immediate_bool(true),
            }
    }));
}

TEST_F(analyze_scalar_expression_test, binary_expression_invalid_left) {
    invalid(ast::scalar::binary_expression {
            erroneous_expression(),
            ast::scalar::binary_operator::concatenation,
            literal(string("'right'")),
    });
}

TEST_F(analyze_scalar_expression_test, binary_expression_invalid_right) {
    invalid(ast::scalar::binary_expression {
            literal(string("'left'")),
            ast::scalar::binary_operator::concatenation,
            erroneous_expression(),
    });
}

TEST_F(analyze_scalar_expression_test, placeholder_reference_value_with_colon) {
    options_.host_parameter_declaration_starts_with_colon() = true;
    auto c0 = vdesc();
    placeholders_.add(":1", { ttype::int8 {}, tvalue::int8 { 1 } });

    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::placeholder_reference { 1 },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_EQ(*r, immediate(1));
}

TEST_F(analyze_scalar_expression_test, placeholder_reference_value_without_colon) {
    options_.host_parameter_declaration_starts_with_colon() = false;
    auto c0 = vdesc();
    placeholders_.add("23", { ttype::int8 {}, tvalue::int8 { 1 } });

    auto r = analyze_scalar_expression(
            context(),
            ast::scalar::placeholder_reference { 23 },
            scope,
            {});
    ASSERT_TRUE(r) << diagnostics();
    expect_no_error();
    EXPECT_EQ(*r, immediate(1));
}

} // namespace mizugaki::analyzer::details
