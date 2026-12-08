#include "catch.hpp"
#include "duckdb/parser/expression/columnref_expression.hpp"
#include "duckdb/parser/expression/constant_expression.hpp"
#include "duckdb/parser/expression/function_expression.hpp"
#include "duckdb/parser/expression/pattern_expression.hpp"
#include "duckdb/parser/expression/subquery_expression.hpp"
#include "duckdb/parser/parsed_ast_visitor.hpp"
#include "duckdb/parser/parser.hpp"
#include "duckdb/parser/query_node/select_node.hpp"
#include "duckdb/parser/statement/select_statement.hpp"
#include "duckdb/parser/tableref/basetableref.hpp"
#include "duckdb/parser/tableref/emptytableref.hpp"
#include "duckdb/parser/tableref/match_recognize_ref.hpp"

using namespace duckdb;

namespace {
class LiteralVisitor : public ParsedASTVisitor {
public:
	duckdb::vector<string> literals;

protected:
	using ParsedASTVisitor::Visit;
	void Visit(const ConstantExpression &node) override {
		literals.push_back(node.GetLiteral().text);
	}
};

class RecordingParsedASTVisitor : public ParsedASTVisitor {
public:
	duckdb::vector<string> events;
	bool prune_g = false;

protected:
	using ParsedASTVisitor::Visit;

	void Visit(const EmptyTableRef &node) override {
		events.emplace_back("empty");
		ParsedASTVisitor::Visit(node);
	}

	void Visit(const BaseTableRef &node) override {
		events.push_back(node.Table().GetIdentifierName());
		ParsedASTVisitor::Visit(node);
	}

	void Visit(const FunctionExpression &node) override {
		const auto &name = node.FunctionName().GetIdentifierName();
		events.push_back(name);
		if (prune_g && name == "g") {
			return;
		}
		auto parent = scope;
		scope = name;
		ParsedASTVisitor::Visit(node);
		scope = parent;
	}

	void Visit(const FunctionArgument &node) override {
		events.emplace_back("arg");
		auto parent = scope;
		if (node.HasName()) {
			scope += "." + node.GetName().GetIdentifierName();
		}
		node.VisitChildren(*this);
		scope = parent;
	}

	void Visit(const OrderModifier &node) override {
		events.emplace_back("order");
		ParsedASTVisitor::Visit(node);
	}

	void Visit(const OrderByNode &node) override {
		events.emplace_back("key");
		ParsedASTVisitor::Visit(node);
	}

	void Visit(const ConstantExpression &node) override {
		events.push_back(scope + ":" + node.GetLiteral().text);
		ParsedASTVisitor::Visit(node);
	}

	void Visit(const ConcatenationExpression &node) override {
		events.emplace_back("concat");
		ParsedASTVisitor::Visit(node);
	}

	void Visit(const QuantifiedExpression &node) override {
		events.emplace_back("quant");
		ParsedASTVisitor::Visit(node);
	}

	void Visit(const AlternationExpression &node) override {
		events.emplace_back("alt");
		ParsedASTVisitor::Visit(node);
	}

	void Visit(const AnchorExpression &node) override {
		events.emplace_back(node.at_end ? "$" : "^");
		ParsedASTVisitor::Visit(node);
	}

	void Visit(const ColumnRefExpression &node) override {
		events.push_back(node.ColumnNames().back().GetIdentifierName());
		ParsedASTVisitor::Visit(node);
	}

	void VisitUnsupported(const char *site) override {
		events.emplace_back(site);
	}

	string scope;
};

class SelectScopeVisitor : public RecordingParsedASTVisitor {
public:
	bool prune_nested = false;

protected:
	using RecordingParsedASTVisitor::Visit;

	void Visit(const SelectNode &node) override {
		if (prune_nested && !scope.empty()) {
			events.emplace_back("pruned");
			return;
		}
		scope += ">";
		ParsedASTVisitor::Visit(node);
		scope.pop_back();
	}
};
} // namespace

TEST_CASE("Default parsed AST callbacks reach literals in visit order", "[parsed_ast_visitor]") {
	auto parser = Parser::GetBuiltinParser();
	LiteralVisitor visitor;
	visitor.Walk(*parser.ParseSingleExpression("f(g(1), 2 ORDER BY 3, 4)"));
	REQUIRE(visitor.literals == duckdb::vector<string> {"3", "4", "1", "2"});
}

