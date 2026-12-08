#include "duckdb/parser/parsed_ast_visitor.hpp"

#include "duckdb/common/assert.hpp"
#include "duckdb/parser/expression/columnref_expression.hpp"
#include "duckdb/parser/expression/constant_expression.hpp"
#include "duckdb/parser/expression/function_expression.hpp"
#include "duckdb/parser/expression/pattern_expression.hpp"
#include "duckdb/parser/result_modifier.hpp"

namespace duckdb {

ParsedASTVisitor::~ParsedASTVisitor() = default;

void ParsedASTVisitor::Visit(const FunctionExpression &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const FunctionArgument &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const ConstantExpression &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const OrderModifier &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const OrderByNode &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const ConcatenationExpression &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const QuantifiedExpression &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const AnchorExpression &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const AlternationExpression &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const ColumnRefExpression &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::VisitUnsupported(const char *site) {
	D_ASSERT(false);
}

} // namespace duckdb
