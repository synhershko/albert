// Copyright (c) 2024 Manuel Schneider

#pragma once
#include <QString>

// Opens the persistent log; returns its path, or an empty string on failure.
QString initializeLogFile();

void messageHandler(QtMsgType type, const QMessageLogContext &context, const QString &message);
