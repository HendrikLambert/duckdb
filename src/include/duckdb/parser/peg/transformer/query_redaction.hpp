//===----------------------------------------------------------------------===//
//                         DuckDB
//
// duckdb/parser/peg/transformer/query_redaction.hpp
//
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/vector.hpp"

namespace duckdb {

class FunctionArgument;
struct GenericCopyOption;
struct QualifiedName;
struct StatementRedaction;

//! Collects the source ranges of sensitive query operands, without changing their values.
struct QueryRedaction {
	static void AttachOptions(StatementRedaction &redaction, const vector<GenericCopyOption> &options);
	static void CopyOptions(StatementRedaction &redaction, const vector<GenericCopyOption> &options);
	static void SecretOptions(StatementRedaction &redaction, const vector<GenericCopyOption> &options);
	static void TableFunction(StatementRedaction &redaction, const QualifiedName &callee,
	                          const vector<FunctionArgument> &arguments);
};

} // namespace duckdb
