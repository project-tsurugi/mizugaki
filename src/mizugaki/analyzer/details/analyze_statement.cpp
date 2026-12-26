#include <mizugaki/analyzer/details/analyze_statement.h>

#include <algorithm>
#include <functional>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include <cstdint>

#include <tsl/hopscotch_set.h>

#include <takatori/value/int.h>
#include <takatori/value/decimal.h>

#include <takatori/type/int.h>

#include <takatori/scalar/immediate.h>
#include <takatori/scalar/variable_reference.h>
#include <takatori/scalar/cast.h>
#include <takatori/scalar/function_call.h>
#include <takatori/scalar/extension.h>
#include <takatori/scalar/walk.h>
#include <takatori/scalar/comparison_operator.h>

#include <takatori/relation/emit.h>
#include <takatori/relation/filter.h>
#include <takatori/relation/project.h>
#include <takatori/relation/scan.h>
#include <takatori/relation/values.h>
#include <takatori/relation/write.h>

#include <takatori/statement/empty.h>
#include <takatori/statement/create_table.h>
#include <takatori/statement/create_index.h>
#include <takatori/statement/rename_table.h>
#include <takatori/statement/rename_index.h>
#include <takatori/statement/rename_column.h>
#include <takatori/statement/drop_table.h>
#include <takatori/statement/drop_index.h>
#include <takatori/statement/drop_partition.h>
#include <takatori/statement/truncate_table.h>
#include <takatori/statement/grant_table.h>
#include <takatori/statement/revoke_table.h>
#include <takatori/statement/create_foreign_catalog.h>
#include <takatori/statement/drop_foreign_catalog.h>
#include <takatori/statement/write.h>

#include <takatori/util/string_builder.h>

#include <yugawara/binding/extract.h>
#include <yugawara/binding/factory.h>

#include <yugawara/extension/scalar/subquery.h>
#include <yugawara/extension/scalar/exists.h>
#include <yugawara/extension/scalar/quantified_compare.h>

#include <yugawara/function/declaration.h>

#include <yugawara/storage/sequence.h>
#include <yugawara/storage/partition/prefix_extractor.h>

#include <mizugaki/ast/statement/dispatch.h>
#include <mizugaki/ast/scalar/variable_reference.h>
#include <mizugaki/ast/scalar/extract_expression.h>
#include <mizugaki/ast/scalar/builtin_function_invocation.h>
#include <mizugaki/ast/scalar/function_invocation.h>

#include <mizugaki/analyzer/details/analyze_description.h>
#include <mizugaki/analyzer/details/analyze_name.h>
#include <mizugaki/analyzer/details/analyze_query_expression.h>
#include <mizugaki/analyzer/details/analyze_scalar_expression.h>
#include <mizugaki/analyzer/details/analyze_type.h>

#include "extract_function_constants.h"
#include "name_print_support.h"

namespace mizugaki::analyzer::details {

namespace tvalue = ::takatori::value;
namespace tstatement = ::takatori::statement;
namespace trelation = ::takatori::relation;
namespace tscalar = ::takatori::scalar;

using ::takatori::util::optional_ptr;
using ::takatori::util::string_builder;
using ::takatori::util::unsafe_downcast;

using diagnostic_type = analyzer_context::diagnostic_type;
using diagnostic_code = diagnostic_type::code_type;

using result_type = analyze_statement_result_type;

namespace {

class subquery_detector {
public:
    [[nodiscard]] bool find(tscalar::expression const& expr) {
        found_ = false;
        tscalar::walk(*this, expr);
        return found_;
    }

    [[nodiscard]] bool operator()(tscalar::expression const& expr) const noexcept {
        (void) expr;
        // NOTE: dig only if subqueries not found yet
        return !found_;
    }

    void operator()(tscalar::extension const& expr) noexcept {
        switch (expr.extension_id()) {
            case ::yugawara::extension::scalar::subquery::extension_tag:
            case ::yugawara::extension::scalar::exists::extension_tag:
            case ::yugawara::extension::scalar::quantified_compare::extension_tag:
                found_ = true;
                break;
            default:
                break;
        }
    }

private:
    bool found_ {};
};

class engine {
public:
    explicit engine(analyzer_context& context) noexcept :
            context_ { context }
    {}

    [[nodiscard]] result_type process(ast::statement::statement const& statement) {
        auto r = dispatch(statement);
        return r;
    }

    [[nodiscard]] result_type operator()(ast::statement::statement const& stmt) {
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported statement: "
                        << stmt.node_kind()
                        << string_builder::to_string,
                stmt.region());
        return {};
    }

    [[nodiscard]] result_type operator()(ast::statement::select_statement const& stmt) {
        if (!stmt.targets().empty()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "target statement is not supported yet",
                    stmt.targets().at(0).region());
            return {};
        }
        auto graph = std::make_unique<::takatori::relation::graph_type>();
        if (!stmt.expression()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "SELECT statement must have a query expression",
                    stmt.targets().at(0).region());
            return {};
        }

        query_scope query {};
        name_scope scope { query };
        auto result = analyze_query_expression(
                context_,
                *graph,
                *stmt.expression(),
                scope,
                {});

        if (!result) {
            return {}; // erroneous
        }

        auto&& relation = result.relation();
        auto columns = create_vector<trelation::emit::column>(relation.columns().size());
        for (auto&& rc : relation.columns()) {
            if (rc.exported()) {
                if (auto& id = rc.identifier()) {
                    columns.emplace_back(rc.variable(), *id);
                } else {
                    columns.emplace_back(rc.variable());
                }
            }
        }
        trelation::emit::ordering_type ordering {};
        if (result.explicitly_ordered()) {
            ordering.insert(trelation::emit_ordering::preserve_output);
        }
        auto&& op = graph->insert(context_.create<trelation::emit>(
                stmt.expression()->region(),
                std::move(columns),
                ordering));
        op.input().connect_to(result.output());

