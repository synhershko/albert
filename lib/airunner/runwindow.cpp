#include "runwindow.h"
#include <algorithm>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDir>
#include <QButtonGroup>
#include <QCheckBox>
#include <QLineEdit>
#include <QScreen>
#include <QScrollArea>
#include <QShortcut>
#include <QTextBrowser>
#include <albert/markdownpreview.h>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QScrollBar>
#include <QTextCursor>
#include <QTextDocument>
#include <QVBoxLayout>
#ifdef Q_OS_UNIX
#include <signal.h>
#include <unistd.h>
#endif

using namespace Qt::StringLiterals;
namespace airunner
{
namespace {
class AnswerBrowser : public QTextBrowser
{
    // Model output must not fetch images or read local resources while rendering.
    QVariant loadResource(int, const QUrl &) override { return {}; }
};
}

QString providerName(Provider provider)
{
    return provider == Provider::Claude ? u"Claude"_s : u"Codex"_s;
}

QStringList arguments(Provider provider)
{
    if (provider == Provider::Claude)
        return {u"-p"_s, u"--output-format"_s, u"stream-json"_s,
                u"--verbose"_s, u"--include-partial-messages"_s,
                u"--input-format"_s, u"stream-json"_s,
                u"--permission-prompt-tool"_s, u"stdio"_s,
                u"--permission-mode"_s, u"manual"_s,
                u"--model"_s, u"claude-haiku-5-5"_s,
                u"--append-system-prompt"_s,
                u"You are the assistant in Albert, with Haiku 5.5 as the main agent. "
                "Assess task complexity before acting and reassess as you learn. Handle simple tasks yourself. "
                "For harder, well-scoped implementation, debugging or research, launch a Sonnet sub-agent "
                "using the Agent tool with model sonnet. For difficult architecture, ambiguous multi-step "
                "reasoning, subtle failures or high-complexity work, launch an Opus sub-agent with model opus. "
                "Give each sub-agent a concrete task and relevant context, review its result, and synthesize "
                "the answer yourself. Keep the main agent on Haiku 5.5. Briefly explain delegation without "
                "exposing private reasoning. Keep delegated work in the foreground so you can review it. "
                "Use the normal tool permission mechanism whenever approval is required; the host can ask "
                "the user and return a decision. Never bypass a denial. Use AskUserQuestion when you need "
                "clarification. Continue working after the user responds and preserve context for follow-ups."_s};
    return {u"exec"_s, u"--json"_s, u"--color"_s, u"never"_s,
            u"--skip-git-repo-check"_s, u"-"_s};
}

RunWindow::RunWindow(Provider provider, const QString &executable, const QString &directory,
                     const QString &prompt) : provider_(provider)
{
    setObjectName(u"aiRunWindow"_s);
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("%1 — %2").arg(providerName(provider), prompt.simplified().left(80)));
    auto uiFont = font();
    uiFont.setFamilies({u"Inter"_s, u"SF Pro Text"_s, u"Segoe UI"_s, u"Noto Sans"_s});
    uiFont.setPointSize(11);
    setFont(uiFont);
    initialPrompt_ = prompt;
    resize(960, 760);
    if (screen()) resize(size().boundedTo(screen()->availableGeometry().size() - QSize(48, 80)));
    setMinimumSize(520, 440);
    const bool dark = palette().color(QPalette::Window).lightness() < 128;
    const QString surface = dark ? u"#20262e"_s : u"#ffffff"_s;
    const QString muted = dark ? u"#a9b5c6"_s : u"#596579"_s;
    const QString border = dark ? u"#3b4554"_s : u"#dce3ec"_s;
    const QString accent = dark ? u"#9bc2ff"_s : u"#245da8"_s;
    const QString foreground = dark ? u"#e8edf5"_s : u"#202a39"_s;
    auto colors = palette();
    colors.setColor(QPalette::PlaceholderText, QColor(muted));
    setPalette(colors);
    setStyleSheet(uR"(
        QWidget#aiRunWindow { background: %1; }
        QLabel#modelBadge, QLabel#runLocation { color: %2; }
        QLabel#modelBadge { border: 1px solid %3; border-radius: 12px; padding: 5px 12px; }
        QTextBrowser#runOutput { background: transparent; border: none; }
        QPlainTextEdit, QLineEdit { color: %5; background: %1; border: 1px solid %3; border-radius: 8px; padding: 8px; }
        QPlainTextEdit:disabled, QLineEdit:disabled { color: %2; }
        QWidget#permissionCard { border: 1px solid %4; border-radius: 10px; }
        QPushButton { border: 1px solid %3; border-radius: 7px; padding: 7px 12px; }
        QPushButton:hover, QPushButton:checked { background: %3; }
        QPushButton:disabled { color: %2; }
        QPushButton#sendMessage, QPushButton#allowPermission { background: %4; color: %1; border: none; }
        QPushButton#sendMessage:disabled, QPushButton#allowPermission:disabled {
            background: transparent; color: %2; border: 1px solid %3;
        }
        QLabel#runStatus { color: %2; }
        QProgressBar { border: none; background: %3; border-radius: 2px; }
        QProgressBar::chunk { background: %4; border-radius: 2px; }
    )"_s.arg(surface, muted, border, accent, foreground));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 16);
    layout->setSpacing(12);
    auto *header = new QHBoxLayout;
    auto *title = new QLabel(provider_ == Provider::Claude ? tr("✳  Claude") : tr("›  Codex"));
    auto titleFont = font();
    titleFont.setPointSize(20);
    titleFont.setWeight(QFont::DemiBold);
    title->setFont(titleFont);
    header->addWidget(title);
    header->addStretch();
    auto *model = new QLabel(provider_ == Provider::Claude ? tr("Haiku 5.5") : tr("Coding assistant"));
    model->setObjectName(u"modelBadge"_s);
    header->addWidget(model);
    layout->addLayout(header);
    auto *question = new QLabel(prompt.simplified());
    question->setTextFormat(Qt::PlainText);
    question->setWordWrap(true);
    question->setMaximumHeight(64);
    question->setToolTip(prompt);
    question->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(question);
    auto *location = new QLabel(QDir::toNativeSeparators(directory));
    location->setObjectName(u"runLocation"_s);
    location->setTextFormat(Qt::PlainText);
    location->setToolTip(tr("Working directory: %1").arg(directory));
    location->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(location);

    answer_ = new AnswerBrowser;
    answer_->setObjectName(u"runOutput"_s);
    albert::configureMarkdownPreview(answer_);
    // Restrict external navigation for model-authored links.
    disconnect(answer_, &QTextBrowser::anchorClicked, nullptr, nullptr);
    connect(answer_, &QTextBrowser::anchorClicked, this, [](const QUrl &url) {
        if (url.scheme() == u"https" || url.scheme() == u"http" || url.scheme() == u"mailto")
            QDesktopServices::openUrl(url);
    });
    answer_->setPlaceholderText(tr("Thinking through your request…"));
    layout->addWidget(answer_, 1);

    permission_ = new QWidget;
    permission_->setObjectName(u"permissionCard"_s);
    layout->addWidget(permission_);
    permission_->hide();
    activity_ = new QPlainTextEdit;
    activity_->setObjectName(u"runActivity"_s);
    activity_->setReadOnly(true);
    activity_->setMaximumBlockCount(2000);
    activity_->setMaximumHeight(120);
    layout->addWidget(activity_);
    activity_->hide();

    auto *composerRow = new QHBoxLayout;
    composer_ = new QPlainTextEdit;
    composer_->setObjectName(u"followUp"_s);
    composer_->setPlaceholderText(tr("Ask a follow-up…  Ctrl+Enter to send"));
    composer_->setFixedHeight(72);
    composer_->setEnabled(false);
    composerRow->addWidget(composer_, 1);
    send_ = new QPushButton(tr("Send"));
    send_->setObjectName(u"sendMessage"_s);
    send_->setEnabled(false);
    composerRow->addWidget(send_);
    if (provider_ == Provider::Claude) layout->addLayout(composerRow);
    else { delete composerRow; delete composer_; delete send_; composer_ = nullptr; send_ = nullptr; }
    if (composer_)
    {
        connect(composer_, &QPlainTextEdit::textChanged, this, [this] {
            send_->setEnabled(!turnActive_ && !finished_ && !stopping_ && initialized_
                              && !composer_->toPlainText().trimmed().isEmpty());
        });
        connect(send_, &QPushButton::clicked, this, [this] {
            if (!send_->isEnabled()) return;
            const auto text = composer_->toPlainText();
            composer_->clear();
            sendMessage(text);
        });
        auto *shortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return), this);
        connect(shortcut, &QShortcut::activated, send_, &QPushButton::click);
    }

    auto *footer = new QWidget;
    footer->setObjectName(u"runFooter"_s);
    auto *footerLayout = new QVBoxLayout(footer);
    footerLayout->setContentsMargins(0, 0, 0, 0);
    progress_ = new QProgressBar;
    progress_->setRange(0, 0);
    progress_->setTextVisible(false);
    progress_->setFixedHeight(3);
    footerLayout->addWidget(progress_);
    auto *buttons = new QHBoxLayout;
    status_ = new QLabel;
    status_->setObjectName(u"runStatus"_s);
    status_->setTextFormat(Qt::PlainText);
    status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    buttons->addWidget(status_, 1);
    auto *details = new QPushButton(tr("Details"));
    details->setObjectName(u"toggleDetails"_s);
    details->setCheckable(true);
    connect(details, &QPushButton::toggled, activity_, &QWidget::setVisible);
    buttons->addWidget(details);
    copy_ = new QPushButton(tr("Copy output"));
    copy_->setObjectName(u"copyOutput"_s);
    copy_->setEnabled(false);
    buttons->addWidget(copy_);
    stop_ = new QPushButton(tr("Stop"));
    stop_->setObjectName(u"stopRun"_s);
    buttons->addWidget(stop_);
    close_ = new QPushButton(tr("Close"));
    close_->setObjectName(u"closeRun"_s);
    close_->setEnabled(false);
    buttons->addWidget(close_);
    footerLayout->addLayout(buttons);
    layout->addWidget(footer);
    connect(copy_, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(answerText_);
    });
    connect(close_, &QPushButton::clicked, this, &QWidget::close);
    connect(stop_, &QPushButton::clicked, this, &RunWindow::stop);
    connect(&timer_, &QTimer::timeout, this, &RunWindow::updateStatus);
    renderTimer_.setSingleShot(true);
    renderTimer_.setInterval(60);
    connect(&renderTimer_, &QTimer::timeout, this, &RunWindow::renderAnswer);
    initializeTimer_.setSingleShot(true);
    connect(&initializeTimer_, &QTimer::timeout, this, [this] {
        activity(tr("Claude did not initialize its interactive protocol. Update the Claude CLI and try again."));
        stop();
    });
    killTimer_.setSingleShot(true);
    connect(&killTimer_, &QTimer::timeout, this, [this] { signalProcess(true); });
    connect(&process_, &QProcess::started, this, [this, prompt] {
        processGroup_ = process_.processId();
        if (stopping_) return signalProcess(false);
        if (provider_ == Provider::Claude)
        {
            writeMessage({{u"type"_s, u"control_request"_s}, {u"request_id"_s, u"albert-init"_s},
                          {u"request"_s, QJsonObject{{u"subtype"_s, u"initialize"_s}}}});
            initializeTimer_.start(60000);
        }
        else
        {
            phase_ = tr("Working…");
            // Stdin keeps arbitrary multiline prompts out of shell/option parsing.
            process_.write(prompt.toUtf8());
            process_.closeWriteChannel();
        }
    });
    connect(&process_, &QProcess::readyReadStandardOutput, this, [this] { readOutput(); });
    connect(&process_, &QProcess::readyReadStandardError, this, [this] {
        activity(stderrDecoder_(process_.readAllStandardError()));
    });
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        activity(process_.errorString());
        if (error == QProcess::FailedToStart)
            finish(tr("Could not start %1. Check the executable in plugin settings.")
                       .arg(providerName(provider_)));
    });
    connect(&process_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus exitStatus) {
        readOutput(true);
        activity(stderrDecoder_(process_.readAllStandardError()));
        if (stopping_) finish(tr("Stopped"));
        else if (exitStatus == QProcess::CrashExit) finish(tr("Process crashed"));
        else if (code != 0) finish(tr("Failed (exit code %1). Open Details for diagnostics.").arg(code));
        else if (failed_) finish(tr("Task failed. Open Details for diagnostics."));
        else if (provider_ == Provider::Claude && !resultReceived_)
            finish(tr("Session ended before a response was completed. Open Details."));
        else finish(tr("Done"));
    });
