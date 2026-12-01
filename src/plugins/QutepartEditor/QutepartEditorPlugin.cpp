/**
 * \file QutepartEditorPlugin.cpp
 * \brief Makes the Qutepart editor backend available as a plugin.
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include "QutepartEditorPlugin.h"

QutepartEditorPlugin::QutepartEditorPlugin() {
    // The backend's syntax files and themes live in Qutepart's static resources.
    // Nothing else references them, so they are initialised here, with the plugin
    // that actually needs them.
    Q_INIT_RESOURCE(qutepart_syntax_files);
    Q_INIT_RESOURCE(qutepart_theme_data);

    name = QStringLiteral("QutepartEditor");
    author = tr("Diego Iastrubni <diegoiast@gmail.com>");
    iVersion = 0;
    sVersion = QStringLiteral("0.0.1");
    autoEnabled = true;
    alwaysEnabled = true;

    config.pluginName = tr("Qutepart editor");
    config.description = tr("Full syntax-highlighting editor backend");
}
