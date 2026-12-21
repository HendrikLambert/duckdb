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

struct GenericCopyOption;
class Identifier;
struct QueryLocation;
struct StatementRedaction;

//! Collects the source ranges of sensitive query operands, without changing their values.
struct QueryRedaction {
	static void AttachOptions(StatementRedaction &redaction, const vector<GenericCopyOption> &options);
	static void CopyOptions(StatementRedaction &redaction, const vector<GenericCopyOption> &options);
	static void SecretOptions(StatementRedaction &redaction, const vector<GenericCopyOption> &options);
	static void NamedValue(StatementRedaction &redaction, const Identifier &name, QueryLocation value_location);
};

} // namespace duckdb