#ifdef Q_OS_UNIX
    // Keep tool subprocesses in our own session so Stop also reaches them.
    process_.setChildProcessModifier([] { setsid(); });
#endif
    process_.setWorkingDirectory(directory);
    if (provider_ == Provider::Claude)
    {
        auto environment = QProcessEnvironment::systemEnvironment();
        // Modern CLIs distinguish a finished turn from background agents still working.
        environment.insert(u"CLAUDE_CODE_SDK_READS_SESSION_STATE"_s, u"1"_s);
        process_.setProcessEnvironment(environment);
    }
    elapsed_.start();
    phase_ = tr("Starting %1…").arg(providerName(provider));
    status_->setText(phase_);
    timer_.start(250);
    if (!QDir(directory).exists())
        finish(tr("Working directory does not exist: %1").arg(directory));
    else
        process_.start(executable, arguments(provider));
}

RunWindow::~RunWindow()
{
    // The plugin closes its windows before unloading code, including during app shutdown.
    process_.disconnect(this);
    if (process_.state() != QProcess::NotRunning)
    {
        signalProcess(true);
        process_.waitForFinished(1000);
    }
}

void RunWindow::signalProcess(bool force)
{
#ifdef Q_OS_UNIX
    if (processGroup_ > 0) ::kill(-pid_t(processGroup_), force ? SIGKILL : SIGTERM);
#endif
    if (process_.state() != QProcess::NotRunning)
    {
        if (force) process_.kill();
        else process_.terminate();
    }
}

