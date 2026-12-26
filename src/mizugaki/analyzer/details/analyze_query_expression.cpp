#include <mizugaki/analyzer/details/analyze_query_expression.h>

#include <algorithm>
#include <numeric>
#include <optional>
#include <vector>

#include <tsl/hopscotch_set.h>

#include <takatori/type/table.h>

#include <takatori/value/primitive.h>

#include <takatori/scalar/immediate.h>
#include <takatori/scalar/variable_reference.h>
#include <takatori/scalar/binary.h>
#include <takatori/scalar/cast.h>
#include <takatori/scalar/coalesce.h>
#include <takatori/scalar/compare.h>
#include <takatori/scalar/walk.h>

#include <takatori/relation/scan.h>
#include <takatori/relation/values.h>
#include <takatori/relation/filter.h>
#include <takatori/relation/project.h>
#include <takatori/relation/apply.h>

#include <takatori/relation/intermediate/join.h>
#include <takatori/relation/intermediate/distinct.h>
#include <takatori/relation/intermediate/limit.h>
#include <takatori/relation/intermediate/union.h>
#include <takatori/relation/intermediate/difference.h>
#include <takatori/relation/intermediate/intersection.h>

#include <takatori/util/downcast.h>
#include <takatori/util/fail.h>
#include <takatori/util/string_builder.h>

#include <yugawara/analyzer/balanced_binary.h>
#include <yugawara/binding/factory.h>

#include <yugawara/extension/relation/subquery.h>
#include <yugawara/extension/scalar/exists.h>
#include <yugawara/extension/scalar/quantified_compare.h>
#include <yugawara/extension/scalar/subquery.h>

#include <mizugaki/ast/scalar/value_constructor.h>
#include <mizugaki/ast/scalar/variable_reference.h>

#include <mizugaki/ast/query/dispatch.h>
#include <mizugaki/ast/table/dispatch.h>

#include <mizugaki/analyzer/details/analyze_name.h>
#include <mizugaki/analyzer/details/analyze_scalar_expression.h>
#include <yugawara/binding/extract.h>
#include <yugawara/type/category.h>
#include <yugawara/type/conversion.h>
#include <yugawara/binding/variable_info.h>

#include "set_function_processor.h"
#include "name_print_support.h"

namespace mizugaki::analyzer::details {

namespace tdescriptor = ::takatori::descriptor;
namespace tvalue = ::takatori::value;
namespace trelation = ::takatori::relation;
namespace tscalar = ::takatori::scalar;

using output_port = ::takatori::relation::expression::output_port_type;
using result_type = analyze_query_expression_result;

using ::takatori::util::debug_string_builder;
using ::takatori::util::optional_ptr;
using ::takatori::util::reference_vector;
using ::takatori::util::string_builder;
using ::takatori::util::unsafe_downcast;

template<class T>
using node_vector = std::vector<std::unique_ptr<T>>;

namespace {

/**
 * @brief the result of analyzing a table expression.
 * @details a table expression yields a "concatenated relation", represented as a list of relation_info.
 */
class table_result {
public:
    /**
     * @brief creates a new instance which represents the analysis was failed.
     */
    table_result() = default;

    /**
     * @brief creates a new instance which consists of a single relation.
     * @param output the output port
     * @param relation the relation
     */
    table_result(output_port& output, relation_info relation) :
        output_ { output }
    {
        relations_.emplace_back(std::move(relation));
    }

    /**
     * @brief creates a new instance.
     * @param output the output port
     * @param relations the relations which the table expression yields, in order
     */
    table_result(output_port& output, std::vector<relation_info> relations) noexcept :
        output_ { output },
        relations_ { std::move(relations) }
    {}

    /**
     * @brief returns whether the analysis was succeeded.
     * @return true if it was succeeded
     * @return false otherwise
     */
    [[nodiscard]] explicit operator bool() const noexcept {
        return static_cast<bool>(output_);
    }

    /**
     * @brief returns the output port.
     * @return the output port
     * @warning undefined behavior if the analysis was failed
     */
    [[nodiscard]] output_port& output() {
        return *output_;
    }

    /**
     * @brief returns the relations which the table expression yields, in order.
     * @return the relations
     */
    [[nodiscard]] std::vector<relation_info>& relations() noexcept {
        return relations_;
    }

private:
    optional_ptr<output_port> output_ {};
    std::vector<relation_info> relations_ {};
};

/**
 * @brief ORDER BY and LIMIT which enclose the query expression to analyze.
 * @details Sort keys of a query specification (SELECT ...) can refer to its inside, that is, the relations in the
 *      FROM clause and set functions, as well as its result columns. Therefore, it receives the enclosing ones
 *      as an auxiliary argument, and processes them by itself. The other query expressions just ignore the argument.
 * @attention never pass the received one to operands, or it would be applied only to the operand.
 */
using enclosing_ordering = optional_ptr<ast::query::ordered_expression const>;

/**
 * @brief checks whether expressions are determined only by the result columns of SELECT DISTINCT.
 * @details Each result row of SELECT DISTINCT may come from two or more rows. If an expression is
 *      determined only by the result columns, it always has the same value for all of the original rows.
 */
class distinct_expression_checker {
public:
    /**
     * @brief creates a new instance.
     * @param columns the result columns, which are the target of `DISTINCT`
     * @param select_columns the operator which computes the result columns (i.e., the input of `DISTINCT`)
     */
    explicit distinct_expression_checker(
            relation_info const& columns,
            trelation::project const& select_columns) :
        select_columns_ { select_columns }
    {
        for (auto&& column : columns.columns()) {
            variables_.emplace(column.variable());
        }
        for (auto&& column : select_columns.columns()) {
            // NOTE: the original variable has the same value as the result column
            if (column.value().kind() == tscalar::variable_reference::tag) {
                variables_.emplace(unsafe_downcast<tscalar::variable_reference>(column.value()).variable());
            }
        }
    }

    /**
     * @brief checks the expression.
     * @param expr the target expression
     * @return true if the expression is determined only by the result columns
     * @return false otherwise
     */
    [[nodiscard]] bool check(tscalar::expression const& expr) {
        determined_ = true;
        tscalar::walk(*this, expr);
        return determined_;
    }

    bool operator()(tscalar::expression const& expr) {
        // NOTE: don't look into the expressions which are the same as the result columns
        return determined_ && !is_selected(expr);
    }

    void operator()(tscalar::variable_reference const& expr) {
        accept(expr.variable());
    }

    void operator()(tscalar::extension const& expr) {
        using namespace ::yugawara::extension::scalar;
        if (!determined_ || is_selected(expr)) {
            return;
        }
        switch (expr.extension_id()) {
            case subquery::extension_tag:
                accept_parameters(unsafe_downcast<subquery>(expr).parameters());
                break;
            case exists::extension_tag:
                accept_parameters(unsafe_downcast<exists>(expr).parameters());
                break;
            case quantified_compare::extension_tag: {
                auto&& compare = unsafe_downcast<quantified_compare>(expr);
                accept_parameters(compare.parameters());
                tscalar::walk(*this, compare.left());
                break;
            }
            default:
                // NOTE: includes set functions, whose results depend on individual groups
                determined_ = false;
                break;
        }
    }

private:
    trelation::project const& select_columns_;
    ::tsl::hopscotch_set<tdescriptor::variable> variables_ {};
    bool determined_ { true };

    [[nodiscard]] bool is_selected(tscalar::expression const& expr) const {
        return std::any_of(
                select_columns_.columns().begin(),
                select_columns_.columns().end(),
                [&](auto&& column) { return column.value() == expr; });
    }

    void accept(tdescriptor::variable const& variable) {
        // NOTE: the other variables (e.g. query parameters) are constant in the query
        if (::yugawara::binding::kind_of(variable) == ::yugawara::binding::variable_info_kind::stream_variable
                && !variables_.contains(variable)) {
            determined_ = false;
        }
    }

    template<class Parameters>
    void accept_parameters(Parameters const& parameters) {
        for (auto&& parameter : parameters) {
            accept(parameter.source());
        }
    }
};

class engine {
public:
    engine(
            analyzer_context& context,
            trelation::graph_type& graph) noexcept :
        context_ { context },
        graph_ { graph }
    {}

    [[nodiscard]] result_type process(
            ast::query::expression const& expression,
            name_scope const& parent,
            row_value_context const& value_context) {
        return dispatch(expression, parent, value_context);
    }

    [[nodiscard]] result_type operator()(
            ast::query::expression const& expr,
            name_scope const&,
            row_value_context const&,
            enclosing_ordering const&) {
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported query expression: "
                        << expr.node_kind()
                        << string_builder::to_string,
                expr.region());
        return {};
    }

