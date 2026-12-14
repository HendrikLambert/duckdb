#include "duckdb/parser/sql_statement.hpp"
#include "duckdb/common/pair.hpp"

#include <algorithm>

namespace duckdb {

void SQLStatement::MoveQueryFrom(SQLStatement &source) {
	query = std::move(source.query);
	redaction = std::move(source.redaction);
}

string SQLStatement::GetRedactedQuery() const {
	static constexpr char MARKER[] = "[REDACTED]";
	if (redaction.redact_statement) {
		return MARKER;
	}
	if (redaction.spans.empty()) {
		return query;
	}
	if (!redaction.statement_start.IsValid()) {
		return MARKER;
	}

	// Validate every range against the paired slice before copying any source text.
	const auto statement_start = redaction.statement_start.GetIndex();
	vector<pair<idx_t, idx_t>> ranges;
	ranges.reserve(redaction.spans.size());
	for (const auto &span : redaction.spans) {
		// A missing or empty range, or one starting before this statement, cannot identify what to redact.
		if (!span.IsValid() || span.length == 0 || span.offset < statement_start) {
			return MARKER;
		}
		auto start = span.offset - statement_start;
		// A range starting or ending past this query slice cannot be applied safely, so mask the whole statement.
		if (start > query.size() || span.length > query.size() - start) {
			return MARKER;
		}
		ranges.emplace_back(start, start + span.length);
	}

	std::sort(ranges.begin(), ranges.end());
	string result;
	idx_t cursor = 0;
	for (const auto &range : ranges) {
		// An overlapping range extends the previous mask instead of emitting another one.
		if (range.first >= cursor) {
			result.append(query, cursor, range.first - cursor);
			result += MARKER;
		}
		cursor = MaxValue(cursor, range.second);
	}
	result.append(query, cursor, string::npos);
	return result;
}

} // namespace duckdb
