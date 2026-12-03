#pragma once

#include <QElapsedTimer>
#include <QJsonObject>
#include <QProcess>
#include <QStringDecoder>
#include <QTimer>
#include <QWidget>

class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QTextBrowser;
class QLineEdit;

namespace airunner
{
enum class Provider { Claude, Codex };
QString providerName(Provider provider);
QStringList arguments(Provider provider);

// A top-level window, independent of the launcher and its query lifetime.
class RunWindow : public QWidget
{
public:
    RunWindow(Provider provider, const QString &executable, const QString &directory,
              const QString &prompt);
    ~RunWindow() override;

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    void readOutput(bool flush = false);
    void consumeLine(const QByteArray &line);
    void consumeClaude(const QJsonObject &event);
    void consumeCodex(const QJsonObject &event);
    void appendAnswer(const QString &text);
    void renderAnswer();
    void sendMessage(const QString &text);
    bool writeMessage(const QJsonObject &message);
    void showPermission();
    void answerPermission(bool allow);
    void updateStatus();
    void completeTurn();
    void activity(const QString &text);
    void finish(const QString &status);
    void stop();
    void signalProcess(bool force);

    Provider provider_;
    QProcess process_;
    QTimer timer_;
    QTimer killTimer_;
    QTimer renderTimer_;
    QTimer initializeTimer_;
    QElapsedTimer elapsed_;
    QByteArray pending_;
    QStringDecoder stderrDecoder_{QStringDecoder::Utf8};
    QLabel *status_;
    QTextBrowser *answer_;
    QPlainTextEdit *activity_;
    QProgressBar *progress_;
    QPushButton *copy_;
    QPushButton *stop_;
    QPushButton *close_;
    QPushButton *send_;
    QPlainTextEdit *composer_;
    QWidget *permission_;
    QList<QJsonObject> permissions_;
    QList<QPair<QString, QLineEdit *>> questions_;
    QString initialPrompt_;
    QString answerText_;
    QString historyHtml_;
    QString userPrompt_;
    QString phase_;
    qint64 processGroup_ = 0;
    bool finished_ = false;
    bool stopping_ = false;
    bool closeWhenFinished_ = false;
    bool failed_ = false;
    bool streamedText_ = false;
    bool turnActive_ = true;
    bool initialized_ = false;
    bool resultReceived_ = false;
    bool sessionStateKnown_ = false;
    bool sessionIdle_ = false;
};
}