    [[nodiscard]] result_type operator()( // NOLINT(*-function-cognitive-complexity)
            ast::query::query const& expr,
            name_scope const& parent,
            row_value_context const&,
            enclosing_ordering const& enclosing) {
        name_scope scope { parent.query(), parent };

        // FROM ...
        auto from = process_from_clause(expr.from(), scope);
        if (!from) {
            return {};
        }
        optional_ptr<output_port> output { from.output() };
        // NOTE: the relations become visible in the name scope only after the whole FROM clause was analyzed.
        // That is, elements in FROM clause (table subqueries, join conditions, and arguments of APPLY) cannot refer
        // the relations of their siblings through this scope.
        for (auto&& relation : from.relations()) {
            scope.add(std::move(relation));
        }

        // WHERE ...
        if (expr.where()) {
            auto predicate = analyze_scalar_expression(context_, *expr.where(), scope);
            if (!predicate) {
                return {};
            }
            if (predicate.saw_aggregate()) {
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        "aggregated function in WHERE clause is not yet supported",
                        expr.where()->region());
                return {};
            }
            auto&& filter = graph_.emplace<trelation::filter>(
                    predicate.release());
            if (!context_.resolve(filter)) {
                return {};
            }
            filter.region() = context_.convert(expr.where()->region());
            filter.input().connect_to(*output);
            output = filter.output();
        }

        // GROUP BY ...
        set_function_processor set_functions { context_, graph_ };
        optional_ptr<output_port> set_function_entry { output };
        if (auto&& group_by = expr.group_by()) {
            set_functions.activate();
            for (auto&& element : group_by->elements()) {
                auto r = dispatch(*element, set_functions, scope);
                if (!r) {
                    return {};
                }
            }
        }

        // HAVING ...
        if (expr.having()) {
            set_functions.activate();
            auto predicate = analyze_scalar_expression(context_, *expr.having(), scope);
            if (!predicate) {
                return {};
            }
            auto&& filter = graph_.insert(context_.create<trelation::filter>(
                    expr.having()->region(),
                    predicate.release()));
            if (!set_functions.process(filter.ownership_condition())) {
                return {};
            }
            if (!context_.resolve(filter)) {
                return {};
            }
            filter.input().connect_to(*output);
            output = filter.output();
        }

        // SELECT ...
        relation_info info;
        // positions of the columns with an AS clause, which take precedence over the others with the same name
        ::tsl::hopscotch_set<std::size_t> explicit_names {};
        optional_ptr<trelation::project> select_columns {};
        {
            auto&& project = graph_.emplace<trelation::project>(std::vector<trelation::project::column> {});
            project.columns().reserve(std::min(expr.elements().size(), std::size_t { 8 }));
            if (!expr.elements().empty()) {
                project.region() = context_.convert(
                        expr.elements().front()->region() | expr.elements().back()->region());
            }
            for (auto&& e : expr.elements()) {
                auto select = dispatch(*e, scope, project, info);
                if (!select.success) {
                    return {};
                }
                if (select.saw_aggregate) {
                    set_functions.activate();
                }
                if (has_explicit_name(*e)) {
                    explicit_names.emplace(info.columns().size() - 1);
                }
            }
            if (!context_.resolve(project)) {
                return {};
            }
            // NOTE: we never omit `SELECT *`, then later option may reduce it
            project.input().connect_to(*output);
            output = project.output();
            select_columns = project;
        }

        // SELECT DISTINCT
        if (auto&& quantifier = expr.quantifier(); quantifier == ast::query::set_quantifier::distinct) {
            auto keys = create_vector<tdescriptor::variable>(info.columns().size());
            for (auto&& column : info.columns()) {
                keys.emplace_back(column.variable());
            }
            auto&& distinct = graph_.emplace<trelation::intermediate::distinct>(std::move(keys));
            distinct.region() = context_.convert(quantifier->region());
            if (!context_.resolve(distinct)) {
                return {};
            }
            distinct.input().connect_to(*output);
            output = distinct.output();
        }

        // ORDER BY ... LIMIT ...
        optional_ptr<trelation::project> sort_columns {};
        if (enclosing) {
            auto named_columns = collect_named_columns(info, explicit_names);
            name_scope result_scope { scope.query(), scope };
            result_scope.add_reference(named_columns);
            std::optional<distinct_expression_checker> distinct_checker {};
            if (expr.quantifier() == ast::query::set_quantifier::distinct) {
                distinct_checker.emplace(info, *select_columns);
            }
            auto ordering = process_ordering(
                    *enclosing,
                    *output,
                    scope,
                    [&](ast::scalar::expression const& key) {
                        // NOTE: only plain names can refer to the result columns, and the others are analyzed
                        //       in the same way as expressions in the SELECT clause
                        auto result = analyze_scalar_expression(
                                context_,
                                key,
                                is_plain_name(key) ? result_scope : scope);
                        if (result && distinct_checker) {
                            result = process_distinct_sort_key(
                                    key,
                                    std::move(result),
                                    *distinct_checker,
                                    *select_columns);
                        }
                        if (result && result.saw_aggregate()) {
                            set_functions.activate();
                        }
                        return result;
                    });
            if (!ordering.output) {
                return {};
            }
            output = ordering.output;
            sort_columns = ordering.sort_columns;
        }

        if (set_functions.active()) {
            if (auto project = select_columns) {
                for (auto&& column : project->columns()) {
                    if (!set_functions.process(column.ownership_value())) {
                        return {};
                    }
                    set_functions.add_aggregated(column.variable());
                }
            }
            if (auto project = sort_columns) {
                for (auto&& column : project->columns()) {
                    if (!set_functions.process(column.ownership_value())) {
                        return {};
                    }
                    set_functions.add_aggregated(column.variable());
                }
            }
            auto aggregate_output = set_functions.install(*set_function_entry);
            if (!aggregate_output) {
                return {};
            }
            if (auto project = select_columns) {
                if (!context_.resolve(*project)) {
                    return {};
                }
            }
            if (auto project = sort_columns) {
                if (!context_.resolve(*project)) {
                    return {};
                }
            }

            if (!aggregate_output->opposite()) {
                // it seems the aggregate output is tail - consider it as the query output
                output = aggregate_output;
            }
        }
        // NOTE: the result is explicitly ordered only if ORDER BY is explicitly specified for this query
        result_type result { *output, std::move(info), static_cast<bool>(sort_columns) };
        result.ordering_processed() = static_cast<bool>(enclosing);
        return result;
    }

    [[nodiscard]] static bool has_explicit_name(ast::query::select_element const& element) {
        return element.node_kind() == ast::query::select_column::tag
                && unsafe_downcast<ast::query::select_column>(element).name();
    }

    [[nodiscard]] static bool is_plain_name(ast::scalar::expression const& expr) {
        return expr.node_kind() == ast::scalar::variable_reference::tag
                && unsafe_downcast<ast::scalar::variable_reference>(expr).name()->node_kind() == ast::name::simple::tag;
    }

    /**
     * @brief collects the result columns which ORDER BY clause can refer to by their names.
     * @details If two or more columns have the same name, this only includes those with an AS clause.
     *      The others just come from the relations in the FROM clause (e.g. `SELECT *, a`), and
     *      they are still available as the columns of the relations.
     *      The name is ambiguous only if two or more columns explicitly have it.
     * @param columns all the result columns
     * @param explicit_names the positions of the columns with an AS clause
     * @return the collected columns
     */
    [[nodiscard]] static relation_info collect_named_columns(
            relation_info const& columns,
            ::tsl::hopscotch_set<std::size_t> const& explicit_names) {
        relation_info result {};
        std::size_t index = 0;
        for (auto&& column : columns.columns()) {
            if (auto&& name = column.identifier()) {
                bool const unique = !columns.find(*name, column_filter::exported).is_ambiguous();
                if (unique || explicit_names.contains(index)) {
                    result.add(column);
                }
            }
            ++index;
        }
        return result;
    }

