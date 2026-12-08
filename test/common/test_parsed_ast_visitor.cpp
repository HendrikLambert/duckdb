#include "catch.hpp"
#include "duckdb/parser/expression/constant_expression.hpp"
#include "duckdb/parser/expression/function_expression.hpp"
#include "duckdb/parser/parsed_ast_visitor.hpp"
#include "duckdb/parser/parser.hpp"

using namespace duckdb;

namespace {
class RecordingParsedASTVisitor : public ParsedASTVisitor {
public:
	duckdb::vector<string> events;
	bool prune_g = false;

protected:
	using ParsedASTVisitor::Visit;

	void Visit(const FunctionArgument &argument) override {
		if (argument.HasName()) {
			events.push_back(argument.GetName().GetIdentifierName());
		}
		VisitChildren(argument);
	}

	void Visit(const FunctionExpression &expr) override {
		const auto &name = expr.FunctionName().GetIdentifierName();
		events.push_back(name);
		if (prune_g && name == "g") {
			return;
		}
		auto parent = scope;
		scope = name;
		ParsedASTVisitor::Visit(expr);
		scope = parent;
	}

	void Visit(const ConstantExpression &expr) override {
		events.push_back(scope + ":" + expr.GetLiteral().text);
	}

	void VisitUnsupported(const char *site) override {
		events.emplace_back(site);
	}

private:
	string scope;
};
} // namespace

TEST_CASE("ParsedASTVisitor walks function expressions", "[parsed_ast_visitor]") {
	auto parser = Parser::GetBuiltinParser();
	RecordingParsedASTVisitor visitor;

	SECTION("Nested functions restore the enclosing scope for siblings") {
		visitor.Walk(*parser.ParseSingleExpression("f(g(1), k := 2)"));
		REQUIRE(visitor.events == duckdb::vector<string> {"f", "g", "g:1", "k", "f:2"});
	}
	SECTION("Pruning hides descendants but not siblings") {
		visitor.prune_g = true;
		visitor.Walk(*parser.ParseSingleExpression("f(g(1), 2)"));
		REQUIRE(visitor.events == duckdb::vector<string> {"f", "g", "f:2"});
	}
	SECTION("Filter and order expressions precede arguments") {
		visitor.Walk(*parser.ParseSingleExpression("f(1 ORDER BY 2, 3) FILTER (WHERE true)"));
		REQUIRE(visitor.events == duckdb::vector<string> {"f", "f:true", "f:2", "f:3", "f:1"});
	}
	SECTION("An unsupported cast skips its operand but not the next argument") {
		visitor.Walk(*parser.ParseSingleExpression("f(CAST(1 AS INTEGER), 2)"));
		REQUIRE(visitor.events == duckdb::vector<string> {"f", "ParsedExpression", "f:2"});
	}
	SECTION("Absent order modifier and missing argument expression") {
		duckdb::vector<FunctionArgument> arguments;
		arguments.emplace_back(nullptr);
		arguments.emplace_back(parser.ParseSingleExpression("2"));
		FunctionExpression expr("f", std::move(arguments));
		expr.OrderByMutable().reset();
		visitor.Walk(expr);
		REQUIRE(visitor.events == duckdb::vector<string> {"f", "FunctionArgument.expression", "f:2"});
	}
}
