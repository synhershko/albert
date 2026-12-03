#include "answerview.h"
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QEvent>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QKeyEvent>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QVBoxLayout>
using namespace Qt::StringLiterals;

namespace {
// Model answers may contain Markdown, but images must not load local files or remote resources.
class AnswerBrowser : public QTextBrowser
{
    QVariant loadResource(int type, const QUrl &url) override
    {
        if (type == QTextDocument::ImageResource)
            return {};
        return QTextBrowser::loadResource(type, url);
    }
};
}

AnswerView::AnswerView(QWidget *parent) : QWidget(parent)
{
    setObjectName(u"ollamaAnswer"_s);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 18, 24, 18);
    layout->setSpacing(16);

    auto *header = new QHBoxLayout;
    header->setSpacing(12);
    auto *icon = new QLabel;
    icon->setPixmap(QPixmap(u":ollama"_s).scaled(28, 28, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    header->addWidget(icon);
    auto *title = new QLabel(tr("Ollama"));
    auto title_font = font();
    title_font.setPointSize(18);
    title_font.setWeight(QFont::DemiBold);
    title->setFont(title_font);
    header->addWidget(title);
    header->addStretch();
    model_ = new QLabel(tr("Local assistant"));
    model_->setObjectName(u"modelBadge"_s);
    model_->setTextFormat(Qt::PlainText);
    model_->setMaximumWidth(360);
    header->addWidget(model_);
    layout->addLayout(header);

    progress_ = new QProgressBar;
    progress_->setRange(0, 0);
    progress_->setTextVisible(false);
    progress_->setFixedHeight(3);
    layout->addWidget(progress_);

    text_ = new AnswerBrowser;
    text_->setObjectName(u"answerText"_s);
    text_->setFrameShape(QFrame::NoFrame);
    text_->setOpenLinks(false);
    text_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto body_font = font();
    body_font.setFamilies({u"Inter"_s, u"Segoe UI"_s, body_font.family()});
    body_font.setPointSizeF(qMax(14.0, body_font.pointSizeF() + 3.0));
    text_->setFont(body_font);
    text_->document()->setDocumentMargin(2);
    connect(text_, &QTextBrowser::anchorClicked, this, [](const QUrl &url) {
        if (url.scheme() == u"https" || url.scheme() == u"http" || url.scheme() == u"mailto")
            QDesktopServices::openUrl(url);
    });
    layout->addWidget(text_, 1);

    command_card_ = new QWidget;
    command_card_->setObjectName(u"commandCard"_s);
    auto *command_layout = new QVBoxLayout(command_card_);
    command_layout->setContentsMargins(16, 14, 16, 14);
    command_layout->setSpacing(10);
    command_title_ = new QLabel(tr("SUGGESTED COMMAND"));
    command_title_->setObjectName(u"commandTitle"_s);
    command_title_->setTextFormat(Qt::PlainText);
    command_layout->addWidget(command_title_);
    command_text_ = new QLabel;
    command_text_->setTextFormat(Qt::PlainText);
    command_text_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    command_text_->setWordWrap(true);
    auto code_font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    code_font.setPointSize(12);
    command_text_->setFont(code_font);
    command_layout->addWidget(command_text_);
    auto *command_actions = new QHBoxLayout;
    run_ = new QPushButton(tr("Run in terminal"));
    run_->setObjectName(u"runCommand"_s);
    connect(run_, &QPushButton::clicked, this, [this] { emit runCommandRequested(command_); });
    command_actions->addWidget(run_);
    auto *copy_command = new QPushButton(tr("Copy command"));
    connect(copy_command, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(command_);
    });
    command_actions->addWidget(copy_command);
    command_actions->addStretch();
    command_layout->addLayout(command_actions);
    layout->addWidget(command_card_);
    command_card_->hide();

    auto *footer = new QHBoxLayout;
    status_ = new QLabel;
    status_->setObjectName(u"answerStatus"_s);
    footer->addWidget(status_);
    footer->addStretch();
    copy_ = new QPushButton(tr("Copy answer"));
    copy_->setObjectName(u"copyAnswer"_s);
    copy_->setEnabled(false);
    connect(copy_, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(answer_);
        copy_->setText(tr("Copied"));
        QTimer::singleShot(1800, this, [this] { copy_->setText(tr("Copy answer")); });
    });
    footer->addWidget(copy_);
    layout->addLayout(footer);
    mcp_warning_ = new QLabel;
    mcp_warning_->setObjectName(u"mcpWarning"_s);
    mcp_warning_->setTextFormat(Qt::RichText);
    mcp_warning_->setWordWrap(true);
    mcp_warning_->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
    mcp_warning_->setOpenExternalLinks(false);
    connect(mcp_warning_, &QLabel::linkActivated, this, [this](const QString &link) {
        bool ok;
        const auto index = link.toInt(&ok);
        if (ok) emit mcpAuthenticationRequested(index);
    });
    layout->addWidget(mcp_warning_);
    mcp_warning_->hide();
    setStatus(tr("Asking Ollama…"));
}

void AnswerView::setMcpWarning(const QString &html, const QString &details)
{
    mcp_warning_->setText(html);
    mcp_warning_->setToolTip(details);
    mcp_warning_->setVisible(!html.isEmpty());
}

void AnswerView::setModel(const QString &model)
{
    model_->setText(model);
    model_->setToolTip(model);
}

