#include "duckdb/parser/sql_statement.hpp"

#include "duckdb/parser/parsed_ast_visitor.hpp"

namespace duckdb {

void SQLStatement::AcceptVisitor(ParsedASTVisitor &visitor) const {
	visitor.Unsupported("SQLStatement");
}

} // namespace duckdb
