#include "duckdb/parser/parsed_ast_visitor.hpp"

#include "duckdb/common/assert.hpp"
#include "duckdb/parser/expression/columnref_expression.hpp"
#include "duckdb/parser/expression/constant_expression.hpp"
#include "duckdb/parser/expression/function_expression.hpp"
#include "duckdb/parser/expression/pattern_expression.hpp"
#include "duckdb/parser/expression/subquery_expression.hpp"
#include "duckdb/parser/query_node/select_node.hpp"
#include "duckdb/parser/result_modifier.hpp"
#include "duckdb/parser/statement/select_statement.hpp"
#include "duckdb/parser/tableref/basetableref.hpp"
#include "duckdb/parser/tableref/emptytableref.hpp"

namespace duckdb {

ParsedASTVisitor::~ParsedASTVisitor() = default;

void ParsedASTVisitor::Visit(const SelectStatement &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const SelectNode &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const CommonTableExpressionMap &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const CommonTableExpressionInfo &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const GroupByNode &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const BaseTableRef &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const EmptyTableRef &node) {
	node.VisitChildren(*this);
}

void ParsedASTVisitor::Visit(const SubqueryExpression &node) {
	node.VisitChildren(*this);
}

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
