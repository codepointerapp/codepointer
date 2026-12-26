/**
 * \file DebuggerPlugin.hpp
 * \brief Debugging support
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#pragma once

#include "BreakpointStore.hpp"
#include "iplugin.h"

class qmdiEditor;

class DebuggerPlugin : public IPlugin {
    Q_OBJECT

  public:
    DebuggerPlugin();

    // IPlugin interface
    virtual void on_client_merged(qmdiHost *host) override;
    virtual void loadConfig(QSettings &settings) override;
    virtual void saveConfig(QSettings &settings) override;

  private:
    void connectClient(qmdiClient *client);
    void toggleBreakpoint(qmdiEditor *editor, int line);
    void showBreakpoints(qmdiEditor *editor);
    /// Lines move while editing, so the editor knows better than the store.
    void storeBreakpoints(qmdiEditor *editor);

    BreakpointStore breakpoints;
};
