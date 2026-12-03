// Copyright (c) 2022-2026 Manuel Schneider
#pragma once

#include <QDesktopServices>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QScrollBar>
#include <QTextBrowser>
#include <QTextDocument>

namespace albert
{
inline constexpr qint64 markdownPreviewSizeLimit = 2 * 1024 * 1024;

inline bool isMarkdownPreviewable(const QString &path)
{
    const QFileInfo file(path);
    return file.isFile() && file.isReadable() && file.size() <= markdownPreviewSizeLimit;
}

// Shared typography and reading surface for file previews and assistant output.
inline void configureMarkdownPreview(QTextBrowser *v)
{
    using namespace Qt::StringLiterals;
    v->setFrameShape(QFrame::NoFrame);
    v->setOpenExternalLinks(false);
    v->setOpenLinks(false);
    QObject::connect(v, &QTextBrowser::anchorClicked, v,
                     [](const QUrl &u){ QDesktopServices::openUrl(u); });
    v->viewport()->setAutoFillBackground(false);

    const auto families = QStringList{u"Inter"_s, u"SF Pro Text"_s, u"Segoe UI"_s, u"Noto Sans"_s};
    QFont font = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    font.setFamilies(families);
    font.setPointSizeF(12);
    v->document()->setDefaultFont(font);
    v->document()->setDocumentMargin(28);
    v->document()->setDefaultStyleSheet(uR"(
        body { line-height: 160%; }
        h1 { font-size: 26pt; font-weight: 800; margin-top: 8px; margin-bottom: 14px; }
        h2 { font-size: 19pt; font-weight: 700; margin-top: 26px; margin-bottom: 10px; }
        h3 { font-size: 15pt; font-weight: 650; margin-top: 22px; margin-bottom: 8px; }
        h4, h5, h6 { font-size: 12.5pt; font-weight: 650; margin-top: 18px; margin-bottom: 6px; }
        p { margin-top: 4px; margin-bottom: 10px; line-height: 165%; }
        li { margin-bottom: 4px; line-height: 160%; }
        a { color: #6cb0ff; text-decoration: none; }
        code { font-family: 'JetBrains Mono', 'Fira Code', 'Cascadia Code', 'DejaVu Sans Mono', monospace;
               font-size: 10.5pt; background-color: rgba(127,127,127,0.20); }
        pre { font-family: 'JetBrains Mono', 'Fira Code', 'Cascadia Code', 'DejaVu Sans Mono', monospace;
              font-size: 10.5pt; background-color: rgba(127,127,127,0.14);
              margin-top: 8px; margin-bottom: 12px; line-height: 140%; }
        blockquote { color: #9aa0a6; margin-left: 8px; }
        th { font-weight: 700; background-color: rgba(127,127,127,0.20); padding: 6px; }
        td { padding: 6px; }
        hr { color: rgba(127,127,127,0.4); }
    )"_s);
}

// Shared file renderer for Files and Obsidian quick view actions.
inline QTextBrowser *createMarkdownPreview(const QString &path)
{
    if (!isMarkdownPreviewable(path))
        return nullptr;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return nullptr;
    const auto content = file.read(markdownPreviewSizeLimit + 1);
    if (file.error() != QFileDevice::NoError || content.size() > markdownPreviewSizeLimit)
        return nullptr;

    auto *view = new QTextBrowser;
    configureMarkdownPreview(view);
    view->document()->setMarkdown(QString::fromUtf8(content), QTextDocument::MarkdownDialectGitHub);
    view->moveCursor(QTextCursor::Start);
    view->verticalScrollBar()->setValue(0);
    return view;
}
}