TEST_CASE("Parsed AST visitor walks a function in context", "[parsed_ast_visitor]") {
	auto parser = Parser::GetBuiltinParser();
	RecordingParsedASTVisitor visitor;

	SECTION("Nested functions restore the enclosing scope for named arguments") {
		visitor.Walk(*parser.ParseSingleExpression("f(g(1), k := 2, n := 3)"));
		REQUIRE(visitor.events == duckdb::vector<string> {"f", "order", "arg", "g", "order", "arg", "g:1", "arg",
		                                                  "f.k:2", "arg", "f.n:3"});
	}
	SECTION("Pruning hides descendants but not siblings") {
		visitor.prune_g = true;
		visitor.Walk(*parser.ParseSingleExpression("f(g(1), 2)"));
		REQUIRE(visitor.events == duckdb::vector<string> {"f", "order", "arg", "g", "arg", "f:2"});
	}
	SECTION("Filter and order keys precede arguments") {
		visitor.Walk(*parser.ParseSingleExpression("f(1 ORDER BY 2, 3) FILTER (WHERE true)"));
		REQUIRE(visitor.events ==
		        duckdb::vector<string> {"f", "f:true", "order", "key", "f:2", "key", "f:3", "arg", "f:1"});
	}
	SECTION("An unsupported cast skips its operand but not the next argument") {
		visitor.Walk(*parser.ParseSingleExpression("f(CAST(1 AS INTEGER), 2)"));
		REQUIRE(visitor.events == duckdb::vector<string> {"f", "order", "arg", "ParsedExpression", "arg", "f:2"});
	}
	SECTION("Absent filter and order are optional but each argument needs an expression") {
		auto root = parser.ParseSingleExpression("f(1, 2)");
		auto &fn = root->Cast<FunctionExpression>();
		fn.OrderByMutable().reset();
		fn.GetArgumentsMutable()[0].GetExpressionMutable().reset();
		visitor.Walk(*root);
		REQUIRE(visitor.events == duckdb::vector<string> {"f", "arg", "FunctionArgument.expression", "arg", "f:2"});
	}
	SECTION("An unsupported limit reached through its base reports the modifier root") {
		LimitModifier limit;
		const ResultModifier &modifier = limit;
		visitor.Walk(modifier);
		REQUIRE(visitor.events == duckdb::vector<string> {"ResultModifier"});
	}
	SECTION("An order modifier reached through its base continues past a missing key") {
		auto root = parser.ParseSingleExpression("f(1 ORDER BY 2, 3)");
		auto &order = *root->Cast<FunctionExpression>().OrderByMutable();
		order.orders[0].expression.reset();
		const ResultModifier &modifier = order;
		visitor.Walk(modifier);
		REQUIRE(visitor.events == duckdb::vector<string> {"order", "key", "OrderByNode.expression", "key", ":3"});
	}
}

TEST_CASE("Parsed AST visitor walks inherited and local SELECT children once", "[parsed_ast_visitor]") {
	auto parser = Parser::GetBuiltinParser();
	parser.ParseQuery("WITH z AS (SELECT 11), a AS (SELECT 12) "
	                  "SELECT f(21 ORDER BY 22), projected FROM t WHERE filtered "
	                  "GROUP BY GROUPING SETS ((g1, g2), (g1)) HAVING h QUALIFY q ORDER BY sorted");
	const SQLStatement &statement = *parser.statements.at(0);
	RecordingParsedASTVisitor visitor;
	visitor.Walk(statement);
	REQUIRE(visitor.events == duckdb::vector<string> {":11", "empty",    ":12", "empty", "order", "key",  "sorted",
	                                                  "f",   "order",    "key", "f:22",  "arg",   "f:21", "projected",
	                                                  "t",   "filtered", "g1",  "g2",    "h",     "q"});
}

TEST_CASE("Parsed AST visitor continues past unsupported statement, query and table roots", "[parsed_ast_visitor]") {
	auto parser = Parser::GetBuiltinParser();
	parser.ParseQuery("DROP TABLE t; WITH c AS (SELECT 1 UNION SELECT 2) SELECT 3 FROM a JOIN b ON true WHERE 4");
	RecordingParsedASTVisitor visitor;
	for (const auto &statement : parser.statements) {
		visitor.Walk(*statement);
	}
	REQUIRE(visitor.events == duckdb::vector<string> {"SQLStatement", "QueryNode", ":3", "TableRef", ":4"});
}