void RunWindow::stop()
{
    if (finished_ || stopping_) return;
    stopping_ = true;
    initializeTimer_.stop();
    permissions_.clear();
    showPermission();
    if (composer_) { composer_->setEnabled(false); send_->setEnabled(false); }
    phase_ = tr("Stopping…");
    updateStatus();
    stop_->setEnabled(false);
    signalProcess(false);
    killTimer_.start(2000);
}

void RunWindow::closeEvent(QCloseEvent *event)
{
    if (!finished_)
    {
        closeWhenFinished_ = true;
        stop();
        event->ignore();
    }
    else event->accept();
}

void RunWindow::finish(const QString &status)
{
    if (finished_) return;
    finished_ = true;
    timer_.stop();
    initializeTimer_.stop();
    killTimer_.stop();
    permissions_.clear();
    showPermission();
    renderAnswer();
    if (composer_) { composer_->setEnabled(false); send_->setEnabled(false); }

    if (stopping_) signalProcess(true); // Reap tools that ignored termination.
    processGroup_ = 0;
    progress_->hide();
    stop_->setEnabled(false);
    close_->setEnabled(true);
    status_->setText(tr("%1 · %2 s").arg(status).arg(elapsed_.elapsed() / 1000));
    if (closeWhenFinished_) close();
}

