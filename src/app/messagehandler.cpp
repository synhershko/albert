// Copyright (c) 2024 Manuel Schneider

#include "messagehandler.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QString>
#include <QTime>
#include <mutex>

namespace {
std::mutex log_mutex;
QFile log_file;
constexpr qint64 max_log_size = 5 * 1024 * 1024;

void logFileError(const char *operation)
{
    // Do not use Qt logging from inside the message handler.
    fprintf(stderr, "Albert: could not %s log %s: %s\n", operation,
            qPrintable(log_file.fileName()), qPrintable(log_file.errorString()));
    fflush(stderr);
}

bool openLogFile()
{
    if (!log_file.open(QIODevice::WriteOnly | QIODevice::Append))
    {
        logFileError("open");
        return false;
    }
    log_file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return true;
}

void writeLog(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    const std::lock_guard lock(log_mutex);
    if (!log_file.isOpen())
        return;

    if (log_file.size() >= max_log_size)
    {
        const auto path = log_file.fileName();
        const auto backup = path + ".1";
        // Keep one previous log and never truncate the current log if rotation fails.
        if (!QFile::exists(backup) || QFile::remove(backup))
        {
            log_file.close();
            if (!log_file.rename(backup))
                logFileError("rotate");
            log_file.setFileName(path);
            if (!openLogFile())
                return;
        }
    }

    const char *level = "unknown";
    switch (type) {
    case QtDebugMsg: level = "debug"; break;
    case QtInfoMsg: level = "info"; break;
    case QtWarningMsg: level = "warning"; break;
    case QtCriticalMsg: level = "critical"; break;
    case QtFatalMsg: level = "fatal"; break;
    }
    const auto line = QString("%1 [%2:%3] %4\n")
                          .arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs),
                               QString::fromLatin1(level), QString::fromUtf8(context.category), message)
                          .toUtf8();
    if (log_file.write(line) != line.size() || !log_file.flush())
        logFileError("write");
}
}

QString initializeLogFile()
{
    const std::lock_guard lock(log_mutex);
    const auto dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (dir.isEmpty() || !QDir().mkpath(dir))
    {
        fprintf(stderr, "Albert: could not create log directory %s\n", qPrintable(dir));
        return {};
    }
    log_file.close();
    log_file.setFileName(QDir(dir).filePath("albert.log"));
    return openLogFile() ? log_file.fileName() : QString();
}

void messageHandler(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    writeLog(type, context, message);
    // Todo use std::format as soon as apple gets it off the ground
    switch (type) {
    case QtDebugMsg:
        fprintf(stdout, "%s \x1b[34m[debg:%s]\x1b[0m %s\x1b[0m\n",
                QTime::currentTime().toString().toLocal8Bit().constData(),
                context.category,
                message.toLocal8Bit().constData());
        break;
    case QtInfoMsg:
        fprintf(stdout, "%s \x1b[32m[info:%s]\x1b[0m %s\n",
                QTime::currentTime().toString().toLocal8Bit().constData(),
                context.category,
                message.toLocal8Bit().constData());

        break;
    case QtWarningMsg:
        fprintf(stdout, "%s \x1b[33m[warn:%s]\x1b[0m %s\x1b[0m\n",
                QTime::currentTime().toString().toLocal8Bit().constData(),
                context.category,
                message.toLocal8Bit().constData());
        break;
    case QtCriticalMsg:
        fprintf(stdout, "%s \x1b[31m[crit:%s] %s\x1b[0m\n",
                QTime::currentTime().toString().toLocal8Bit().constData(),
                context.category,
                message.toLocal8Bit().constData());
        break;
    case QtFatalMsg:
        fprintf(stderr, "%s \x1b[41;30;4m[fatal:%s]\x1b[0;1m %s  --  [%s]\x1b[0m\n",
                QTime::currentTime().toString().toLocal8Bit().constData(),
                context.category,
                message.toLocal8Bit().constData(),
                context.function);
        fflush(stdout);
        std::abort();
    }
    fflush(stdout);
}
