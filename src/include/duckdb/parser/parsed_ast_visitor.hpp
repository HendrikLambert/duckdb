//===----------------------------------------------------------------------===//
//                         DuckDB
//
// duckdb/parser/parsed_ast_visitor.hpp
//
//
//===----------------------------------------------------------------------===//

#pragma once

#include "duckdb/common/winapi.hpp"

namespace duckdb {

class AlternationExpression;
class AnchorExpression;
class ColumnRefExpression;
class ConcatenationExpression;
class ConstantExpression;
class FunctionArgument;
class FunctionExpression;
struct OrderByNode;
class OrderModifier;
class QuantifiedExpression;

class ParsedASTVisitor {
public:
	DUCKDB_API virtual ~ParsedASTVisitor();

	template <class T>
	void Walk(const T &node) {
		node.AcceptVisitor(*this);
	}

	//! AcceptVisitor supplies the concrete node type to select the callback.
	template <class T>
	void Dispatch(const T &node) {
		Visit(node);
	}

	void Unsupported(const char *site) {
		VisitUnsupported(site);
	}

protected:
	//! Each default visits the node's children. Omit recursion in an override to prune its subtree.
	DUCKDB_API virtual void Visit(const FunctionExpression &node);
	DUCKDB_API virtual void Visit(const FunctionArgument &node);
	DUCKDB_API virtual void Visit(const ConstantExpression &node);
	DUCKDB_API virtual void Visit(const OrderModifier &node);
	DUCKDB_API virtual void Visit(const OrderByNode &node);
	DUCKDB_API virtual void Visit(const ConcatenationExpression &node);
	DUCKDB_API virtual void Visit(const QuantifiedExpression &node);
	DUCKDB_API virtual void Visit(const AnchorExpression &node);
	DUCKDB_API virtual void Visit(const AlternationExpression &node);
	DUCKDB_API virtual void Visit(const ColumnRefExpression &node);

	//! The default asserts on unsupported nodes and missing required children. With assertions disabled, the walk skips
	//! that site and continues. Consumers that need a complete walk must override this to record incompleteness.
	DUCKDB_API virtual void VisitUnsupported(const char *site);
};

} // namespace duckdb
