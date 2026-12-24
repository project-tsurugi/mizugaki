# mizugaki-explain-cli

Compiles SQL program and prints its execution plan as JSON format.

```sh
mizugaki-explain-cli [options]
```

This only compiles the SQL programs and then interprets only DDL statements, such as `CREATE TABLE`, `CREATE INDEX`, `DROP TABLE`, and `DROP INDEX`.
The other DML statements, such as `SELECT` and `INSERT`, are only show their execution plan.
Note that, the defined tables and indexes are only available in the same execution, so that you can only access them in the trailing statements like `"CREATE TABLE t (...); SELECT * FROM t"`.

The pre-defined symbols are [listed here](#pre-defined-symbols).

Available options:

* `-text <source text>`
  * compile the given text
* `-file <source file>`
  * compile the content of the given file
* `-placeholders <placeholder definitions>`
  * define placeholders for the SQL statements
  * format: `<name1>:<type1>[:<location1>],<name2>:<type2>[:<location2>],...`
  * `<location>` is the location where the placeholder is available, and it is effective only if the locations are computed (see `-locations`)
    * `0` (the local location), a location ID specified in `-remote_tables`, or `*` (all locations)
    * default: `*`
  * available types:
    * `int`
    * `bigint`
    * `real`
    * `double`
    * `decimal`
    * `varchar`
    * `date`
    * `time`
    * `timestamp`
* `-features=<runtime feature specification>`
  * configure the runtime features of the compiler
  * format: `[all|none,]<+|-><feature name>,<+|-><feature name>,...`
    * `all` starts from the recommended features (`yugawara::runtime_feature_all`), and it is the default
    * `none` starts from no features
    * `+<feature name>` enables the feature, and `-<feature name>` disables it
  * available feature names are the names of `yugawara::runtime_feature` (e.g. `index_join`), and an unknown name shows the list of them
  * please use the `-features=...` form, because the value may start with `-`
  * note that, the runtime features may differ from the ones of the actual database
* `-index_features=<index feature specification>`
  * add features to the secondary indices declared by `CREATE INDEX`
  * format: `+<feature name>,+<feature name>,...`
  * available feature names are the names of `yugawara::storage::index_feature` (e.g. `ties_ordered_by_primary_key`)
* `-locations`
  * compute the executable locations of each step, and print them in the execution plan
  * all tables are defined only in the local location (`0`), unless they are specified in `-remote_tables`
  * functions and aggregate functions are defined only in the local location
  * placeholders are defined in all locations, unless their locations are specified in `-placeholders`
  * each step and the statement in the execution plan has an additional property `operation_locations`, which is an array of `{"location_id": ..., "location_name": ...}` ordered by `location_id` (see `yugawara::remote::location_object_scanner`)
* `-remote_tables=<remote table specification>`
  * define the tables which are defined only in the remote locations (implies `-locations`)
  * format: `<table name>:<location ID>[:<location name>],...`
    * `<table name>` is the simple name of the table (after identifier normalization, e.g. `t0`)
    * `<location ID>` must be a positive integer (`0` is the local location)
    * `<location name>` is used in the diagnostic messages (default: `remote<location ID>`)
* `-allow_empty_locations`
  * don't report errors even if there are steps which cannot be executed in any locations, and print their locations as `{}` (implies `-locations`)
  * this corresponds to `yugawara::remote::location_options::allow_empty_operation_location()`
* `-remote_kinds=<name>`
  * set the kinds of elements which can be executed in remote locations, in `yugawara::remote::location_options`
  * this is effective only if the locations are computed (`-locations`, `-remote_tables`, or `-allow_empty_locations`)
  * available names:
    * `universe` (default): all kinds
    * `phase1`: the kinds which the distributed query engine accepts in its phase 1
  * **this option is transient**: it is only for checking the compiler, and it may be changed or removed in the future without notice
* `-allow_context_independent_null`
  * allow `NULL` literals which do not have any type context (e.g. `SELECT NULL`), instead of reporting `missing_context_of_null`
  * this corresponds to `mizugaki::analyzer::sql_analyzer_options::allow_context_independent_null()`, and its default value is `false`
* `-max_total_column_count=<count>`
  * limit the total number of columns of all query expressions in the statement, and report `exceed_query_size_limit` if exceeded
  * this corresponds to `mizugaki::analyzer::sql_analyzer_options::max_total_column_count()`
  * default: `2000000` (`mizugaki::analyzer::sql_analyzer_options::default_max_total_column_count`), or a negative value for unlimited
* `-max_intermediate_operator_count=<count>`
  * limit the number of operators in the plan before the optimization, and report `exceed_query_size_limit` if exceeded
  * this corresponds to `yugawara::query_size_limits::max_intermediate_operator_count()`
  * default: `30000` (`yugawara::query_size_limits::default_max_intermediate_operator_count`), or a negative value for unlimited
* `-max_element_count=<count>`
  * limit the number of operators, columns, and expressions in the plan, and report `exceed_query_size_limit` if exceeded
  * this corresponds to `yugawara::query_size_limits::max_element_count()`
  * default: `1000000` (`yugawara::query_size_limits::default_max_element_count`), or a negative value for unlimited
* `-max_total_exchange_column_count=<count>`
  * limit the total number of columns of all exchanges in the execution plan, and report `exceed_query_size_limit` if exceeded
  * this corresponds to `yugawara::query_size_limits::max_total_exchange_column_count()`
  * default: `1000000` (`yugawara::query_size_limits::default_max_total_exchange_column_count`), or a negative value for unlimited
* `-max_step_count=<count>`
  * limit the number of steps in the execution plan, and report `exceed_query_size_limit` if exceeded
  * this corresponds to `yugawara::query_size_limits::max_step_count()`
  * default: `2000` (`yugawara::query_size_limits::default_max_step_count`), or a negative value for unlimited
* `-max_process_operator_count=<count>`
  * limit the number of operators in each process, and report `exceed_query_size_limit` if exceeded
  * this corresponds to `yugawara::query_size_limits::max_process_operator_count()`
  * default: `2000` (`yugawara::query_size_limits::default_max_process_operator_count`), or a negative value for unlimited
* `-max_expression_growth=<count>`
  * limit the number of scalar expressions which each operation of the compiler can add
  * if exceeded in mandatory operations, the compiler reports `exceed_query_size_limit`
  * if exceeded in optimizations (e.g. pushing down conditions), the compiler just limits them, and then the plan may be less optimized
  * this corresponds to `yugawara::query_size_limits::max_expression_growth()`
  * default: `1000000` (`yugawara::query_size_limits::default_max_expression_growth`), or a negative value for unlimited
* `-filter_combining`
  * combine the adjacent `filter` operators into one
  * this corresponds to `yugawara::compiler_options::enable_filter_combining()`
  * default: `true` (it may differ from the value in the actual database), or `-nofilter_combining` to disable
* `-stack_guard_size_kb=<size>`
  * run the whole process in a stack guard region of this size in KiB (see `takatori::util::run_with_stack_guard()`), and report an error instead of crashing if the statements are too deep
  * it must be greater than `-stack_guard_margin_kb`, and at most `2097152` (2 GiB)
  * default: `8192` (`takatori::util::stack_guard_default_size`)
  * `0` runs without the stack guard
  * if takatori is built without the stack guard, this runs on the current stack, and deep statements may crash
* `-stack_guard_margin_kb=<size>`
  * the margin in KiB at the end of the stack guard region, which must be at least `64`
  * default: `256` (`takatori::util::stack_guard_default_margin`)
* `-echo`
  * print the processing SQL snippet
* `-quiet`
  * don't print the execution plan
* `-help`
  * print help messages

## Pre-defined symbols

* tables
  * `ksv`
    * `k` (BIGINT, PRIMARY KEY)
    * `s` (DECIAL(18, 2), DEFAULT is `0.00`)
    * `v` (VARCHAR(*), DEFAULT is `''`)
* indexes
  * `ksv_s` (index of `ksv.s`)

The index definitions, including the ones created by `CREATE TABLE` or `CREATE INDEX`, follow the ones in jogasaki:
the primary index has all non-key columns as its values, and the secondary index has no values.
On the other hand, this never generates a hidden primary key column for the table without primary key.
* scalar functions
  * the following built-in functions (a subset of the ones in jogasaki, and the ones for the virtual columns of the partition keys)
    * `OCTET_LENGTH(T)`
      * `VARCHAR(*)`, `VARBINARY(*)`, `BLOB` (not yet in jogasaki), `CLOB` (not yet in jogasaki)
    * `SUBSTRING(T FROM BIGINT [FOR BIGINT])`
      * `VARCHAR(*)`, `VARBINARY(*)`
    * `ABS(T)`, `FLOOR(T)`
      * `INT`, `BIGINT`, `REAL`, `DOUBLE`, `DECIMAL(*, *)`
    * `FLOOR(T, BIGINT)`, `FLOOR_DIV(T, BIGINT)` (not yet in jogasaki)
      * `INT`, `BIGINT`, `DECIMAL(*, *)`
    * `EXTRACT(<field> FROM T)`
      * `DATE`, `TIME`, `TIMESTAMP`, `TIMESTAMP WITH TIME ZONE` (as same as jogasaki for each field)
    * `CURRENT_DATE`
  * the built-in functions above are deterministic, except:
    * `CURRENT_DATE`, as it reads the current date
    * the ones that take `TIMESTAMP WITH TIME ZONE`, as jogasaki converts it with the time zone setting of the server
  * the following user-defined function (not deterministic, as same as the user-defined functions in jogasaki)
    * `usf`
      * parameters:
        * `a: INT`
      * return type: `INT`
* aggregate functions
  * `COUNT(*)`
  * `COUNT(T)`, `COUNT(DISTINCT T)`, `MIN(T)`, `MAX(T)`
    * `INT`, `BIGINT`, `REAL`, `DOUBLE`, `DECIMAL(*, *)`, `VARCHAR(*)`, `DATE`, `TIME`, `TIMESTAMP`
  * `SUM(T)`
    * `INT`, `BIGINT`, `REAL`, `DOUBLE`, `DECIMAL(*, *)`
* table-valued functions
  * `tvf`
    * parameters:
      * `a: BIGINT`
    * return columns:
      * `u: BIGINT`
      * `v: VARCHAR(*)`
      * `w: DECIMAL(*, *)`

## How to install

Please build this project with `-DINSTALL_EXAMPLES=ON` option, then `cmake --build . --target install` will place `<install-prefix>/bin/mizugaki-explain-cli`.

## Examples

```sh
# compile a statement
./mizugaki-explain-cli -echo -text "SELECT * FROM ksv;"

# compile statements in file
./mizugaki-explain-cli -echo -file "example.sql"

# compile a DDL and then access to the defined table
./mizugaki-explain-cli -echo -text "CREATE TABLE other (k BIGINT PRIMARY KEY); SELECT * FROM ksv JOIN other ON ksv.k = other.k;"

# compile a statement and pretty print by https://stedolan.github.io/jq/
./mizugaki-explain-cli -text "TABLE ksv;" | jq .

# compile a statement without index join
./mizugaki-explain-cli -features=-index_join -text "SELECT * FROM ksv JOIN ksv AS other ON ksv.k = other.k;"

# compile a statement only with aggregate exchange
./mizugaki-explain-cli -features=none,+aggregate_exchange -text "SELECT k, COUNT(*) FROM ksv GROUP BY k;"

# compile a wrong statement
./mizugaki-explain-cli -text "INSERT INTO ksv VALUES 1;"

# compile a statement with wrong symbols
./mizugaki-explain-cli -text "INSERT INTO invalid VALUES (1, 1.00, 'XXX');"
```
