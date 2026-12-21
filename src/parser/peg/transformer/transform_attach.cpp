#include "duckdb/common/static_string_table.hpp"
#include "duckdb/parser/peg/ast/generic_copy_option.hpp"
#include "duckdb/parser/statement/attach_statement.hpp"
#include "duckdb/parser/peg/transformer/peg_transformer.hpp"

namespace duckdb {

void PEGTransformerFactory::RedactAttachOptions(PEGTransformer &transformer, const vector<GenericCopyOption> &options) {
	static constexpr const char *const CREDENTIAL_OPTIONS[] = {"encryption_key", "client_secret", "token",
	                                                           "refresh_token",  "credential",    "extra_http_headers",
	                                                           "api_key",        "bearer_token"};
	const StaticStringSet credential_options(CREDENTIAL_OPTIONS);
	for (const auto &option : options) {
		if (credential_options.Contains(option.name)) {
			transformer.redaction.AddSpan(option.value_location);
		}
	}
}

unique_ptr<SQLStatement> PEGTransformerFactory::TransformAttachStatement(
    PEGTransformer &transformer, const optional<bool> &or_replace, const optional<bool> &if_not_exists,
    const bool &has_result, unique_ptr<ParsedExpression> database_path, const optional<Identifier> &attach_alias,
    const optional<vector<GenericCopyOption>> &attach_options) {
	auto result = make_uniq<AttachStatement>();
	auto info = make_uniq<AttachInfo>();

	if (or_replace && if_not_exists) {
		throw ParserException("Cannot specify both OR REPLACE and IF NOT EXISTS at the same time");
	}

	if (or_replace) {
		info->on_conflict = OnCreateConflict::REPLACE_ON_CONFLICT;
	} else if (if_not_exists) {
		info->on_conflict = OnCreateConflict::IGNORE_ON_CONFLICT;
	} else {
		info->on_conflict = OnCreateConflict::ERROR_ON_CONFLICT;
	}

	info->parsed_path = std::move(database_path);
	if (attach_alias) {
		info->name = Identifier(*attach_alias);
	}
	result->info = std::move(info);
	if (!attach_options) {
		return std::move(result);
	}

	RedactAttachOptions(transformer, *attach_options);
	auto &attach_info = *result->info;
	SplitGenericOptions(*attach_options, attach_info.parsed_options, attach_info.options, "ATTACH");
	return std::move(result);
}

Identifier PEGTransformerFactory::TransformAttachAlias(PEGTransformer &transformer, const Identifier &col_id) {
	VerifyNonEmptyName(col_id, "database");
	return Identifier(col_id);
}

vector<GenericCopyOption>
PEGTransformerFactory::TransformAttachOptions(PEGTransformer &transformer,
                                              const vector<GenericCopyOption> &generic_copy_option_list) {
	return generic_copy_option_list;
}

unique_ptr<ParsedExpression> PEGTransformerFactory::TransformDatabasePath(PEGTransformer &transformer,
                                                                          unique_ptr<ParsedExpression> expression) {
	return expression;
}

} // namespace duckdb
