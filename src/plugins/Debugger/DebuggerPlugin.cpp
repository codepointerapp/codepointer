/**
 * \file DebuggerPlugin.cpp
 * \brief Debugging support
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include <QAction>
#include <QCoreApplication>
#include <QDir>
#include <QDockWidget>
#include <QFileInfo>
#include <QFontDatabase>
#include <QScrollBar>
#include <QSettings>
#include <QStandardPaths>
#include <QTextEdit>
#include <QtConcurrent>

#include "AnsiToHTML.hpp"
#include "DapSession.hpp"
#include "DebuggerPlugin.hpp"
#include "GlobalCommands.hpp"
#include "HoverExpression.hpp"
#include "widgets/qmdieditor.h"

/// The file of the user, and then the one which is installed with the IDE.
static QStringList adapterFiles() {
#if defined(Q_OS_WINDOWS)
    auto shareDir = QCoreApplication::applicationDirPath() + "/share/";
#else
    auto shareDir = QCoreApplication::applicationDirPath() + "/../share/";
#endif
    auto const name = QStringLiteral("/debug-adapters.json");
    return {QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + name,
            shareDir + QCoreApplication::applicationName() + name};
}

DebuggerPlugin::DebuggerPlugin() {
    name = tr("Debugger");
    author = tr("Diego Iastrubni <diegoiast@gmail.com>");
    iVersion = 0;
    sVersion = "0.0.1";
    autoEnabled = true;
    alwaysEnabled = false;
    config.pluginName = "Debugger";

    auto toggleAction = new QAction(tr("Toggle breakpoint"), this);
    toggleAction->setShortcut(QKeySequence(Qt::Key_F9));
    connect(toggleAction, &QAction::triggered, this, [this]() {
        if (auto editor = dynamic_cast<qmdiEditor *>(getManager()->currentClient())) {
            toggleBreakpoint(editor, editor->getCodeEditor()->cursorLine());
        }
    });

    auto addDebugAction = [this](const QString &icon, const QString &text,
                                 const QKeySequence &shortcut, auto &&handler) {
        auto action = new QAction(QIcon::fromTheme(icon), text, this);
        action->setShortcut(shortcut);
        connect(action, &QAction::triggered, this, handler);
        menus[tr("&Debug")]->addAction(action);
        toolbars[tr("Debug")]->addAction(action);
        return action;
    };
    startAction = addDebugAction("debug-run", tr("Start debugging"), QKeySequence(Qt::Key_F5),
                                 [this]() { startOrContinue(); });
    stopAction = addDebugAction("process-stop", tr("Stop debugging"),
                                QKeySequence(Qt::SHIFT | Qt::Key_F5), [this]() {
                                    untriedAdapters.clear();
                                    session->stop();
                                });
    stepOverAction = addDebugAction("debug-step-over", tr("Step over"), QKeySequence(Qt::Key_F10),
                                    [this]() { session->stepOver(); });
    stepIntoAction = addDebugAction("debug-step-into", tr("Step into"), QKeySequence(Qt::Key_F11),
                                    [this]() { session->stepInto(); });
    stepOutAction =
        addDebugAction("debug-step-out", tr("Step out"), QKeySequence(Qt::SHIFT | Qt::Key_F11),
                       [this]() { session->stepOut(); });
    menus[tr("&Debug")]->addAction(toggleAction);
    updateActions();
}

DebuggerPlugin::~DebuggerPlugin() {
    // The editors and the panel may be gone already
    delete session;
}

void DebuggerPlugin::on_client_merged(qmdiHost *host) {
    IPlugin::on_client_merged(host);
    connect(getManager(), &PluginManager::newClientAdded, this, &DebuggerPlugin::connectClient);

    outputWidget = new QTextEdit;
    outputWidget->setReadOnly(true);
    outputWidget->setLineWrapMode(QTextEdit::NoWrap);
    outputWidget->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    outputDock =
        getManager()->createNewPanel(Panels::South, "debuggeroutput", tr("Debugger"), outputWidget);
    outputDock->hide();
}

void DebuggerPlugin::loadConfig(QSettings &settings) {
    IPlugin::loadConfig(settings);
    settings.beginGroup(config.pluginName);
    breakpoints.load(settings);
    settings.endGroup();
}

void DebuggerPlugin::saveConfig(QSettings &settings) {
    IPlugin::saveConfig(settings);
    for (auto editor : editors()) {
        storeBreakpoints(editor);
    }

    settings.beginGroup(config.pluginName);
    breakpoints.save(settings);
    settings.endGroup();
}

int DebuggerPlugin::canHandleAsyncCommand(const QString &command, const CommandArgs &args) const {
    // In other files, a variable with the same name is probably not the same variable
    if (command == GlobalCommands::KeywordTooltip && !passingOn && !stoppedFile.isEmpty() &&
        QFileInfo(args[GlobalArguments::FileName].toString()) == QFileInfo(stoppedFile)) {
        // Before LSP, which has the highest priority
        return CommandPriority::HighestPriority + 1;
    }
    return CommandPriority::CannotHandle;
}

/// Tooltips: the value of the variable. If there is none, the next plugin answers.
QFuture<CommandArgs> DebuggerPlugin::handleCommandAsync(const QString &command,
                                                        const CommandArgs &args) {
    auto passOn = [this, command, args]() {
        passingOn = true;
        auto future = getManager()->handleCommandAsync(command, args);
        passingOn = false;
        return future;
    };

    auto lineNumber = args[GlobalArguments::LineNumber].toInt();
    auto line = args[GlobalArguments::Content].toString().section('\n', lineNumber, lineNumber);
    auto expression = hoverExpression(line, args[GlobalArguments::ColumnNumber].toInt());
    if (!session || expression.isEmpty()) {
        return passOn();
    }

    auto promise = std::make_shared<QPromise<CommandArgs>>();
    promise->start();
    session->evaluate(expression, [this, promise, passOn, expression](const QString &value) {
        if (!value.isEmpty()) {
            // Values can have "<", which should not become HTML
            auto text = QString("%1 = %2").arg(expression, value.left(1000)).toHtmlEscaped();
            promise->addResult(
                CommandArgs{{GlobalArguments::Tooltip, "<code>" + text + "</code>"}});
            promise->finish();
            return;
        }
        auto next = passOn();
        if (!next.isValid()) {
            promise->addResult(CommandArgs());
            promise->finish();
            return;
        }
        next.then(this, [promise](const CommandArgs &result) {
            promise->addResult(result);
            promise->finish();
        });
    });
    return promise->future();
}

void DebuggerPlugin::connectClient(qmdiClient *client) {
    auto editor = dynamic_cast<qmdiEditor *>(client);
    if (!editor) {
        return;
    }

    // An editor is added again when it moves between splits
    disconnect(editor, nullptr, this, nullptr);
    connect(editor, &qmdiEditor::contentLoaded, this, [this, editor]() {
        showBreakpoints(editor);
        if (!stoppedFile.isEmpty() &&
            QFileInfo(editor->mdiClientFileName()) == QFileInfo(stoppedFile)) {
            editor->setLineExecuting(stoppedLine, true);
        }
    });
    connect(editor, &qmdiEditor::contentSaved, this,
            [this, editor]() { storeBreakpoints(editor); });
    connect(editor, &qmdiEditor::markAreaClicked, this,
            [this, editor](int line) { toggleBreakpoint(editor, line); });
}

void DebuggerPlugin::toggleBreakpoint(qmdiEditor *editor, int line) {
    auto lines = editor->breakpoints();
    if (!lines) {
        return;
    }
    editor->setLineBreakpoint(line, !lines->contains(line));
    storeBreakpoints(editor);
    if (session) {
        auto fileName = editor->mdiClientFileName();
        session->setBreakpoints(fileName, breakpoints.lines(fileName));
    }
}

void DebuggerPlugin::showBreakpoints(qmdiEditor *editor) {
    auto shown = editor->breakpoints();
    if (!shown) {
        return;
    }
    auto const stored = breakpoints.lines(editor->mdiClientFileName());
    for (auto line : *shown) {
        editor->setLineBreakpoint(line, false);
    }
    for (auto line : stored) {
        editor->setLineBreakpoint(line, true);
    }
}

void DebuggerPlugin::storeBreakpoints(qmdiEditor *editor) {
    if (auto lines = editor->breakpoints()) {
        breakpoints.setLines(editor->mdiClientFileName(), *lines);
    }
}

void DebuggerPlugin::startOrContinue() {
    if (debugging) {
        session->resume();
        return;
    }

    outputWidget->clear();
    getManager()->showPanels(Qt::BottomDockWidgetArea);
    outputDock->show();
    outputDock->raise();

    auto future = getManager()->handleCommandAsync(GlobalCommands::GetDebugTarget, {});
    if (!future.isValid() || future.resultCount() == 0) {
        appendOutput(tr("Nothing to debug: open a project, and select an executable") + "\n");
        return;
    }
    auto const args = future.result();
    target.program = args[GlobalArguments::FileName].toString();
    target.runDirectory = args[GlobalArguments::RunDirectory].toString();
    target.buildDirectory = args[GlobalArguments::BuildDirectory].toString();
    target.sourceDirectory = args[GlobalArguments::SourceDirectory].toString();
    target.kit = args[GlobalArguments::CurrentKit].toString();

    debugging = true;
    updateActions();

    struct Found {
        QString error;
        QList<DebugAdapter> adapters;
    };
    QtConcurrent::run([target = target, files = adapterFiles()]() -> Found {
        if (!QFileInfo(target.program).isFile()) {
            return {tr("%1 does not exist. Build the project first").arg(target.program), {}};
        }
        if (!QFileInfo(target.runDirectory).isDir()) {
            return {tr("The directory %1 does not exist").arg(target.runDirectory), {}};
        }
        auto all = DebugAdapters::fromFiles(files);
        return {all.error, all.forProgram(target.program)};
    }).then(this, [this](const Found &found) {
        if (!found.error.isEmpty()) {
            appendOutput(found.error + "\n");
            sessionEnded();
            return;
        }
        for (auto editor : editors()) {
            storeBreakpoints(editor);
        }
        appendOutput(tr("Debugging %1").arg(target.program) + "\n");
        untriedAdapters = found.adapters;
        startNextAdapter();
    });
}

void DebuggerPlugin::startNextAdapter() {
    if (untriedAdapters.isEmpty()) {
        appendOutput(tr("No debugger works for this program") + "\n");
        sessionEnded();
        return;
    }

    auto const adapter = untriedAdapters.takeFirst();
    session = new DapSession(adapter, target, breakpoints, this);
    connect(session, &DapSession::output, this, &DebuggerPlugin::appendOutput);
    connect(session, &DapSession::stoppedAt, this, &DebuggerPlugin::showStoppedLine);
    connect(session, &DapSession::stateChanged, this, [this]() {
        if (session->state() != DapSession::State::Stopped) {
            clearStoppedLine();
        }
        updateActions();
    });
    connect(session, &DapSession::adapterFailed, this, [this, adapter](const QString &reason) {
        appendOutput(tr("%1 does not work: %2").arg(adapter.name, reason) + "\n");
        if (!adapter.homepage.isEmpty()) {
            appendOutput(tr("    See %1").arg(adapter.homepage) + "\n");
        }
        session->deleteLater();
        session->disconnect(this);
        session = nullptr;
        startNextAdapter();
    });
    connect(session, &DapSession::ended, this, &DebuggerPlugin::sessionEnded);
    updateActions();
    session->start();
}

void DebuggerPlugin::sessionEnded() {
    if (session) {
        session->deleteLater();
        session = nullptr;
    }
    untriedAdapters.clear();
    debugging = false;
    clearStoppedLine();
    updateActions();
}

void DebuggerPlugin::updateActions() {
    auto stopped = session && session->state() == DapSession::State::Stopped;
    startAction->setText(debugging ? tr("Continue") : tr("Start debugging"));
    startAction->setEnabled(stopped || !debugging);
    stopAction->setEnabled(session);
    stepOverAction->setEnabled(stopped);
    stepIntoAction->setEnabled(stopped);
    stepOutAction->setEnabled(stopped);
}

void DebuggerPlugin::showStoppedLine(const QString &fileName, int line) {
    clearStoppedLine();
    if (fileName.isEmpty()) {
        appendOutput(tr("Stopped in code which has no source") + "\n");
        return;
    }
    stoppedFile = fileName;
    stoppedLine = line;

    // The debugger may spell the name in another way, and the file would be opened twice
    auto openName = fileName;
    for (auto editor : editors()) {
        if (QFileInfo(editor->mdiClientFileName()) == QFileInfo(fileName)) {
            openName = editor->mdiClientFileName();
        }
    }
    auto editor = dynamic_cast<qmdiEditor *>(getManager()->openFile(openName, line, 0));
    if (editor && editor->breakpoints()) {
        editor->setLineExecuting(line, true);
    }
}

void DebuggerPlugin::clearStoppedLine() {
    if (stoppedFile.isEmpty()) {
        return;
    }
    stoppedFile.clear();
    for (auto editor : editors()) {
        editor->clearLineExecuting();
    }
}

void DebuggerPlugin::appendOutput(const QString &text) {
    appendAnsiText(outputWidget, text, target.sourceDirectory);
    auto scrollBar = outputWidget->verticalScrollBar();
    scrollBar->setValue(scrollBar->maximum());
}

QList<qmdiEditor *> DebuggerPlugin::editors() const {
    auto result = QList<qmdiEditor *>();
    auto server = getManager()->getMdiServer();
    for (auto i = 0; i < server->getClientsCount(); i++) {
        if (auto editor = dynamic_cast<qmdiEditor *>(server->getClient(i))) {
            result.append(editor);
        }
    }
    return result;
}
