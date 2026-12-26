/**
 * \file DebuggerPlugin.hpp
 * \brief Debugging support
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#pragma once

#include "BreakpointStore.hpp"
#include "DebugAdapters.hpp"
#include "iplugin.h"

class DapSession;
class QAction;
class QDockWidget;
class QTextEdit;
class qmdiEditor;

class DebuggerPlugin : public IPlugin {
    Q_OBJECT

  public:
    DebuggerPlugin();
    ~DebuggerPlugin();

    // IPlugin interface
    virtual void on_client_merged(qmdiHost *host) override;
    virtual void loadConfig(QSettings &settings) override;
    virtual void saveConfig(QSettings &settings) override;
    virtual int canHandleAsyncCommand(const QString &command,
                                      const CommandArgs &args) const override;
    virtual QFuture<CommandArgs> handleCommandAsync(const QString &command,
                                                    const CommandArgs &args) override;

  private:
    void connectClient(qmdiClient *client);
    void toggleBreakpoint(qmdiEditor *editor, int line);
    void showBreakpoints(qmdiEditor *editor);
    /// Lines move while editing, so the editor knows better than the store.
    void storeBreakpoints(qmdiEditor *editor);

    void startOrContinue();
    /// Tries the adapters one by one, until one of them works.
    void startNextAdapter();
    void sessionEnded();
    void updateActions();
    void showStoppedLine(const QString &fileName, int line);
    void clearStoppedLine();
    void appendOutput(const QString &text);
    QList<qmdiEditor *> editors() const;

    BreakpointStore breakpoints;

    DapSession *session = nullptr;
    DebugTarget target;
    QList<DebugAdapter> untriedAdapters;
    /// True from pressing "start", until the session ends.
    bool debugging = false;
    /// Where the program stopped. Empty when it runs.
    QString stoppedFile;
    int stoppedLine = -1;
    /// True while another plugin is chosen to answer instead of us.
    bool passingOn = false;

    QAction *startAction = nullptr;
    QAction *stopAction = nullptr;
    QAction *stepOverAction = nullptr;
    QAction *stepIntoAction = nullptr;
    QAction *stepOutAction = nullptr;
    QTextEdit *outputWidget = nullptr;
    QDockWidget *outputDock = nullptr;
};
