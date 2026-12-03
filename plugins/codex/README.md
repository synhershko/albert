# Codex

Enable **Codex** in Albert's plugin settings, then enter
`codex <question or task>` and press Enter. Each activation opens a separate
window and starts one CLI process. The launcher remains available for other work.

Install the Codex CLI and sign in from a terminal first. In plugin settings,
**Executable** accepts a command name or absolute path (without arguments).
**Working directory** selects the task's context and defaults to your home directory.
For installations managed by nvm or another version manager, set the absolute
executable path if Albert's desktop environment does not include it in PATH.

Uses `codex exec --json --color never --skip-git-repo-check -`.
The prompt is passed unchanged over standard input, without a shell.
The CLI uses its existing login, model, tools, configuration and permissions;
the plugin adds no permission-bypass options. Configure permissions in the CLI
before running tasks that need them; this window cannot answer interactive prompts.

The window shows elapsed time, response text, tool activity and diagnostics.
**Copy output** copies the response, including while it is being generated.
**Stop** cancels the task and retains partial output. On completion or error,
**Close** dismisses the window in one click. The title-bar close button stops
an active task before dismissing it. Multiple windows can run independently.
Disabling the plugin or quitting Albert stops its tasks and closes its windows.
Windows are independent of the launcher, but do not survive Albert exiting.

The plugin does not log prompts or output to Albert's diagnostics. The CLI's own
session persistence settings still apply.
