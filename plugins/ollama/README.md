# Ollama

Ask questions with `ai <question>`. Select a model that supports tool calling to use
MCP servers. The plugin uses Qt's process, networking and JSON APIs; no MCP or
Ollama SDK is required.

Open a result's alternate actions and choose **Change Model: <name>** to select the
next installed model. Repeat to cycle through all models. The launcher stays open,
preserves your prompt, and saves the selection for future questions. The action is
omitted when there is no alternative model.

## MCP configuration

In Albert's **Ollama** plugin settings, enter a JSON object in **MCP servers (JSON)**
and click **Save MCP servers**. Changes apply to the next question. An empty editor
or `{"mcpServers": {}}` disables MCP. Invalid configuration is not saved.

```json
{
  "mcpServers": {
    "linear": {
      "type": "http",
      "url": "https://mcp.linear.app/mcp"
    },
    "filesystem": {
      "command": "npx",
      "args": ["-y", "@modelcontextprotocol/server-filesystem", "/tmp"],
      "enabled": false
    }
  }
}
```

Ask a question, then click **Authenticate** beside Linear in the small warning
below the answer. Complete the browser consent screen and ask your next question
to use its tools. The answer remains available during login. Authentication uses
OAuth discovery, dynamic public-client registration, PKCE and a local loopback
callback. Closing the preview or switching to the browser does not cancel login.
Tokens are reused and refreshed automatically on subsequent questions.

For manual authentication, add `"bearerTokenEnv": "LINEAR_TOKEN"` and set
`LINEAR_TOKEN` in Albert's environment before launching Albert. It can contain a
bearer access token, JWT accepted by the server, or Linear API key. Explicit
credentials take precedence over browser authentication; update them in settings
or remove them to use browser login. Tokens are passed unchanged as
`Authorization: Bearer <token>`; JWTs are not validated locally. Linear also offers
`https://mcp.linear.app/mcp/readonly` for a server exposing only read tools; see
[Linear's authentication documentation](https://linear.app/docs/mcp).

For public servers, supply only `url` and omit authentication fields. No account
or token is required by the bridge. The server controls its own access policy.

Each named server accepts:

| Field | Purpose |
| --- | --- |
| `enabled` | Optional boolean, defaults to `true`. |
| `command`, `args` | Local executable and an array of string arguments. Runs directly, without a shell. |
| `cwd`, `env` | Optional working directory and string environment overrides for a local server. Inherits Albert's environment. |
| `url` | Remote Streamable HTTP endpoint; mutually exclusive with `command`. |
| `bearerTokenEnv` | Name of an environment variable containing the token. Recommended for secrets. |
| `bearerToken` | Literal bearer token, if environment configuration is unavailable. |
| `headers` | Optional string HTTP headers, e.g. `{"Authorization": "Bearer ${LINEAR_TOKEN}"}`. Transport headers are reserved. |

`${VARIABLE}` references in local commands, arguments, working directories,
environment overrides, tokens and header values are expanded when a question
starts. Missing or empty referenced variables disconnect only that server. Use only one
source of the Authorization header. Remote servers with headers require HTTPS;
HTTP is allowed for localhost development. Redirects are not followed.

Configuration is stored in Albert's settings (`ollama/mcp_servers`). Literal
credentials in that configuration are stored as plain text; use environment
references to keep credentials out of the settings file. Prompts, tool arguments,
tool results and server stderr are not written to the plugin's diagnostics.
Browser credentials are stored separately in `mcp-oauth-<endpoint hash>.json` in
the plugin's data directory, with owner-only read/write permissions. These files
contain unencrypted access and refresh tokens; deleting one while Albert is
closed forgets that server's login.

## Behavior and limits

Enabled local processes start when an answer preview opens. Enabled servers'
tools are available to the model, and tool calls execute automatically with those
servers' permissions. Enable only servers and access scopes you intend the model
to use. Closing the preview stops local processes and releases its connections;
this cannot undo a tool action already accepted by a server.

The bridge initializes servers concurrently, discovers all pages of tools, and assigns
collision-free tool aliases across servers. It sends Ollama non-streaming chat
requests, preserves assistant tool-call messages, executes calls in order, and
passes text and structured tool results back to the model until it answers.
MCP `isError` results are returned to the model. Connection, discovery and
tool-transport failures disconnect only the affected server; other servers and
ordinary answers continue working. Incomplete tool lists are discarded. A small
footer warning lists disconnected servers, with details on hover and an
**Authenticate** link for remote servers requiring browser login. Failed tool
calls are reported to the model and never automatically replayed. Reopen the
preview to reconnect after session expiry or authentication.

Supported transports are newline-delimited stdio and Streamable HTTP with JSON or
SSE POST responses, including session and negotiated protocol headers. The client
requests protocol `2025-06-18` and also accepts `2025-03-26` and `2024-11-05`.
Legacy HTTP+SSE endpoints, unsolicited SSE GET
subscriptions, sampling, elicitation, prompts and resource discovery are not
implemented. Server pings receive a response; unsupported server requests receive
JSON-RPC method-not-found. Non-text media blocks are represented as omitted content.

Connection and tool discovery share a five-second deadline across all servers;
servers that are still pending are skipped for that question. Their names appear
while connecting, and failures are shown in the footer immediately. A first-time
`npx` package download may need another question once the package is cached.
Tool calls have a 120-second deadline and an 8 MiB response limit. Discovery
is bounded to 1,024 tools and 100 continuation pages per server. A question is
limited to 16 tool rounds and 64 calls. The existing command suggestion safety
checks still apply to shell commands shown in the answer.

## Tests

With `BUILD_TESTS=ON` and the Ollama plugin enabled:

```sh
cmake --build build --target ollama ollama_mcp_test ollama_workflow_test
ctest --test-dir build -R '^ollama_' --output-on-failure
```

`ollama_mcp_test` uses its own subprocess fixture and local HTTP servers.
`ollama_workflow_test` exercises the launcher and multi-call Ollama/MCP exchanges
with local fixtures. No real credentials or installed Ollama server are needed.
