#include "catch.hpp"
#include "duckdb_cpp.hpp"

#include <vector>

namespace {

using namespace duckdb::cxx;

struct RetainedHTTPSessions {
	explicit RetainedHTTPSessions(std::vector<HTTPSession> &sessions) : sessions(sessions) {
	}
	std::vector<HTTPSession> &sessions;
};

void CreateHTTPSession(PragmaFunction::ExecInput &input) {
	auto &sessions = input.GetUserData<RetainedHTTPSessions>().sessions;
	sessions.push_back(input.GetContext().CreateHTTPSession("s3://bucket/key"));
}

} // namespace

TEST_CASE("C++ API: HTTP sessions outlive their context and connection", "[cpp_api][http_session]") {
	auto db = Instance(":memory:");
	std::vector<HTTPSession> sessions;
	{
		auto conn = db.Connect();
		auto function = PragmaFunction::Create(conn.GetFactory());
		function.SetName("cpp_create_http_session")
		    .SetExecCallback(CreateHTTPSession)
		    .SetUserData<RetainedHTTPSessions>(sessions);
		conn.Register(function);
		conn.Execute("PRAGMA cpp_create_http_session").Drain();
		sessions.push_back(conn.CreateHTTPSession({}));
	}
	REQUIRE(sessions.size() == 2);
	REQUIRE(sessions[0]);
	REQUIRE(sessions[1]);
}
