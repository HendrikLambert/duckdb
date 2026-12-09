#pragma once

#include "duckdb/common/query_location.hpp"
#include "duckdb/common/string.hpp"
#include "duckdb/common/vector.hpp"

namespace duckdb {

class ParseResult;

enum class PEGRedactionStatus : uint8_t { LIMITED_POLICY, UNSUPPORTED_PARSER, PARSE_FAILED, UNCERTAIN_RANGE };

struct PEGRedactionResult {
	PEGRedactionStatus status;
	string masked;
	vector<QueryLocation> ranges;
};

//! Internal probe for a few syntactic roles in the built-in grammar, not a logging policy.
class PEGRedactionCollector {
	friend class Parser;
	friend class PEGTransformerFactory;

private:
	//! The root is borrowed only for this call. Offsets index the full normalized input, not statement->query.
	void Collect(const ParseResult &root, idx_t statement_start, idx_t statement_end);
	PEGRedactionResult Mask(const string &original);
	static PEGRedactionResult Fallback(PEGRedactionStatus status);

private:
	vector<QueryLocation> ranges;
	bool uncertain = false;
};

} // namespace duckdb