        return graph;
    }

    [[nodiscard]] result_type operator()(ast::statement::insert_statement const& stmt) { // NOLINT(*-function-cognitive-complexity)
        // <table-expression> -> write[insert]

        auto info_opt = extract_table(*stmt.table_name());
        if (!info_opt) {
            return {}; // error
        }
        auto info = std::move(*info_opt);
        auto index = info.primary_index();

        auto destination_columns = create_vector<::yugawara::storage::column const*>();
        auto columns_context = create_vector<scalar_value_context>();

        // FIXME: treat default values
        if (stmt.columns().empty()) {
            destination_columns.reserve(info.columns().size());
            columns_context.reserve(info.columns().size());
            for (auto&& column : info.columns()) {
                if (column.accessible()) {
                    destination_columns.push_back(column.declaration().get());
                    columns_context.emplace_back(column.declaration()->shared_type());
                }
            }
        } else {
            ::tsl::hopscotch_set<::yugawara::storage::column const*> saw_columns { stmt.columns().size() };
            destination_columns.reserve(stmt.columns().size());
            columns_context.reserve(stmt.columns().size());
            for (auto&& column_name : stmt.columns()) {
                auto identifier = normalize_identifier(context_, *column_name, name_kind::variable);
                auto column = info.find(identifier, column_filter::accessible);
                if (!column || !column->declaration()) {
                    // may not ambiguous
                    context_.report(
                            sql_analyzer_code::column_not_found,
                            string_builder {}
                                    << "column is not found: "
                                    << info.primary_index()->table().simple_name()
                                    << "."
                                    << print_support { *column_name }
                                    << string_builder::to_string,
                            column_name->region());
                    return {};
                }
                auto column_ptr = column->declaration().get();
                if (std::find(
                        saw_columns.begin(), saw_columns.end(),
                        column_ptr) != saw_columns.end()) {
                    context_.report(
                            sql_analyzer_code::column_already_exists,
                            string_builder {}
                                    << "duplicate column in insert statement: "
                                    << info.primary_index()->table().simple_name()
                                    << "."
                                    << print_support { *column_name }
                                    << string_builder::to_string,
                            column_name->region());
                    return {};
                }
                saw_columns.insert(column_ptr);
                destination_columns.push_back(column_ptr);
                columns_context.emplace_back(column->declaration()->shared_type());
            }
        }

        // empty source means "INSERT INTO ~ DEFAULT VALUES"
        if (!stmt.expression()) {
            return process_insert_default_values(stmt, info);
        }

        auto graph = std::make_unique<::takatori::relation::graph_type>();
        query_scope query {};
        name_scope scope { query };
        auto source = analyze_query_expression(
                context_,
                *graph,
                *stmt.expression(),
                scope,
                row_value_context { std::move(columns_context) });
        if (!source) {
            return {}; // error
        }

        auto&& source_columns = source.relation().columns();
        if (source_columns.size() != destination_columns.size()) {
            context_.report(
                    sql_analyzer_code::inconsistent_columns,
                    string_builder {}
                            << "column count mismatch in insert statement: "
                            << "source-columns="
                            << source_columns.size()
                            << ", "
                            << "destination-columns="
                            << destination_columns.size()
                            << string_builder::to_string,
                    stmt.expression()->region());
            return {};
        }

        auto write_operator = compute_write_type(stmt);
        if (!write_operator) {
            return {};
        }

        if (context_.options()->prefer_write_statement() && check_simple_values(source.output().owner())) {
            // prefer write statement instead of execute statement with values - write flow.
            auto write_columns = create_vector<tstatement::write::column>(destination_columns.size());
            for (auto column : destination_columns) {
                write_columns.emplace_back(factory_(*column));
            }

            auto&& values = unsafe_downcast<trelation::values>(source.output().owner());
            auto write_tuples = create_vector<tstatement::write::tuple>(values.rows().size());
            for (auto&& row : values.rows()) {
                write_tuples.emplace_back(row.elements().release_elements());
            }
            return context_.create<tstatement::write>(
                    stmt.region(),
                    *write_operator,
                    factory_(index),
                    std::move(write_columns),
                    std::move(write_tuples));
        }

        auto write_tuples = create_vector<trelation::write::column>(destination_columns.size());
        for (std::size_t idx = 0, size = destination_columns.size(); idx < size; ++idx) {
            auto dest = destination_columns[idx];
            auto& src = source_columns[idx];
            write_tuples.emplace_back(src.variable(), factory_(*dest));
        }

        auto key_positions = create_vector<std::size_t>(index->keys().size());
        for (auto&& key : index->keys()) {
            auto iter = std::find(
                    destination_columns.begin(), destination_columns.end(),
                    std::addressof(key.column()));
            if (iter == destination_columns.end()) {
                // NOTE: key columns may not present in insertion columns for default values or implicit columns
                continue;
            }
            auto position = static_cast<std::size_t>(std::distance(destination_columns.begin(), iter));
            key_positions.push_back(position);
        }

        auto write_keys = create_vector<trelation::write::key>(key_positions.size());
        auto write_values = create_vector<trelation::write::key>(destination_columns.size() - key_positions.size());
        for (std::size_t idx = 0, size = destination_columns.size(); idx < size; ++idx) {
            // NOTE: use linear search to keep key ordering
            auto is_key = std::find(key_positions.begin(), key_positions.end(), idx) != key_positions.end();
            if (is_key) {
                write_keys.emplace_back(std::move(write_tuples[idx]));
            } else {
                write_values.emplace_back(std::move(write_tuples[idx]));
            }
        }

        auto&& op_write = graph->insert(context_.create<trelation::write>(
                stmt.table_name()->region(),
                *write_operator,
                factory_(index),
                std::move(write_keys),
                std::move(write_values)));
        op_write.input().connect_to(source.output());

        return graph;
    }

    [[nodiscard]] bool check_simple_values(trelation::expression const& expr) const {
        if (expr.kind() != trelation::expression_kind::values) {
            return false;
        }
        auto&& values = unsafe_downcast<trelation::values>(expr);
        subquery_detector detector {};
        for (auto&& row : values.rows()) {
            for (auto&& element : row.elements()) {
                if (detector.find(element)) {
                    // if values contains subquery, we cannot convert INSERT statement into a simple write_statement...
                    return false;
                }
            }
        }
        return true;
    }

    [[nodiscard]] result_type process_insert_default_values(
            ast::statement::insert_statement const& stmt,
            relation_info const& relation) {
        auto index = relation.primary_index();
        auto write_operator = compute_write_type(stmt);
        if (!write_operator) {
            return {};
        }

        if (context_.options()->prefer_write_statement()) {
            auto write_tuples = create_vector<tstatement::write::tuple>(1);
            write_tuples.emplace_back(::takatori::util::reference_vector<tscalar::expression> {});
            return context_.create<tstatement::write>(
                    stmt.region(),
                    *write_operator,
                    factory_(index),
                    std::vector<tstatement::write::column> {},
                    std::move(write_tuples));
        }

        auto graph = std::make_unique<::takatori::relation::graph_type>();
        auto rows = create_vector<trelation::values::row>(1);
        rows.emplace_back(::takatori::util::reference_vector<tscalar::expression> {});
        auto&& op_values = graph->insert(context_.create<trelation::values>(
                stmt.table_name()->region(),
                std::vector<trelation::values::column> {},
                std::move(rows)));
        auto&& op_write = graph->insert(context_.create<trelation::write>(
                stmt.table_name()->region(),
                *write_operator,
                factory_(index),
                std::vector<trelation::write::key> {},
                std::vector<trelation::write::column> {}));
        op_write.input().connect_to(op_values.output());
        return graph;
    }

    [[nodiscard]] std::optional<trelation::write_kind> compute_write_type(
            ast::statement::insert_statement const& stmt) {
        using from = ast::statement::insert_statement_option;
        using to = trelation::write_kind;
        auto result = to::insert;
        bool saw = false;
        for (auto&& option : stmt.options()) {
            switch (*option) {
                case from::or_ignore:
                    if (saw) {
                        context_.report(
                                sql_analyzer_code::malformed_syntax,
                                "multiple insert options are not supported",
                                option.region());
                    }
                    saw = true;
                    result = to::insert_skip;
                    break;
                case from::or_replace:
                    if (saw) {
                        context_.report(
                                sql_analyzer_code::malformed_syntax,
                                "multiple insert options are not supported",
                                option.region());
                    }
                    saw = true;
                    result = to::insert_overwrite;
                    break;
                default:
                    context_.report(
                            sql_analyzer_code::unsupported_feature,
                            string_builder {}
                                    << "unsupported insert option: "
                                    << *option
                                    << string_builder::to_string,
                            option.region());
                    return {};
            }
        }

        return result;
    }

    [[nodiscard]] result_type operator()(ast::statement::update_statement const& stmt) {
        // scan (-> filter) -> project -> write[update]
        if (stmt.elements().empty()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "empty UPDATE SET is not supported",
                    stmt.region());
            return {};
        }

        auto info_opt = extract_table(*stmt.table_name(), stmt.alias_name());
        if (!info_opt) {
            return {}; // error
        }
        query_scope query {};
        name_scope scope { query };
        auto&& info = scope.add(std::move(*info_opt));
        auto index = info.primary_index();

        auto graph = std::make_unique<::takatori::relation::graph_type>();
        auto&& op_scan = graph->insert(build_table_scan(info, stmt.table_name()->region()));

        auto* upstream = std::addressof(op_scan.output());

        if (stmt.where()) {
            auto predicate = build_filter(*stmt.where(), scope);
            if (!predicate) {
                return {}; // error
            }
            auto&& op_filter = graph->insert(std::move(predicate));
            op_filter.input().connect_to(*upstream);
            upstream = std::addressof(op_filter.output());
        }

        auto write_keys = build_write_keys(info, stmt.table_name()->region());

        ::tsl::hopscotch_set<::yugawara::storage::column const*> saw_columns { stmt.elements().size() };
        auto projections = create_vector<trelation::project::column>(stmt.elements().size());
        auto write_columns = create_vector<trelation::write::column>(stmt.elements().size());
        for (auto&& element : stmt.elements()) {
            if (element.target()->node_kind() != ast::name::kind::simple) {
                // may not ambiguous
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        "qualified UPDATE SET target is not supported",
                        element.target()->region());
                return {};
            }

            auto identifier = normalize_identifier(context_, element.target()->last_name(), name_kind::variable);
            auto column = info.find(identifier, column_filter::all);
            if (!column || !column->declaration()) {
                context_.report(
                        sql_analyzer_code::column_not_found,
                        string_builder {}
                                << "UPDATE SET target column is not found: "
                                << info.primary_index()->table().simple_name()
                                << "."
                                << print_support { *element.target() }
                                << string_builder::to_string,
                        element.target()->region());
                return {};
            }
            auto column_ptr = column->declaration().get();
            if (std::find(
                    saw_columns.begin(), saw_columns.end(),
                    column_ptr) != saw_columns.end()) {
                context_.report(
                        sql_analyzer_code::column_already_exists,
                        string_builder {}
                                << "duplicate column in update statement: "
                                << info.primary_index()->table().simple_name()
                                << "."
                                << print_support { *element.target() }
                                << string_builder::to_string,
                        element.target()->region());
                return {};
            }
            saw_columns.insert(column_ptr);
            auto variable = factory_.stream_variable(identifier);
            auto value = analyze_scalar_expression(
                    context_,
                    *element.value(),
                    scope,
                    scalar_value_context { column->declaration()->shared_type() });
            if (!value) {
                return {};
            }

            projections.emplace_back(variable, value.release());

            write_columns.emplace_back(std::move(variable), factory_(*column->declaration()));
        }

        auto&& op_project = graph->insert(context_.create<trelation::project>(
                stmt.table_name()->region(),
                std::move(projections)));
        op_project.input().connect_to(*upstream);
        upstream = std::addressof(op_project.output());

        auto&& op_write = graph->insert(context_.create<trelation::write>(
                stmt.table_name()->region(),
                trelation::write_kind::update,
                factory_(index),
                std::move(write_keys),
                std::move(write_columns)));
        op_write.input().connect_to(*upstream);

        return graph;
    }

    [[nodiscard]] result_type operator()(ast::statement::delete_statement const& stmt) {
        // scan (-> filter) -> write[delete]

        auto info_opt = extract_table(*stmt.table_name(), stmt.alias_name());
        if (!info_opt) {
            return {}; // error
        }
        query_scope query {};
        name_scope scope { query };
        auto&& info = scope.add(std::move(*info_opt));
        auto index = info.primary_index();

        auto graph = std::make_unique<::takatori::relation::graph_type>();
        auto&& op_scan = graph->insert(build_table_scan(info, stmt.table_name()->region()));

        auto* upstream = std::addressof(op_scan.output());

        if (stmt.where()) {
            auto predicate = build_filter(*stmt.where(), scope);
            if (!predicate) {
                return {}; // error
            }
            auto&& op_filter = graph->insert(std::move(predicate));
            op_filter.input().connect_to(*upstream);
            upstream = std::addressof(op_filter.output());
        }

        auto write_keys = build_write_keys(info, stmt.table_name()->region());

        auto&& op_write = graph->insert(context_.create<trelation::write>(
                stmt.table_name()->region(),
                trelation::write_kind::delete_,
                factory_(index),
                std::move(write_keys),
                create_vector<trelation::write::key>()));
        op_write.input().connect_to(*upstream);

        return graph;
    }

    [[nodiscard]] std::optional<relation_info> extract_table(
            ast::name::name const& table_name,
            std::unique_ptr<ast::name::simple> const& alias_name_opt = {}) {
        auto result = analyze_table_name(context_, table_name, true);
        if (!result) {
            return {}; // relation not found
        }
        auto&& table = *result->second;
        auto info = build_relation_info(context_, table, true, true);
        if (!info.primary_index()) {
            context_.report(
                    sql_analyzer_code::primary_index_not_found,
                    string_builder {}
                            << "missing primary index for table: " << table.simple_name()
                            << string_builder::to_string,
                    table_name.region());
            return {};
        }
        if (alias_name_opt) {
            auto alias_name = normalize_identifier(context_, *alias_name_opt, name_kind::relation);
            info.identifier() = alias_name;
        }
        return info;
    }

    [[nodiscard]] std::unique_ptr<trelation::scan> build_table_scan(
            relation_info const& info,
            ast::node_region region) {
        std::vector<trelation::scan::column> scan_columns {};
        if (!info.columns().empty()) {
            scan_columns.reserve(info.columns().size());
        }
        for (auto&& column : info.columns()) {
            scan_columns.emplace_back(factory_(*column.declaration()), column.variable());
        }
        auto result = context_.create<trelation::scan>(
                region,
                factory_(*info.primary_index()),
                std::move(scan_columns),
                trelation::scan::endpoint {},
                trelation::scan::endpoint {});
        return result;
    }

    [[nodiscard]] std::unique_ptr<trelation::filter> build_filter(
            ast::scalar::expression const& expr,
            name_scope const& scope) {
        auto predicate = analyze_scalar_expression(
                context_,
                expr,
                scope,
                {});
        if (!predicate) {
            return {}; // error
        }
        if (predicate.saw_aggregate()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "aggregated function in WHERE clause is not yet supported",
                    expr.region());
            return {};
        }
        auto result = context_.create<trelation::filter>(
                expr.region(),
                predicate.release());
        return result;
    }

    [[nodiscard]] std::vector<trelation::write::column> build_write_keys(
            relation_info const& info,
            ast::node_region region) {
        auto&& index = info.primary_index();
        auto write_keys = create_vector<trelation::write::key>(index->keys().size());
        for (auto&& k : index->keys()) {
            auto column = info.find(k.column());
            if (!column) { // may not occur
                context_.report(
                        sql_analyzer_code::column_not_found,
                        string_builder {}
                                << "missing column for primary key: " << k.column().simple_name()
                                << string_builder::to_string,
                        region);
                return {};
            }
            write_keys.emplace_back(column->variable(), factory_(k.column()));
        }
        if (write_keys.empty()) {
            context_.report(
                    sql_analyzer_code::unknown,
                    string_builder {}
                            << "primary index has no keys: " << index->table().simple_name()
                            << string_builder::to_string,
                    region);
            return {};
        }
        return write_keys;
    }

    template<class TName>
    [[nodiscard]] bool check_constraint_name(::tsl::hopscotch_set<std::string>& saw, TName const& name) {
        if (!name) {
            return true;
        }
        auto normalized = normalize_identifier(context_, name->last_name(), name_kind::relation);
        auto [iter, success] = saw.insert(normalized);
        (void) iter;
        if (!success) {
            context_.report(
                    sql_analyzer_code::constraint_already_exists,
                    string_builder {}
                            << "constraint is already defined: "
                            << normalized
                            << string_builder::to_string,
                    name->region());
            return false;
        }
        return true;
    }

    [[nodiscard]] result_type operator()(ast::statement::table_definition const& stmt) { // NOLINT(*-function-cognitive-complexity)
        // NOTE: TEMPORARY is ignored for now, and this creates a regular table.
        // We do not reject it, because users may write it in advance to work well when temporary tables become available.

        // check features
        if (!stmt.parameters().empty()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "table parameters are not supported yet",
                    stmt.parameters().at(0).name()->region());
            return {};
        }

        // check existing table
        if (auto existing = analyze_table_name(context_, *stmt.name(), false)) {
            if (find(stmt.options(), ast::statement::table_definition_option::if_not_exists)) {
                return context_.create<tstatement::empty>(stmt.region());
            }
            context_.report(
                    sql_analyzer_code::table_already_exists,
                    string_builder {}
                            << "table is already defined: "
                            << print_support { *stmt.name() }
                            << string_builder::to_string,
                    stmt.name()->region());
            return {};
        }

        if (stmt.name()->node_kind() != ast::name::kind::simple) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "qualified table table_name is not supported",
                    stmt.name()->region());
            return {};
        }

        auto table_name = normalize_identifier(context_, stmt.name()->last_name(), name_kind::relation);

        // extract columns
        ::takatori::util::reference_vector<::yugawara::storage::column> table_columns {};
        ::tsl::hopscotch_set<std::string_view> saw_columns {};
        table_columns.reserve(stmt.elements().size());
        saw_columns.reserve(stmt.elements().size());
        optional_ptr<::yugawara::storage::column const> primary_key_column {};
        ::tsl::hopscotch_set<std::string> saw_constraints {};
        for (auto&& element : stmt.elements()) {
            if (element->node_kind() != ast::statement::table_element_kind::column_definition) {
                continue;
            }
            auto&& column = unsafe_downcast<ast::statement::column_definition>(*element);
            auto column_name = normalize_identifier(context_, *column.name(), name_kind::variable);
            auto column_type = analyze_type(context_, *column.type());
            if (!column_type) {
                return {}; // error
            }
            if (std::find(
                    saw_columns.begin(), saw_columns.end(),
                    column_name) != saw_columns.end()) {
                context_.report(
                        sql_analyzer_code::column_already_exists,
                        string_builder {}
                                << "duplicate column in table definition: "
                                << table_name
                                << "."
                                << column_name
                                << string_builder::to_string,
                        column.name()->region());
                return {};
            }
            auto description = extract_description(column.description());
            auto prototype = std::make_unique<::yugawara::storage::column>(
                    std::move(column_name),
                    std::move(column_type),
                    ::yugawara::variable::criteria {},
                    ::yugawara::storage::column_value {},
                    ::yugawara::storage::column_feature_set {},
                    std::move(description));
            saw_columns.insert(prototype->simple_name());
            bool saw_nullity = false;
            for (auto&& constraint_def : column.constraints()) {
                if (!check_constraint_name(saw_constraints, constraint_def.name())) {
                    return {};
                }
                // NOTE: restricted combinations of column constraints
                // - PRIMARY KEY + PRIMARY KEY
                // - PRIMARY KEY + NULL
                // - NULL + NULL
                // - NULL + NOT NULL
                // - NOT NULL + NOT NULL
                // - DEFAULT + DEFAULT
                auto&& constraint = *constraint_def.body();
                using kind = ast::statement::constraint_kind;
                switch (constraint.node_kind()) {
                    case kind::primary_key:
                        if (auto&& values = unsafe_downcast<ast::statement::key_constraint>(constraint).values();
                                !values.empty()) {
                            context_.report(
                                    sql_analyzer_code::unsupported_feature,
                                    "index values are not supported yet",
                                    values.at(0)->region());
                            return {};
                        }
                        if (auto&& parameters = unsafe_downcast<ast::statement::key_constraint>(constraint).parameters();
                                !parameters.empty()) {
                            context_.report(
                                    sql_analyzer_code::unsupported_feature,
                                    "index parameters are not supported yet",
                                    parameters.at(0).name()->region());
                            return {};
                        }
                        // capture primary indices
                        if (primary_key_column) {
                            context_.report(
                                    sql_analyzer_code::primary_index_already_exists,
                                    "multiple primary keys are not supported",
                                    constraint.region());
                            return {};
                        }
                        if (saw_nullity && prototype->criteria().nullity() == ::yugawara::variable::nullable) {
                            context_.report(
                                    sql_analyzer_code::invalid_constraint,
                                    "primary key must not be NULL-able",
                                    constraint.region());
                            return {};
                        }
                        prototype->criteria().nullity(~::yugawara::variable::nullable);
                        primary_key_column.reset(prototype.get());
                        break;
                    case kind::null:
                        if (saw_nullity) {
                            context_.report(
                                    sql_analyzer_code::invalid_constraint,
                                    "multiple NULL-ity constraints are not supported",
                                    constraint.region());
                            return {};
                        }
                        if (prototype->criteria().nullity() == ~::yugawara::variable::nullable) {
                            context_.report(
                                    sql_analyzer_code::invalid_constraint,
                                    "primary key must not be NULL-able",
                                    constraint.region());
                            return {};
                        }
                        saw_nullity = true;
                        prototype->criteria().nullity(::yugawara::variable::nullable);
                        break;
                    case kind::not_null:
                        if (saw_nullity) {
                            context_.report(
                                    sql_analyzer_code::invalid_constraint,
                                    "multiple NULL-ity constraints are not supported",
                                    constraint.region());
                            return {};
                        }
                        saw_nullity = true;
                        prototype->criteria().nullity(~::yugawara::variable::nullable);
                        break;
                    case kind::default_clause:
                        if (prototype->default_value()) {
                            context_.report(
                                    sql_analyzer_code::invalid_constraint,
                                    "multiple default values are not supported",
                                    constraint.region());
                            return {};
                        }
                        {
                            auto result = process_column_value(
                                    unsafe_downcast<ast::statement::expression_constraint>(constraint),
                                    *prototype);
                            if (!result) {
                                return {};
                            }
                            prototype->default_value() = std::move(result.value());
                        }
                        break;
                    case kind::identity_column:
                        if (prototype->default_value()) {
                            context_.report(
                                    sql_analyzer_code::invalid_constraint,
                                    "multiple default values are not supported",
                                    constraint.region());
                            return {};
                        }
                        {
                            auto result = process_column_value(
                                    unsafe_downcast<ast::statement::identity_constraint>(constraint),
                                    *prototype);
                            if (!result) {
                                return {};
                            }
                            prototype->default_value() = std::move(result.value());
                        }
                        break;


                    default:
                        // FIXME: impl more column constraints
                        context_.report(
                                sql_analyzer_code::unsupported_feature,
                                string_builder {}
                                        << "unsupported column constraint_def: "
                                        << constraint.node_kind()
                                        << string_builder::to_string,
                                constraint.region());
                        return {};
                }
            }
            table_columns.push_back(std::move(prototype));
        }
        if (table_columns.empty()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "table definition must have at least one column",
                    stmt.region());
            return {};
        }
        saw_columns.clear();

        auto description = extract_description(stmt.description());

        auto declaration = std::make_shared<::yugawara::storage::table>(
                std::nullopt,
                std::move(table_name),
                std::move(table_columns),
                std::move(description));

        std::shared_ptr<::yugawara::storage::index> primary_index {};
        if (primary_key_column) {
            auto index_keys = create_vector<::yugawara::storage::index::key>(1);
            index_keys.emplace_back(*primary_key_column);
            primary_index = std::make_shared<::yugawara::storage::index>(
                    std::nullopt,
                    declaration,
                    std::string {}, // empty name for primary indices
                    std::move(index_keys),
                    std::vector<::yugawara::storage::index::column_ref>(),
                    ::yugawara::storage::index_feature_set {
                            ::yugawara::storage::index_feature::primary,
                    });
        }

        for (auto&& element : stmt.elements()) {
            if (element->node_kind() != ast::statement::table_element_kind::constraint_definition) {
                continue;
            }
            auto&& constraint_def = unsafe_downcast<ast::statement::table_constraint_definition>(*element);
            if (!check_constraint_name(saw_constraints, constraint_def.name())) {
                return {};
            }
            auto&& constraint = *constraint_def.body();
            using kind = ast::statement::constraint_kind;
            switch (constraint.node_kind()) {
                case kind::primary_key:
                    if (primary_index) {
                        context_.report(
                                sql_analyzer_code::primary_index_already_exists,
                                "multiple primary keys are not supported",
                                constraint.region());
                        return {};
                    }
                    {
                        auto result = process_primary_key(
                                unsafe_downcast<ast::statement::key_constraint>(constraint),
                                declaration);
                        if (!result) {
                            return {};
                        }
                        primary_index = std::move(result);
                        primary_index->features().insert(::yugawara::storage::index_feature::primary);

                        // primary key columns are implicitly not nullable
                        for (auto&& key : primary_index->keys()) {
                            if (key.column().criteria().nullity() == ::yugawara::variable::nullable) {
                                auto&& columns = declaration->columns();
                                // FIXME: warn if not found
                                if (auto iter = std::find(columns.begin(), columns.end(), key.column()); iter != columns.end()) {
                                    iter->criteria().nullity(~::yugawara::variable::nullable);
                                }
                            }
                        }
                    }
                    break;

                default:
                    // FIXME: impl more column constraints
                    context_.report(
                            sql_analyzer_code::unsupported_feature,
                            string_builder {}
                                    << "unsupported column constraint_def: "
                                    << constraint.node_kind()
                                    << string_builder::to_string,
                            constraint.region());
                    return {};
            }
        }
        if (!primary_index) {
            primary_index = std::make_shared<::yugawara::storage::index>(
                    std::nullopt,
                    declaration,
                    std::string {}, // empty name for primary indices
                    std::vector<::yugawara::storage::index::key>(),
                    std::vector<::yugawara::storage::index::column_ref>(),
                    ::yugawara::storage::index_feature_set {
                            ::yugawara::storage::index_feature::primary,
                    });
        }
        if (auto&& partition = stmt.partition()) {
            if (!process_partition(*partition, *primary_index, *declaration)) {
                return {};
            }
        }
        // fill implicit column default values
        for (auto&& column : declaration->columns()) {
            if (column.criteria().nullity() == ::yugawara::variable::nullable && !column.default_value()) {
                column.default_value() = { context_.values().get(tvalue::unknown {}) };
            }
        }

        auto result = context_.create<tstatement::create_table>(
                stmt.region(),
                factory_(context_.options()->default_schema_shared()),
                factory_(std::move(declaration)),
                factory_(std::move(primary_index)));

        return result;
    }

    [[nodiscard]] std::optional<::yugawara::storage::column_value> process_column_value(
            ast::statement::expression_constraint const& constraint,
            ::yugawara::storage::column const& prototype) {
        query_scope query {};
        name_scope scope { query };
        auto result = analyze_scalar_expression(
                context_,
                *constraint.expression(),
                scope,
                { prototype.shared_type() });
        if (!result) {
            return {}; // error
        }
        auto value = extract_column_value(constraint, result.release());
        return value;
    }

    [[nodiscard]] std::optional<::yugawara::storage::column_value> extract_column_value(
            ast::statement::expression_constraint const& constraint,
            std::unique_ptr<tscalar::expression> expr) {
        using kind = tscalar::expression_kind;
        switch (expr->kind()) {
            case kind::immediate:
            {
                auto&& expr_ref = context_.clear_expression_resolution(std::move(expr));
                auto&& value = unsafe_downcast<tscalar::immediate>(expr_ref);
                return ::yugawara::storage::column_value { context_.values().get(value.value()) };
            }
            case kind::function_call:
            {
                auto&& expr_ref = context_.clear_expression_resolution(std::move(expr));
                auto&& value = unsafe_downcast<tscalar::function_call>(expr_ref);
                if (!value.arguments().empty()) {
                    context_.report(
                            sql_analyzer_code::unsupported_feature,
                            "function call in default value must not have any parameters",
                            constraint.expression()->region());
                    return {};
                }
                auto&& function = ::yugawara::binding::extract_shared(value.function());
                if (!function->features().contains(::yugawara::function::function_feature::scalar_function)) {
                    context_.report(
                            sql_analyzer_code::inconsistent_function_type,
                            "function call in default value must be a scalar function",
                            constraint.expression()->region());
                    return {};
                }
                return ::yugawara::storage::column_value { std::move(function) };
            }
            case kind::cast:
            {
                auto&& cast = unsafe_downcast<tscalar::cast>(*expr);
                auto&& operand = cast.release_operand();
                context_.clear_expression_resolution(std::move(expr));
                // FIXME: impl casting
                return extract_column_value(constraint, std::move(operand));
            }
            default:
                context_.clear_expression_resolution(std::move(expr));
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        "default value must be a literal",
                        constraint.expression()->region());
                return {};
        }
    }

    [[nodiscard]] std::optional<::yugawara::storage::column_value> process_column_value( // NOLINT(*-function-cognitive-complexity)
            ast::statement::identity_constraint const& constraint,
            ::yugawara::storage::column& prototype) {
        auto&& type = prototype.type();
        bool is_int8 {};
        if (type.kind() == ::takatori::type::int4::tag) {
            is_int8 = false;
        } else if (type.kind() == ::takatori::type::int8::tag) {
            is_int8 = true;
        } else {
            context_.report(
                    sql_analyzer_code::inconsistent_type,
                    "IDENTITY column must be INT or BIGINT type",
                    constraint.region());
            return {};
        }

        if (constraint.generation() == ast::statement::identity_generation_type::always) {
            // GENERATED ALWAYS AS IDENTITY
            prototype.features().insert(::yugawara::storage::column_feature::read_only);
        }

        std::int64_t increment_value = 1;
        if (auto&& expr = constraint.increment_value()) {
            auto value = extract_sequence_value(*expr, is_int8);
            if (!value) {
                return {};
            }
            if (value == 0) {
                context_.report(
                        sql_analyzer_code::invalid_sequence_value,
                        "increment value must not be zero",
                        expr->region());
                return {};
            }
            increment_value = *value;
        }

        std::int64_t min_value { is_int8 ?
                std::numeric_limits<std::int64_t>::min() :
                std::numeric_limits<std::int32_t>::min() };
        std::int64_t max_value { is_int8 ?
                std::numeric_limits<std::int64_t>::max() :
                std::numeric_limits<std::int32_t>::max() };
        if (increment_value > 0) {
            min_value = +1;
        } else {
            max_value = -1;
        }
        if (auto&& expr = constraint.min_value()) {
            auto value = extract_sequence_value(*expr, is_int8);
            if (!value) {
                return {};
            }
            min_value = *value;
        }
        if (auto&& expr = constraint.max_value()) {
            auto value = extract_sequence_value(*expr, is_int8);
            if (!value) {
                return {};
            }
            max_value = *value;
        }

        std::int64_t initial_value { increment_value > 0 ? min_value : max_value };
        if (auto&& expr = constraint.initial_value()) {
            auto value = extract_sequence_value(*expr, is_int8);
            if (!value) {
                return {};
            }
            initial_value = *value;
        }
        if (initial_value < min_value || initial_value > max_value) {
            context_.report(
                    sql_analyzer_code::invalid_sequence_value,
                    string_builder {}
                            << "initial value is out of range: "
                            << initial_value
                            << " (min=" << min_value << ", max=" << max_value << ")"
                            << string_builder::to_string,
                    constraint.region());
            return {};
        }

        auto cycle = context_.options()->default_sequence_cycle();
        if (auto&& value = constraint.cycle()) {
            cycle = **value;
        }

        auto sequence = std::make_shared<::yugawara::storage::sequence>(
                std::nullopt,
                std::string {},
                initial_value,
                increment_value,
                min_value,
                max_value,
                cycle);
        ::yugawara::storage::column_value result { std::move(sequence) };
        return { std::move(result) };
    }

    [[nodiscard]] std::optional<std::int64_t> extract_sequence_value(
            ast::scalar::expression const& expr,
            bool is_int8) {
        query_scope query {};
        name_scope scope { query };
        auto result = analyze_scalar_expression(
                context_,
                expr,
                scope,
                {});
        if (!result) {
            return {};
        }
        if (result.value().kind() == ::takatori::scalar::expression_kind::immediate) {
            auto&& data = unsafe_downcast<::takatori::scalar::immediate>(result.value()).value();
            using ::takatori::value::value_kind;
            switch (data.kind()) {
                case value_kind::int4:
                    // int4 value is always in range.
                    return unsafe_downcast<::takatori::value::int4>(data).get();

                case value_kind::int8:
                {
                    auto value = unsafe_downcast<::takatori::value::int8>(data).get();
                    if (!is_int8 && (value < std::numeric_limits<std::int32_t>::min() ||
                            value > std::numeric_limits<std::int32_t>::max())) {
                        context_.report(
                                sql_analyzer_code::invalid_sequence_value,
                                string_builder {}
                                        << "sequence value is out of range: "
                                        << value
                                        << string_builder::to_string,
                                expr.region());
                        return {};
                    }
                    return value;
                }
                break;

                case value_kind::decimal:
                {
                    ::decimal::Decimal value { unsafe_downcast<::takatori::value::decimal>(data).get() };
                    if (!value.isinteger()) {
                        // not an integer
                        break;
                    }
                    try {
                        if (is_int8) {
                            return value.i64();
                        }
                        return value.i32();
                    } catch (::decimal::ValueError const&) {
                        context_.report(
                                sql_analyzer_code::invalid_sequence_value,
                                string_builder {}
                                        << "sequence value is out of range: "
                                        << value
                                        << string_builder::to_string,
                                expr.region());
                        return {};
                    }
                }
                break;

                default:
                    break;
            }
        }
        context_.report(
                sql_analyzer_code::invalid_sequence_value,
                "sequence value must be an integer literal",
                expr.region());
        return {};
    }

    [[nodiscard]] std::shared_ptr<::yugawara::storage::index> process_primary_key(
            ast::statement::key_constraint const& constraint,
            std::shared_ptr<::yugawara::storage::table const> table) {
        // check features
        if (!constraint.values().empty()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "index values are not supported yet",
                    constraint.values().at(0)->region());
            return {};
        }
        if (!constraint.parameters().empty()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "index parameters are not supported yet",
                    constraint.parameters().at(0).name()->region());
            return {};
        }

        query_scope query {};
        name_scope scope { query };
        scope.add(build_relation_info(context_, *table, false));

        auto index_keys = build_index_keys(constraint.key(), scope, constraint.region());
        if (index_keys.empty()) {
            return {};
        }

        auto declaration = std::make_shared<::yugawara::storage::index>(
                std::nullopt,
                std::move(table),
                std::string {},
                std::move(index_keys),
                std::vector<::yugawara::storage::index::column_ref>(),
                ::yugawara::storage::index_feature_set {});

        return declaration;
    }

    [[nodiscard]] bool process_partition(
            ast::statement::partition_definition const& partition,
            ::yugawara::storage::index& primary_index,
            ::yugawara::storage::table const& table) {
        if (partition.elements().empty()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "partition definition must have at least one key element",
                    partition.region());
            return false;
        }

        query_scope query {};
        name_scope scope { query };
        scope.add(build_relation_info(context_, table, false));

        auto&& keys = primary_index.keys();
        auto&& partition_keys = primary_index.partition_key_columns();
        auto&& elements = partition.elements();
        for (std::size_t i = 0, n = elements.size(); i < n; ++i) {
            auto&& element = elements[i];
            auto result = analyze_scalar_expression(
                    context_,
                    *element.value(),
                    scope,
                    {});
            if (!result) {
                return false;
            }
            std::optional<::yugawara::storage::partition_key_element> key {};
            if (auto column = extract_column(*result)) {
                key = process_partition_column(element, *column);
            } else {
                key = process_virtual_column(element, *result, table);
                if (key && i + 1 != n) {
                    context_.report(
                            sql_analyzer_code::invalid_partition_key,
                            string_builder {}
                                    << "virtual column must be the last partition key element: "
                                    << key->column_name()
                                    << string_builder::to_string,
                            element.value()->region());
                    key.reset();
                }
            }
            context_.clear_expression_resolution(result.release());
            if (!key) {
                return false;
            }
            if (!check_partition_key_position(element, key->column(), i, keys)) {
                return false;
            }
            partition_keys.emplace_back(std::move(*key));
        }
        return true;
    }

    [[nodiscard]] static optional_ptr<::yugawara::storage::column const> extract_column(tscalar::expression const& expr) {
        if (expr.kind() != tscalar::expression_kind::variable_reference) {
            return {};
        }
        auto&& variable = unsafe_downcast<tscalar::variable_reference>(expr).variable();
        return ::yugawara::binding::extract_if<::yugawara::storage::column>(variable);
    }

    [[nodiscard]] std::optional<::yugawara::storage::partition_key_element> process_partition_column(
            ast::statement::partition_key_element const& element,
            ::yugawara::storage::column const& column) {
        if (element.name()) {
            context_.report(
                    sql_analyzer_code::invalid_partition_key,
                    string_builder {}
                            << "virtual column name is not allowed for table column: "
                            << column.simple_name()
                            << string_builder::to_string,
                    element.name()->region());
            return {};
        }
        return ::yugawara::storage::partition_key_element { column };
    }

    [[nodiscard]] bool check_partition_key_position(
            ast::statement::partition_key_element const& element,
            ::yugawara::storage::column const& column,
            std::size_t position,
            std::vector<::yugawara::storage::index::key> const& keys) {
        if (position >= keys.size() || keys[position].column() != column) {
            context_.report(
                    sql_analyzer_code::invalid_partition_key,
                    string_builder {}
                            << "partition key must be a prefix of primary key: "
                            << column.simple_name()
                            << " is not the primary key column at position " << (position + 1)
                            << string_builder::to_string,
                    element.value()->region());
            return false;
        }
        return true;
    }

    [[nodiscard]] std::optional<::yugawara::storage::partition_key_element> process_virtual_column(
            ast::statement::partition_key_element const& element,
            tscalar::expression const& expr,
            ::yugawara::storage::table const& table) {
        // NOTE: the expression has been analyzed as a plain SQL expression, so that it is a valid expression here
        auto source = build_virtual_column_source(*element.value(), expr);
        if (!source) {
            return {};
        }
        auto&& column = source->first.get();
        auto&& extractor = source->second;
        if (!element.name()) {
            context_.report(
                    sql_analyzer_code::invalid_partition_key,
                    "virtual column name is required for the partition key expression",
                    element.value()->region());
            return {};
        }
        auto name = normalize_identifier(context_, *element.name(), name_kind::variable);
        for (auto&& table_column : table.columns()) {
            if (table_column.simple_name() == name) {
                context_.report(
                        sql_analyzer_code::column_already_exists,
                        string_builder {}
                                << "virtual column name conflicts with table column: "
                                << name
                                << string_builder::to_string,
                        element.name()->region());
                return {};
            }
        }
        if (!::yugawara::storage::partition::is_applicable(extractor.kind(), column.type())) {
            context_.report(
                    sql_analyzer_code::invalid_partition_key,
                    string_builder {}
                            << "virtual column " << name << " is not available for the column type: "
                            << column.simple_name()
                            << " (" << column.type() << ")"
                            << string_builder::to_string,
                    element.value()->region());
            return {};
        }
        auto expected = ::yugawara::storage::partition::compute_type(extractor, column.type(), context_.types());
        auto actual = context_.resolve(expr);
        if (!actual || *actual != *expected) {
            // NOTE: the function declaration does not follow the typing rules of the prefix extractors
            string_builder message {};
            message << "inconsistent function type for virtual column " << name << ": "
                    << "expected=" << *expected << ", ";
            if (actual) {
                message << "actual=" << *actual;
            } else {
                message << "actual=(unresolved)";
            }
            context_.report(
                    sql_analyzer_code::inconsistent_function_type,
                    message << string_builder::to_string,
                    element.value()->region());
            return {};
        }
        return ::yugawara::storage::partition_key_element {
                column,
                std::move(name),
                extractor,
        };
    }

    using virtual_column_source = std::pair<
            std::reference_wrapper<::yugawara::storage::column const>,
            ::yugawara::storage::partition::prefix_extractor>;

    [[nodiscard]] std::optional<virtual_column_source> build_virtual_column_source(
            ast::scalar::expression const& source,
            tscalar::expression const& expr) {
        if (expr.kind() != tscalar::expression_kind::function_call) {
            report_unsupported_virtual_column(source);
            return {};
        }
        auto&& call = unsafe_downcast<tscalar::function_call>(expr);
        switch (source.node_kind()) {
            case ast::scalar::extract_expression::tag:
                return build_extract_source(
                        unsafe_downcast<ast::scalar::extract_expression>(source),
                        call);
            case ast::scalar::builtin_function_invocation::tag:
                return build_builtin_function_source(
                        unsafe_downcast<ast::scalar::builtin_function_invocation>(source),
                        call);
            case ast::scalar::function_invocation::tag:
                return build_function_source(
                        unsafe_downcast<ast::scalar::function_invocation>(source),
                        call);
            default:
                break;
        }
        report_unsupported_virtual_column(source);
        return {};
    }

    void report_unsupported_virtual_column(ast::scalar::expression const& source) {
        context_.report(
                sql_analyzer_code::invalid_partition_key,
                "unsupported expression for virtual column",
                source.region());
    }

    [[nodiscard]] optional_ptr<::yugawara::storage::column const> extract_source_column(
            ast::scalar::expression const& source,
            tscalar::function_call const& call,
            std::size_t index) {
        auto&& arguments = call.arguments();
        if (index < arguments.size()) {
            if (auto column = extract_column(arguments[index])) {
                return column;
            }
        }
        context_.report(
                sql_analyzer_code::invalid_partition_key,
                "virtual column must be computed from a table column",
                source.region());
        return {};
    }

    [[nodiscard]] std::optional<virtual_column_source> build_extract_source(
            ast::scalar::extract_expression const& source,
            tscalar::function_call const& call) {
        namespace p = ::yugawara::storage::partition;
        using kind = ast::scalar::extract_field_kind;
        auto field = *source.field();
        if (call.arguments().size() != (extract_includes_second.contains(field) ? 2U : 1U)) {
            report_unsupported_virtual_column(source);
            return {};
        }
        auto column = extract_source_column(source, call, 0);
        if (!column) {
            return {};
        }
        if (column->type().kind() == ::takatori::type::type_kind::date) {
            switch (field) {
                case kind::year: return virtual_column_source { *column, p::date_truncate { p::date_unit::year } };
                case kind::year_to_month: return virtual_column_source { *column, p::date_truncate { p::date_unit::month } };
                case kind::date:
                case kind::year_to_day: return virtual_column_source { *column, p::date_truncate { p::date_unit::day } };
                default: break;
            }
        } else {
            switch (field) {
                case kind::year: return virtual_column_source { *column, p::timestamp_truncate { p::timestamp_unit::year } };
                case kind::year_to_month: return virtual_column_source { *column, p::timestamp_truncate { p::timestamp_unit::month } };
                case kind::date:
                case kind::year_to_day: return virtual_column_source { *column, p::timestamp_truncate { p::timestamp_unit::day } };
                case kind::year_to_hour: return virtual_column_source { *column, p::timestamp_truncate { p::timestamp_unit::hour } };
                case kind::year_to_minute: return virtual_column_source { *column, p::timestamp_truncate { p::timestamp_unit::minute } };
                case kind::year_to_second: {
                    // NOTE: the second precision has been resolved in the second argument
                    auto precision = read_integer(call.arguments()[1]);
                    if (!precision
                            || *precision < 0
                            || static_cast<std::uint64_t>(*precision) > extract_max_second_precision) {
                        report_unsupported_virtual_column(source);
                        return {};
                    }
                    return virtual_column_source {
                            *column,
                            p::timestamp_truncate {
                                    p::timestamp_unit::second,
                                    static_cast<std::size_t>(*precision),
                            },
                    };
                }
                default: break;
            }
        }
        context_.report(
                sql_analyzer_code::invalid_partition_key,
                string_builder {}
                        << "unsupported EXTRACT field for virtual column: "
                        << field
                        << string_builder::to_string,
                source.field().region());
        return {};
    }

    [[nodiscard]] std::optional<virtual_column_source> build_builtin_function_source(
            ast::scalar::builtin_function_invocation const& source,
            tscalar::function_call const& call) {
        namespace p = ::yugawara::storage::partition;
        using kind = ast::scalar::builtin_function_kind;
        auto&& arguments = call.arguments();
        switch (*source.function()) {
            case kind::substring: {
                if (arguments.size() != 3) {
                    context_.report(
                            sql_analyzer_code::invalid_partition_key,
                            "SUBSTRING for virtual column must have the length (FOR clause)",
                            source.region());
                    return {};
                }
                auto column = extract_source_column(source, call, 0);
                if (!column) {
                    return {};
                }
                auto start = read_integer(arguments[1]);
                if (!start || *start != 1) {
                    context_.report(
                            sql_analyzer_code::invalid_partition_key,
                            "the start position of SUBSTRING for virtual column must be 1",
                            source.arguments()[1]->region());
                    return {};
                }
                auto length = read_integer(arguments[2]);
                if (!length || *length <= 0) {
                    context_.report(
                            sql_analyzer_code::invalid_partition_key,
                            "the length of SUBSTRING for virtual column must be a positive integer literal",
                            source.arguments()[2]->region());
                    return {};
                }
                if (column->type().kind() == ::takatori::type::type_kind::octet) {
                    return virtual_column_source { *column, p::binary_prefix { static_cast<std::size_t>(*length) } };
                }
                return virtual_column_source { *column, p::character_prefix { static_cast<std::size_t>(*length) } };
            }
            case kind::floor: {
                if (arguments.size() != 1 && arguments.size() != 2) {
                    break;
                }
                auto column = extract_source_column(source, call, 0);
                if (!column) {
                    return {};
                }
                if (arguments.size() == 1) {
                    return virtual_column_source { *column, p::floor_fractional { 0 } };
                }
                auto scale = read_integer(arguments[1]);
                if (!scale || *scale < 0) {
                    context_.report(
                            sql_analyzer_code::invalid_partition_key,
                            "the number of fractional digits of FLOOR for virtual column must be a non-negative integer literal",
                            source.region());
                    return {};
                }
                // NOTE: the scale larger than the max decimal digits does not change the result
                auto max_scale = static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max());
                auto resolved = std::min(static_cast<std::uint64_t>(*scale), max_scale);
                return virtual_column_source { *column, p::floor_fractional { static_cast<std::size_t>(resolved) } };
            }
            default:
                break;
        }
        report_unsupported_virtual_column(source);
        return {};
    }

    [[nodiscard]] std::optional<virtual_column_source> build_function_source(
            ast::scalar::function_invocation const& source,
            tscalar::function_call const& call) {
        namespace p = ::yugawara::storage::partition;
        if (!is_floor_division_function(source, call)) {
            report_unsupported_virtual_column(source);
            return {};
        }
        auto column = extract_source_column(source, call, 0);
        if (!column) {
            return {};
        }
        auto divisor = read_integer(call.arguments()[1]);
        if (!divisor || *divisor <= 0) {
            context_.report(
                    sql_analyzer_code::invalid_partition_key,
                    "the divisor of the floor division for virtual column must be a positive integer literal",
                    source.region());
            return {};
        }
        return virtual_column_source { *column, p::floor_division { *divisor } };
    }

    [[nodiscard]] bool is_floor_division_function(
            ast::scalar::function_invocation const& source,
            tscalar::function_call const& call) {
        // NOTE: the floor division function is identified by its name, the number of arguments,
        // and whether it is a built-in function
        using ::yugawara::function::declaration;
        if (call.arguments().size() != 2) {
            return false;
        }
        auto&& name = *source.name();
        if (name.node_kind() != ast::name::kind::simple) {
            return false;
        }
        auto identifier = normalize_identifier(context_, name.last_name(), name_kind::function);
        if (identifier != context_.options()->floor_division_function_name()) {
            return false;
        }
        auto function = ::yugawara::binding::extract_if<declaration>(call.function());
        if (!function) {
            return false;
        }
        auto id = function->definition_id();
        return declaration::minimum_builtin_function_id <= id && id < declaration::minimum_user_function_id;
    }

    [[nodiscard]] static std::optional<std::int64_t> read_integer(tscalar::expression const& expr) {
        if (expr.kind() != tscalar::expression_kind::immediate) {
            return {};
        }
        auto&& value = unsafe_downcast<tscalar::immediate>(expr).value();
        switch (value.kind()) {
            case tvalue::value_kind::int4:
                return unsafe_downcast<tvalue::int4>(value).get();
            case tvalue::value_kind::int8:
                return unsafe_downcast<tvalue::int8>(value).get();
            default:
                break;
        }
        return {};
    }

    [[nodiscard]] std::vector<::yugawara::storage::index::key> build_index_keys(
            std::vector<ast::common::sort_element> const& source_keys,
            name_scope const& scope,
            ast::node_region region) {
        ::tsl::hopscotch_set<::yugawara::storage::column const*> saw_columns { source_keys.size() };
        auto index_keys = create_vector<::yugawara::storage::index::key>(source_keys.size());
        for (auto&& key : source_keys) {
            if (auto&& c = key.collation()) {
                // FIXME: impl COLLATE for indices
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        "index key element with COLLATE is not supported",
                        c->region());
                return {};
            }
            if (auto&& p = key.null_location()) {
                // FIXME: impl NULLS FIRST/LAST for indices
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        "index key element with NULLS location is not supported",
                        p->region());
                return {};
            }

            auto result = analyze_scalar_expression(
                    context_,
                    *key.key(),
                    scope,
                    {});
            if (!result) {
                return {};
            }
            auto&& expr = context_.clear_expression_resolution(result.release());
            if (expr.kind() != tscalar::expression_kind::variable_reference) {
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        "index key element must be a table column",
                        key.key()->region());
                return {};
            }
            auto&& variable = unsafe_downcast<tscalar::variable_reference>(expr).variable();
            auto binding = ::yugawara::binding::extract_if<::yugawara::storage::column>(variable);
            if (!binding) {
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        "index key element must be a table column",
                        key.key()->region());
                return {};
            }
            if (std::find(
                    saw_columns.begin(), saw_columns.end(),
                    binding.get()) != saw_columns.end()) {
                context_.report(
                        sql_analyzer_code::column_already_exists,
                        string_builder {}
                                << "duplicate column in index definition: "
                                << binding->simple_name()
                                << string_builder::to_string,
                        key.key()->region());
                return {};
            }
            saw_columns.insert(binding.get());
            index_keys.emplace_back(*binding, to_sort_direction(key.direction()));
        }
        if (index_keys.empty()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "index with empty key is not supported",
                    region);
            return {};
        }
        return index_keys;
    }

    [[nodiscard]] result_type operator()(ast::statement::index_definition const& stmt) {
        // check features
        if (!stmt.values().empty()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "index values are not supported yet",
                    stmt.values().at(0)->region());
            return {};
        }
        if (stmt.predicate()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "index predicate is not supported yet",
                    stmt.predicate()->region());
            return {};
        }
        if (auto opt = find(stmt.options(), ast::statement::index_definition_option::unique)) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "unique index is not supported yet",
                    opt->region());
            return {};
        }
        if (!stmt.parameters().empty()) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "index parameters are not supported yet",
                    stmt.parameters().at(0).name()->region());
            return {};
        }

        // check existing
        if (stmt.name()) {
            if (auto existing = analyze_index_name(context_, *stmt.name(), false)) {
                if (find(stmt.options(), ast::statement::index_definition_option::if_not_exists)) {
                    return context_.create<tstatement::empty>(stmt.region());
                }
                context_.report(
                        sql_analyzer_code::index_already_exists,
                        string_builder {}
                                << "index is already defined: "
                                << print_support { *stmt.name() }
                                << string_builder::to_string,
                        stmt.name()->region());
                return {};
            }
        }

        auto table_result = analyze_table_name(context_, *stmt.table_name());
        if (!table_result) {
            return {}; // error already reported
        }

        auto&& table_ptr = table_result->second;

        ast::node_region region;
        std::string name {};
        if (stmt.name()) {
            // FIXME: impl qualified index name
            if (stmt.name()->node_kind() != ast::name::kind::simple) {
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        "qualified index name is not supported",
                        stmt.name()->region());
                return {};
            }
            name = normalize_identifier(context_, stmt.name()->last_name(), name_kind::relation);
            region = stmt.name()->region();
        }

        query_scope query {};
        name_scope scope { query };
        scope.add(build_relation_info(context_, *table_ptr, false));

        auto index_keys = build_index_keys(stmt.keys(), scope, region);
        if (index_keys.empty()) {
            return {};
        }

        auto description = extract_description(stmt.description());

        auto declaration = std::make_shared<::yugawara::storage::index>(
                std::nullopt,
                table_result->second,
                std::move(name),
                std::move(index_keys),
                std::vector<::yugawara::storage::index::column_ref>(),
                ::yugawara::storage::index_feature_set {},
                std::move(description));

        auto result = context_.create<tstatement::create_index>(
                stmt.region(),
                factory_.schema(context_.options()->default_schema_shared()),
                factory_(std::move(declaration)));

        return result;
    }

    [[nodiscard]] trelation::sort_direction to_sort_direction(
            std::optional<ast::common::regioned<ast::common::ordering_specification>> const& direction) {
        if (direction && *direction == ast::common::ordering_specification::desc) {
            return trelation::sort_direction::descendant;
        }
        return trelation::sort_direction::ascendant;
    }

    template<class T>
    [[nodiscard]] static std::optional<ast::common::regioned<T>> find(
            std::vector<ast::common::regioned<T>> const& container,
            T const& value) {
        auto iter = std::find(
                container.begin(), container.end(),
                value);
        if (iter != container.end()) {
            return *iter;
        }
        return {};
    }

