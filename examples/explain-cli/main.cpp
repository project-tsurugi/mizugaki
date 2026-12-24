#include <gflags/gflags.h>

#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <takatori/type/int.h>
#include <takatori/type/float.h>
#include <takatori/type/decimal.h>
#include <takatori/type/character.h>
#include <takatori/type/date.h>
#include <takatori/type/time_of_day.h>
#include <takatori/type/time_point.h>

#include <takatori/serializer/json_printer.h>
#include <takatori/serializer/object_acceptor.h>

#include <takatori/util/exception.h>
#include <takatori/util/optional_ptr.h>
#include <takatori/util/stack_guard.h>

#include <yugawara/compiler.h>
#include <yugawara/compiler_options.h>
#include <yugawara/compiler_result.h>
#include <yugawara/compiled_info.h>
#include <yugawara/query_size_limits.h>

#include <yugawara/remote/location_object_scanner.h>

#include <yugawara/variable/configurable_provider.h>
#include <yugawara/variable/declaration.h>

#include <mizugaki/parser/sql_parser.h>
#include <mizugaki/parser/sql_parser_options.h>
#include <mizugaki/parser/sql_parser_result.h>

#include <mizugaki/ast/statement/statement.h>

#include <mizugaki/analyzer/sql_analyzer.h>

#include "ddl_interpreter.h"
#include "location_query.h"
#include "options.h"

namespace mizugaki::examples::explain_cli {

static parser::sql_parser_result parse(std::string path, std::string source, parser::sql_parser_options options) {
    parser::sql_parser engine { std::move(options) };
    auto result = engine(std::move(path), std::move(source));
    return result;
}

static void add_variable(
        ::yugawara::variable::configurable_provider& provider,
        std::string const& key,
        std::string const& value) {
    if (value == "int4" || value == "int" || value == "integer") {
        provider.add({ key, ::takatori::type::int4 {} });
    } else if (value == "int8" || value == "bigint" || value == "bigingeger") {
        provider.add({ key, ::takatori::type::int8 {} });
    } else if (value == "float4" || value == "real") {
        provider.add({ key, ::takatori::type::float4 {} });
    } else if (value == "float8" || value == "double") {
        provider.add({ key, ::takatori::type::float8 {} });
    } else if (value == "decimal") {
        provider.add({ key, ::takatori::type::decimal {} });
    } else if (value == "varchar") {
        provider.add({ key, ::takatori::type::character { ::takatori::type::varying, {} } });
    } else if (value == "date") {
        provider.add({ key, ::takatori::type::date {} });
    } else if (value == "time") {
        provider.add({ key, ::takatori::type::time_of_day {} });
    } else if (value == "timestamp") {
        provider.add({ key, ::takatori::type::time_point {} });
    } else {
        throw std::runtime_error("unsupported placeholder type: " + value);
    }
}

static std::pair<
        std::shared_ptr<::yugawara::variable::configurable_provider>,
        std::vector<placeholder_location_entry>>
parse_variables(std::string const& sequence) {
    auto result = std::make_shared<::yugawara::variable::configurable_provider>();
    std::vector<placeholder_location_entry> locations {};

    // parse name:type pairs separated by ','
    std::size_t start = 0;
    while (start < sequence.size()) {
        auto end = sequence.find(',', start);
        if (end == std::string::npos) {
            end = sequence.size();
        }
        // separate name and type by ':'
        auto pair = sequence.substr(start, end - start);
        auto equal_pos = pair.find(':');
        if (equal_pos != std::string::npos) {
            auto key = pair.substr(0, equal_pos);
            auto value = pair.substr(equal_pos + 1);
            // optional location after the type
            if (auto location_pos = value.find(':'); location_pos != std::string::npos) {
                locations.push_back(placeholder_location_entry { key, value.substr(location_pos + 1) });
                value = value.substr(0, location_pos);
            }
            for (auto& c : value) {
                if ('A' <= c && c <= 'Z') {
                    c = static_cast<char>(c - 'A' + 'a');
                }
            }
            add_variable(*result, key, value);
        } else {
            throw std::runtime_error("invalid placeholder definition: " + pair);
        }
        start = end + 1;
    }
    return { std::move(result), std::move(locations) };
}

static analyzer::sql_analyzer_result analyze(
        ast::statement::statement const& statement,
        ast::compilation_unit const& source,
        analyzer::sql_analyzer_options const& options,
        ::yugawara::variable::provider const& variables) {
    analyzer::sql_analyzer engine {};
    auto result = engine(options, statement, source, {}, variables);
    return result;
}

static ::yugawara::compiler_result compile(
        std::unique_ptr<::takatori::statement::statement> statement,
        ::yugawara::compiler_options const& options) {
    ::yugawara::compiler engine {};
    auto result = engine(options, std::move(statement));
    return result;
}

static ::yugawara::compiler_result compile(
        std::unique_ptr<::takatori::relation::graph_type> graph,
        ::yugawara::compiler_options const& options) {
    ::yugawara::compiler engine {};
    auto result = engine(options, std::move(*graph));
    graph->clear();
    return result;
}

} // namespace mizugaki::examples::explain_cli

