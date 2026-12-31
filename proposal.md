# HTTP auth and transport contract

The flows below use shorthand rather than literal C signatures. Names are provisional.

## Responsibilities

| Part | Owns |
|---|---|
| Consumer | Lookup path, auth choice, request construction, corrections and renewing its own credentials |
| Core | Settings, applying HTTP options, configuration snapshots, access checks, retries, pooling and response delivery |
| Auth provider | Preparing credentials and authenticating each attempt |
| Transport provider | Private transport state, clients and sending |

Two rules keep these separate:

- The transport never sees a secret. It receives the final options and headers.
- The auth provider never writes transport configuration. It can name the secret that holds the HTTP options, and core applies them.

HTTP options are the secret keys `http_proxy`, `http_proxy_username`, `http_proxy_password`, `verify_ssl` and `extra_http_headers`. Core reads them from any secret type, since an `s3` secret can carry its own proxy. Every other key, including `bearer_token`, belongs to the auth provider.

## Provider selection

```text
register_default_auth(httpfs_auth)
register_transport(curl_transport)
```

The two registrations are independent. Each session chooses its auth:

- **default**: the auth provider registered on the database, or no auth if there is none.
- **none**: no credentials. HTTP options still apply.
- **explicit provider**: used instead of the default, never in addition to it.

A session captures both providers. Changing a registration only affects new sessions.

## Create a session

```text
create_session(context, path, secret_name?, auth, http_options) -> session
  core:      capture providers and read settings
  auth:      prepare(context, path, secret_name?)          skipped for none
               -> credential state
               -> optional secret for HTTP options
  core:      apply HTTP options over the settings
  transport: initialize(context) -> private state
  core:      freeze the configuration and return the session
```

`context` is the client's context if there is one, otherwise the database's. Core operations such as extension downloads therefore use the same path. A database context sees committed secrets only. The context is borrowed during creation and never retained for sends.

Only `prepare` and `initialize` need the context. After creation the session never reads a secret again, so it can be used from several threads and in file callbacks without a context. The transport receives the proxy, TLS and timeout options when it creates a client and for each send, and `initialize` only captures its own settings.

`path` is the path used for secret lookup, for example `s3://` or `hf://`. It can differ from the request URL. A named secret that does not exist, is out of scope or has an unsupported type is an error, not a reason to look one up by path.

### Which secret supplies the HTTP options

The first applicable rule wins. Options from different secrets are not merged.

1. The consumer's choice, either a secret or explicitly none.
2. The secret named by the auth provider.
3. The best `http` secret for the path.

An auth provider that takes credentials from a secret should also name that secret when it can carry HTTP options, so both come from one version of it.

### How core applies them

- An empty `http_proxy` is ignored. Empty proxy credentials replace the configured ones.
- `verify_ssl` replaces the configured value only when present, and must not be NULL.
- `extra_http_headers` merges over the setting per header name. It must be a map without NULL values.

### Requirements on `prepare`

- It is optional. A provider that manages its own credentials only needs `authenticate`.
- It can look up secrets. No client is leased and no core lock is held while it runs.
- HTTP requests made from it must choose their auth explicitly, otherwise they could recurse into the same provider.
- The returned state is shared by concurrent requests. It is destroyed before the provider's own data.
- Failure fails the session creation.

## Create and send a request

```text
create_request(session, method, url) -> request
  core:     capture the session snapshot and copy its default headers
  consumer: set headers, body, callbacks and an optional shared budget

send(request) -> response
  core: wait for capacity, then lease a pooled client or create one
  core: check access
  for each attempt:
    core: copy the request headers
    auth.authenticate(state, request, attempt_headers)     skipped for none
    transport.send(client, private state, request, attempt_headers, response)
      headers_ready(response) -> core -> consumer headers callback
      write(response, bytes)  -> core -> consumer callback or buffer
    core: log and classify the result
    retry admitted: charge the budget, wait, recreate the client and repeat
  core: return or destroy the client and release capacity
```

A request keeps its snapshot across sends and can outlive the session.

### Requirements on `authenticate`

- It runs once per attempt, so signatures get a fresh date.
- It can read the method, URL, headers and body. It can only change the attempt's headers.
- An `Authorization` header already on the request wins. The provider then adds no credentials.
- Removing `Authorization` from a request does not disable auth. Use auth **none** for that.
- It must not look up secrets, renew credentials or send HTTP requests, since a client is leased while it runs. It can read credentials that were renewed elsewhere, if access to them is synchronized.
- Failure is terminal. The attempt is not sent or retried.

Afterwards the transport can add missing `Host` and body-framing headers, and defaults for a missing `User-Agent` or `Content-Type`. It cannot change headers that are already set, otherwise signatures would break. A provider that signs one of these headers sets it itself.

Clients are pooled by transport configuration, not by credentials. A transport must not keep credentials from an earlier send.

## Redirects

A redirect is either followed by the transport or not followed at all. Core, consumers and auth providers never follow one themselves. In WASM the browser can follow a redirect or refuse it, but does not expose the individual hops, so native transports offer the same two choices.

