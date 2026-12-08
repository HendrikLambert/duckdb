#include "duckdb/parser/statement/select_statement.hpp"

#include "duckdb/parser/parsed_ast_visitor.hpp"

namespace duckdb {

void SelectStatement::AcceptVisitor(ParsedASTVisitor &visitor) const {
	visitor.Dispatch(*this);
}

void SelectStatement::VisitChildren(ParsedASTVisitor &visitor) const {
	if (!node) {
		visitor.Unsupported("SelectStatement.node");
		return;
	}
	visitor.Walk(*node);
}

SelectStatement::SelectStatement(const SelectStatement &other) : SQLStatement(other), node(other.node->Copy()) {
}

unique_ptr<SQLStatement> SelectStatement::Copy() const {
	return unique_ptr<SelectStatement>(new SelectStatement(*this));
}

bool SelectStatement::Equals(const SQLStatement &other_p) const {
	if (type != other_p.type) {
		return false;
	}
	auto &other = other_p.Cast<SelectStatement>();
	return node->Equals(other.node.get());
}

string SelectStatement::ToString() const {
	return node->ToString();
}

} // namespace duckdb
