#pragma once
#include <QString>
#include <QMap>
#include <albert/extensionplugin.h>
#include <albert/globalqueryhandler.h>
#include <albert/plugindependency.h>
#include <albert/plugin/applications.h>
#include <memory>
class QNetworkAccessManager;
class McpOAuth;
class QUrl;
class OllamaItem;

class Plugin : public albert::ExtensionPlugin,
               public albert::GlobalQueryHandler
{
    ALBERT_PLUGIN

public:
    Plugin();
    ~Plugin();

    QWidget *buildConfigWidget() override;
    QString synopsis(const QString &) const override;
    QString defaultTrigger() const override;
    std::vector<albert::RankItem> rankItems(albert::QueryContext &) override;

    QString host() const;
    QString model() const;  ///< Configured model, empty means auto-detect
    bool autoStart() const;
    QString mcpConfig() const;
    McpOAuth *mcpAuthentication(const QUrl &url);

    /// Starts `ollama serve` detached. Returns false if the executable was not found.
    bool startServer() const;

    /// Runs a *vetted* command in a visible terminal. Returns false if it was rejected.
    bool runCommand(const QString &command) const;

private:
    QWidget *makePreview(const QString &prompt);
    void updateModelItem(const std::shared_ptr<OllamaItem> &item);

    // Remembered from the last answer, for the secondary item actions
    QString last_answer_;
    QString last_command_;
    QMap<QString, McpOAuth *> mcp_authentication_;

    albert::StrongDependency<applications::Plugin> apps_{QStringLiteral("applications")};
};
