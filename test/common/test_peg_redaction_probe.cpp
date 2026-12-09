#include "catch.hpp"
#include "duckdb/parser/parser.hpp"
#include "duckdb/parser/peg/compiled_grammar.hpp"
#include "duckdb/parser/peg/peg_redaction_probe.hpp"
#include "duckdb/parser/statement/attach_statement.hpp"

using namespace duckdb;

TEST_CASE("PEG operand ranges index the original multi-statement input", "[peg_redaction_probe]") {
	const string key = "CAST(concat($tag$dummy$tag$, 'it''s') AS VARCHAR)";
	const string config = "{footer_key_value: 'dummy'}";
	const string prefix =
	    "SELECT 'dummy' AS encryption_key;\n-- attach next\nATTACH\xC2\xA0'dummy.db' (ENCRYPTION_KEY ";
	const string middle = " /*keep*/);\n SELECT * FROM (SELECT * FROM read_parquet('dummy', encryption_config := ";
	const string suffix = " /*keep*/)) t;";
	auto sql = prefix + key + middle + config + suffix;
	auto parser = Parser::GetBuiltinParser();
	auto probe = parser.ParseQueryWithRedactionProbe(sql);
	REQUIRE(probe.status == PEGRedactionStatus::LIMITED_POLICY);
	REQUIRE(probe.ranges.size() == 2);
	CHECK(probe.ranges[0] == QueryLocation(prefix.size(), key.size()));
	CHECK(probe.ranges[1] == QueryLocation(prefix.size() + key.size() + middle.size(), config.size()));
	CHECK(probe.masked == prefix + "[REDACTED]" + middle + "[REDACTED]" + suffix);
	CHECK(sql == prefix + key + middle + config + suffix);
	REQUIRE(parser.statements.size() == 3);
}

TEST_CASE("PEG policy distinguishes option and argument owners", "[peg_redaction_probe]") {
	const string sql = "CREATE SECRET s (TYPE dummy, arbitrary 'du''mmy'); "
	                   "COPY t TO 'dummy' (encryption_config {footer_key_value: 'dummy'}); "
	                   "PRAGMA add_parquet_key('dummy', 'dum'\n'my'); PRAGMA add_parquet_key = 'dummy'; "
	                   "SELECT * FROM read_parquet(other(encryption_config := 'dummy')); "
	                   "SELECT 'add_parquet_key', encryption_config FROM t; SELECT 'dummy'.lower();";
	auto parser = Parser::GetBuiltinParser();
	auto probe = parser.ParseQueryWithRedactionProbe(sql);
	REQUIRE(probe.status == PEGRedactionStatus::LIMITED_POLICY);
	CHECK(probe.masked == "CREATE SECRET s (TYPE [REDACTED], arbitrary [REDACTED]); "
	                      "COPY t TO 'dummy' (encryption_config [REDACTED]); "
	                      "PRAGMA add_parquet_key('dummy', [REDACTED]); PRAGMA add_parquet_key = 'dummy'; "
	                      "SELECT * FROM read_parquet(other(encryption_config := 'dummy')); "
	                      "SELECT 'add_parquet_key', encryption_config FROM t; SELECT 'dummy'.lower();");
}

TEST_CASE("PEG probe selects Parquet operands across call and export syntax", "[peg_redaction_probe]") {
	string prefix;
	string suffix = ");";
	SECTION("CALL") {
		prefix = "CALL read_parquet('dummy', encryption_config := ";
	}
	SECTION("Qualified scan synonym") {
		prefix = "SELECT * FROM main.PaRqUeT_ScAn('dummy', encryption_config => ";
	}
	SECTION("Scalar call with a separate ordering expression") {
		prefix = "SELECT read_parquet('dummy', encryption_config => ";
		suffix = " ORDER BY other(encryption_config := 'dummy'));";
	}
	SECTION("EXPORT") {
		prefix = "EXPORT DATABASE 'dummy' (FORMAT parquet, ENCRYPTION_CONFIG ";
	}
	const string value = "{footer_key_value:'dummy', metadata:'é'}";
	auto parser = Parser::GetBuiltinParser();
	auto result = parser.ParseQueryWithRedactionProbe(prefix + value + suffix);
	CHECK(result.status == PEGRedactionStatus::LIMITED_POLICY);
	CHECK(result.masked == prefix + "[REDACTED]" + suffix);
	REQUIRE(result.ranges.size() == 1);
	CHECK(result.ranges[0] == QueryLocation(prefix.size(), value.size()));
}

