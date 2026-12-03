#pragma once
#include "runwindow.h"
#include <QPointer>
#include <albert/extensionplugin.h>
#include <albert/globalqueryhandler.h>

namespace airunner
{
class PluginBase : public albert::ExtensionPlugin, public albert::GlobalQueryHandler
{
public:
    explicit PluginBase(Provider provider);
    ~PluginBase() override;
    QString defaultTrigger() const override;
    QString synopsis(const QString &) const override;
    std::vector<albert::RankItem> rankItems(albert::QueryContext &context) override;
    QWidget *buildConfigWidget() override;

private:
    QString executable() const;
    QString directory() const;
    void launch(const QString &prompt);
    Provider provider_;
    QList<QPointer<RunWindow>> windows_;
};
}