// FIXME: impl

//    [[nodiscard]] result_type operator()(ast::statement::view_definition const& stmt) {
//        (void) stmt;
//        return {};
//    }
//
//    [[nodiscard]] result_type operator()(ast::statement::sequence_definition const& stmt) {
//        (void) stmt;
//        return {};
//    }
//
//    [[nodiscard]] result_type operator()(ast::statement::schema_definition const& stmt) {
//        (void) stmt;
//        return {};
//    }

    [[nodiscard]] result_type operator()(ast::statement::foreign_catalog_definition const& stmt) {
        // NOTE: the catalog name and the server name are not resolved here; the SQL engine resolves them.
        auto catalog_name = foreign_catalog_name(*stmt.name());
        if (!catalog_name) {
            return {};
        }
        // NOTE: server names are treated as name_kind::not_specified until their own handling is decided.
        auto server_name = simple_name(*stmt.server_name(), name_kind::not_specified, "server name");
        if (!server_name) {
            return {};
        }
        tstatement::create_foreign_catalog::option_set_type options {};
        if (find(stmt.options(), ast::statement::foreign_catalog_definition_option::if_not_exists)) {
            options.insert(tstatement::create_foreign_catalog_option_kind::if_catalog_not_exists);
        }
        if (find(stmt.options(), ast::statement::foreign_catalog_definition_option::if_server_exists)) {
            options.insert(tstatement::create_foreign_catalog_option_kind::if_server_exists);
        }
        return context_.create<tstatement::create_foreign_catalog>(
                stmt.region(),
                std::move(*catalog_name),
                std::move(*server_name),
                options);
    }

    [[nodiscard]] result_type process_drop_foreign_catalog(ast::statement::drop_statement const& stmt) {
        for (auto option : {
                ast::statement::drop_statement_option::cascade,
                ast::statement::drop_statement_option::restrict }) {
            if (auto opt = find(stmt.options(), option)) {
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        string_builder {}
                                << "DROP FOREIGN CATALOG statement does not support "
                                << option
                                << string_builder::to_string,
                        opt->region());
                return {};
            }
        }
        // NOTE: the catalog name is not resolved here; the SQL engine resolves it, and "IF EXISTS" is passed through.
        auto catalog_name = foreign_catalog_name(*stmt.name());
        if (!catalog_name) {
            return {};
        }
        tstatement::drop_foreign_catalog::option_set_type options {};
        if (find(stmt.options(), ast::statement::drop_statement_option::if_exists)) {
            options.insert(tstatement::drop_foreign_catalog_option_kind::if_catalog_exists);
        }
        return context_.create<tstatement::drop_foreign_catalog>(
                stmt.region(),
                std::move(*catalog_name),
                options);
    }

    [[nodiscard]] std::optional<std::string> foreign_catalog_name(ast::name::name const& name) {
        return simple_name(name, name_kind::catalog, "foreign catalog name");
    }

    [[nodiscard]] std::optional<std::string> simple_name(
            ast::name::name const& name,
            name_kind kind,
            std::string_view what) {
        if (name.node_kind() != ast::name::kind::simple) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    string_builder {}
                            << "qualified "
                            << what
                            << " is not supported: "
                            << print_support { name }
                            << string_builder::to_string,
                    name.region());
            return {};
        }
        return normalize_identifier(context_, name.last_name(), kind);
    }

    [[nodiscard]] result_type operator()(ast::statement::alter_table_statement const& stmt) {
        auto optional = *stmt.if_exists();
        auto result = analyze_table_name(context_, *stmt.name(), !optional);
        if (!result) {
            if (optional) {
                // NOTE: replace as no-op instead, to achieve "IF EXISTS"
                return context_.create<tstatement::empty>(stmt.region());
            }
            // NOTE: error already reported
            return {};
        }
        return ast::statement::dispatch(
                *this,
                *stmt.action(),
                stmt,
                std::move(result->first),
                std::move(result->second));
    }

    [[nodiscard]] result_type operator()(
            ast::statement::rename_table_action const& action,
            ast::statement::alter_table_statement const& stmt,
            ::takatori::util::maybe_shared_ptr<::yugawara::schema::declaration const> schema,
            std::shared_ptr<::yugawara::storage::table const> table) {
        auto&& replacement = normalize_identifier(context_, *action.replacement(), name_kind::relation);
        if (replacement == table->simple_name()) {
            context_.report(
                    sql_analyzer_code::table_already_exists,
                    string_builder {}
                            << "cannot rename table to the same name: \""
                            << print_support { *action.replacement() }
                            << "\""
                            << string_builder::to_string,
                    action.replacement()->region());
            return {};
        }
        if (schema->shared_storage_provider()->find_table(replacement)) {
            context_.report(
                    sql_analyzer_code::table_already_exists,
                    string_builder {}
                            << "table is already defined: \""
                            << print_support { *action.replacement() }
                            << "\""
                            << string_builder::to_string,
                    action.replacement()->region());
            return {};
        }
        return context_.create<tstatement::rename_table>(
                stmt.region(),
                factory_.schema(std::move(schema)),
                factory_.storage(std::move(table)),
                std::move(replacement));
    }

    [[nodiscard]] result_type operator()(
            ast::statement::rename_column_action const& action,
            ast::statement::alter_table_statement const& stmt,
            ::takatori::util::maybe_shared_ptr<::yugawara::schema::declaration const> const& schema,
            std::shared_ptr<::yugawara::storage::table const> table) {
        (void) schema;
        auto&& column_opt = find_column(*table, *action.column_name());
        auto optional = *action.if_exists();
        if (!column_opt) {
            if (optional) {
                // NOTE: replace as no-op instead, to achieve "IF EXISTS"
                return context_.create<tstatement::empty>(stmt.region());
            }
            context_.report(
                    sql_analyzer_code::column_not_found,
                    string_builder {}
                            << "column is not found: \""
                            << print_support { *action.column_name() }
                            << "\", in table \""
                            << table->simple_name()
                            << "\""
                            << string_builder::to_string,
                    action.replacement()->region());
            return {};
        }
        if (find_column(*table, *action.replacement())) {
            context_.report(
                    sql_analyzer_code::column_already_exists,
                    string_builder {}
                            << "column is already defined: \""
                            << print_support { *action.replacement() }
                            << "\", in table \""
                            << table->simple_name()
                            << "\""
                            << string_builder::to_string,
                    action.replacement()->region());
            return {};
        }
        return context_.create<tstatement::rename_column>(
                stmt.region(),
                factory_.storage(std::move(table)),
                factory_.table_column(*column_opt),
                normalize_identifier(context_, *action.replacement(), name_kind::variable));
    }

    [[nodiscard]] result_type operator()(
            ast::statement::drop_partition_action const& action,
            ast::statement::alter_table_statement const& stmt,
            ::takatori::util::maybe_shared_ptr<::yugawara::schema::declaration const> const& schema,
            std::shared_ptr<::yugawara::storage::table const> const& table) {
        auto index = schema->shared_storage_provider()->find_primary_index(*table);
        if (!index) {
            context_.report(
                    sql_analyzer_code::primary_index_not_found,
                    string_builder {}
                            << "missing primary index for table: " << table->simple_name()
                            << string_builder::to_string,
                    stmt.name()->region());
            return {};
        }
        auto&& keys = index->partition_key_columns();
        if (keys.empty()) {
            context_.report(
                    sql_analyzer_code::index_not_partitioned,
                    string_builder {}
                            << "table is not partitioned: " << table->simple_name()
                            << string_builder::to_string,
                    stmt.name()->region());
            return {};
        }
        std::vector<tstatement::details::partition_criteria> target {};
        target.reserve(action.target().size());
        for (auto&& criteria : action.target()) {
            auto result = process_partition_criteria(criteria, keys);
            if (!result) {
                return {};
            }
            target.emplace_back(std::move(*result));
        }
        return context_.create<tstatement::drop_partition>(
                stmt.region(),
                factory_.index(std::move(index)),
                std::move(target));
    }

    /**
     * @brief a predicate in partition criteria, whose partition key column and literal value are resolved.
     */
    struct partition_predicate {
        /// @brief the position of the target column in the partition key.
        std::size_t position {};
        /// @brief the comparison operator, where the target column is on the left hand side.
        tscalar::comparison_operator operator_kind {};
        /// @brief the literal value.
        std::shared_ptr<tvalue::data const> value {};
        /// @brief the region of the source predicate.
        ast::node::region_type region {};
    };

    [[nodiscard]] std::optional<tstatement::details::partition_criteria> process_partition_criteria(
            ast::statement::partition_criteria const& criteria,
            std::vector<::yugawara::storage::partition_key_element> const& keys) {
        if (criteria.predicates().empty()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "partition criteria must have at least one predicate",
                    criteria.region());
            return {};
        }

        // resolves each predicate, and groups them by the partition key column
        std::vector<std::vector<partition_predicate>> groups {};
        groups.resize(keys.size());
        for (auto&& predicate : criteria.predicates()) {
            auto resolved = resolve_partition_predicate(*predicate, keys);
            if (!resolved) {
                return {};
            }
            groups[resolved->position].emplace_back(std::move(*resolved));
        }

        // removes the trailing columns without predicates (the remaining last one is not empty)
        while (groups.back().empty()) {
            groups.pop_back();
        }

        // checks whether the criteria represents a single range in the lexicographic order of the partition key:
        // equalities for each column except the last one, and a range for the last one
        for (std::size_t position = 0, n = groups.size(); position < n; ++position) {
            auto&& group = groups[position];
            if (position + 1 < n) {
                if (!check_partition_equality_predicates(group, keys[position], criteria.region())) {
                    return {};
                }
            } else if (!normalize_partition_range_predicates(group, keys[position])) {
                return {};
            }
        }

        std::vector<tstatement::details::partition_key_element> elements {};
        elements.reserve(groups.size());
        for (std::size_t position = 0, n = groups.size(); position < n; ++position) {
            auto&& key = keys[position];
            std::vector<tstatement::details::partition_key_element::predicate_type> predicates {};
            predicates.reserve(groups[position].size());
            for (auto&& predicate : groups[position]) {
                predicates.emplace_back(predicate.operator_kind, std::move(predicate.value));
            }
            elements.emplace_back(
                    factory_.table_column(key.column()),
                    std::string { key.column_name() },
                    std::move(predicates));
        }
        return tstatement::details::partition_criteria { std::move(elements) };
    }

    [[nodiscard]] std::optional<partition_predicate> resolve_partition_predicate(
            ast::scalar::comparison_predicate const& predicate,
            std::vector<::yugawara::storage::partition_key_element> const& keys) {
        auto operator_kind = convert_partition_operator(predicate.operator_kind());
        if (!operator_kind) {
            return {};
        }
        auto left_name = extract_partition_column_name(*predicate.left());
        auto right_name = extract_partition_column_name(*predicate.right());
        if (static_cast<bool>(left_name) == static_cast<bool>(right_name)) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "partition criteria must compare a partition key column with a literal",
                    predicate.region());
            return {};
        }
        auto column_name = left_name ? left_name : right_name;
        auto&& value_expression = left_name ? *predicate.right() : *predicate.left();
        if (!left_name) {
            // `<literal> <op> <column>` -> `<column> <transposed op> <literal>`
            operator_kind = tscalar::transpose(*operator_kind);
        }

        auto name = normalize_identifier(context_, *column_name, name_kind::variable);
        auto iter = std::find_if(keys.begin(), keys.end(), [&](auto&& key) {
            return key.column_name() == name;
        });
        if (iter == keys.end()) {
            context_.report(
                    sql_analyzer_code::column_not_found,
                    string_builder {}
                            << "partition key column is not found: \""
                            << print_support { *column_name }
                            << "\""
                            << string_builder::to_string,
                    column_name->region());
            return {};
        }

        auto value = resolve_partition_value(value_expression);
        if (!value) {
            return {};
        }
        return partition_predicate {
                static_cast<std::size_t>(std::distance(keys.begin(), iter)),
                *operator_kind,
                std::move(value),
                predicate.region(),
        };
    }

    [[nodiscard]] std::optional<tscalar::comparison_operator> convert_partition_operator(
            ast::common::regioned<ast::scalar::comparison_operator> const& source) {
        using from = ast::scalar::comparison_operator;
        using to = tscalar::comparison_operator;
        switch (*source) {
            case from::equals: return to::equal;
            case from::less_than: return to::less;
            case from::less_than_or_equals: return to::less_equal;
            case from::greater_than: return to::greater;
            case from::greater_than_or_equals: return to::greater_equal;
            default: break;
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported comparison operator in partition criteria: " << *source
                        << string_builder::to_string,
                source.region());
        return {};
    }

    [[nodiscard]] static optional_ptr<ast::name::simple const> extract_partition_column_name(
            ast::scalar::expression const& expression) noexcept {
        if (expression.node_kind() != ast::scalar::variable_reference::tag) {
            return {};
        }
        auto&& name = unsafe_downcast<ast::scalar::variable_reference>(expression).name();
        if (name->node_kind() != ast::name::kind::simple) {
            return {};
        }
        return unsafe_downcast<ast::name::simple>(*name);
    }

    [[nodiscard]] std::shared_ptr<tvalue::data const> resolve_partition_value(ast::scalar::expression const& expression) {
        // NOTE: `NULL` is reported as missing_context_of_null here, unless allow_context_independent_null() is set
        query_scope query {};
        name_scope scope { query };
        auto result = analyze_scalar_expression(context_, expression, scope, {});
        if (!result) {
            return {};
        }
        auto&& resolved = context_.clear_expression_resolution(result.release());
        if (resolved.kind() != tscalar::expression_kind::immediate) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "partition criteria value must be a literal",
                    expression.region());
            return {};
        }
        auto&& value = unsafe_downcast<tscalar::immediate>(resolved).value();
        if (value.kind() == tvalue::value_kind::unknown) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "partition criteria value must not be NULL",
                    expression.region());
            return {};
        }
        return context_.values().get(value);
    }

    /**
     * @brief checks whether the predicates for a partition key column, except the last one, are a single equality.
     * @param predicates the predicates for the same partition key column
     * @param key the partition key column
     * @param criteria_region the region of the partition criteria, used if no predicates are specified
     * @return true if the form is valid
     * @return false otherwise, and the error is reported
     */
    [[nodiscard]] bool check_partition_equality_predicates(
            std::vector<partition_predicate> const& predicates,
            ::yugawara::storage::partition_key_element const& key,
            ast::node::region_type criteria_region) {
        if (predicates.empty()) {
            context_.report(
                    sql_analyzer_code::invalid_partition_key,
                    string_builder {}
                            << "partition criteria must specify the partition key columns from the first one: "
                            << key.column_name()
                            << " is not specified"
                            << string_builder::to_string,
                    criteria_region);
            return false;
        }
        for (auto&& predicate : predicates) {
            if (predicate.operator_kind != tscalar::comparison_operator::equal) {
                context_.report(
                        sql_analyzer_code::invalid_partition_key,
                        string_builder {}
                                << "partition criteria must have only an equality for each column except the last one: "
                                << key.column_name()
                                << string_builder::to_string,
                        predicate.region);
                return false;
            }
        }
        if (predicates.size() != 1) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    string_builder {}
                            << "partition criteria must have a single equality for each column except the last one: "
                            << key.column_name()
                            << string_builder::to_string,
                    predicates[1].region);
            return false;
        }
        return true;
    }

    /**
     * @brief checks the form of predicates for the last partition key column in the criteria, and arranges them.
     * @details The valid forms are: a single equality, a single inequality, or a pair of lower and upper bounds.
     *      The pair is arranged as the lower bound, and then the upper bound.
     * @param predicates the predicates for the same partition key column, must not be empty
     * @param key the partition key column
     * @return true if the form is valid
     * @return false otherwise, and the error is reported
     */
    [[nodiscard]] bool normalize_partition_range_predicates(
            std::vector<partition_predicate>& predicates,
            ::yugawara::storage::partition_key_element const& key) {
        using kind = tscalar::comparison_operator;
        if (predicates.size() == 1) {
            return true;
        }
        auto is_lower = [](kind k) { return k == kind::greater || k == kind::greater_equal; };
        auto is_upper = [](kind k) { return k == kind::less || k == kind::less_equal; };
        if (predicates.size() == 2) {
            auto&& first = predicates[0];
            auto&& second = predicates[1];
            if (is_lower(first.operator_kind) && is_upper(second.operator_kind)) {
                return true;
            }
            if (is_upper(first.operator_kind) && is_lower(second.operator_kind)) {
                std::swap(first, second);
                return true;
            }
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "partition criteria must have a single equality, a single inequality, "
                           "or a pair of lower and upper bounds for the last column: "
                        << key.column_name()
                        << string_builder::to_string,
                predicates[1].region);
        return false;
    }


    [[nodiscard]] optional_ptr<::yugawara::storage::column const> find_column(
            ::yugawara::storage::table const& table,
            ast::name::simple const& name) {
        auto&& column_name = normalize_identifier(context_, name, name_kind::variable);
        auto iter_columns = std::find_if(
                table.columns().begin(),
                table.columns().end(),
                [&](auto&& column) {
                    return column.simple_name() == column_name;
                });
        if (iter_columns == table.columns().end()) {
            return {};
        }
        return *iter_columns;
    }

    [[nodiscard]] result_type operator()(ast::statement::alter_index_statement const& stmt) {
        auto optional = *stmt.if_exists();
        auto result = analyze_index_name(context_, *stmt.name(), !optional);
        if (!result) {
            if (optional) {
                // NOTE: replace as no-op instead, to achieve "IF EXISTS"
                return context_.create<tstatement::empty>(stmt.region());
            }
            // NOTE: error already reported
            return {};
        }
        return ast::statement::dispatch(
                *this,
                *stmt.action(),
                stmt,
                std::move(result->first),
                std::move(result->second));
    }

    [[nodiscard]] result_type operator()(
            ast::statement::rename_index_action const& action,
            ast::statement::alter_index_statement const& stmt,
            ::takatori::util::maybe_shared_ptr<::yugawara::schema::declaration const> schema,
            std::shared_ptr<::yugawara::storage::index const> index) {
        if (index->features().contains(::yugawara::storage::index_feature::primary)) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "renaming primary index is not supported",
                    action.replacement()->region());
            return {};
        }
        auto&& replacement = normalize_identifier(context_, *action.replacement(), name_kind::relation);
        if (replacement == index->simple_name()) {
            context_.report(
                    sql_analyzer_code::index_already_exists,
                    string_builder {}
                            << "cannot rename index to the same name: \""
                            << print_support { *action.replacement() }
                            << "\""
                            << string_builder::to_string,
                    action.replacement()->region());
            return {};
        }
        auto&& conflict = schema->shared_storage_provider()->find_index(replacement);
        if (conflict) {
            context_.report(
                    sql_analyzer_code::index_already_exists,
                    string_builder {}
                            << "index is already defined: \""
                            << print_support { *action.replacement() }
                            << "\""
                            << string_builder::to_string,
                    action.replacement()->region());
            return {};
        }
        return context_.create<tstatement::rename_index>(
                stmt.region(),
                factory_.schema(std::move(schema)),
                factory_.index(std::move(index)),
                std::move(replacement));
    }

    [[nodiscard]] result_type operator()(ast::statement::drop_statement const& stmt) {
        auto cascade = find(stmt.options(), ast::statement::drop_statement_option::cascade);
        auto restrict = find(stmt.options(), ast::statement::drop_statement_option::restrict);
        if (cascade && restrict) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "DROP statement must not declare both CASCADE and RESTRICT",
                    cascade->region());
            return {};
        }

        using tag_t = ast::statement::kind;
        switch (stmt.node_kind()) {
            case tag_t::drop_table_statement:
                return process_drop_table(stmt);
            case tag_t::drop_index_statement:
                return process_drop_index(stmt);
            case tag_t::drop_foreign_catalog_statement:
                return process_drop_foreign_catalog(stmt);
            default:
                break;
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported statement: "
                        << stmt.node_kind()
                        << string_builder::to_string,
                stmt.region());
        return {};
    }

    [[nodiscard]] result_type process_drop_table(ast::statement::drop_statement const& stmt) {
        if (auto opt = find(stmt.options(), ast::statement::drop_statement_option::cascade)) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "CASCADE option in DROP TABLE statement is not supported yet",
                    opt->region());
            return {};
        }
        // NOTE: restrict option is default behavior

        auto optional = find(stmt.options(), ast::statement::drop_statement_option::if_exists).has_value();

        auto result = analyze_table_name(context_, *stmt.name(), !optional);
        if (!result) {
            if (optional) {
                // NOTE: replace as no-op instead, to achieve "IF EXISTS"
                return context_.create<tstatement::empty>(stmt.region());
            }
            // NOTE: error already reported
            return {};
        }
        auto schema = std::move(result->first);
        auto target = std::move(result->second);
        return context_.create<tstatement::drop_table>(
                stmt.region(),
                factory_.schema(std::move(schema).ownership()),
                factory_.storage(std::move(target)));
    }

    [[nodiscard]] result_type process_drop_index(ast::statement::drop_statement const& stmt) {
        if (auto opt = find(stmt.options(), ast::statement::drop_statement_option::cascade)) {
            context_.report(
                    sql_analyzer_code::unsupported_feature,
                    "CASCADE option in DROP TABLE statement is not supported yet",
                    opt->region());
            return {};
        }
        // NOTE: restrict option is default behavior

        auto optional = find(stmt.options(), ast::statement::drop_statement_option::if_exists).has_value();

        auto result = analyze_index_name(context_, *stmt.name(), !optional);
        if (!result) {
            if (optional) {
                // NOTE: replace as no-op instead, to achieve "IF EXISTS"
                return context_.create<tstatement::empty>(stmt.region());
            }
            // NOTE: error already reported
            return {};
        }
        auto schema = std::move(result->first);
        auto target = std::move(result->second);
        return context_.create<tstatement::drop_index>(
                stmt.region(),
                factory_.schema(std::move(schema).ownership()),
                factory_.index(std::move(target)));
    }

    [[nodiscard]] result_type operator()(ast::statement::truncate_table_statement const& stmt) {
        auto result = analyze_table_name(context_, *stmt.name());
        if (!result) {
            // NOTE: error already reported
            return {};
        }
        auto target = std::move(result->second);

        tstatement::truncate_table::option_set_type options {};
        if (auto&& opt = stmt.identity_column_option()) {
            if (*opt == ast::statement::identity_column_restart_option::restart_identity) {
                options.insert(tstatement::truncate_table_option_kind::restart_identity);
            }
            // NOTE: CONTINUE IDENTITY is default behavior
        }
        return context_.create<tstatement::truncate_table>(
                stmt.region(),
                factory_.storage(std::move(target)),
                options);
    }

    [[nodiscard]] result_type operator()(ast::statement::grant_privilege_statement const& stmt) {
        return process_privilege<tstatement::grant_table>(stmt, false);
    }

    [[nodiscard]] result_type operator()(ast::statement::revoke_privilege_statement const& stmt) {
        return process_privilege<tstatement::revoke_table>(stmt, true);
    }

    template<class TTable, class TFrom>
    [[nodiscard]] result_type process_privilege(TFrom const& stmt, bool accept_all_users) {
        if (stmt.actions().empty()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "statement requires at least one privilege action",
                    stmt.region());
            return {};
        }
        if (stmt.objects().empty()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    string_builder {}
                            << "statement requires at least one object"
                            << string_builder::to_string,
                    stmt.region());
            return {};
        }
        if (stmt.users().empty()) {
            context_.report(
                    sql_analyzer_code::malformed_syntax,
                    "statement requires at least one authorization targets",
                    stmt.region());
            return {};
        }
        using ast::statement::privilege_object_kind;
        auto object_kind = extract_privilege_object_kind(stmt);
        if (!object_kind) {
            return {};
        }
        switch (*object_kind) {
            case privilege_object_kind::table:
                return process_table_privilege<TTable>(stmt, accept_all_users);
            case privilege_object_kind::schema: // not supported
                break;
        }
        context_.report(
                sql_analyzer_code::unsupported_feature,
                string_builder {}
                        << "unsupported privilege object kind: "
                        << *object_kind
                        << string_builder::to_string,
                stmt.region());
        return {};
    }

    template<class T>
    [[nodiscard]] std::optional<ast::statement::privilege_object_kind> extract_privilege_object_kind(T const& stmt) {
        using ast::statement::privilege_object_kind;
        std::optional<privilege_object_kind> result {};
        for (auto&& object : stmt.objects()) {
            auto kind = *object.object_kind().value_or(privilege_object_kind::table);
            if (!result || result == kind) {
                result.emplace(kind);
            } else {
                context_.report(
                        sql_analyzer_code::unsupported_feature,
                        string_builder {}
                                << "cannot specify multiple object types: "
                                << *result << " <=> " << kind
                                << string_builder::to_string,
                        stmt.region());
                return {};
            }
        }
        return result;
    }

    template<class TTo, class TFrom>
    [[nodiscard]] result_type process_table_privilege(TFrom const& stmt, bool accept_all_users) {
        std::vector<tstatement::details::table_privilege_element> elements {};
        elements.reserve(stmt.objects().size());

        ::tsl::hopscotch_set<::yugawara::storage::table const*> saw_tables { stmt.objects().size() };

        for (auto&& object : stmt.objects()) {
            auto&& table_decl = analyze_table_name(context_, *object.object_name(), true);
            if (!table_decl) {
                return {}; // error already reported
            }
            auto table = std::move(table_decl->second);
            if (saw_tables.find(table.get()) != saw_tables.end()) {
                // skip duplicated tables
                continue;
            }
            saw_tables.insert(table.get());

            auto actions = process_table_privilege_actions(*table, stmt.actions());
            if (actions.empty()) {
                return {}; // error already reported
            }
            auto table_privilege = process_table_privilege(
                    std::move(table),
                    std::move(actions),
                    stmt.users(),
                    accept_all_users);
            if (!table_privilege) {
                return {};
            }
            elements.emplace_back(std::move(*table_privilege));
        }

        return context_.create<TTo>(
                stmt.region(),
                std::move(elements));
    }

    [[nodiscard]] std::vector<tstatement::details::table_privilege_action> process_table_privilege_actions(
            ::yugawara::storage::table const& table,
            std::vector<ast::statement::privilege_action> const& actions) {
        (void) table; // unused, but may be used in future
        std::vector<tstatement::details::table_privilege_action> result {};
        result.reserve(actions.size());
        for (auto&& action : actions) {
            using from = ast::statement::privilege_action_kind;
            using to = tstatement::table_action_kind;
            switch (*action.action_kind()) {
                case from::all_privileges:
                    result.emplace_back(to::control);
                    break;
                case from::select:
                    result.emplace_back(to::select);
                    break;
                case from::insert:
                    result.emplace_back(to::insert);
                    break;
                case from::update:
                    result.emplace_back(to::update);
                    break;
                case from::delete_:
                    result.emplace_back(to::delete_);
                    break;
                default:
                    context_.report(
                            sql_analyzer_code::unsupported_feature,
                            string_builder {}
                                    << "unsupported table privilege: "
                                    << action.action_kind()
                                    << string_builder::to_string,
                            action.region());
                    return {};
            }
        }
        return result;
    }

    [[nodiscard]] std::optional<tstatement::details::table_privilege_element> process_table_privilege(
            std::shared_ptr<::yugawara::storage::table const> table,
            std::vector<tstatement::details::table_privilege_action> actions,
            std::vector<ast::statement::privilege_user> const& users,
            bool accept_all_users) {

        std::vector<tstatement::details::table_privilege_action> defaults {};
        std::vector<tstatement::details::table_authorization_entry> entries {};
        entries.reserve(users.size());

        ::tsl::hopscotch_set<std::string> saw_users { users.size() };

        for (auto&& user : users) {
            using kind = ast::statement::privilege_user_kind;
            switch (user.user_kind()) {
                case kind::identifier: {
                    auto&& id = user.authorization_identifier();
                    if (saw_users.contains(id->identifier())) {
                        // skip duplicated users
                        continue;
                    }
                    saw_users.insert(id->identifier());
                    entries.emplace_back(tstatement::authorization_user_kind::specified, id->identifier(), actions);
                    break;
                }

                case kind::public_: {
                    if (defaults.empty()) {
                        defaults = actions;
                    }
                    break;
                }

                case kind::all_users: {
                    if (!accept_all_users) {
                        context_.report(
                                sql_analyzer_code::malformed_syntax,
                                "control privileges for all users (*) are not permitted here",
                                user.region());
                        return {};
                    }
                    entries.emplace_back(tstatement::authorization_user_kind::all_users, "", actions);
                    break;
                }

                case kind::current_user: {
                    entries.emplace_back(tstatement::authorization_user_kind::current_user, "", actions);
                    break;
                }
            }
        }
        actions.clear();

        auto privilege = tstatement::details::table_privilege_element {
                factory_.storage(std::move(table)),
                std::move(defaults),
                std::move(entries),
        };
        return privilege;
    }

    [[nodiscard]] result_type operator()(ast::statement::empty_statement const& stmt) {
        return context_.create<tstatement::empty>(stmt.region());
    }

private:
    analyzer_context& context_; // NOLINT(*-avoid-const-or-ref-data-members)
    ::yugawara::binding::factory factory_;

    [[nodiscard]] result_type dispatch(ast::statement::statement const& statement) {
        return ast::statement::dispatch(*this, statement);
    }

    template<class T>
    [[nodiscard]] std::vector<T> create_vector(std::size_t capacity = 0) {
        std::vector<T> result {};
        if (capacity > 0) {
            result.reserve(capacity);
        }
        return result;
    }

    [[nodiscard]] std::string extract_description(ast::node_region region) const {
        auto result = analyze_description(context_, region);
        return result;
    }
};

} // namespace

analyze_statement_result_type analyze_statement(
        analyzer_context& context,
        ast::statement::statement const& statement) {
    engine e { context };
    auto result = e.process(statement);
    return result;
}

} // namespace mizugaki::analyzer::details
