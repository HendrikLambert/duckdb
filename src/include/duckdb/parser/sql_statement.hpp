//===----------------------------------------------------------------------===//
//                         DuckDB
//
// duckdb/parser/sql_statement.hpp
//
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/identifier.hpp"
#include "duckdb/common/enums/statement_type.hpp"
#include "duckdb/common/exception.hpp"
#include "duckdb/common/printer.hpp"
#include "duckdb/common/named_parameter_map.hpp"
#include "duckdb/common/query_location.hpp"

namespace duckdb {

struct StatementRedaction {
	//! Start of the query slice in the full parser input, including any leading trivia
	optional_idx statement_start;
	//! Sensitive operand ranges in that same input's byte coordinates
	vector<QueryLocation> spans;
	//! Mask the whole query instead of applying source ranges
	bool redact_statement = false;

	void AddSpan(QueryLocation location) {
		spans.push_back(location);
	}
};

//! SQLStatement is the base class of any type of SQL statement.
class SQLStatement {
public:
	static constexpr const StatementType TYPE = StatementType::INVALID_STATEMENT;

public:
	explicit SQLStatement(StatementType type) : type(type) {
	}
	virtual ~SQLStatement() {
	}

	//! The statement type
	StatementType type;
	//! The source location of the statement within the query string
	QueryLocation stmt_location = QueryLocation(0, 0);
	//! The map of named parameter to param index
	identifier_map_t<idx_t> named_param_map;
	//! Whether the statement contains any anonymous (? or $N) parameters
	bool has_anonymous_parameters = false;
	//! The query text that corresponds to this SQL statement
	string query;
	//! Source-only metadata paired with query, not with regenerated SQL or the serialized AST
	StatementRedaction redaction;

	//! Keep the original query and its redaction policy together when replacing a statement
	void MoveQueryFrom(SQLStatement &source);
	//! Return a copy of query masking the collected operands, not a general-purpose SQL sanitizer
	DUCKDB_API string GetRedactedQuery() const;

protected:
	SQLStatement(const SQLStatement &other) = default;

public:
	virtual string ToString() const = 0;
	//! Create a copy of this SelectStatement
	DUCKDB_API virtual unique_ptr<SQLStatement> Copy() const = 0;

public:
public:
	template <class TARGET>
	TARGET &Cast() {
		if (type != TARGET::TYPE && TARGET::TYPE != StatementType::INVALID_STATEMENT) {
			InternalException::Throw("Failed to cast statement to type - statement type mismatch");
		}
		return reinterpret_cast<TARGET &>(*this);
	}

	template <class TARGET>
	const TARGET &Cast() const {
		if (type != TARGET::TYPE && TARGET::TYPE != StatementType::INVALID_STATEMENT) {
			InternalException::Throw("Failed to cast statement to type - statement type mismatch");
		}
		return reinterpret_cast<const TARGET &>(*this);
	}
};
} // namespace duckdb
