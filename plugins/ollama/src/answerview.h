#pragma once
#include <QWidget>

class QLabel;
class QProgressBar;
class QPushButton;
class QTextBrowser;

class AnswerView : public QWidget
{
    Q_OBJECT
public:
    explicit AnswerView(QWidget *parent = nullptr);
    void setModel(const QString &model);
    void setStatus(const QString &text, bool error = false);
    void setAnswer(const QString &answer, const QString &command, const QString &blockedReason = {});

signals:
    void runCommandRequested(const QString &command);

protected:
    void changeEvent(QEvent *) override;
    void keyPressEvent(QKeyEvent *) override;

private:
    void applyColors();
    void formatAnswer();
    QLabel *model_;
    QLabel *status_;
    QProgressBar *progress_;
    QTextBrowser *text_ = nullptr;
    QWidget *command_card_;
    QLabel *command_title_;
    QLabel *command_text_;
    QPushButton *run_;
    QPushButton *copy_;
    QString answer_;
    QString command_;
    bool error_ = false;
    bool ready_ = false;
    bool updating_colors_ = false;
};
