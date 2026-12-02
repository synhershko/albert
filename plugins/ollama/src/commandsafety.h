#pragma once
#include <QString>

/// Conservative vetting of model-suggested shell commands.
///
/// This is defense in depth, NOT a sandbox: a denylist can never be complete. The real guards are
/// that commands never run automatically and are always run in a visible terminal after an
/// explicit user action.
///
/// Returns an empty string if the command passed, otherwise a human readable reason for rejection.
QString checkCommandSafety(const QString &command);
