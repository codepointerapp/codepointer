/**
 * \file DebuggerPlugin.cpp
 * \brief Debugging support
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include <QAction>
#include <QSettings>

#include "DebuggerPlugin.hpp"
#include "widgets/qmdieditor.h"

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
    menus[tr("&Debug")]->addAction(toggleAction);
}

void DebuggerPlugin::on_client_merged(qmdiHost *host) {
    IPlugin::on_client_merged(host);
    connect(getManager(), &PluginManager::newClientAdded, this, &DebuggerPlugin::connectClient);
}

void DebuggerPlugin::loadConfig(QSettings &settings) {
    IPlugin::loadConfig(settings);
    settings.beginGroup(config.pluginName);
    breakpoints.load(settings);
    settings.endGroup();
}

void DebuggerPlugin::saveConfig(QSettings &settings) {
    IPlugin::saveConfig(settings);
    auto server = getManager()->getMdiServer();
    for (auto i = 0; i < server->getClientsCount(); i++) {
        if (auto editor = dynamic_cast<qmdiEditor *>(server->getClient(i))) {
            storeBreakpoints(editor);
        }
    }

    settings.beginGroup(config.pluginName);
    breakpoints.save(settings);
    settings.endGroup();
}

void DebuggerPlugin::connectClient(qmdiClient *client) {
    auto editor = dynamic_cast<qmdiEditor *>(client);
    if (!editor) {
        return;
    }

    // An editor is added again when it moves between splits
    disconnect(editor, nullptr, this, nullptr);
    connect(editor, &qmdiEditor::contentLoaded, this,
            [this, editor]() { showBreakpoints(editor); });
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
