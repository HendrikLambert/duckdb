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

	const uint8_t body[] = {'a', 0, 0xff};
	auto get = sessions[0].CreateRequest(HTTPMethod::GET_REQUEST, "http://example.com");
	auto post = sessions[1].CreateRequest(HTTPMethod::POST_REQUEST, "https://example.com");
	auto patch = sessions[1].CreateRequest(HTTPMethod::PATCH_REQUEST, "https://example.com");
	REQUIRE(get);
	REQUIRE(post);
	REQUIRE(patch);
	REQUIRE(&post.SetBody(body, sizeof(body)).SetBody(nullptr, 0) == &post);
	REQUIRE(&patch.SetBody(body, sizeof(body)).SetBody(nullptr, 0) == &patch);

	auto headers = post.GetHeaders();
	headers.Set("X-Test", "first");
	auto saved_value = post.GetHeaders().Get("X-Test");
	headers.Set("X-Test", "second");
	REQUIRE(saved_value.value() == "first");
}