    /**
     * @brief checks a sort key of SELECT DISTINCT, and replaces it with the result column if possible.
     * @param source the source expression of the sort key
     * @param key the sort key
     * @param checker the checker for the result columns
     * @param select_columns the operator which computes the result columns
     * @return the sort key
     * @return empty if the sort key is not determined only by the result columns
     */
    [[nodiscard]] analyze_scalar_expression_result process_distinct_sort_key(
            ast::scalar::expression const& source,
            analyze_scalar_expression_result key,
            distinct_expression_checker& checker,
            trelation::project const& select_columns) {
        // NOTE: refer to the result column if it is the same expression, instead of computing it again.
        //       Literals are out of the target, because they are not allowed as sort keys.
        if (key.value().kind() != tscalar::variable_reference::tag && key.value().kind() != tscalar::immediate::tag) {
            for (auto&& column : select_columns.columns()) {
                if (column.value() == key.value()) {
                    context_.clear_expression_resolution(key.release());
                    return { context_.create<tscalar::variable_reference>(source.region(), column.variable()), false };
                }
            }
        }
        if (checker.check(key.value())) {
            return key;
        }
        // FIXME: use sql_analyzer_code::invalid_sort_key, after the SQL execution engine supports it
        context_.report(
                sql_analyzer_code::invalid_aggregation_column,
                "sort keys of SELECT DISTINCT must be determined only by the selected columns",
                source.region());
        context_.clear_expression_resolution(key.release());
        return {};
    }

    [[nodiscard]] result_type operator()(
            ast::query::ordered_expression const& expr,
            name_scope const& parent,
            row_value_context const& val,
            enclosing_ordering const&) {
        auto body = dispatch(*expr.expression(), parent, val, expr);
        if (!body) {
            return {};
        }
        if (body.ordering_processed()) {
            // NOTE: this is only about the ordering of this expression, and the enclosing one has not been processed yet
            body.ordering_processed() = false;
            return body;
        }

        // only the result columns of the body are available
        name_scope scope { parent.query(), parent };
        scope.add_reference(body.relation());
        auto ordering = process_ordering(
                expr,
                body.output(),
                scope,
                [&](ast::scalar::expression const& key) -> analyze_scalar_expression_result {
                    auto result = analyze_scalar_expression(context_, key, scope);
                    if (result && result.saw_aggregate()) {
                        context_.report(
                                sql_analyzer_code::unsupported_feature,
                                "set functions are not allowed in ORDER BY clause of this query expression",
                                key.region());
                        context_.clear_expression_resolution(result.release());
                        return {};
                    }
                    return result;
                });
        if (!ordering.output) {
            return {};
        }
        // NOTE: LIMIT keeps the order of the body
        bool const ordered = ordering.sort_columns || body.explicitly_ordered();
        return { *ordering.output, std::move(body.relation()), ordered };
    }

    /**
     * @brief the result of process_ordering().
     */
    struct ordering_result {
        /// @brief the output port, or empty if the analysis was failed.
        optional_ptr<output_port> output {};

        /// @brief the operator which computes the sort keys, or empty if ORDER BY is not specified.
        optional_ptr<trelation::project> sort_columns {};
    };

    /**
     * @brief adds operators for ORDER BY and LIMIT.
     * @param expr the expression which has ORDER BY and LIMIT (its body is not used)
     * @param input the output port of the relation to order
     * @param fetch_first_scope the scope to analyze the operand of LIMIT
     * @param analyze_key the function to analyze the individual sort keys
     * @return the result
     */
    template<class AnalyzeKey>
    [[nodiscard]] ordering_result process_ordering( // NOLINT(*-function-cognitive-complexity)
            ast::query::ordered_expression const& expr,
            output_port& input,
            name_scope const& fetch_first_scope,
            AnalyzeKey const& analyze_key) {
        ordering_result result { input };
        optional_ptr<trelation::intermediate::limit> sort_limit {};
        if (auto&& order_by = expr.order_by(); !order_by.empty()) {
            auto sort_keys = create_vector<trelation::intermediate::limit::sort_key>(order_by.size());
            auto&& project = graph_.emplace<trelation::project>(std::vector<trelation::project::column> {});
            project.columns().reserve(order_by.size());
            for (auto&& spec : order_by) {
                if (spec.collation()) {
                    context_.report(
                            sql_analyzer_code::unsupported_feature,
                            "collation in ORDER BY is not yet supported",
                            spec.region());
                    return {};
                }
                if (spec.null_location()) {
                    context_.report(
                            sql_analyzer_code::unsupported_feature,
                            "NULLS FIRST/LAST in ORDER BY is not yet supported",
                            spec.region());
                    return {};
                }
                auto key = analyze_key(*spec.key());
                if (!key) {
                    return {};
                }
                if (key.value().kind() == tscalar::immediate::tag) {
                    context_.report(
                            sql_analyzer_code::unsupported_feature,
                            "plain literal is not allowed in ORDER BY clause",
                            spec.key()->region());
                    return {};
                }
                // FIXME: debug string for order key column
                auto variable = factory_.stream_variable();
                variable.region() = key.value().region();
                auto direction = convert(spec.direction());
                if (!direction) {
                    context_.clear_expression_resolution(key.release());
                    return {};
                }
                project.columns().emplace_back(variable, key.release());
                sort_keys.emplace_back(std::move(variable), *direction);
            }
            if (!context_.resolve(project)) {
                return {};
            }
            auto&& sort = graph_.insert(context_.create<trelation::intermediate::limit>(
                    order_by.front().region() | order_by.back().region(),
                    std::vector<tdescriptor::variable> {},
                    std::move(sort_keys)));
            if (!context_.resolve(sort)) {
                return {};
            }

            project.input().connect_to(*result.output);
            sort.input().connect_to(project.output());
            result.output = sort.output();
            result.sort_columns = project;
            sort_limit = sort;
        }

        // LIMIT
        if (auto&& fetch_first = expr.fetch_first()) {
            auto nrows_expr = analyze_scalar_expression(context_, *fetch_first, fetch_first_scope);
            if (!nrows_expr) {
                return {};
            }
            auto nrows = extract_size(nrows_expr.release());
            if (!nrows) {
                return {};
            }
            // NOTE: we never check aggregated view, because the operand must be a constant
            if (sort_limit) {
                // NOTE: combine previous ORDER BY operation to represent a "top-k" operator
                sort_limit->row_slice().count() = *nrows;
                sort_limit->region() = context_.convert(
                        expr.order_by().front().region() | fetch_first->region());
            } else {
                auto&& slice = graph_.insert(context_.create<trelation::intermediate::limit>(
                        fetch_first->region(),
                        create_vector<tdescriptor::variable>(),
                        create_vector<trelation::intermediate::limit::sort_key>(),
                        trelation::intermediate::limit::row_slice_type { {}, *nrows }));
                if (!context_.resolve(slice)) {
                    return {};
                }
                slice.input().connect_to(*result.output);
                result.output = slice.output();
            }
        }
        return result;
    }

    [[nodiscard]] std::optional<trelation::sort_direction> convert(
            std::optional<ast::common::regioned<ast::common::ordering_specification>> const& source) {
        using from = ast::common::ordering_specification;
        using to = trelation::sort_direction;
        if (!source) {
            return to::ascendant;
        }
        switch (**source) {
            case from::asc:
                return to::ascendant;
            case from::desc:
                return to::descendant;
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported ordering specification: "
                        << *source
                        << string_builder::to_string,
                source.value().region());
        return {};
    }

    [[nodiscard]] result_type operator()(
            ast::query::table_reference const& expr,
            name_scope const& scope,
            row_value_context const&,
            enclosing_ordering const&) {
        return process_relation_reference(*expr.name(), scope);
    }

    [[nodiscard]] result_type operator()(
            ast::query::table_value_constructor const& expr,
            name_scope const& scope,
            row_value_context const& val,
            enclosing_ordering const&) {
        // compute row values only which is a row value constructor
        auto rows = create_vector<trelation::values::row>(expr.elements().size());
        for (auto&& row_value : expr.elements()) {
            if (auto row_ctor = as_row_value_constructor(*row_value)) {
                auto row = create_ref_vector<tscalar::expression>(row_ctor->elements().size());
                std::size_t index = 0;
                for (auto&& elem_expr : row_ctor->elements()) {
                    auto elem = analyze_scalar_expression(
                            context_,
                            *elem_expr,
                            scope,
                            get_column_value(val, index));
                    if (!elem) {
                        return {};
                    }
                    // FIXME: can appear agg func if this is in a sub-query
                    row.push_back(elem.release());
                    ++index;
                }
                rows.emplace_back(std::move(row));
            } else {
                // FIXME: merge another `values` op and then extract rows by `project`
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        string_builder {}
                                << "table value constructor element: "
                                << row_value->node_kind()
                                << string_builder::to_string,
                        expr.region());
                return {};
            }
        }

        // compute max number of columns
        auto ncols = std::accumulate(
                rows.begin(),
                rows.end(),
                std::size_t { 0 },
                [](std::size_t c, auto&& r) {
                    return std::max(c, r.elements().size());
                });
        if (!context_.acquire_columns(ncols, expr.region())) {
            return {};
        }
        auto columns = create_vector<trelation::values::column>(ncols);
        for (std::size_t i = 0; i < ncols; ++i) {
            auto variable = factory_.stream_variable(
                    debug_string_builder {}
                            << "values_" << i
                            << debug_string_builder::to_string);
            columns.emplace_back(std::move(variable));
        }

