#include "messagehandler.h"
#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <thread>
#include <vector>

class MessageHandlerTests : public QObject
{
    Q_OBJECT
private slots:
    void persistent_rotation_and_concurrent_writes()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        qputenv("XDG_CACHE_HOME", dir.path().toUtf8());
        const auto path = initializeLogFile();
        QCOMPARE(path, dir.path() + "/albert/albert.log");
        const QMessageLogContext context(__FILE__, __LINE__, Q_FUNC_INFO, "test");
        messageHandler(QtWarningMsg, context, QString::fromUtf8("persistent warning: שלום"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        auto contents = file.readAll();
        QVERIFY(contents.contains("[warning:test] persistent warning:"));
        QVERIFY(contents.contains(QString::fromUtf8("שלום").toUtf8()));
        QVERIFY(!contents.contains('\x1b'));
        QVERIFY(!file.permissions().testFlag(QFileDevice::ReadOther));
        file.close();

        // Restarting appends; exceeding the limit preserves the previous log.
        QCOMPARE(initializeLogFile(), path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Append));
        QVERIFY(file.resize(5 * 1024 * 1024));
        file.close();
        messageHandler(QtInfoMsg, context, "after rotation");
        QFile backup(path + ".1");
        QVERIFY(backup.open(QIODevice::ReadOnly));
        QVERIFY(backup.readLine().contains("persistent warning:"));

        std::vector<std::thread> threads;
        for (int i = 0; i < 4; ++i)
            threads.emplace_back([&context, i] {
                for (int j = 0; j < 25; ++j)
                    messageHandler(QtInfoMsg, context, QString("worker %1 message %2").arg(i).arg(j));
            });
        for (auto &thread : threads)
            thread.join();
        QVERIFY(file.open(QIODevice::ReadOnly));
        contents = file.readAll();
        QCOMPARE(contents.count('\n'), 101);
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 25; ++j)
                QVERIFY(contents.contains(QString("worker %1 message %2\n").arg(i).arg(j).toUtf8()));
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName("albert");
    MessageHandlerTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "messagehandlertest.moc"
