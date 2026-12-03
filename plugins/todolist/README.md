# To-do List

Manage tasks through `todo ` using either **Obsidian notes** (the default) or
**Todoist's direct API**. Choose the source in Albert → Plugins → To-do List.
Switching sources does not copy, migrate, or delete tasks.

## Commands and actions

| Query | Result |
| --- | --- |
| `todo ` | Task overview; Enter opens the tasks ordered by priority and due date |
| `todo top` | Active tasks ordered by priority, then earliest due date |
| `todo <text>` | Search; if no active task matches, offer to create it |
| `todo add <task>` | Preview a task; press Enter to create it |
| `todo add` | Open the New task dialog |
| `todo today` | Due today, including overdue tasks |
| `todo overdue` | Unfinished tasks past their due date/time |
| `todo upcoming` | Tasks due after today |
| `todo undated` | Tasks without a due date |
| `todo lists` | Lists/projects with active tasks |
| `todo list Work` | Active tasks in Work |
| `todo search proposal` | Search task titles and list names |
| `todo done` | Completed Obsidian tasks |
| `todo refresh` | Refresh from the selected source |

Unmatched plain text uses the same preview and creation action as `todo add`;
nothing is saved until you press Enter. Explicit filters and `todo search` never
turn into task creation. Filters accept a search suffix, for example
`todo overdue proposal`. Enter completes the selected task. Alternate actions
open the source, edit the task, move it to tomorrow, or set a local reminder one
hour from now. Completed Obsidian tasks can be reopened. Moving a recurring
Todoist task is done through Edit or Todoist to keep its recurrence explicit.

Tasks have **Urgent**, **High**, **Normal**, or **Low** priority. New tasks and old
Obsidian notes without a priority default to **Normal**. Priority is displayed in
the task subtitle and editable in the task dialog. Capture accepts
`priority:high` (or `p2`); `p1`, `p2`, `p3`, and `p4` mean Urgent, High, Normal,
and Low respectively. Tasks sort by priority first, then by earliest due date;
undated tasks come last within each priority. Albert's activation history does
not change this order. An empty `todo ` submission opens the list and does not
complete or create a task.

Date-only tasks become overdue on the next local calendar day. Tasks with a time
become overdue after that instant. Reminding later does not change the due date.

## Obsidian

Enable the **Obsidian** plugin and choose a vault in To-do List settings. To-do List
uses its `obsidian::VaultProvider` extension for vault discovery and change
notifications. This is a runtime optional dependency: the plugin remains usable
with Todoist when Obsidian is disabled or not built.

Tasks are whole notes marked `type: task`, indexed throughout the selected vault.
New notes go into `Tasks` by default; the folder is configurable. Hidden folders
and symbolic links are not indexed. Ordinary notes and inline checkbox tasks are
not changed or treated as tasks.

```yaml
---
type: task
title: Send proposal
status: open
priority: normal
project: Work
due: 2026-12-10
remind_at: 2026-12-10T09:00:00
repeat: weekly
---

Context, links, and any Markdown can go here.
```

Only `type: task` is required. Title defaults to the filename; status defaults to
`open`. `status` accepts `open` or `done`; `priority` defaults to `normal` and accepts
`urgent`, `high`, `normal`, `low`, or `p1`–`p4`. Dates, reminder, project, and repeat are
optional. Set `due` to Obsidian's Date (or Date & time) property type and
`remind_at` to Date & time. Use a consistent due-date type within a vault.

Quick capture examples:

```text
todo add Buy paper list:Personal
todo add Send proposal due:tomorrow@15:00 remind:tomorrow@14:30 list:Work
todo add Weekly review due:2026-12-11 repeat:weekly list:Work
todo Send proposal due:tomorrow priority:high list:Work
```

Dates accept `today`, `tomorrow`, `YYYY-MM-DD`, and ISO date/time values; `@` is an
alias for `T`. A reminder always requires a date and time. Use the edit dialog for
list names containing spaces. Natural language beyond these date shortcuts is
available with Todoist, not the Obsidian backend.

Supported recurrence values are `daily`, `weekly`, and `monthly`. Completing a
recurring note advances its due date by one interval from the previous due date
and moves its reminder by the same number of days. It does not create a completed
history note or skip missed occurrences. Monthly dates clamp to the next month's
last day when necessary.

