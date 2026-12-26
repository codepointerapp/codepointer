/**
 * \file DebugPanel.hpp
 * \brief Displays a debugging session: call stack, variables and output
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#pragma once

#include <QPointer>
#include <QSet>
#include <QSplitter>

#include <dap/types.h>

class DapSession;
class QComboBox;
class QTextEdit;
class QTreeWidget;
class QTreeWidgetItem;

class DebugPanel : public QSplitter {
    Q_OBJECT

  public:
    explicit DebugPanel(QWidget *parent = nullptr);

    /// The call stack and the variables are displayed only when there is a session.
    void setSession(DapSession *newSession);
    void clearOutput();
    /// Files in the output are links, relative to this directory.
    void appendOutput(const QString &text, const QString &baseDirectory);

  private:
    void showThreads();
    void showFrames();
    void showScopes();
    void loadChildren(QTreeWidgetItem *item);
    void addVariable(QTreeWidgetItem *parent, const dap::Variable &variable);
    static QString pathOf(const QTreeWidgetItem *item);

    QPointer<DapSession> session;
    QWidget *stackPanel = nullptr;
    QComboBox *threads = nullptr;
    QTreeWidget *stack = nullptr;
    QTreeWidget *variables = nullptr;
    QTextEdit *output = nullptr;

    /// Changes each time the variables are replaced, as answers may arrive after that.
    int variablesVersion = 0;
    /// Which variables the user opened, so they stay open after each step.
    QSet<QString> expanded;
};