void RunWindow::updateStatus()
{
    const auto phase = permissions_.isEmpty() ? phase_ : tr("Waiting for your response");
    status_->setText(tr("%1 · %2 s").arg(phase).arg(elapsed_.elapsed() / 1000));
    status_->setToolTip(status_->text());
}

void RunWindow::activity(const QString &text)
{
    if (text.trimmed().isEmpty()) return;
    activity_->appendPlainText(text.trimmed());
    if (!stopping_ && !finished_)
    {
        phase_ = text.simplified().left(120);
        updateStatus();
    }
}

void RunWindow::appendAnswer(const QString &text)
{
    answerText_ += text;
    copy_->setEnabled(!answerText_.isEmpty());
    if (!renderTimer_.isActive()) renderTimer_.start();
}

void RunWindow::renderAnswer()
{
    renderTimer_.stop();
    auto *scroll = answer_->verticalScrollBar();
    const int previous = scroll->value();
    const bool atBottom = previous >= scroll->maximum() - 8;
    QTextDocument document;
    document.setDefaultFont(answer_->document()->defaultFont());
    document.setDefaultStyleSheet(answer_->document()->defaultStyleSheet());
    document.setMarkdown(answerText_, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) | QTextDocument::MarkdownNoHTML);
    QString html = document.toHtml();
    html = html.mid(html.indexOf(u"<body"));
    html = html.mid(html.indexOf(u'>') + 1);
    html = html.left(html.lastIndexOf(u"</body>"));
    answer_->setHtml(historyHtml_ + userPrompt_ + html);
    scroll->setValue(atBottom ? scroll->maximum() : previous);
}