The note editor understands single-line scalar task properties (plain,
single-quoted, or JSON-compatible double-quoted). It preserves the note body,
unrelated properties, UTF-8 BOM, and line endings. Complex YAML values in task
properties, duplicate task properties, and invalid dates are reported instead of
rewritten. Edits reread the note, reject stale task data, and save atomically.
Concurrent edits to unrelated body text are preserved when observed before save;
filesystem writes cannot provide a transaction with another editor.

### Local reminders

Enable local reminders in settings and set `remind_at` on a task. Due dates alone
do not create notifications. Albert checks absolute times every ten seconds and
records delivered timestamps in its plugin data directory. Missed reminders after
restart or sleep are combined into one notification; clicking it opens the task
list. Snoozing changes `remind_at` and retains the deadline.

Albert must be running with To-do List enabled and Obsidian selected. Desktop
notification permissions/Do Not Disturb still apply. Notes work with the Obsidian
application closed, provided the vault is locally available. Albert does not
provide phone notifications or synchronize reminder-delivery state across devices.

## Todoist

1. Copy your personal API token from Todoist Settings → Integrations → Developer.
2. In To-do List settings, enter it and click **Connect Todoist**.
3. Use `todo ` to browse and `todo add Send proposal tomorrow at 3pm #Work` to create.

The token is stored using QtKeychain in the system credential store, never in
Albert's settings or task cache. If keychain storage fails, the error is shown.
Alternatively, set `TODOIST_API_TOKEN` in Albert's environment, select Todoist,
and save the task source. The environment token takes precedence at startup.
Remove that variable before connecting a different account through settings.
Forget token removes the keychain entry and disconnects the current session; it
does not remove an environment variable.

This backend uses `https://api.todoist.com/api/v1/` with bearer authentication:

- Paginated `GET projects` and `GET tasks` for the active task list.
- `POST tasks/quick` with `auto_reminder: true` for Quick Add.
- `POST tasks/{id}` for editing/rescheduling.
- `POST tasks/{id}/close` for completion, including recurring occurrences.

Todoist parses dates, recurring expressions, and `#Project` names. Quick Add
preserves explicit `p1`–`p4`/`!!1`–`!!4` priorities, translates `priority:high`
into `p2`, and supplies `p3` (Normal) when no priority is given. Priority text
inside a ` // description` remains untouched. Existing Todoist priorities are
preserved, including P4/Low. The [API values](https://developer.todoist.com/api/v1/#tag/Sync/Tasks)
are reversed relative to UI names: 4 is P1/Urgent and 1 is P4/Low.
Quick Add
creates a default reminder for a dated-and-timed task according to the account's
reminder settings. Todoist delivers reminders; Albert does not duplicate them.
API access and ordinary task dates/reminders are available on Beginner, while
paid features such as separate deadlines and custom reminders remain subject to
the account plan. See the [API](https://developer.todoist.com/api/v1/),
[plans](https://www.todoist.com/pricing), and
[reminder documentation](https://www.todoist.com/help/articles/introduction-to-reminders-9PezfU).

Search uses a local cache, refreshed every minute and after successful mutations.
Failed refreshes retain the last known list and show an error. Cache files are
separated by a hash of the token. Writes require connectivity; there is no offline
write queue or automatic replay. After a write error, refresh before retrying,
because the server may already have accepted it. Redirects are not followed,
requests time out, and HTTP 429 responses defer requests using Retry-After.
Completed history, project administration, subtasks, and custom remote reminder
editing are available in Todoist itself; this plugin focuses on active tasks.

## Build and validation

The root build discovers this directory automatically. It requires Qt Core,
Widgets, Network, Concurrent, and QtKeychain. The optional Obsidian extension
contract is included as a header without linking the Obsidian library.

```sh
cmake -S . -B build -DBUILD_TESTS=ON
cmake --build build --target todolist todolist_test todolist_workflow_test
ctest --test-dir build -R '^(todolist.*|obsidian_workflow_test)$' --output-on-failure
```

Unit tests cover dates, note preservation, conflicting edits, path containment,
priority defaults/persistence/order, capture priority parsing, recurrence,
missed/snoozed reminders, API pagination, authentication, rate limits,
redirect rejection, and write errors. Linux workflow tests exercise the actual
plugin loader and launcher with isolated vaults, including implicit creation,
priority editing, empty submission, and a run without Obsidian.
HTTP tests use a local server; no Todoist account is contacted.
