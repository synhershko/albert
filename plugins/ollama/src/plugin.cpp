#include "commandsafety.h"
#include "plugin.h"
#include <QApplication>
#include <QCoreApplication>
#include <QUrl>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QHBoxLayout>
#include <QFileInfo>
#include <QElapsedTimer>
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
#include <QStandardPaths>
#include <QTimer>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <albert/icon.h>
#include <albert/logging.h>
#include <albert/standarditem.h>
#include <albert/systemutil.h>
ALBERT_LOGGING_CATEGORY("ollama")
using namespace Qt::StringLiterals;
using namespace albert;
using namespace std;

namespace
{

const auto key_host = u"host"_s;
const auto key_model = u"model"_s;
const auto def_host = u"http://localhost:11434"_s;
const auto key_autostart = u"auto_start"_s;
const auto def_model = QString();  // empty = auto-detect
QString tr_starting() { return QCoreApplication::translate("Ollama", "Starting Ollama…"); }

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


bool isLocal(const QString &host)
{
    const auto h = QUrl(host).host();
    return h == u"localhost"_s || h == u"127.0.0.1"_s || h == u"::1"_s || h == u"[::1]"_s;
}

QNetworkRequest jsonRequest(const QString &url)
{
    QNetworkRequest req{QUrl(url)};
    req.setHeader(QNetworkRequest::ContentTypeHeader, u"application/json"_s);
    req.setTransferTimeout(120'000);
    return req;
}

/// Fetches installed model names. cb(reachable, models)
void fetchModels(QNetworkAccessManager *nam, const QString &host, QObject *ctx,
                 function<void(bool, const QStringList &)> cb)
{
    auto *r = nam->get(jsonRequest(host + u"/api/tags"_s));
    QObject::connect(r, &QNetworkReply::finished, ctx, [r, cb = std::move(cb)] {
        r->deleteLater();
        if (r->error() != QNetworkReply::NoError)
        {
            WARN << "Failed to fetch Ollama models:" << r->errorString();
            return cb(false, {});
        }
        QJsonParseError error;
        const auto response = QJsonDocument::fromJson(r->readAll(), &error);
        if (error.error != QJsonParseError::NoError || !response.object()[u"models"_s].isArray())
        {
            WARN << "Invalid Ollama model list:" << error.errorString();
            return cb(false, {});
        }
        QStringList names;
        for (const auto &m : response.object()[u"models"_s].toArray())
            names << m.toObject()[u"name"_s].toString();
        cb(true, names);
    });
}

/// Picks the configured model if installed, else the best qwen3, else the first one.
QString pickModel(const QStringList &installed, const QString &preferred = {})
{
    if (installed.isEmpty())
        return {};
    if (!preferred.isEmpty() && installed.contains(preferred))
        return preferred;
    for (const auto &n : installed)
        if (n.startsWith(u"qwen3"_s))
            return n;
    return installed.first();
}

/// Makes sure the server answers; starts `ollama serve` once if allowed. cb(ok)
void ensureServer(QNetworkAccessManager *nam, const Plugin &plugin, QObject *ctx,
                  function<void(const QString &)> status, function<void(bool)> cb)
{
    auto *r = nam->get(jsonRequest(plugin.host() + u"/api/version"_s));
    QObject::connect(r, &QNetworkReply::finished, ctx,
                     [=, &plugin, status = std::move(status), cb = std::move(cb)]() mutable {
        r->deleteLater();
        if (r->error() == QNetworkReply::NoError)
            return cb(true);

        WARN << "Ollama connection failed at" << plugin.host() << ':' << r->errorString();

        if (r->error() != QNetworkReply::ConnectionRefusedError
            || !plugin.autoStart() || !isLocal(plugin.host()) || !plugin.startServer())
            return cb(false);

        status(tr_starting());
        auto poll = make_shared<function<void(int)>>();
        *poll = [=, &plugin](int tries_left) {
            auto *p = nam->get(jsonRequest(plugin.host() + u"/api/version"_s));
            QObject::connect(p, &QNetworkReply::finished, ctx, [=] {
                p->deleteLater();
                if (p->error() == QNetworkReply::NoError)
                    cb(true);
                else if (tries_left <= 0)
                {
                    WARN << "Ollama did not become ready:" << p->errorString();
                    cb(false);
                }
                else
                    QTimer::singleShot(500, ctx, [=] { (*poll)(tries_left - 1); });
            });
        };
        (*poll)(30);
    });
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
        text_->setPlainText(tr("Asking Ollama…"));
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
        INFO << "Opening Ollama answer preview; server:" << plugin_.host();
        ensureServer(nam_, plugin_, this, [this](const QString &t) { text_->setPlainText(t); },
                     [this, prompt](bool ok) {
            if (!ok)
                return text_->setPlainText(
                    tr("Ollama is not reachable at %1.\nStart it with `ollama serve` or check the "
                       "server in the plugin settings.").arg(plugin_.host()));

            fetchModels(nam_, plugin_.host(), this, [this, prompt](bool reachable, const QStringList &installed) {
                if (!reachable)
                    return text_->setPlainText(tr("Could not fetch models from %1. Check the server and logs.")
                                                  .arg(plugin_.host()));
                const auto model = pickModel(installed, plugin_.model());
                if (installed.isEmpty() || (!plugin_.model().isEmpty() && model != plugin_.model()))
                {
                    WARN << "Ollama model unavailable; configured:" << plugin_.model()
                         << "installed:" << installed;
                    return text_->setPlainText(
                        installed.isEmpty()
                            ? tr("No models installed. Run `ollama pull qwen3`.")
                            : tr("Model '%1' is not installed. Installed: %2")
                                  .arg(plugin_.model(), installed.join(u", "_s)));
                }
                chat(prompt, model);
            });
        });
    }

    void chat(const QString &prompt, const QString &model)
    {
        text_->setPlainText(tr("Asking %1…").arg(model));
        QJsonObject body{
            {u"model"_s, model},
            {u"stream"_s, false},
            {u"think"_s, false},  // qwen3: skip the thinking phase, we want a fast answer
            {u"format"_s, responseSchema()},
            {u"keep_alive"_s, u"10m"_s},
            {u"options"_s, QJsonObject{{u"temperature"_s, 0.2}}},
            {u"messages"_s, QJsonArray{QJsonObject{{u"role"_s, u"system"_s}, {u"content"_s, system_prompt}},
                                    QJsonObject{{u"role"_s, u"user"_s}, {u"content"_s, prompt}}}},
        };

        const auto req = jsonRequest(plugin_.host() + u"/api/chat"_s);

        INFO << "Sending Ollama chat request; model:" << model;
        QElapsedTimer elapsed;
        elapsed.start();
        auto *reply = nam_->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
        connect(reply, &QNetworkReply::finished, this, [this, reply, elapsed] {
            reply->deleteLater();
            if (reply->error() != QNetworkReply::NoError)
            {
                WARN << "Ollama request failed after" << elapsed.elapsed() << "ms:"
                     << reply->errorString();
                text_->setPlainText(tr("Ollama request failed: %1\n%2")
                                        .arg(reply->errorString(),
                                             QString::fromUtf8(reply->readAll()).left(300)));
                return;
            }
            QJsonParseError error;
            const auto response = QJsonDocument::fromJson(reply->readAll(), &error);
            const auto msg = response.object()[u"message"_s].toObject();
            if (error.error != QJsonParseError::NoError
                || msg[u"content"_s].toString().trimmed().isEmpty())
            {
                WARN << "Ollama returned an invalid or empty answer after" << elapsed.elapsed() << "ms";
                text_->setPlainText(tr("Ollama returned an invalid or empty answer. Check the server and logs."));
                return;
            }
            INFO << "Ollama answer received after" << elapsed.elapsed() << "ms";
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
{
    QString h = settings()->value(key_host).toString().trimmed();
    if (h.isEmpty())
        h = qEnvironmentVariable("OLLAMA_HOST").trimmed();  // auto-detect: honour Ollama's own env
    if (h.isEmpty())
        h = def_host;
    if (!h.contains(u"://"_s))
        h.prepend(u"http://"_s);
    h.replace(u"//0.0.0.0"_s, u"//localhost"_s);
    if (QUrl(h).port() < 0)
        h += u":11434"_s;
    return h.remove(QRegularExpression(u"/+$"_s));
}

QString Plugin::model() const { return settings()->value(key_model, def_model).toString(); }

bool Plugin::autoStart() const { return settings()->value(key_autostart, true).toBool(); }

bool Plugin::startServer() const
{
    QString exe = QStandardPaths::findExecutable(u"ollama"_s);
    for (const auto &p : {u"/usr/local/bin/ollama"_s, u"/usr/bin/ollama"_s, u"/snap/bin/ollama"_s})
        if (exe.isEmpty() && QFileInfo::exists(p))
            exe = p;
    if (exe.isEmpty())
    {
        WARN << "ollama executable not found";
        return false;
    }
    INFO << "Starting" << exe << "serve";
    return runDetachedProcess({exe, u"serve"_s}) > 0;
}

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
    auto *nam = new QNetworkAccessManager(w);

    auto *host = new QLineEdit(settings()->value(key_host).toString());
    host->setPlaceholderText(this->host() + tr(" (auto-detected)"));
    l->addRow(tr("Server"), host);

    auto *model = new QComboBox;
    model->setEditable(true);
    model->lineEdit()->setPlaceholderText(tr("Auto (prefers qwen3)"));
    model->setCurrentText(this->model());
    auto *refresh = new QPushButton(tr("Refresh"));
    auto *row = new QHBoxLayout;
    row->addWidget(model, 1);
    row->addWidget(refresh);
    l->addRow(tr("Model"), row);

    auto *status = new QLabel;
    auto *start = new QPushButton(tr("Start Ollama"));
    start->hide();
    auto *srow = new QHBoxLayout;
    srow->addWidget(status, 1);
    srow->addWidget(start);
    l->addRow(tr("Status"), srow);

    auto *autostart = new QCheckBox(tr("Start Ollama automatically when needed"));
    autostart->setChecked(this->autoStart());
    l->addRow(autostart);

    auto *note = new QLabel(tr("Suggested commands are never run automatically. They are vetted "
                               "against a denylist and run in a visible terminal on request."));
    note->setWordWrap(true);
    l->addRow(note);

    auto do_refresh = [=, this] {
        status->setText(tr("Checking…"));
        fetchModels(nam, this->host(), w, [=, this](bool reachable, const QStringList &names) {
            start->setVisible(!reachable);
            if (!reachable)
                return status->setText(tr("Not reachable at %1").arg(this->host()));
            const auto cur = model->currentText();
            model->blockSignals(true);
            model->clear();
            model->addItems(names);
            model->setCurrentText(cur);
            model->blockSignals(false);
            status->setText(tr("Connected, %n model(s) installed", nullptr, int(names.size())));
        });
    };

    connect(host, &QLineEdit::editingFinished, this, [=, this] {
        settings()->setValue(key_host, host->text().trimmed());
        do_refresh();
    });
    connect(model, &QComboBox::editTextChanged, this, [this](const QString &t) {
        if (t.trimmed().isEmpty()) settings()->remove(key_model);
        else settings()->setValue(key_model, t.trimmed());
    });
    connect(autostart, &QCheckBox::toggled, this,
            [this](bool on) { settings()->setValue(key_autostart, on); });
    connect(refresh, &QPushButton::clicked, w, do_refresh);
    connect(start, &QPushButton::clicked, w, [=, this] {
        status->setText(tr("Starting…"));
        if (!startServer())
            return status->setText(tr("Could not find the ollama executable"));
        QTimer::singleShot(2000, w, do_refresh);
    });

    do_refresh();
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
    ask.text = tr("Ask Ollama");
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
                                          model().isEmpty() ? tr("Ask Ollama") : tr("Ask %1").arg(model()),
                                          prompt,
                                          [] { return Icon::image(u":ollama"_s); },
                                          std::move(actions)),
                       1.0);
    return items;
}