bool RunWindow::writeMessage(const QJsonObject &message)
{
    if (process_.state() != QProcess::Running || stopping_) return false;
    const auto bytes = QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
    if (process_.write(bytes) == bytes.size()) return true;
    activity(tr("Could not send a response to Claude."));
    stop();
    return false;
}

void RunWindow::sendMessage(const QString &text)
{
    if (finished_ || stopping_ || !initialized_) return;
    if (!answerText_.isEmpty())
    {
        renderAnswer();
        historyHtml_ = answer_->document()->toHtml();
        historyHtml_ = historyHtml_.mid(historyHtml_.indexOf(u"<body"));
        historyHtml_ = historyHtml_.mid(historyHtml_.indexOf(u'>') + 1);
        historyHtml_ = historyHtml_.left(historyHtml_.lastIndexOf(u"</body>"));
        userPrompt_ = u"<hr><p><b>You</b></p><p>"_s + text.toHtmlEscaped().replace(u"\n"_s, u"<br>"_s)
                      + u"</p><p><b>Claude</b></p>"_s;
    }
    answerText_.clear();
    streamedText_ = false;
    failed_ = false;
    resultReceived_ = false;
    sessionIdle_ = false;
    turnActive_ = true;
    composer_->setEnabled(false);
    send_->setEnabled(false);
    stop_->setEnabled(true);
    copy_->setEnabled(false);
    progress_->show();
    elapsed_.restart();
    timer_.start(250);
    phase_ = tr("Working…");
    updateStatus();
    renderAnswer();
    writeMessage({{u"type"_s, u"user"_s}, {u"session_id"_s, u""_s},
                  {u"parent_tool_use_id"_s, QJsonValue::Null}, {u"client_composed"_s, true},
                  {u"message"_s, QJsonObject{{u"role"_s, u"user"_s}, {u"content"_s, text}}}});
}

void RunWindow::completeTurn()
{
    turnActive_ = false;
    renderAnswer();
    timer_.stop();
    phase_ = failed_ ? tr("Task failed · open Details") : tr("Done · ready for a follow-up");
    updateStatus();
    progress_->hide();
    stop_->setEnabled(false);
    close_->setEnabled(true);
    composer_->setEnabled(!finished_ && !stopping_);
    send_->setEnabled(composer_->isEnabled() && !composer_->toPlainText().trimmed().isEmpty());
    composer_->setFocus();
}

