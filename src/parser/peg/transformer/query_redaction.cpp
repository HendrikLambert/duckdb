#include "duckdb/parser/peg/transformer/query_redaction.hpp"

#include "duckdb/common/static_string_table.hpp"
#include "duckdb/parser/expression/cast_expression.hpp"
#include "duckdb/parser/expression/comparison_expression.hpp"
#include "duckdb/parser/expression/function_expression.hpp"
#include "duckdb/parser/peg/ast/generic_copy_option.hpp"
#include "duckdb/parser/sql_statement.hpp"

namespace duckdb {

void QueryRedaction::AttachOptions(StatementRedaction &redaction, const vector<GenericCopyOption> &options) {
	static constexpr const char *const CREDENTIAL_OPTIONS[] = {"encryption_key", "client_secret", "token",
	                                                           "refresh_token",  "credential",    "extra_http_headers",
	                                                           "api_key",        "bearer_token"};
	const StaticStringSet credential_options(CREDENTIAL_OPTIONS);
	for (const auto &option : options) {
		if (credential_options.Contains(option.name)) {
			redaction.AddSpan(option.value_location);
		}
	}
}

void QueryRedaction::CopyOptions(StatementRedaction &redaction, const vector<GenericCopyOption> &options) {
	for (const auto &option : options) {
		if (option.name == "encryption_config") {
			redaction.AddSpan(option.value_location);
		}
	}
}

void QueryRedaction::SecretOptions(StatementRedaction &redaction, const vector<GenericCopyOption> &options) {
	for (const auto &option : options) {
		redaction.AddSpan(option.value_location);
	}
}

static optional_ptr<const FunctionExpression> FileConstructor(const ParsedExpression &expr, const char *name) {
	if (expr.GetExpressionClass() != ExpressionClass::FUNCTION) {
		return nullptr;
	}
	auto &function = expr.Cast<FunctionExpression>();
	return function.FunctionName() == name ? &function : nullptr;
}

static const ParsedExpression &UnwrapFileVariant(const ParsedExpression &file) {
	if (file.GetExpressionClass() == ExpressionClass::CAST) {
		auto &cast = file.Cast<CastExpression>();
		auto &type = cast.TargetType();
		if (type.GetQualifiedName().Path().size() == 1 && type.GetTypeName() == "variant" &&
		    type.GetChildren().empty()) {
			return cast.Child();
		}
	}
	return file;
}

static void RedactFileKey(StatementRedaction &redaction, const ParsedExpression &file) {
	auto fields = FileConstructor(UnwrapFileVariant(file), "struct_pack");
	if (!fields) {
		return;
	}
	for (const auto &field : fields->GetArguments()) {
		if (field.GetName() == "encryption_key") {
			redaction.AddSpan(field.GetValueLocation());
		}
	}
}

void QueryRedaction::TableFunction(StatementRedaction &redaction, const QualifiedName &callee,
                                   const vector<FunctionArgument> &arguments) {
	static constexpr const char *const SCANS[] = {"read_parquet", "parquet_scan", "read_single_parquet_file"};
	static constexpr const char *const METADATA[] = {
	    "parquet_metadata",    "parquet_schema",     "parquet_kv_metadata",  "parquet_file_metadata",
	    "parquet_bloom_probe", "parquet_page_index", "parquet_full_metadata"};
	// Match the written name without binding, even if a user function shadows it.
	bool scan = StaticStringSet(SCANS).Contains(callee.Name());
	if (!scan && !StaticStringSet(METADATA).Contains(callee.Name())) {
		return;
	}
	bool seen_file = false;
	for (const auto &arg : arguments) {
		if (arg.HasName()) {
			if (scan && arg.GetName() == "encryption_config") {
				redaction.AddSpan(arg.GetValueLocation());
			}
		} else if (auto name = arg.GetUnqualifiedEqualityName()) {
			if (scan && *name == "encryption_config") {
				redaction.AddSpan(arg.GetExpression().Cast<ComparisonExpression>().right_location);
			}
		} else if (!seen_file) {
			seen_file = true;
			if (auto list = FileConstructor(arg.GetExpression(), "list_value")) {
				for (const auto &file : list->GetArguments()) {
					RedactFileKey(redaction, file.GetExpression());
				}
			} else {
				RedactFileKey(redaction, arg.GetExpression());
			}
		}
	}
}

} // namespace duckdb
