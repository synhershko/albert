# Albert launcher

[![GitHub tag (latest by date)](https://img.shields.io/github/v/tag/albertlauncher/albert)](https://github.com/albertlauncher/albert/tags)
[![Docker CI Status](https://github.com/albertlauncher/albert/actions/workflows/ci.yml/badge.svg?event=push)](https://github.com/albertlauncher/albert/actions/workflows/ci.yml) 
[![OBS status](https://build.opensuse.org/projects/home:manuelschneid3r/packages/albert/badge.svg?type=percent)](https://build.opensuse.org/package/show/home:manuelschneid3r/albert)
[![Telegram community chat](https://img.shields.io/badge/chat-telegram-0088cc.svg?style=flat)](https://telegram.me/albert_launcher_community)
[![Discord](https://img.shields.io/badge/chat-discord-7289da.svg?style=flat)](https://discord.gg/t8G2EkvRZh)

Albert is a plugin-based, desktop-agnostic C++/Qt keyboard launcher.

Visit the [*website*](https://albertlauncher.github.io/) for more information.

Enjoy using Albert! If you find it helpful, feel free to [tip me](https://albertlauncher.github.io/donation/).

## Debugging

Albert writes timestamped logs to `~/.cache/albert/albert.log` on Linux
(`$XDG_CACHE_HOME/albert/albert.log` when set), as well as the console. The startup
message reports the exact path. Logs are flushed after each message and rotated
at 5 MiB, keeping the previous log as `albert.log.1`.

Use `tail -f ~/.cache/albert/albert.log` while reproducing a problem. Ollama logs
include connection failures, the selected model, and request completion or errors.
Ollama prompts and answers are not included in these request diagnostics.