void RunWindow::showPermission()
{
    // Rebuild only when the visible request changes. The queue also covers sub-agents.
    questions_.clear();
    if (auto *layout = permission_->layout())
    {
        while (auto *item = layout->takeAt(0)) { delete item->widget(); delete item; }
        delete layout;
    }
    permission_->setVisible(!permissions_.isEmpty());
    if (permissions_.isEmpty()) return;
    const auto request = permissions_.first()[u"request"_s].toObject();
    const bool asking = request[u"tool_name"_s] == u"AskUserQuestion"_s;
    auto *layout = new QVBoxLayout(permission_);
    layout->setContentsMargins(16, 12, 16, 12);
    auto *title = new QLabel(asking ? tr("Claude has a question")
                                   : tr("Permission needed · %1").arg(request[u"tool_name"_s].toString()));
    title->setTextFormat(Qt::PlainText);
    title->setWordWrap(true);
    layout->addWidget(title);
    const auto input = request[u"input"_s].toObject();
    const auto description = request[u"description"_s].toString(input[u"description"_s].toString());
    if (!description.isEmpty())
    {
        auto *label = new QLabel(description);
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        layout->addWidget(label);
    }
    if (asking)
    {
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setMaximumHeight(220);
        auto *form = new QWidget;
        auto *formLayout = new QVBoxLayout(form);
        for (const auto &entry : input[u"questions"_s].toArray())
        {
            const auto question = entry.toObject();
            const auto text = question[u"question"_s].toString();
            auto *label = new QLabel(text);
            label->setTextFormat(Qt::PlainText);
            label->setWordWrap(true);
            formLayout->addWidget(label);
            auto *answer = new QLineEdit;
            answer->setObjectName(u"questionAnswer"_s);
            answer->setPlaceholderText(tr("Choose below or type your answer"));
            auto *group = new QButtonGroup(form);
            group->setExclusive(!question[u"multiSelect"_s].toBool());
            for (const auto &option : question[u"options"_s].toArray())
            {
                const auto obj = option.toObject();
                auto *choice = new QCheckBox(obj[u"label"_s].toString());
                choice->setToolTip(obj[u"description"_s].toString());
                group->addButton(choice);
                formLayout->addWidget(choice);
            }
            connect(group, &QButtonGroup::buttonToggled, answer, [group, answer] {
                QStringList selected;
                for (auto *button : group->buttons()) if (button->isChecked()) selected << button->text();
                answer->setText(selected.join(u", "_s));
            });
            formLayout->addWidget(answer);
            questions_.append({text, answer});
        }
        scroll->setWidget(form);
        layout->addWidget(scroll);
    }
    else
    {
        auto *details = new QPlainTextEdit;
        details->setObjectName(u"permissionInput"_s);
        details->setReadOnly(true);
        details->setMaximumHeight(130);
        details->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        // A command is what the user is approving. Other tools retain their full input.
        details->setPlainText(request[u"tool_name"_s] == u"Bash"_s && input.contains(u"command"_s)
            ? input[u"command"_s].toString()
            : QString::fromUtf8(QJsonDocument(input).toJson(QJsonDocument::Indented)));
        details->setFixedHeight(qBound(54, (details->document()->blockCount() + 1)
                                            * details->fontMetrics().height() + 20, 130));
        layout->addWidget(details);
    }
    auto *actions = new QWidget;
    auto *row = new QHBoxLayout(actions);
    row->setContentsMargins(0, 0, 0, 0);
    auto *deny = new QPushButton(asking ? tr("Skip") : tr("Deny"));
    deny->setObjectName(u"denyPermission"_s);
    row->addWidget(deny);
    row->addStretch();
    auto *allow = new QPushButton(asking ? tr("Send answer") : tr("Allow once"));
    allow->setObjectName(u"allowPermission"_s);
    row->addWidget(allow);
    if (asking)
    {
        allow->setEnabled(false);
        for (const auto &question : questions_)
            connect(question.second, &QLineEdit::textChanged, allow, [this, allow] {
                allow->setEnabled(!questions_.isEmpty() && std::all_of(questions_.begin(), questions_.end(),
                    [](const auto &q) { return !q.second->text().trimmed().isEmpty(); }));
            });
    }
    connect(allow, &QPushButton::clicked, this, [this] { answerPermission(true); });
    connect(deny, &QPushButton::clicked, this, [this] { answerPermission(false); });
    layout->addWidget(actions);
    updateStatus();
}

void RunWindow::answerPermission(bool allow)
{
    if (permissions_.isEmpty() || stopping_ || finished_) return;
    const auto event = permissions_.takeFirst();
    auto input = event[u"request"_s].toObject()[u"input"_s].toObject();
    if (allow && !questions_.isEmpty())
    {
        QJsonObject answers;
        for (const auto &question : questions_) answers[question.first] = question.second->text();
        input[u"answers"_s] = answers;
    }
    QJsonObject decision{{u"behavior"_s, allow ? u"allow"_s : u"deny"_s}};
    if (allow) decision[u"updatedInput"_s] = input;
    else decision[u"message"_s] = tr("The user declined this request. Continue without this action.");
    writeMessage({{u"type"_s, u"control_response"_s},
                  {u"response"_s, QJsonObject{{u"subtype"_s, u"success"_s},
                      {u"request_id"_s, event[u"request_id"_s]}, {u"response"_s, decision}}}});
    showPermission();
    phase_ = tr("Working…");
    updateStatus();
}