TEST_CASE("Parsed AST visitor enters and prunes subqueries in context", "[parsed_ast_visitor]") {
	auto parser = Parser::GetBuiltinParser();
	parser.ParseQuery("SELECT 31 = ANY(WITH c AS (SELECT 41) SELECT 42 ORDER BY 43), 32");
	const SQLStatement &statement = *parser.statements.at(0);
	SelectScopeVisitor visitor;
	SECTION("ANY compares in the outer scope and returns to it for the next projection") {
		visitor.Walk(statement);
		REQUIRE(visitor.events == duckdb::vector<string> {">:31", ">>>:41", "empty", "order", "key", ">>:43", ">>:42",
		                                                  "empty", ">:32", "empty"});
	}
	SECTION("Pruning a nested SELECT skips its CTE and modifiers too") {
		visitor.prune_nested = true;
		visitor.Walk(statement);
		REQUIRE(visitor.events == duckdb::vector<string> {">:31", "pruned", ">:32", "empty"});
	}
}

TEST_CASE("Parsed AST visitor walks CTE keys and aggregates before the query", "[parsed_ast_visitor]") {
	auto parser = Parser::GetBuiltinParser();
	parser.ParseQuery("WITH c AS (SELECT 3) SELECT EXISTS (SELECT 4), (SELECT 5)");
	auto &statement = *parser.statements.at(0);
	auto &cte = *statement.Cast<SelectStatement>().node->cte_map.map.at("c");
	cte.key_targets.push_back(parser.ParseSingleExpression("1"));
	cte.payload_aggregates.push_back(parser.ParseSingleExpression("2"));
	RecordingParsedASTVisitor visitor;
	visitor.Walk(statement);
	REQUIRE(visitor.events ==
	        duckdb::vector<string> {":1", ":2", ":3", "empty", ":4", "empty", ":5", "empty", "empty"});
}

TEST_CASE("Parsed AST visitor continues past missing and deferred SELECT children", "[parsed_ast_visitor]") {
	auto parser = Parser::GetBuiltinParser();
	parser.ParseQuery("SELECT 0, 1 = ANY(SELECT 2), 3 FROM t AT (VERSION => 4) TABLESAMPLE SYSTEM (10%) "
	                  "WHERE kept USING SAMPLE 10%");
	auto &statement = *parser.statements.at(0);
	auto &select = statement.Cast<SelectStatement>().node->Cast<SelectNode>();
	RecordingParsedASTVisitor visitor;
	SECTION("A null projection slot is reported without skipping its siblings") {
		select.select_list[0].reset();
		select.select_list[1]->Cast<SubqueryExpression>().GetChildMutable().reset();
		visitor.Walk(statement);
		REQUIRE(visitor.events == duckdb::vector<string> {"SelectNode.select_list", "SubqueryExpression.child", ":2",
		                                                  "empty", ":3", "t", "TableRef.sample",
		                                                  "BaseTableRef.at_clause", "kept", "SelectNode.sample"});
	}
	SECTION("An empty projection list has no missing child") {
		select.select_list.clear();
		visitor.Walk(statement);
		REQUIRE(visitor.events ==
		        duckdb::vector<string> {"t", "TableRef.sample", "BaseTableRef.at_clause", "kept", "SelectNode.sample"});
	}
}

TEST_CASE("Parsed AST visitor distinguishes concrete pattern expressions", "[parsed_ast_visitor]") {
	auto parser = Parser::GetBuiltinParser();
	parser.ParseQuery("SELECT * FROM t MATCH_RECOGNIZE (PATTERN (^ a+ b | c d $) DEFINE a AS true)");
	const auto &select = parser.statements.at(0)->Cast<SelectStatement>().node->Cast<SelectNode>();
	const auto &match = select.from_table->Cast<MatchRecognizeRef>();
	RecordingParsedASTVisitor visitor;
	auto &pattern = *match.config->pattern;
	SECTION("Walk both branches in order") {
		visitor.Walk(pattern);
		REQUIRE(visitor.events == duckdb::vector<string> {"alt", "concat", "quant", "^", "quant", "a", "quant", "b",
		                                                  "concat", "quant", "c", "quant", "d", "quant", "$"});
	}
	SECTION("A missing left branch does not hide the right subtree") {
		REQUIRE(pattern.GetExpressionType() == ExpressionType::ALTERNATION);
		pattern.Cast<AlternationExpression>().child_left.reset();
		visitor.Walk(pattern);
		REQUIRE(visitor.events == duckdb::vector<string> {"alt", "AlternationExpression.child_left", "concat", "quant",
		                                                  "c", "quant", "d", "quant", "$"});
	}
}
