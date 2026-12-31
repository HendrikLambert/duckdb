# HTTP C API handoff

## Where we are

Done in the C API: headers, sessions, requests, responses, retry budgets, auth providers and statistics.

**Next: the transport provider.** The spec is ready (`provider.yaml` and the last four functions in `response.yaml`), the code isn't. 19 functions are still stubs in `capi_v2_stubs.cpp`. Plan:
1. Create and register a provider, its options and the three callbacks, with a status, headers and errors in the response.
2. Streaming the body, stopping early and the statistics a transport reports. If it doesn't report the received bytes, DuckDB should count the delivered ones.

The last commit is a WIP commit. It also has the C API tests, the generated files and the `CMakeLists.txt` changes, which should end up in a final commit of their own.

**Working on it**
- Change the YAML in `api_spec/v2/http`, then run `./scripts/capi_v2_regen.sh`. Don't edit the generated files. Delete `api_spec/uv.lock` afterwards.
- Run the tests with `build/reldebug/test/unittest "[capi_v2]"` and `"[http]"`.
- The httpfs changes are in patches 0004 and 0005 in `.github/patches/extensions/httpfs`.
- `proposal.md` has the design for splitting auth from transport. Remove it and this file before a PR.

**Not tested:** a real S3 server, Linux, Windows, WASM and the other extensions.

**Later**
- S3 through the C API can't renew credentials during a read, because creating a secret needs a connection.
- httpfs: if switching a client to other settings fails, it still thinks it has the old ones. Nothing runs into this today.

## Open questions

### File access checks for file systems with their own paths

**Problem:** every HTTP request is checked against the file access settings (`HTTPUtil::ExecuteRequest`). A session from the C API has no other path, so the request URL is checked. For `s3://bucket/key` that is the wrong one: the user allowed or blocked the `s3://` path, not the `https://` URL behind it.

Native code sets `HTTPParams::access_path` to the original path (S3 and `hf://` in httpfs). The C API has no equivalent, and letting the caller pass that path would let it choose what is checked.

**Idea:** create the session from the VFS, for a file operation such as open or glob. The `FileSystem` functions check that path before they call the file system, so requests of that session don't need another one. The caller never names the path itself.

**To work out:**
- Needs the file system provider API.
- Checks that depend on how a session was created may be easy to get wrong.
- Sessions created any other way keep checking the URL.

### Auth providers without a connection

DuckDB creates some HTTP sessions without a connection, for example to download an extension. A C API context always needs one, so a C auth provider with a `prepare` callback fails for those sessions with a clear error. Until this is fixed, such a provider shouldn't be made the default.

[#30508](https://github.com/duckdb/duckdb/pull/30508) adds a C API context for just the database. Once it's merged, pass that context to `prepare` instead of throwing (`CV2CallbackHTTPAuthProvider::Prepare` in `capi_v2_http.cpp`).

## Possible cleanups

- `PostRequestInfo::send_post_as_get_request` can now be removed, as it's no longer used anywhere.