void RunWindow::readOutput(bool flush)
{
    pending_ += process_.readAllStandardOutput();
    qsizetype end;
    while ((end = pending_.indexOf('\n')) >= 0)
    {
        consumeLine(pending_.left(end));
        pending_.remove(0, end + 1);
    }
    if (flush && !pending_.isEmpty())
    {
        consumeLine(pending_);
        pending_.clear();
    }
    // A broken CLI must not accumulate an unbounded unterminated record.
    if (pending_.size() > 8 * 1024 * 1024)
    {
        activity(tr("Output record exceeded 8 MiB; stopping the process."));
        pending_.clear();
        stop();
    }
}

void RunWindow::consumeLine(const QByteArray &line)
{
    if (line.trimmed().isEmpty()) return;
    QJsonParseError error;
    const auto doc = QJsonDocument::fromJson(line, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject())
    {
        activity(QString::fromUtf8(line));
        return;
    }
    if (provider_ == Provider::Claude) consumeClaude(doc.object());
    else consumeCodex(doc.object());
}

void RunWindow::consumeClaude(const QJsonObject &event)
{
    const auto type = event[u"type"_s].toString();
    // Control requests must be handled before filtering out sub-agent output.
    if (type == u"control_response")
    {
        const auto response = event[u"response"_s].toObject();
        if (response[u"request_id"_s] == u"albert-init"_s && !initialized_ && !stopping_)
        {
            initializeTimer_.stop();
            if (response[u"subtype"_s] == u"success"_s)
            {
                initialized_ = true;
                sendMessage(initialPrompt_);
                initialPrompt_.clear();
            }
            else { activity(response[u"error"_s].toString()); stop(); }
        }
        return;
    }
    if (type == u"control_request")
    {
        const auto id = event[u"request_id"_s].toString();
        if (id.isEmpty() || stopping_ || finished_) return;
        const auto request = event[u"request"_s].toObject();
        if (request[u"subtype"_s] != u"can_use_tool"_s)
        {
            writeMessage({{u"type"_s, u"control_response"_s}, {u"response"_s,
                QJsonObject{{u"subtype"_s, u"error"_s}, {u"request_id"_s, id},
                            {u"error"_s, u"Unsupported control request"_s}}}});
            return;
        }
        for (const auto &pending : permissions_) if (pending[u"request_id"_s] == id) return;
        permissions_.append(event);
        if (permissions_.size() == 1) showPermission();
        return;
    }
    if (type == u"control_cancel_request")
    {
        const bool visible = !permissions_.isEmpty()
            && permissions_.first()[u"request_id"_s] == event[u"request_id"_s];
        permissions_.removeIf([&](const auto &p) { return p[u"request_id"_s] == event[u"request_id"_s]; });
        if (visible) showPermission();
        updateStatus();
        return;
    }
    // Only the main conversation supplies the answer; delegation remains visible in the footer.
    if (!event[u"parent_tool_use_id"_s].toString().isEmpty())
    {
        if (type == u"assistant") activity(tr("Sub-agent working…"));
        return;
    }
    if (type == u"stream_event")
    {
        const auto stream = event[u"event"_s].toObject();
        const auto subtype = stream[u"type"_s].toString();
        if (subtype == u"message_start")
        {
            streamedText_ = false;
            resultReceived_ = false;
            if (!answerText_.isEmpty()) appendAnswer(u"\n\n"_s);
        }
        else if (subtype == u"content_block_delta")
        {
            const auto delta = stream[u"delta"_s].toObject();
            if (delta[u"type"_s] == u"text_delta"_s)
            {
                if (!stopping_) phase_ = tr("Writing response…");
                streamedText_ = true;
                appendAnswer(delta[u"text"_s].toString());
            }
            else if (delta[u"type"_s] == u"thinking_delta"_s && !stopping_)
                phase_ = tr("Thinking…");
        }
        else if (subtype == u"content_block_start")
        {
            const auto block = stream[u"content_block"_s].toObject();
            if (block[u"type"_s] == u"tool_use"_s)
                activity(tr("Running tool: %1").arg(block[u"name"_s].toString()));
        }
    }
    else if (type == u"assistant")
    {
        for (const auto &value : event[u"message"_s].toObject()[u"content"_s].toArray())
        {
            const auto block = value.toObject();
            if (block[u"type"_s] == u"text"_s && !streamedText_)
                appendAnswer(block[u"text"_s].toString());
            else if (block[u"type"_s] == u"tool_use"_s)
                activity(tr("Tool: %1").arg(block[u"name"_s].toString()));
        }
    }
    else if (type == u"result")
    {
        failed_ = event[u"is_error"_s].toBool();
        const auto result = event[u"result"_s].toString();
        if (!result.isEmpty()) { answerText_ = result; copy_->setEnabled(true); }
        resultReceived_ = true;
        for (const auto &error : event[u"errors"_s].toArray()) activity(error.toString());
        if (failed_) activity(result.isEmpty() ? event[u"subtype"_s].toString() : result);
        if (!event[u"permission_denials"_s].toArray().isEmpty())
            activity(tr("Some tools were denied by your permission rules. You can discuss alternatives in a follow-up."));
        renderAnswer();
        if (!stopping_ && (!sessionStateKnown_ || sessionIdle_)) completeTurn();
    }
    else if (type == u"system")
    {
        const auto subtype = event[u"subtype"_s].toString();
        if (subtype == u"session_state_changed")
        {
            sessionStateKnown_ = true;
            sessionIdle_ = event[u"state"_s] == u"idle"_s;
            if (sessionIdle_ && resultReceived_ && !stopping_) completeTurn();
            else if (!sessionIdle_ && !stopping_)
            {
                turnActive_ = true;
                composer_->setEnabled(false);
                send_->setEnabled(false);
                stop_->setEnabled(true);
                progress_->show();
                timer_.start(250);
            }
        }
        else if (subtype == u"task_started" || subtype == u"task_progress")
            activity(tr("Sub-agent: %1").arg(event[u"description"_s].toString(tr("Working…"))));
        else if (subtype == u"task_notification")
            activity(tr("Sub-agent %1").arg(event[u"status"_s].toString()));
        else activity(tr("Session: %1").arg(subtype));
    }
}