        auto&& op = graph_.emplace<trelation::values>(
                std::move(columns),
                std::move(rows));
        op.region() = context_.convert(expr.region());
        if (!context_.resolve(op)) {
            return {};
        }

        relation_info info {};
        info.reserve(ncols, false);
        for (auto&& column : op.columns()) {
            info.add({
                    std::nullopt,
                    column,
                    std::nullopt,
            });
        }

        return { op.output(), std::move(info) };
    }

    [[nodiscard]] result_type operator()(
            ast::query::binary_expression const& expr,
            name_scope const& parent,
            row_value_context const& val,
            enclosing_ordering const&) {
        using kind = ast::query::binary_operator;
        switch (*expr.operator_kind()) {
            case kind::union_:
                return process_union(expr, parent, val);

            case kind::except:
                return process_except_intersect<trelation::intermediate::difference>(expr, parent, val);

            case kind::intersect:
                return process_except_intersect<trelation::intermediate::intersection>(expr, parent, val);

            case kind::outer_union:
            default:
                break;
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                    << "unsupported binary operator: "
                    << expr.operator_kind()
                    << string_builder::to_string,
                expr.region());
        return {};
    }

    [[nodiscard]] result_type process_union(
            ast::query::binary_expression const& expr,
            name_scope const& parent,
            row_value_context const& val) {
        if (expr.corresponding()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "CORRESPONDING clause is not yet supported",
                    expr.region());
            return {};
        }
        auto left = dispatch(*expr.left(), parent, val);
        if (!left) {
            return {};
        }
        auto right = dispatch(*expr.right(), parent, val);
        if (!right) {
            return {};
        }

        auto&& left_info = left.relation();
        auto&& right_info = right.relation();

        auto left_columns = extract_exported_columns(left_info.columns());
        auto right_columns = extract_exported_columns(right_info.columns());
        if (left_columns.size() != right_columns.size()) {
            context_.report(
                    sql_analyzer_code::inconsistent_columns,
                    "column count mismatch",
                    expr.operator_kind().region());
            return {};
        }

        trelation::set_quantifier quantifier { trelation::set_quantifier::distinct };
        if (expr.quantifier() == ast::query::set_quantifier::all) {
            quantifier = trelation::set_quantifier::all;
        }

        if (!context_.acquire_columns(left_columns.size(), expr.operator_kind().region())) {
            return {};
        }
        relation_info output_info {};
        output_info.reserve(left_info.columns().size());

        std::vector<trelation::intermediate::union_::mapping> mappings {};
        mappings.reserve(left_info.columns().size());
        for (std::size_t index = 0, size = left_columns.size(); index < size; ++index) {
            auto&& left_column = *left_columns[index];
            auto&& right_column = *right_columns[index];
            auto output_column = factory_.stream_variable(left_column.variable());
            mappings.emplace_back(left_column.variable(), right_column.variable(), output_column);
            output_info.add({
                    {},
                    std::move(output_column),
                    left_column.identifier(), // NOTE: pick the column identifier from the left-most query
            });
        }
        auto&& result = graph_.insert(context_.create<trelation::intermediate::union_>(
                expr.operator_kind().region(),
                quantifier,
                std::move(mappings)));
        result.left() << left.output();
        result.right() << right.output();
        if (!context_.resolve(result)) {
            return {};
        }
        return { result.output(), std::move(output_info) };
    }

    template<class T>
    [[nodiscard]] result_type process_except_intersect(
            ast::query::binary_expression const& expr,
            name_scope const& parent,
            row_value_context const& val) {
        using operator_type = T;
        if (expr.corresponding()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "CORRESPONDING clause is not yet supported",
                    expr.region());
            return {};
        }
        auto left = dispatch(*expr.left(), parent, val);
        if (!left) {
            return {};
        }
        auto right = dispatch(*expr.right(), parent, val);
        if (!right) {
            return {};
        }

        auto&& left_info = left.relation();
        auto&& right_info = right.relation();

        auto left_columns = extract_exported_columns(left_info.columns());
        auto right_columns = extract_exported_columns(right_info.columns());
        if (left_columns.size() != right_columns.size()) {
            context_.report(
                    sql_analyzer_code::inconsistent_columns,
                    "column count mismatch",
                    expr.operator_kind().region());
            return {};
        }

        trelation::set_quantifier quantifier { trelation::set_quantifier::distinct };
        if (expr.quantifier() == ast::query::set_quantifier::all) {
            quantifier = trelation::set_quantifier::all;
        }

        if (!context_.acquire_columns(left_columns.size(), expr.operator_kind().region())) {
            return {};
        }
        relation_info output_info {};
        output_info.reserve(left_info.columns().size());

        std::vector<typename operator_type::group_key_pair> mappings {};
        mappings.reserve(left_info.columns().size());
        for (std::size_t index = 0, size = left_columns.size(); index < size; ++index) {
            auto&& left_column = *left_columns[index];
            auto&& right_column = *right_columns[index];
            mappings.emplace_back(left_column.variable(), right_column.variable());
            output_info.add({
                    {},
                    left_column.variable(),
                    left_column.identifier(), // NOTE: pick the column identifier from the left-most query
            });
        }
        auto&& result = graph_.insert(context_.create<operator_type>(
                expr.operator_kind().region(),
                quantifier,
                std::move(mappings)));
        result.left() << left.output();
        result.right() << right.output();
        return { result.output(), std::move(output_info) };
    }

    [[nodiscard]] std::vector<column_info const*> extract_exported_columns(
            ::takatori::util::sequence_view<column_info> columns) {
        std::vector<column_info const*> results {};
        results.reserve(columns.size());
        for (auto&& c : columns) {
            if (c.exported()) {
                results.emplace_back(std::addressof(c));
            }
        }
        return results;
    }

    [[nodiscard]] result_type operator()(
            ast::query::with_expression const& expr,
            name_scope const& parent,
            row_value_context const& val,
            enclosing_ordering const&) {
        name_scope scope { parent.query(), parent };

        if (expr.is_recursive()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "RECURSIVE is not yet supported",
                    expr.region());
            return {};
        }
        for (auto&& element : expr.elements()) {
            auto success = process_with_common_table_element(element, scope);
            if (!success) {
                return {};
            }
        }
        return dispatch(*expr.expression(), scope, val);
    }

    [[nodiscard]] bool process_with_common_table_element(
            ast::query::with_element const& element,
            name_scope& scope) {
        trelation::graph_type subgraph {};
        engine subengine { context_, subgraph };
        query_scope common_table { scope.query(), query_scope_kind::independent };
        name_scope common_table_names { common_table, scope };
        auto result = subengine.dispatch(*element.expression(), common_table_names, {});
        if (!result) {
            return {};
        }
        auto&& relation = result.relation();
        std::vector<::takatori::descriptor::variable> columns;
        columns.reserve(relation.columns().size());
        std::vector<std::optional<std::string>> column_names;
        column_names.reserve(relation.columns().size());
        for (auto&& column : relation.columns()) {
            if (!column.exported()) {
                continue;
            }
            columns.emplace_back(column.variable());
            column_names.emplace_back(column.identifier());
        }

        if (!element.column_names().empty()) {
            if (element.column_names().size() != column_names.size()) {
                context_.report(
                    sql_analyzer_code::inconsistent_columns,
                    string_builder {}
                            << "common table expression column count mismatch: expected "
                            << column_names.size()
                            << " but got "
                            << element.column_names().size()
                            << string_builder::to_string,
                    element.region());
                return false;
            }
            ::tsl::hopscotch_set<std::string> saw_column_names {};
            for (std::size_t index = 0, size = element.column_names().size(); index < size; ++index) {
                auto identifier = normalize_identifier(
                        context_,
                        *element.column_names()[index],
                        name_kind::variable);
                auto [iter, success] = saw_column_names.emplace(identifier);
                (void) iter;
                if (!success) {
                    context_.report(
                        sql_analyzer_code::column_already_exists,
                        string_builder {}
                                << "duplicate column name in common table expression: "
                                << print_support { *element.column_names()[index] }
                                << string_builder::to_string,
                        element.column_names()[index]->region());
                    return false;
                }
                column_names[index] = std::move(identifier);
            }
        }

        auto subquery = std::make_shared<query_info>(
                std::make_shared<trelation::graph_type const>(std::move(subgraph)),
                std::move(columns),
                std::move(column_names));

        auto inserted = scope.add(
                normalize_identifier(context_, *element.name(), name_kind::relation),
                std::move(subquery));

        if (!inserted) {
            context_.report(
                sql_analyzer_code::view_already_exists,
                string_builder {}
                        << "common table element is already declared as the same name: "
                        << print_support { *element.name() }
                        << string_builder::to_string,
                element.name()->region());
            return false;
        }
        return true;
    }

    // table expressions
    [[nodiscard]] table_result operator()(
            ast::table::table_reference const& expr,
            name_scope const& scope) {
        // FIXME: treat is_only()
        auto result = process_relation_reference(*expr.name(), scope);
        if (!result) {
            return {};
        }
        auto&& info = result.relation();
        if (auto&& corr = expr.correlation()) {
            if (!rebuild_relation_info(info, *corr)) {
                return {};
            }
        }
        return { result.output(), std::move(info) };
    }

    [[nodiscard]] result_type process_relation_reference(
            ast::name::name const& relation,
            name_scope const& scope) {
        auto r = analyze_relation_name(context_, relation, scope);
        if (std::holds_alternative<std::monostate>(r)) {
            return {};
        }
        if (std::holds_alternative<std::reference_wrapper<::yugawara::storage::table const>>(r)) {
            auto& table = std::get<std::reference_wrapper<::yugawara::storage::table const>>(r).get();
            return process_table_reference(table, relation);
        }
        if (std::holds_alternative<std::shared_ptr<query_info const>>(r)) {
            auto query = std::get<std::shared_ptr<query_info const>>(r);
            return process_query_reference(query, relation);
        }
        // FIXME: impl for views
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported relation kind: "
                        << print_support { relation }
                        << string_builder::to_string,
                relation.region());
        return {};
    }

    [[nodiscard]] result_type process_table_reference(
            ::yugawara::storage::table const& table,
            ast::name::name const& relation) {
        // NOTE: this has all columns of the table, even if most of them are not used
        if (!context_.acquire_columns(table.columns().size(), relation.region())) {
            return {};
        }
        auto info = build_relation_info(context_, table);
        auto index = info.primary_index();
        if (!index) {
            context_.report(
                    sql_analyzer_code::primary_index_not_found,
                    string_builder {}
                            << "missing primary index for table: " << table.simple_name()
                            << string_builder::to_string,
                    relation.region());
            return {};
        }

        auto columns = create_vector<trelation::scan::column>(info.columns().size());
        for (auto&& column : info.columns()) {
            columns.emplace_back(factory_(*column.declaration()), column.variable());
        }

        auto&& op = graph_.emplace<trelation::scan>(
                factory_(*index),
                std::move(columns),
                trelation::scan::endpoint {},
                trelation::scan::endpoint {});
        op.region() = context_.convert(relation.region());
        if (!context_.resolve(op)) {
            return {};
        }

        return { op.output(), std::move(info) };
    }

    [[nodiscard]] result_type process_query_reference(
            std::shared_ptr<query_info const> const& query,
            ast::name::name const& relation) {
        if (!context_.acquire_columns(query->output_columns().size(), relation.region())) {
            return {};
        }
        std::vector<::yugawara::extension::relation::subquery::mapping_type> mappings {};
        mappings.reserve(query->output_columns().size());

        relation_info info {
                {},
                normalize_identifier(context_, relation.last_name(), name_kind::relation),
        };
        info.reserve(query->output_columns().size());

        for (std::size_t index = 0, size = query->output_columns().size(); index < size; ++index) {
            std::optional<std::string> name {};
            if (index < query->output_column_names().size()) {
                name = query->output_column_names()[index];
            }
            auto&& source = query->output_columns()[index];
            auto destination = factory_.stream_variable(source);
            mappings.emplace_back(source, destination);
            info.add({
                    {},
                    std::move(destination),
                    std::move(name),
            });
        }
        auto&& op = graph_.emplace<::yugawara::extension::relation::subquery>(
                query->query_graph(),
                std::move(mappings));
        op.region() = context_.convert(relation.region());
        if (!context_.resolve(op)) {
            return {};
        }
        auto subquery_output = op.find_output_port();
        if (!subquery_output) {
            context_.report(
                    sql_analyzer_code::unknown,
                    "failed to find output port from subquery relation",
                    relation.region());
            return {};
        }

        return { op.output(), std::move(info) };
    }

    [[nodiscard]] table_result operator()(
            ast::table::unnest const& expr,
            name_scope const&) {
        // FIXME: impl
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported table expression: "
                        << expr.node_kind()
                        << string_builder::to_string,
                expr.region());
        return {};
    }

    [[nodiscard]] table_result operator()(
            ast::table::join const& expr,
            name_scope const& scope) {
        using from = ast::table::join_type;
        using to = trelation::join_kind;
        switch (*expr.operator_kind()) {
            case from::cross: return process_join(to::inner, false, expr, scope);
            case from::inner: return process_join(to::inner, false, expr, scope);
            case from::left_outer: return process_join(to::left_outer, false, expr, scope);
            case from::right_outer: return process_join(to::left_outer, false, expr, scope, true);
            case from::full_outer: return process_join(to::full_outer, false, expr, scope);
            case from::natural_inner: return process_join(to::inner, true, expr, scope);
            case from::natural_left_outer: return process_join(to::left_outer, true, expr, scope);
            case from::natural_right_outer: return process_join(to::left_outer, true, expr, scope, true);
            case from::natural_full_outer: return process_join(to::full_outer, true, expr, scope);
        }
        ::takatori::util::fail();
    }

    [[nodiscard]] table_result operator()(
            ast::table::subquery const& expr,
            name_scope const& scope) {
        // FIXME: treat is_lateral
        if (expr.is_lateral()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "LATERAL is not yet supported",
                    expr.region());
            return {};
        }
        name_scope next { scope.query(), scope };
        auto result = dispatch(*expr.expression(), next, {});
        if (!result) {
            return {};
        }
        auto&& info = result.relation();
        if (!rebuild_relation_info(info, expr.correlation())) {
            return {};
        }
        return { result.output(), std::move(info) };
    }

    [[nodiscard]] table_result operator()( // NOLINT(*-cognitive-complexity)
            ast::table::apply const& expr,
            name_scope const& scope) {
        auto operand = dispatch(*expr.operand(), scope);
        if (!operand) {
            return {};
        }
        auto operator_kind = convert(expr.operator_kind());
        if (!operator_kind) {
            return {};
        }

        ::takatori::util::reference_vector<tscalar::expression> arguments {};
        arguments.reserve(expr.arguments().size());
        std::vector<std::shared_ptr<::takatori::type::data const>> argument_types {};
        argument_types.reserve(expr.arguments().size());
        {
            // NOTE: the arguments can only refer the columns of the operand (and the outer queries)
            name_scope input { scope.query(), scope };
            for (auto&& relation : operand.relations()) {
                input.add_reference(relation);
            }
            for (auto&& arg : expr.arguments()) {
                auto value = analyze_scalar_expression(context_, *arg, input);
                if (!value) {
                    return {};
                }
                auto type = context_.resolve(*value);
                if (!type) {
                    return {};
                }
                arguments.push_back(value.release());
                argument_types.emplace_back(type);
            }
        }

        // search for table-valued functions
        auto function_list = analyze_function_name(context_, *expr.name(), expr.arguments().size());
        std::vector<std::shared_ptr<::yugawara::function::declaration const>> function_candidates {};
        function_candidates.reserve(function_list.size());
        for (auto&& function: function_list) {
            // keep only table-valued functions to prevent overloading resolution to other functional types
            if (!function->features().contains(::yugawara::function::function_feature::table_valued_function)) {
                continue;
            }
            if (is_parameter_applicable(argument_types, function->shared_parameter_types())) {
                function_candidates.emplace_back(function);
            }
        }
        if (function_candidates.empty()) {
            context_.report(
                    sql_analyzer_code::function_not_found,
                    string_builder {}
                            << "table-valued function not declared: "
                            << print_support { *expr.name() }
                            << string_builder::to_string,
                    expr.region());
            return {};
        }
        auto target = resolve_function_overload(context_, function_candidates, expr.region());
        if (!target) {
            return {};
        }
        if (target->return_type().kind() != ::takatori::type::table::tag) {
            context_.report(
                    sql_analyzer_code::inconsistent_type,
                    string_builder {}
                            << "function must return table type: " << target->name()
                            << ", id=" << target->definition_id()
                            << string_builder::to_string,
                    expr.region());
            return {};
        }
        auto&& table_type = unsafe_downcast<::takatori::type::table>(target->return_type());
        if (table_type.columns().empty()) {
            context_.report(
                    sql_analyzer_code::inconsistent_type,
                    string_builder {}
                            << "function returned table has no columns: " << target->name()
                            << ", id=" << target->definition_id()
                            << string_builder::to_string,
                    expr.region());
            return {};
        }
        if (!context_.acquire_columns(table_type.columns().size(), expr.region())) {
            return {};
        }
        std::vector<trelation::apply::column_type> columns {};
        columns.reserve(table_type.columns().size());
        for (auto&& column_decl : table_type.columns()) {
            auto variable = factory_.stream_variable(column_decl.name());
            columns.emplace_back(columns.size(), std::move(variable));
        }
        auto&& correlation = expr.correlation();
        if (!correlation.column_names().empty()
                && correlation.column_names().size() != table_type.columns().size()) {
            context_.report(
                    sql_analyzer_code::inconsistent_columns,
                    string_builder {}
                            << "mismatch column count between correlation and function result: "
                            << "function=" << target->name()
                            << ", correlation-columns=" << correlation.column_names().size()
                            << ", function-columns=" << table_type.columns().size()
                            << string_builder::to_string,
                    expr.correlation().region());
            return {};
        }

        relation_info info { {}, correlation.correlation_name()->identifier() };
        ::tsl::hopscotch_set<std::string> saw_column_names {};
        saw_column_names.reserve(table_type.columns().size());
        for (std::size_t index = 0; index < table_type.columns().size(); ++index) {
            auto&& column_decl = table_type.columns()[index];
            auto&& column_target = columns[index];
            std::string name {};
            if (!correlation.column_names().empty()) {
                auto&& correlation_column = correlation.column_names()[index];
                name = normalize_identifier(
                        context_,
                        *correlation_column,
                        name_kind::variable);

                // NOTE: only check correlation column names to allow duplicate column names from function result
                auto [iter, inserted] = saw_column_names.emplace(name);
                (void) iter;
                if (!inserted) {
                    context_.report(
                            sql_analyzer_code::column_already_exists,
                            string_builder {}
                                    << "duplicate column name in correlation: "
                                    << name
                                    << string_builder::to_string,
                            correlation_column->region());
                    return {};
                }
            } else {
                name = normalize_identifier(
                        context_,
                        ast::name::simple { column_decl.name() },
                        name_kind::variable);
            }
            info.add({
                    {},
                    column_target.variable(),
                    std::move(name),
            });
        }
        auto&& op = graph_.emplace<trelation::apply>(
                *operator_kind,
                factory_(std::move(target)),
                std::move(arguments),
                std::move(columns));
        op.region() = context_.convert(expr.region());
        op.input().connect_to(operand.output());
        if (!context_.resolve(op)) {
            return {};
        }
        auto relations = std::move(operand.relations());
        relations.emplace_back(std::move(info));
        return { op.output(), std::move(relations) };
    }

    [[nodiscard]] std::optional<trelation::apply_kind> convert(
            std::optional<ast::table::apply::operator_kind_type> const& source) {
        if (!source) {
            // the default apply kind
            return trelation::apply_kind::cross;
        }
        using from = ast::table::apply_type;
        using to = trelation::apply_kind;
        switch (**source) {
            case from::cross: return to::cross;
            case from::outer: return to::outer;
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported apply type: "
                        << **source
                        << string_builder::to_string,
                source->region());
        return {};
    }

    // select_element

    struct select_element_result {
        bool success { false };
        bool saw_aggregate { false };
    };

    [[nodiscard]] std::optional<std::string> maybe_column_name(std::unique_ptr<ast::name::simple> const& n) noexcept {
        if (n) {
            return normalize_identifier(context_, *n, name_kind::variable);
        }
        return std::nullopt;
    }

    [[nodiscard]] select_element_result operator()(
            ast::query::select_column const& elem,
            name_scope const& scope,
            trelation::project& target,
            relation_info& info) {
        if (!context_.acquire_columns(1, elem.region())) {
            return {};
        }
        auto result = analyze_scalar_expression(context_, *elem.value(), scope);
        if (!result) {
            return {};
        }
        std::string name;
        if (auto n = maybe_column_name(elem.name())) {
            name = std::move(*n);
        } else if (name.empty() && elem.value()->node_kind() == ast::scalar::variable_reference::tag) {
            auto&& var = unsafe_downcast<ast::scalar::variable_reference>(*elem.value());
            name = normalize_identifier(context_, var.name()->last_name(), name_kind::variable);
        }

        auto column = factory_.stream_variable(maybe_column_name(elem.name()).value_or(""));
        column.region() = result.value().region();
        target.columns().emplace_back(column, result.release());
        info.add({
                {},
                std::move(column),
                std::move(name),
                true,
        });
        return { true, result.saw_aggregate() };
    }

    [[nodiscard]] select_element_result operator()(
            ast::query::select_asterisk const& elem,
            name_scope const& scope,
            trelation::project&,
            relation_info& info) {
        if (auto&& qualifier = elem.qualifier()) {
            if (qualifier->node_kind() != ast::scalar::variable_reference::tag) {
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        "qualifier must be a plain name",
                        qualifier->region());
                return {};
            }
            auto&& name = unsafe_downcast<ast::scalar::variable_reference>(*qualifier).name();
            auto found = analyze_relation_info_name(context_, *name, scope);
            if (!found) {
                return {}; // error already reported
            }
            // NOTE: must be before copying the columns, because nested asterisks may grow them exponentially.
            // This does not count the exact number of the columns to copy, but all columns in the relation:
            // an upper bound is enough to stop too large queries, and only a few columns are skipped below.
            if (!context_.acquire_columns(found->columns().size(), elem.region())) {
                return {};
            }
            for (auto&& column : found->columns()) {
                if (!column.accessible()) {
                    continue;
                }
                // NOTE: the columns are explicitly selected through the relation, so that they are exported
                // in the result even if they are not in the FROM clause (e.g. columns hidden by JOIN USING)
                auto copy = column;
                copy.exported() = true;
                info.add(std::move(copy));
            }
            return { true };
        }
        bool found = false;
        for (auto&& relation : scope.references()) {
            // NOTE: this is also an upper bound, including the columns which are not exported
            if (!context_.acquire_columns(relation.columns().size(), elem.region())) {
                return {};
            }
            for (auto&& column : relation.columns()) {
                if (!column.exported()) {
                    continue;
                }
                info.add(column);
                found = true;
            }
        }
        if (!found) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "cannot use '*' for empty relations",
                    elem.region());
            return {};
        }
        return { true };
    }

    // grouping_element

    [[nodiscard]] bool operator()(
            ast::query::grouping_element const& elem,
            set_function_processor&,
            name_scope const&) {
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported grouping element: "
                        << elem.node_kind()
                        << string_builder::to_string,
                elem.region());
        return false;
    }

    [[nodiscard]] bool operator()(
            ast::query::grouping_column const& elem,
            set_function_processor& processor,
            name_scope const& scope) {
        if (elem.collation()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "collation in GROUP BY is not yet supported",
                    elem.collation()->region());
            return {};
        }
        auto r = analyze_scalar_expression(context_, *elem.column(), scope);
        if (!r) {
            return {};
        }
        if (r.saw_aggregate()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "set functions are not allowed in GROUP BY clause",
                    elem.region());
            return false;
        }
        auto expr = r.release();

        // check a group key expression
        if (expr->kind() == tscalar::immediate::tag) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "immediate value is not allowed in GROUP BY clause",
                    elem.region());
            return false;
        }
        if (expr->kind() == tscalar::variable_reference::tag) {
            auto&& var_ref = unsafe_downcast<tscalar::variable_reference>(*expr);
            auto var_kind = ::yugawara::binding::kind_of(var_ref.variable());
            if (var_kind == ::yugawara::binding::variable_info_kind::external_variable) {
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        "placeholder is not allowed in GROUP BY clause",
                        elem.region());
                return false;
            }
        }
        processor.add_group_key(std::move(expr));
        return true;
    }

    // join specification

    [[nodiscard]] std::unique_ptr<tscalar::expression> process_join_condition(
            ast::table::join_condition const& elem,
            name_scope const& scope,
            std::vector<relation_info>& left_relations,
            std::vector<relation_info>& right_relations) {
        // NOTE: the join condition can only refer the columns of the join operands (and the outer queries)
        name_scope input { scope.query(), scope };
        for (auto&& relation : left_relations) {
            input.add_reference(relation);
        }
        for (auto&& relation : right_relations) {
            input.add_reference(relation);
        }
        auto r = analyze_scalar_expression(context_, *elem.expression(), input);
        if (!r) {
            return {};
        }
        if (r.saw_aggregate()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "aggregated function in JOIN ON clause is not yet supported",
                    elem.region());
            return {};
        }
        return r.release();
    }

    enum class find_column_status {
        found,
        not_found,
        ambiguous,
    };

    /**
     * @brief finds an exported column with the given name from the relation list.
     * @details this is the same rule as the unqualified column references.
     */
    [[nodiscard]] std::pair<find_column_status, column_info*> find_exported_column(
            std::vector<relation_info>& relations,
            std::string_view id) {
        column_info* found {};
        for (auto&& relation : relations) {
            auto column = relation.find(id, column_filter::exported);
            if (column.is_absent()) {
                continue;
            }
            if (column.is_ambiguous() || found) {
                return { find_column_status::ambiguous, nullptr };
            }
            found = std::addressof(column.value());
        }
        if (!found) {
            return { find_column_status::not_found, nullptr };
        }
        return { find_column_status::found, found };
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> process_join_columns( // NOLINT(*-function-cognitive-complexity)
            ast::table::join_columns const& elem,
            trelation::join_kind join_kind,
            bool transpose,
            std::vector<relation_info>& left_relations,
            std::vector<relation_info>& right_relations,
            relation_info& common_relation,
            std::vector<trelation::project::column>& computed_columns) {
        std::vector<std::unique_ptr<tscalar::expression>> terms {};
        terms.reserve(elem.columns().size());

        ::tsl::hopscotch_set<std::string> saw_column_names {};
        for (auto&& name : elem.columns()) {
            auto&& id = normalize_identifier(context_, *name, name_kind::variable);
            auto [iter, inserted] = saw_column_names.emplace(id);
            (void) iter;
            if (!inserted) {
                context_.report(
                        sql_analyzer_code::column_already_exists,
                        string_builder {}
                                << "duplicate column name in JOIN USING: "
                                << id
                                << string_builder::to_string,
                        name->region());
                return {};
            }
            auto [left_status, left] = find_exported_column(left_relations, id);
            if (left_status == find_column_status::ambiguous) {
                context_.report(
                        sql_analyzer_code::column_ambiguous,
                        string_builder {}
                                << "column '" << id << "' in join left hand side is ambiguous"
                                << string_builder::to_string,
                        name->region());
                return {};
            }
            if (left_status == find_column_status::not_found) {
                context_.report(
                        sql_analyzer_code::column_not_found,
                        string_builder {}
                                << "column '" << id << "' is not found in join left hand side"
                                << string_builder::to_string,
                        name->region());
                return {};
            }
            auto [right_status, right] = find_exported_column(right_relations, id);
            if (right_status == find_column_status::ambiguous) {
                context_.report(
                        sql_analyzer_code::column_ambiguous,
                        string_builder {}
                                << "column '" << id << "' in join right hand side is ambiguous"
                                << string_builder::to_string,
                        name->region());
                return {};
            }
            if (right_status == find_column_status::not_found) {
                context_.report(
                        sql_analyzer_code::column_not_found,
                        string_builder {}
                                << "column '" << id << "' is not found in join right hand side"
                                << string_builder::to_string,
                        name->region());
                return {};
            }

            auto left_variable = left->variable();
            auto right_variable = right->variable();

            terms.emplace_back(context_.create<tscalar::compare>(
                    name->region(),
                    tscalar::comparison_operator::equal,
                    context_.create<tscalar::variable_reference>(
                            name->region(),
                            left_variable),
                    context_.create<tscalar::variable_reference>(
                            name->region(),
                            right_variable)));

            // the common column: COALESCE(L.c, R.c), with the unified type of L.c and R.c
            auto left_type = context_.type_of(left_variable, name->region());
            auto right_type = context_.type_of(right_variable, name->region());
            if (!left_type || !right_type) {
                return {};
            }
            auto common_type = ::yugawara::type::unifying_conversion(*left_type, *right_type);
            if (!common_type
                    || ::yugawara::type::category_of(*common_type) == ::yugawara::type::category::unresolved) {
                context_.report(
                        sql_analyzer_code::inconsistent_type,
                        string_builder {}
                                << "column '" << id << "' in JOIN USING has inconsistent types: "
                                << *left_type << " and " << *right_type
                                << string_builder::to_string,
                        name->region());
                return {};
            }

            std::optional<tdescriptor::variable> common_variable {};
            if (join_kind == trelation::join_kind::full_outer) {
                ::takatori::util::reference_vector<tscalar::expression> alternatives {};
                alternatives.push_back(context_.create<tscalar::variable_reference>(name->region(), left_variable));
                alternatives.push_back(context_.create<tscalar::variable_reference>(name->region(), right_variable));
                auto variable = factory_.stream_variable(id);
                computed_columns.emplace_back(
                        variable,
                        context_.create<tscalar::coalesce>(name->region(), std::move(alternatives)));
                common_variable = std::move(variable);
            } else {
                // NOTE: COALESCE(L.c, R.c) is always L.c for INNER/LEFT, and R.c for RIGHT
                auto&& base_variable = transpose ? right_variable : left_variable;
                auto&& base_type = transpose ? right_type : left_type;
                if (*base_type == *common_type) {
                    common_variable = base_variable;
                } else {
                    auto variable = factory_.stream_variable(id);
                    computed_columns.emplace_back(
                            variable,
                            context_.create<tscalar::cast>(
                                    name->region(),
                                    common_type,
                                    tscalar::cast::loss_policy_type::ignore,
                                    context_.create<tscalar::variable_reference>(name->region(), base_variable)));
                    common_variable = std::move(variable);
                }
            }
            common_relation.add({
                    {},
                    std::move(*common_variable),
                    std::string { id },
            });

            // NOTE: the common column replaces the original columns for unqualified names,
            // so that the original columns are only available via qualified names
            left->exported() = false;
            right->exported() = false;
        }

        if (terms.empty()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "join columns must not be empty",
                    elem.region());
            return {};
        }
        auto result = ::yugawara::analyzer::make_balanced_binary(
                tscalar::binary_operator::conditional_and,
                std::move(terms),
                context_.convert(elem.region()));
        if (!context_.resolve(*result)) {
            return {};
        }
        return result;
    }