TEST_CASE("PEG probe leaves decoded ATTACH values unchanged", "[peg_redaction_probe]") {
	const string sql = "ATTACH 'x' (\"EnCrYpTiOn_KeY\" 'du''mmy')";
	auto normal = Parser::GetBuiltinParser();
	normal.ParseQuery(sql);
	auto observed = Parser::GetBuiltinParser();
	auto probe = observed.ParseQueryWithRedactionProbe(sql);
	REQUIRE(probe.masked == "ATTACH 'x' (\"EnCrYpTiOn_KeY\" [REDACTED])");
	for (Parser &parser : {std::ref(normal), std::ref(observed)}) {
		REQUIRE(parser.statements.size() == 1);
		auto &stmt = parser.statements[0]->Cast<AttachStatement>();
		CHECK(stmt.query == sql);
		CHECK(stmt.info->options.at("encryption_key").GetValue<string>() == "du'mmy");
	}
}

TEST_CASE("Nested PEG selections coalesce into the outer operand", "[peg_redaction_probe]") {
	const string key = "read_parquet('dummy', encryption_config => {footer_key_value: 'dummy'})";
	const string prefix = "ATTACH 'dummy' (ENCRYPTION_KEY ";
	auto parser = Parser::GetBuiltinParser();
	auto result = parser.ParseQueryWithRedactionProbe(prefix + key + ")");
	REQUIRE(result.status == PEGRedactionStatus::LIMITED_POLICY);
	REQUIRE(result.ranges.size() == 1);
	CHECK(result.ranges.front() == QueryLocation(prefix.size(), key.size()));
	CHECK(result.masked == prefix + "[REDACTED])");
}

TEST_CASE("PEG probe discards partial results and rejects unsupported parsers", "[peg_redaction_probe]") {
	auto options = ParserOptions::Builtin();
	auto expected = PEGRedactionStatus::PARSE_FAILED;
	string sql = "ATTACH 'x' (ENCRYPTION_KEY 'dummy'); ";
	SECTION("Unparsable tail") {
		sql += "SELECT ) 'tail'";
	}
	SECTION("Unterminated string") {
		sql += "SELECT 'tail";
	}
	SECTION("Recognized option with no value range") {
		sql += "ATTACH 'tail' (ENCRYPTION_KEY)";
		expected = PEGRedactionStatus::UNCERTAIN_RANGE;
	}
	SECTION("Comparison syntax interpreted as a named argument by the binder") {
		sql += "SELECT * FROM read_parquet('dummy', encryption_config = {footer_key_value: 'dummy'})";
		expected = PEGRedactionStatus::UNCERTAIN_RANGE;
	}
	SECTION("Comparison in CALL") {
		sql += "CALL read_parquet('dummy', encryption_config = {footer_key_value: 'dummy'})";
		expected = PEGRedactionStatus::UNCERTAIN_RANGE;
	}
	SECTION("Parquet dot method after a recognized option") {
		auto method = GENERATE(string("read_parquet"), string("parquet_scan"));
		sql += "SELECT 'dummy'." + method + "(encryption_config := {footer_key_value:'dummy'})";
		expected = PEGRedactionStatus::UNCERTAIN_RANGE;
	}
	SECTION("Key pragma with extra argument") {
		sql += "PRAGMA add_parquet_key('dummy', 'dummy', 'dummy')";
		expected = PEGRedactionStatus::UNCERTAIN_RANGE;
	}
	SECTION("Passthrough") {
		options.match_only = true;
		expected = PEGRedactionStatus::UNSUPPORTED_PARSER;
	}
	SECTION("A different grammar instance with the same built-in rule IDs") {
		options.compiled_grammar = CompiledGrammar::Create();
		expected = PEGRedactionStatus::UNSUPPORTED_PARSER;
	}
	Parser parser(options);
	auto probe = parser.ParseQueryWithRedactionProbe(sql);
	REQUIRE(probe.status == expected);
	CHECK(probe.masked == "[REDACTED]");
	CHECK(probe.ranges.empty());
}