void RunWindow::consumeCodex(const QJsonObject &event)
{
    const auto type = event[u"type"_s].toString();
    if (type == u"turn.failed" || type == u"error")
    {
        failed_ = true;
        activity(event[u"message"_s].toString(event[u"error"_s].toObject()[u"message"_s].toString()));
    }
    else if (type.startsWith(u"item."))
    {
        const auto item = event[u"item"_s].toObject();
        const auto kind = item[u"type"_s].toString();
        const bool complete = type == u"item.completed";
        if (kind == u"agent_message" && complete)
        {
            if (!answerText_.isEmpty()) appendAnswer(u"\n\n"_s);
            appendAnswer(item[u"text"_s].toString());
        }
        else if (kind == u"command_execution")
        {
            activity(tr("%1: %2").arg(complete ? tr("Command finished") : tr("Running command"),
                                           item[u"command"_s].toString()));
            if (complete) activity(item[u"aggregated_output"_s].toString());
        }
        else if (kind == u"mcp_tool_call")
            activity(tr("Tool %1: %2 / %3").arg(item[u"status"_s].toString(),
                item[u"server"_s].toString(), item[u"tool"_s].toString()));
        else if (kind == u"error") activity(item[u"message"_s].toString());
        else if (kind == u"reasoning" && complete) activity(item[u"text"_s].toString());
        else if (kind == u"web_search") activity(tr("Searching the web: %1").arg(item[u"query"_s].toString()));
        else if (kind == u"file_change") activity(tr("Updating files"));
        else if (kind == u"todo_list") activity(tr("Updating task progress"));
    }
    else if (type == u"thread.started") activity(tr("Session started"));
    else if (type == u"turn.started") activity(tr("Working…"));
    else if (type == u"turn.completed") activity(tr("Response complete"));
}
}