private:
    analyzer_context& context_;
    ::takatori::relation::graph_type& graph_;

    ::yugawara::binding::factory factory_ {};

    [[nodiscard]] result_type dispatch(
            ast::query::expression const& expr,
            name_scope const& parent,
            row_value_context const& val,
            enclosing_ordering const& enclosing = {}) {
        return ast::query::dispatch(*this, expr, parent, val, enclosing);
    }

    [[nodiscard]] table_result dispatch(
            ast::table::expression const& expr,
            name_scope const& scope) {
        return ast::table::dispatch(*this, expr, scope);
    }

    [[nodiscard]] select_element_result dispatch(
            ast::query::select_element const& elem,
            name_scope const& scope,
            trelation::project& project,
            relation_info& relation) {
        return ast::query::dispatch(*this, elem, scope, project, relation);
    }

    [[nodiscard]] bool dispatch(
            ast::query::grouping_element const& elem,
            set_function_processor& processor,
            name_scope const& scope) {
        return ast::query::dispatch(*this, elem, processor, scope);
    }

    template<class T>
    [[nodiscard]] std::vector<T> create_vector(std::size_t capacity = 0) {
        std::vector<T> result {};
        if (capacity > 0) {
            result.reserve(capacity);
        }
        return result;
    }

    template<class T>
    [[nodiscard]] reference_vector<T> create_ref_vector(std::size_t capacity = 0) {
        reference_vector<T> result {};
        if (capacity > 0) {
            result.reserve(capacity);
        }
        return result;
    }

    [[nodiscard]] bool rebuild_relation_info(relation_info& info, ast::table::correlation_clause const& correlation) {
        if (correlation.column_names().size() > info.columns().size()) {
            context_.report(
                    sql_analyzer_code::inconsistent_columns,
                    string_builder {}
                            << "too many correlation columns: " << correlation
                            << string_builder::to_string,
                    correlation.region());
            return {};
        }
        info.identifier() = normalize_identifier(context_, *correlation.correlation_name(), name_kind::relation);

        ::tsl::hopscotch_set<std::string> saw_column_names {};
        if (!correlation.column_names().empty()) {
            auto&& rel = info.columns();
            auto&& cor = correlation.column_names();
            saw_column_names.reserve(cor.size());
            for (std::size_t index = 0, n = cor.size(); index < n; ++index) {
                auto identifier = normalize_identifier(context_, *cor[index], name_kind::variable);
                auto [iter, inserted] = saw_column_names.emplace(identifier);
                (void) iter;
                if (!inserted) {
                    context_.report(
                            sql_analyzer_code::column_already_exists,
                            string_builder {}
                                    << "duplicate correlation column name: " << identifier
                                    << string_builder::to_string,
                            cor[index]->region());
                    return {};
                }
                rel[index].identifier() = std::move(identifier);
            }
            // project relation if correlation columns are reduced
            info.erase(cor.size(), rel.size());
            info.rebuild();
        }
        return true;
    }

    [[nodiscard]] std::optional<std::size_t> extract_size(std::unique_ptr<tscalar::expression> expr) {
        auto&& expr_ref = context_.clear_expression_resolution(std::move(expr));
        if (expr_ref.kind() == tscalar::immediate::tag) {
            auto&& immediate = unsafe_downcast<tscalar::immediate>(expr_ref);
            auto value = extract_int_value(immediate.value());
            if (!value || value < 0) {
                context_.report(
                        sql_analyzer_code::invalid_unsigned_integer,
                        string_builder {}
                                << "not a valid unsigned integer: " << immediate.value()
                                << string_builder::to_string,
                        expr_ref.region());
                return {};
            }
            return static_cast<std::size_t>(*value);
        }
        context_.report(
                sql_analyzer_code::invalid_unsigned_integer,
                string_builder {}
                        << "must be a unsigned integer: "
                        << expr_ref.kind()
                        << string_builder::to_string,
                expr_ref.region());
        return {};
    }

    [[nodiscard]] static std::optional<std::int64_t> extract_int_value(tvalue::data const& value) {
        switch (value.kind()) {
            case tvalue::int4::tag: return unsafe_downcast<tvalue::int4>(value).get();
            case tvalue::int8::tag: return unsafe_downcast<tvalue::int8>(value).get();
            default: return {};
        }
    }

    [[nodiscard]] table_result process_from_clause(
            node_vector<ast::table::expression> const& elements,
            name_scope const& scope) {
        if (elements.empty()) {
            // NOTE: postgres extension: w/o from clause
            // we'll treat it as VALUES()
            auto rows = create_vector<trelation::values::row>(1);
            rows.emplace_back(create_ref_vector<tscalar::expression>());
            auto&& op = graph_.emplace<trelation::values>(
                    create_vector<trelation::values::column>(),
                    std::move(rows));
            if (!context_.resolve(op)) {
                return {};
            }
            return { op.output(), relation_info {} };
        }

        optional_ptr<output_port> output {};
        std::vector<relation_info> relations {};
        for (auto&& elem : elements) {
            auto next = dispatch(*elem, scope);
            if (!next) {
                return {};
            }
            for (auto&& r : next.relations()) {
                relations.emplace_back(std::move(r));
            }
            if (!output) {
                output = next.output();
            } else {
                // cross join
                auto&& join = graph_.emplace<trelation::intermediate::join>(trelation::join_kind::inner);
                if (!context_.resolve(join)) {
                    return {};
                }
                join.left().connect_to(*output);
                join.right().connect_to(next.output());
                output = join.output();
            }
        }
        return { *output, std::move(relations) };
    }

    [[nodiscard]] static optional_ptr<ast::scalar::value_constructor const> as_row_value_constructor(
            ast::scalar::expression const& expr) {
        if (expr.node_kind() == ast::scalar::value_constructor::tag) {
            auto&& row = unsafe_downcast<ast::scalar::value_constructor>(expr);
            if (row.operator_kind() == ast::scalar::value_constructor_kind::row) {
                return row;
            }
        }
        return {};
    }

    [[nodiscard]] static scalar_value_context const& get_column_value(row_value_context const& row, std::size_t index) {
        if (row && index < row.elements().size()) {
            return row.elements()[index];
        }
        static scalar_value_context const empty {};
        return empty;
    }

    [[nodiscard]] table_result process_join( // NOLINT(*-function-cognitive-complexity)
            trelation::join_kind join_type,
            bool natural,
            ast::table::join const& expr,
            name_scope const& scope,
            bool transpose = false) {
        auto left = dispatch(*expr.left(), scope);
        if (!left) {
            return {};
        }
        auto right = dispatch(*expr.right(), scope);
        if (!right) {
            return {};
        }
        optional_ptr left_port { left.output() };
        optional_ptr right_port { right.output() };
        if (transpose) {
            std::swap(left_port, right_port);
        }

        relation_info common_relation {};
        std::vector<trelation::project::column> computed_columns {};
        std::unique_ptr<tscalar::expression> condition {};
        if (natural) {
            if (expr.specification()) {
                context_.report(
                        sql_analyzer_code::invalid_unsigned_integer,
                        "natural join must not have any more join specifications",
                        expr.specification()->region());
                return {};
            }
            condition = collect_natural_join_columns(expr);
            if (!condition) {
                return {};
            }
        } else if (auto&& spec = expr.specification()) {
            if (spec->node_kind() == ast::table::join_columns::tag) {
                condition = process_join_columns(
                        unsafe_downcast<ast::table::join_columns>(*spec),
                        join_type,
                        transpose,
                        left.relations(),
                        right.relations(),
                        common_relation,
                        computed_columns);
            } else if (spec->node_kind() == ast::table::join_condition::tag) {
                condition = process_join_condition(
                        unsafe_downcast<ast::table::join_condition>(*spec),
                        scope,
                        left.relations(),
                        right.relations());
            } else {
                ::takatori::util::fail();
            }
            if (!condition) {
                return {};
            }
        }

        auto&& op = graph_.emplace<trelation::intermediate::join>(
                join_type,
                std::move(condition));
        op.region() = context_.convert(expr.region());
        if (!context_.resolve(op)) {
            return {};
        }
        op.left().connect_to(*left_port);
        op.right().connect_to(*right_port);

        optional_ptr<output_port> output { op.output() };
        if (!computed_columns.empty()) {
            auto&& project = graph_.emplace<trelation::project>(std::move(computed_columns));
            project.region() = op.region();
            if (!context_.resolve(project)) {
                return {};
            }
            project.input().connect_to(op.output());
            output = project.output();
        }

        // the result relation: [common columns, left relations..., right relations...]
        std::vector<relation_info> relations {};
        relations.reserve(1 + left.relations().size() + right.relations().size());
        if (!common_relation.columns().empty()) {
            relations.emplace_back(std::move(common_relation));
        }
        for (auto&& r : left.relations()) {
            relations.emplace_back(std::move(r));
        }
        for (auto&& r : right.relations()) {
            relations.emplace_back(std::move(r));
        }
        return { *output, std::move(relations) };
    }

    [[nodiscard]] std::unique_ptr<tscalar::expression> collect_natural_join_columns(
            ast::table::join const& expr) {
        // FIXME: impl
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported natural join: " << expr
                        << string_builder::to_string,
                expr.region());
        return {};
    }
};

} // namespace

