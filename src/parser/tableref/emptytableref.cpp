#include "duckdb/parser/tableref/emptytableref.hpp"

#include "duckdb/parser/parsed_ast_visitor.hpp"

namespace duckdb {

void EmptyTableRef::AcceptVisitor(ParsedASTVisitor &visitor) const {
	visitor.Dispatch(*this);
}

void EmptyTableRef::VisitChildren(ParsedASTVisitor &visitor) const {
	TableRef::VisitChildren(visitor);
}

string EmptyTableRef::ToString() const {
	return "";
}

bool EmptyTableRef::Equals(const TableRef &other) const {
	return TableRef::Equals(other);
}

unique_ptr<TableRef> EmptyTableRef::Copy() {
	auto copy = make_uniq<EmptyTableRef>();
	CopyProperties(*copy);
	return std::move(copy);
}

} // namespace duckdb
