# Claude

Enable **Claude** in Albert's plugin settings, then enter
`claude <question or task>` and press Enter. Each activation opens an independent
conversation window. The launcher remains available for other work.

Install a current Claude Code CLI and sign in from a terminal first. In plugin
settings, **Executable** accepts a command name or absolute path, without arguments.
**Working directory** selects the task's context and defaults to your home directory.
For installations managed by a version manager, set the absolute executable path
if Albert's desktop environment does not include it in PATH.

The main agent is pinned to **Haiku 5.5** (`claude-haiku-5-5`), regardless of the
CLI's configured default. There is no automatic fallback to a different main model.
An appended system prompt instructs it to assess complexity, handle simple tasks
itself, launch a **Sonnet** sub-agent for harder scoped tasks, and use **Opus** for
difficult architecture, reasoning, or debugging. Haiku reviews and presents the
results. Delegation is a model decision, not a fixed complexity classifier.

The window shares the file preview's Markdown typography and reading surface.
Progress, current tool activity, and elapsed time appear in the **footer**.
**Details** reveals diagnostics. **Copy output** copies the current response as
Markdown. The response remains available after completion.

Claude runs with bidirectional `stream-json` input/output and a `stdio` permission
handler in `manual` permission mode. Existing CLI permission rules still apply;
requests that need a decision appear in the window with **Allow once** and **Deny**.
Approvals apply to that request only and do not save new permission rules.
Clarification questions offer choices and a text answer. Decisions are returned
to the running process, including requests from sub-agents. Canceled or closed
requests cannot be approved afterward.

After a response, type a follow-up and click **Send** or press **Ctrl+Enter**.
The same Claude process retains the conversation context. Prompts and responses
use JSON over standard input, without shell interpolation. A CLI that cannot
initialize the interactive protocol reports an error; it does not fall back to
permission bypasses.

**Stop** ends the session and retains partial output. **Close** dismisses the
window and stops the process, including an idle session. Multiple windows can run
independently. Disabling the plugin or quitting Albert stops its tasks and closes
its windows. Windows do not survive Albert exiting.

The plugin does not log prompts or output to Albert's diagnostics. The CLI's own
session persistence settings still apply.

Protocol reference: [Anthropic's Agent SDK control transport](https://github.com/anthropics/claude-agent-sdk-python/blob/main/src/claude_agent_sdk/_internal/query.py).
Model reference: [Claude Haiku 5.5](https://platform.claude.com/docs/en/models/haiku-5-5/overview).