The session makes that choice. When redirects are off, the transport must not contact the target. Callers cannot rely on receiving the redirect's status or `Location`, since a browser may only report that the request failed.

A followed chain is one attempt, and `authenticate` runs only before its first request. When a redirect crosses origins, the transport drops `Authorization`, `Proxy-Authorization` and `Cookie` for the rest of the chain.

## Renewing credentials

Getting new credentials and adding them to a request are separate. The owner of the credentials gets them, which usually needs a context and is outside this contract. A session never changes and has no refresh function.

| Credentials | Who renews them | How requests get the new ones |
|---|---|---|
| Iceberg catalog | Iceberg | Its provider reads the current token in `authenticate` |
| `s3://` files | S3 file system | It builds and signs each request itself |
| Default provider | Nobody | A new session, created with a context |

```text
consumer: send returns an authentication failure and releases its client
  renew the credentials                                    outside this contract
  prepare_correction(shared_budget) -> admitted or refused
  if admitted: send again with the same budget
```

A request that the consumer signed itself has to be created again before it is sent.

### S3

A renewed secret can change the endpoint as well as the keys, for example when Iceberg's catalog returns another one. S3 can therefore not renew through an auth provider, which only changes headers. The session does not depend on the endpoint, so S3 keeps using the same one.

| On renewal | What happens |
|---|---|
| Keys, session token, endpoint, region, URL style | Replaced together from the same secret, so new keys never go to the old endpoint. A region that S3 corrected itself is kept |
| KMS key, SSE-C key, requester pays | Replaced with them |
| Proxy, TLS, extra headers | Kept from when the file was opened |

This describes S3 on top of the C API, where S3 also adds the bearer token of unsigned requests itself. The native S3 file system also picks up changed HTTP options today, and keeps doing so.

## Consumers

| Consumer | Auth | HTTP options |
|---|---|---|
| HTTP files, extension downloads | default | Provider's choice, else the `http` secret |
| `s3://` files | none, signed by the S3 file system | S3 file system's choice |
| `hf://` files | Hugging Face provider | `http` secret |
| Iceberg catalog | explicit provider or its own `Authorization` header | `http` secret or the catalog's choice |
| Iceberg token requests | none | `http` secret or the catalog's choice |
| AWS SDK, Glue | none, signed by the SDK | `http` secret |

Iceberg cannot use the default provider for catalog credentials. Two catalogs can share a host and use different credentials, so the binding has to carry catalog state.

### Example: signing plain HTTPS URLs

[duckdb-httpfs#567](https://github.com/duckdb/duckdb-httpfs/pull/567) lets an `s3` secret scoped to an HTTPS prefix sign requests to that prefix, including extension installs. The PR itself may change, but the contract has to support the requirement:

- Core asks for the default auth and does not need to know about S3.
- `prepare` finds the matching `s3` secret, keeps its credentials and also names it for HTTP options.
- `authenticate` signs each attempt.
- Any transport can send the result.

## C API changes

Remove:

- `http_provider_apply_secret_callback` and its setter
- `http_session_apply_secret`

Add:

- An `http_auth_provider` definition with a name, user data, an optional `prepare` and a required `authenticate` callback, and registration as the default
- The lookup path, secret name, auth choice and HTTP options choice as inputs to session creation
- Read access to the final transport options when creating a client and sending

Change:

- The transport's `initialize` callback only captures its own settings and header defaults, such as `User-Agent`.
- The `context` handle can represent a database context. It currently only wraps a client context, so `prepare` would have no valid handle during an extension download.

## Native C++ changes

- `HTTPAuthProvider::Prepare` returns the credential state and an optional secret for HTTP options. It does not receive `HTTPParams &`.
- Core applies the HTTP options, including the validation that httpfs did before.
- `CreateSession` takes an auth provider and an optional secret for the HTTP options. A reader without a match means that no secret supplies them.
- httpfs's `InitializeParameters` follows the same steps with the default auth, so extensions that call it directly keep their `http` secret settings and bearer token. Without httpfs it only reads settings, since looking up a secret would lock the secret manager's settings.

## Not included yet

- **Renewing a secret without a client:** file callbacks have at most a database context, which cannot create secrets. S3 on top of the C API needs this before it can renew during reads, for example through a core `RefreshSecret(Context &, secret)`. Iceberg's vended credentials would still need the client, since they look up the table in its transaction.
- **Renewal through the auth provider:** with the default provider, the consumer does not know which secret was used, so it cannot renew it or correct an S3 region. An optional provider callback could be added later without changing `prepare` or `authenticate`. Its design is open.
- **Redirects of signed requests:** a followed redirect keeps the original signature, and credential headers such as `x-amz-security-token` or SSE-C keys are not dropped across origins. Any solution has to work without core seeing the individual hops.
- **Client certificates:** transports cannot read secrets, so mTLS would need a new HTTP option in core.

## Open questions

- How do consumers pass the original path for file access checks? `s3://` and `hf://` requests must be checked against that path rather than the request URL, without letting a caller choose what is checked.
- How do we distinguish a default auth provider that was cleared from one that was never set? Loading httpfs should not replace an explicit choice of no default.
- Should legacy `bearer` secrets apply to every default session, or only to HTTP files as before?