void AnswerView::setStatus(const QString &text, bool error)
{
    ready_ = false;
    error_ = error;
    status_->setText(error ? tr("Couldn’t complete the request") : tr("Working on your answer…"));
    progress_->setVisible(!error);
    command_card_->hide();
    copy_->setEnabled(false);
    text_->setPlainText(text);
    formatAnswer();
    applyColors();
}

void AnswerView::setAnswer(const QString &answer, const QString &command, const QString &blockedReason)
{
    answer_ = answer;
    command_ = command;
    ready_ = true;
    error_ = false;
    progress_->hide();
    status_->setText(tr("Answer ready"));
    copy_->setEnabled(!answer.isEmpty());
    text_->document()->setMarkdown(answer, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub)
                                              | QTextDocument::MarkdownNoHTML);
    formatAnswer();
    text_->verticalScrollBar()->setValue(0);
    command_card_->setVisible(!command.isEmpty());
    command_title_->setText(blockedReason.isEmpty() ? tr("SUGGESTED COMMAND")
                                                   : tr("COMMAND BLOCKED · %1").arg(blockedReason));
    command_text_->setText(u"$ "_s + command);
    run_->setVisible(blockedReason.isEmpty());
    applyColors();
}

void AnswerView::formatAnswer()
{
    const bool dark = palette().color(QPalette::Text).lightness() > 128;
    const auto code_background = dark ? QColor(138, 164, 190, 22) : QColor(42, 72, 100, 14);
    for (auto block = text_->document()->begin(); block.isValid(); block = block.next())
    {
        QTextCursor cursor(block);
        auto format = block.blockFormat();
        format.setLineHeight(145, QTextBlockFormat::ProportionalHeight);
        format.setBottomMargin(block.textList() ? 5 : 12);
        if (format.headingLevel())
        {
            format.setTopMargin(block.position() ? 14 : 0);
            format.setBottomMargin(10);
        }
        if (format.hasProperty(QTextFormat::BlockCodeFence))
        {
            format.setBackground(code_background);
            format.setLeftMargin(12);
            format.setRightMargin(12);
            format.setNonBreakableLines(false);
        }
        cursor.setBlockFormat(format);
    }
}

void AnswerView::keyPressEvent(QKeyEvent *event)
{
    auto *scroll = text_->verticalScrollBar();
    switch (event->key()) {
    case Qt::Key_Up: scroll->setValue(scroll->value() - scroll->singleStep()); break;
    case Qt::Key_Down: scroll->setValue(scroll->value() + scroll->singleStep()); break;
    case Qt::Key_PageUp: scroll->setValue(scroll->value() - scroll->pageStep()); break;
    case Qt::Key_PageDown: scroll->setValue(scroll->value() + scroll->pageStep()); break;
    case Qt::Key_Home: scroll->setValue(scroll->minimum()); break;
    case Qt::Key_End: scroll->setValue(scroll->maximum()); break;
    default:
        QWidget::keyPressEvent(event);
        return;
    }
    event->accept();
}

void AnswerView::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange && text_)
        applyColors();
}

void AnswerView::applyColors()
{
    if (updating_colors_)
        return;
    const QScopedValueRollback guard(updating_colors_, true);
    const bool dark = palette().color(QPalette::Text).lightness() > 128;
    const auto muted = dark ? u"#a6b2c3"_s : u"#526279"_s;
    const auto accent = dark ? u"#86d9ca"_s : u"#146b60"_s;
    const auto surface = dark ? u"rgba(138,164,190,18)"_s : u"rgba(42,72,100,12)"_s;
    const auto border = dark ? u"rgba(160,183,207,38)"_s : u"rgba(42,72,100,30)"_s;
    setStyleSheet(uR"(
        QWidget#ollamaAnswer { background: transparent; }
        QTextBrowser#answerText { background: transparent; border: none; }
        QLabel#modelBadge { color: %1; background: %3; border: 1px solid %4;
                            border-radius: 9px; padding: 5px 10px; font-size: 10pt; }
        QWidget#commandCard { background: %3; border: 1px solid %4; border-radius: 12px; }
        QLabel#commandTitle { color: %1; font-size: 9pt; font-weight: 600; }
        QLabel#answerStatus { color: %1; font-size: 10pt; }
        QLabel#mcpWarning { color: %1; font-size: 9pt; }
        QPushButton { background: %3; border: 1px solid %4; border-radius: 8px;
                      padding: 7px 13px; font-size: 10pt; font-weight: 500; }
        QPushButton:hover { border-color: %2; }
        QPushButton:pressed { background: %4; }
        QPushButton:disabled { color: %1; background: transparent; border-color: transparent; }
        QPushButton#runCommand { color: %2; border-color: %2; }
        QProgressBar { background: %3; border: none; border-radius: 1px; }
        QProgressBar::chunk { background: %2; border-radius: 1px; }
        QScrollBar:vertical { background: transparent; width: 7px; margin: 0; }
        QScrollBar::handle:vertical { background: %4; min-height: 28px; border-radius: 3px; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
    )"_s.arg(muted, accent, surface, border));
    status_->setStyleSheet(u"color: %1;"_s.arg(error_ ? (dark ? u"#ffaba3"_s : u"#a63131"_s)
                                                    : ready_ ? accent : muted));
    if (ready_)
        formatAnswer();
}