analyze_query_expression_result::analyze_query_expression_result(
        output_port& output,
        relation_info relation,
        bool explicitly_ordered) noexcept :
    output_ { output },
    relation_ { std::move(relation) },
    explicitly_ordered_ { explicitly_ordered }
{}

bool analyze_query_expression_result::has_value() const noexcept {
    return output_.has_value();
}

analyze_query_expression_result::operator bool() const noexcept {
    return has_value();
}

output_port& analyze_query_expression_result::output() {
    return *output_;
}

relation_info& analyze_query_expression_result::relation() noexcept {
    return relation_;
}

bool analyze_query_expression_result::explicitly_ordered() const noexcept {
    return explicitly_ordered_;
}

bool& analyze_query_expression_result::ordering_processed() noexcept {
    return ordering_processed_;
}

analyze_query_expression_result analyze_query_expression(
        analyzer_context& context,
        trelation::graph_type& graph,
        ast::query::expression const& expression,
        name_scope const& parent,
        row_value_context const& value_context) {
    engine e { context, graph };
    return e.process(expression, parent, value_context);
}

[[nodiscard]] relation_info build_relation_info(
        analyzer_context& context,
        ::yugawara::storage::table const& table,
        bool escape_columns,
        bool include_hidden_columns) {
    relation_info result { table, "" };
    result.reserve(table.columns().size(), true);
    ::yugawara::binding::factory f;
    for (auto&& column : table.columns()) {
        // NOTE: only hidden columns are not accessible by users, regardless of whether they are synthesized or not
        bool hidden = column.features().contains(::yugawara::storage::column_feature::hidden);
        if (hidden && !include_hidden_columns) {
            continue;
        }
        auto variable = escape_columns ?
                f.stream_variable(
                        debug_string_builder {} << column.simple_name() << debug_string_builder::to_string
                ) :
                f.table_column(column);
        context.resolve_as(variable, column);
        result.add(column_info {
                column,
                std::move(variable),
                column_info::name_type { column.simple_name() },
                !hidden,
                !hidden,
        });
    }
    return result;
}

} // namespace mizugaki::analyzer::details
