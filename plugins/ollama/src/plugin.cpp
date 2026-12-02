#include "commandsafety.h"
#include "plugin.h"
#include <QApplication>
#include <QClipboard>
#include <QFormLayout>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QLabel>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPushButton>
#include <QSettings>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <albert/icon.h>
#include <albert/logging.h>
#include <albert/standarditem.h>
ALBERT_LOGGING_CATEGORY("ollama")
using namespace Qt::StringLiterals;
using namespace albert;
using namespace std;

namespace
{

const auto key_host = u"host"_s;
const auto key_model = u"model"_s;
const auto def_host = u"http://localhost:11434"_s;
const auto def_model = u"qwen3"_s;

const auto system_prompt = QStringLiteral(
    "You are a concise assistant inside a desktop launcher on Linux. "
    "Reply ONLY with JSON of the form {\"answer\": string, \"command\": string}. "
    "'answer' is a short plain-text answer, no markdown headings. "
    "'command' is a single-line POSIX shell command ONLY if running a command is clearly the best "
    "way to fulfil the request; otherwise it is an empty string. "
    "A command must be safe: read-only or trivially reversible, never use sudo, never delete, "
    "overwrite, move, format, kill, shut down or reconfigure anything, never redirect output to "
    "files, never pipe into a shell or interpreter, never use command substitution. "
    "If the request needs such an action, leave 'command' empty and explain in 'answer'.");

QJsonObject responseSchema()
{
    return {
        {u"type"_s, u"object"_s},
        {u"properties"_s, QJsonObject{{u"answer"_s, QJsonObject{{u"type"_s, u"string"_s}}},
                                   {u"command"_s, QJsonObject{{u"type"_s, u"string"_s}}}}},
        {u"required"_s, QJsonArray{u"answer"_s, u"command"_s}},
    };
}

///
/// Inline preview: sends the prompt, shows the answer and an optional vetted command.
///
class AnswerWidget : public QWidget
{
public:
    AnswerWidget(Plugin &plugin, const QString &prompt,
                 function<void(const QString&, const QString&)> on_result)
        : plugin_(plugin), on_result_(std::move(on_result))
    {
        auto *l = new QVBoxLayout(this);
        text_ = new QTextBrowser;
        text_->setFrameShape(QFrame::NoFrame);
        text_->setOpenExternalLinks(true);
        text_->setPlainText(tr("Asking %1…").arg(plugin.model()));
        l->addWidget(text_, 1);

        command_label_ = new QLabel;
        command_label_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        command_label_->setWordWrap(true);
        command_label_->hide();
        l->addWidget(command_label_);

        run_button_ = new QPushButton(tr("Run in terminal"));
        run_button_->hide();
        l->addWidget(run_button_, 0, Qt::AlignLeft);
        connect(run_button_, &QPushButton::clicked, this, [this] {
            if (!plugin_.runCommand(command_))
                command_label_->setText(tr("Blocked: command failed the safety check."));
        });

        nam_ = new QNetworkAccessManager(this);  // replies are children → aborted with widget
        send(prompt);
    }

private:
    void send(const QString &prompt)
    {
        QJsonObject body{
            {u"model"_s, plugin_.model()},
            {u"stream"_s, false},
            {u"think"_s, false},  // qwen3: skip the thinking phase, we want a fast answer
            {u"format"_s, responseSchema()},
            {u"keep_alive"_s, u"10m"_s},
            {u"options"_s, QJsonObject{{u"temperature"_s, 0.2}}},
            {u"messages"_s, QJsonArray{QJsonObject{{u"role"_s, u"system"_s}, {u"content"_s, system_prompt}},
                                    QJsonObject{{u"role"_s, u"user"_s}, {u"content"_s, prompt}}}},
        };

        QNetworkRequest req(QUrl(plugin_.host() + u"/api/chat"_s));
        req.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_s);
        req.setTransferTimeout(120'000);

        auto *reply = nam_->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            reply->deleteLater();
            if (reply->error() != QNetworkReply::NoError)
            {
                text_->setPlainText(tr("Ollama request failed: %1\n%2")
                                        .arg(reply->errorString(),
                                             QString::fromUtf8(reply->readAll()).left(300)));
                return;
            }
            const auto msg = QJsonDocument::fromJson(reply->readAll())
                                 .object()[u"message"_s].toObject();
            const auto result = QJsonDocument::fromJson(
                                    msg[u"content"_s].toString().toUtf8()).object();
            if (result.isEmpty())
            {
                text_->setPlainText(msg[u"content"_s].toString());  // model ignored the schema
                return;
            }
            show(result[u"answer"_s].toString().trimmed(),
                 result[u"command"_s].toString().trimmed());
        });
    }

    void show(const QString &answer, QString command)
    {
        text_->setPlainText(answer);

        if (!command.isEmpty())
        {
            if (const auto reason = checkCommandSafety(command); !reason.isEmpty())
            {
                command_label_->setText(tr("Suggested command withheld (%1):\n%2")
                                            .arg(reason, command));
                command_label_->show();
                command.clear();
            }
            else
            {
                command_ = command;
                command_label_->setText(u"<tt>$ %1</tt>"_s.arg(command.toHtmlEscaped()));
                command_label_->show();
                run_button_->show();
            }
        }
        on_result_(answer, command);
    }

    Plugin &plugin_;
    function<void(const QString&, const QString&)> on_result_;
    QNetworkAccessManager *nam_;
    QTextBrowser *text_;
    QLabel *command_label_;
    QPushButton *run_button_;
    QString command_;
};

}  // namespace

