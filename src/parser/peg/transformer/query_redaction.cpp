#include "duckdb/parser/peg/transformer/query_redaction.hpp"

#include "duckdb/common/static_string_table.hpp"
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

void QueryRedaction::NamedValue(StatementRedaction &redaction, const Identifier &name, QueryLocation value_location) {
	if (name == "encryption_key" || name == "encryption_config") {
		redaction.AddSpan(value_location);
	}
}

} // namespace duckdb