using namespace mizugaki::examples::explain_cli;

DEFINE_bool(echo, false, "prints the source SQL"); // NOLINT
DEFINE_bool(quiet, false, "only show diagnostic erroneous"); // NOLINT
DEFINE_string(file, "", "input file path"); // NOLINT
DEFINE_string(text, "", "input text"); // NOLINT
DEFINE_string(placeholders, "", "placeholder definitions (name:type[:location], separated by ,)"); // NOLINT
DEFINE_string(features, "", "runtime features (optional all or none, and then +name or -name, separated by ,)"); // NOLINT
DEFINE_string(index_features, "", "additional features of the secondary indices declared by CREATE INDEX (+name, separated by ,)"); // NOLINT
DEFINE_bool(locations, false, "computes the executable locations of each step and prints them in the plan (tables are local unless -remote_tables)"); // NOLINT
DEFINE_string(remote_tables, "", "remote tables (table:location_id[:location_name], separated by ,), implies -locations"); // NOLINT
DEFINE_bool(allow_empty_locations, false, "allows steps which cannot be executed in any locations, implies -locations"); // NOLINT
DEFINE_string(remote_kinds, "universe", "kinds of elements which can be executed in remote locations (universe or phase1, transient)"); // NOLINT
DEFINE_bool(allow_context_independent_null, false, "allows NULL literals without type context, as same as sql_analyzer_options::allow_context_independent_null()"); // NOLINT
DEFINE_int64(max_total_column_count, ::mizugaki::analyzer::sql_analyzer_options::default_max_total_column_count, "maximum total number of columns of all query expressions (negative: unlimited)"); // NOLINT
DEFINE_int64(max_intermediate_operator_count, ::yugawara::query_size_limits::default_max_intermediate_operator_count, "maximum number of operators in the plan before the optimization (negative: unlimited)"); // NOLINT
DEFINE_int64(max_element_count, ::yugawara::query_size_limits::default_max_element_count, "maximum number of operators, columns, and expressions in the plan (negative: unlimited)"); // NOLINT
DEFINE_int64(max_total_exchange_column_count, ::yugawara::query_size_limits::default_max_total_exchange_column_count, "maximum total number of columns of all exchanges in the execution plan (negative: unlimited)"); // NOLINT
DEFINE_int64(max_step_count, ::yugawara::query_size_limits::default_max_step_count, "maximum number of steps in the execution plan (negative: unlimited)"); // NOLINT
DEFINE_int64(max_process_operator_count, ::yugawara::query_size_limits::default_max_process_operator_count, "maximum number of operators in each process (negative: unlimited)"); // NOLINT
DEFINE_int64(max_expression_growth, ::yugawara::query_size_limits::default_max_expression_growth, "maximum number of scalar expressions which each operation can add (negative: unlimited)"); // NOLINT
DEFINE_bool(filter_combining, true, "combines the adjacent filter operators into one"); // NOLINT
DEFINE_uint64(stack_guard_size_kb, ::takatori::util::stack_guard_default_size / 1024UL, "runs the whole process (parse, analyze, compile, print, and release) in a stack guard region of this size in KiB (0: without the stack guard)"); // NOLINT
DEFINE_uint64(stack_guard_margin_kb, ::takatori::util::stack_guard_default_margin / 1024UL, "margin in KiB at the end of the stack guard region (at least 64)"); // NOLINT

static std::optional<std::size_t> to_limit(std::int64_t value) {
    if (value < 0) {
        return {};
    }
    return static_cast<std::size_t>(value);
}

