#include "duckdb/parser/group_by_node.hpp"

#include "duckdb/parser/parsed_ast_visitor.hpp"

namespace duckdb {

void GroupByNode::AcceptVisitor(ParsedASTVisitor &visitor) const {
	visitor.Dispatch(*this);
}

void GroupByNode::VisitChildren(ParsedASTVisitor &visitor) const {
	for (const auto &expression : group_expressions) {
		if (!expression) {
			visitor.Unsupported("GroupByNode.group_expressions");
			continue;
		}
		visitor.Walk(*expression);
	}
}

} // namespace duckdb