Plugin::Plugin() = default;
Plugin::~Plugin() = default;

QString Plugin::host() const
{ return settings()->value(key_host, def_host).toString().remove(QRegularExpression(u"/+$"_s)); }

QString Plugin::model() const { return settings()->value(key_model, def_model).toString(); }

bool Plugin::runCommand(const QString &command) const
{
    if (command.trimmed().isEmpty() || !checkCommandSafety(command).isEmpty())
    {
        WARN << "Refusing to run command:" << command;
        return false;
    }
    // Always visible, never silent; keep the terminal open so the user sees the result.
    apps_->runTerminal(u"%1 ; exec $SHELL"_s.arg(command));
    return true;
}

QWidget *Plugin::buildConfigWidget()
{
    auto *w = new QWidget;
    auto *l = new QFormLayout(w);

    auto *host = new QLineEdit(this->host());
    host->setPlaceholderText(def_host);
    connect(host, &QLineEdit::editingFinished, this,
            [this, host] { settings()->setValue(key_host, host->text().trimmed()); });
    l->addRow(tr("Server"), host);

    auto *model = new QLineEdit(this->model());
    model->setPlaceholderText(def_model);
    connect(model, &QLineEdit::editingFinished, this,
            [this, model] { settings()->setValue(key_model, model->text().trimmed()); });
    l->addRow(tr("Model"), model);

    auto *note = new QLabel(tr("Suggested commands are never run automatically. They are vetted "
                               "against a denylist and run in a visible terminal on request."));
    note->setWordWrap(true);
    l->addRow(note);
    return w;
}

QString Plugin::synopsis(const QString &) const { return tr("<question or task>"); }

QString Plugin::defaultTrigger() const { return u"ai "_s; }

QWidget *Plugin::makePreview(const QString &prompt)
{
    return new AnswerWidget(*this, prompt, [this](const QString &a, const QString &c) {
        last_answer_ = a;
        last_command_ = c;
    });
}

vector<RankItem> Plugin::rankItems(QueryContext &ctx)
{
    const auto prompt = ctx.query().trimmed();
    if (prompt.isEmpty())
        return {};

    vector<Action> actions;

    Action ask;
    ask.id = u"ask"_s;
    ask.text = tr("Ask %1").arg(model());
    ask.function = [] {};
    ask.hide_on_activation = false;
    ask.preview = [this, prompt] { return makePreview(prompt); };
    actions.push_back(std::move(ask));

    actions.emplace_back(u"run"_s, tr("Run suggested command in terminal"),
                         [this] { runCommand(last_command_); });
    actions.emplace_back(u"copy-cmd"_s, tr("Copy suggested command"),
                         [this] { QApplication::clipboard()->setText(last_command_); });
    actions.emplace_back(u"copy"_s, tr("Copy answer"),
                         [this] { QApplication::clipboard()->setText(last_answer_); });

    vector<RankItem> items;
    items.emplace_back(StandardItem::make(u"ollama"_s,
                                          tr("Ask %1").arg(model()),
                                          prompt,
                                          [] { return Icon::grapheme(u"🦙"_s); },
                                          std::move(actions)),
                       1.0);
    return items;
}