static int do_main() {
    std::string path;
    std::string source;
    if (!FLAGS_text.empty()) {
        path = "<text>";
        source = FLAGS_text;
    } else {
        path = FLAGS_file;
        std::ifstream ifs { FLAGS_file };
        if (ifs.fail()) {
            std::cerr << "failed to open file: " << FLAGS_file << '\n';
            return 2;
        }
        source.assign(
                std::istreambuf_iterator { ifs },
                std::istreambuf_iterator<char> {});
        ifs.close();
    }

    auto [variables, placeholder_locations] = parse_variables(FLAGS_placeholders);
    auto compiler_opts = compiler_options(FLAGS_features, FLAGS_index_features);
    compiler_opts.query_size_limits().max_intermediate_operator_count() = to_limit(FLAGS_max_intermediate_operator_count);
    compiler_opts.query_size_limits().max_element_count() = to_limit(FLAGS_max_element_count);
    compiler_opts.query_size_limits().max_total_exchange_column_count() = to_limit(FLAGS_max_total_exchange_column_count);
    compiler_opts.query_size_limits().max_step_count() = to_limit(FLAGS_max_step_count);
    compiler_opts.query_size_limits().max_process_operator_count() = to_limit(FLAGS_max_process_operator_count);
    compiler_opts.query_size_limits().max_expression_growth() = to_limit(FLAGS_max_expression_growth);
    compiler_opts.enable_filter_combining() = FLAGS_filter_combining;
    bool const locations = FLAGS_locations || !FLAGS_remote_tables.empty() || FLAGS_allow_empty_locations;
    if (locations) {
        auto&& location_opts = compiler_opts.location_options();
        location_opts.symbol_location_query() = make_symbol_location_query(FLAGS_remote_tables, placeholder_locations);
        location_opts.allow_empty_operation_location() = FLAGS_allow_empty_locations;
        apply_remote_kinds(location_opts, FLAGS_remote_kinds);
    }

    // parse
    auto parser_opts = parser_options();
    auto parser_result = parse(std::move(path), std::move(source), std::move(parser_opts));
    if (!parser_result) {
        auto&& info = parser_result.diagnostic();
        std::cerr << "failed to parse SQL: " << info.code() << '\n'
                << "  message: " << info.message() << '\n'
                << "  at " << info.region() << '\n';
        return 1;
    }
    auto compilation_unit = std::move(parser_result.value());

    auto schema = create_default_schema("public");

    for (auto&& statement : compilation_unit->statements()) {
        if (FLAGS_echo) {
            auto&& region = statement->region();
            std::cout << "> "
                    << compilation_unit->document()->contents(region.begin, region.size())
                    << '\n';
        }

        auto analyzer_opts = analyzer_options(schema);
        analyzer_opts.allow_context_independent_null() = FLAGS_allow_context_independent_null;
        analyzer_opts.max_total_column_count() = to_limit(FLAGS_max_total_column_count);
        auto analyzer_result = analyze(*statement, *compilation_unit, analyzer_opts, *variables);

        ::yugawara::compiler_result compiler_result {};
        switch (analyzer_result.kind()) {
            case ::mizugaki::analyzer::sql_analyzer_result_kind::statement: {
                auto stmt = analyzer_result.release<::mizugaki::analyzer::sql_analyzer_result_kind::statement>();
                compiler_result = compile(std::move(stmt), compiler_opts);
                break;
            }
            case ::mizugaki::analyzer::sql_analyzer_result_kind::execution_plan: {
                auto graph = analyzer_result.release<::mizugaki::analyzer::sql_analyzer_result_kind::execution_plan>();
                compiler_result = compile(std::move(graph), compiler_opts);
                break;
            }
            case ::mizugaki::analyzer::sql_analyzer_result_kind::diagnostics: {
                auto errors = analyzer_result.release<::mizugaki::analyzer::sql_analyzer_result_kind::diagnostics>();
                for (auto&& info : errors) {
                    std::cerr << "failed to analyze SQL: " << info.code() << '\n'
                            << "  message: " << info.message() << '\n'
                            << "  at " << info.location() << '\n';
                }
                return 2;
            }
            default:
                std::abort();
        }

        if (!compiler_result) {
            auto errors = compiler_result.diagnostics();
            for (auto&& info : errors) {
                std::cerr << "failed to compile SQL: " << info.code() << '\n'
                        << "  message: " << info.message() << '\n'
                        << "  at " << info.location() << '\n';
            }
            return 3;
        }

        if (!FLAGS_quiet) {
            ::takatori::serializer::json_printer printer { std::cout };
            ::yugawara::remote::location_object_scanner scanner {
                    compiler_result.info().object_scanner(),
                    compiler_result.operation_location_query(),
                    compiler_opts.location_options().symbol_location_query(),
            };
            auto&& compiled = compiler_result.statement();
            scanner(compiled, printer);
            std::cout << '\n' << std::flush;
        }

        interpret(compiler_result.statement());
    }
    return 0;
}

int main(int argc, char* argv[]) noexcept(false) {
    gflags::SetUsageMessage("mizugaki SQL parser CLI");
    gflags::ParseCommandLineFlags(&argc, &argv, true);
    if ((FLAGS_text.empty() && FLAGS_file.empty()) || (!FLAGS_text.empty() && !FLAGS_file.empty())) {
        gflags::ShowUsageWithFlags(argv[0]); // NOLINT
        return 1;
    }
    try {
        if (FLAGS_stack_guard_size_kb == 0) {
            return do_main();
        }
        try {
            return ::takatori::util::run_with_stack_guard(
                    [] { return do_main(); },
                    FLAGS_stack_guard_size_kb * 1024UL,
                    FLAGS_stack_guard_margin_kb * 1024UL);
        } catch (::takatori::util::stack_guard_error const& e) {
            std::cerr << "failed to process SQL: the statement is too complex (stack guard)\n"
                    << "  stack_guard_size_kb: " << FLAGS_stack_guard_size_kb << '\n'
                    << "  stack_guard_margin_kb: " << FLAGS_stack_guard_margin_kb << '\n'
                    << "  message: " << e.what() << '\n';
            return 4;
        }
    } catch (std::exception& e) {
        std::cerr << "what: " << e.what() << "\n";
        ::takatori::util::print_trace(std::cerr, e);
        return 1;
    }
}
