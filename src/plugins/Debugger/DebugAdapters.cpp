/**
 * \file DebugAdapters.cpp
 * \brief The debuggers which can be used, from debug-adapters.json
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: MIT

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include "DebugAdapters.hpp"

static QStringList toStringList(const dap::json &list) {
    auto result = QStringList();
    for (auto const &item : list) {
        result.append(QString::fromStdString(item.get<std::string>()));
    }
    return result;
}

static dap::json expand(const dap::json &value, const DebugTarget &target) {
    if (value.is_string()) {
        auto text = QString::fromStdString(value.get<std::string>());
        text.replace("${executable}", target.program);
        text.replace("${run_directory}", target.runDirectory);
        text.replace("${build_directory}", target.buildDirectory);
        text.replace("${source_directory}", target.sourceDirectory);
        return text.toStdString();
    }
    auto result = value;
    if (value.is_structured()) {
        for (auto &item : result) {
            item = expand(item, target);
        }
    }
    return result;
}

dap::json DebugAdapter::launchArguments(const DebugTarget &target) const {
    return expand(launch, target);
}

DebugAdapters DebugAdapters::fromJson(const QByteArray &text) {
    auto result = DebugAdapters();
    try {
        for (auto const &item : dap::json::parse(text.toStdString())) {
            auto adapter = DebugAdapter();
            adapter.name = QString::fromStdString(item.at("name").get<std::string>());
            adapter.binary = QString::fromStdString(item.at("binary").get<std::string>());
            adapter.homepage = QString::fromStdString(item.value("homepage", ""));
            adapter.arguments = toStringList(item.value("arguments", dap::json::array()));
            adapter.debugInfo = toStringList(item.at("debugInfo"));
            adapter.launch = item.at("launch");
            result.adapters.append(adapter);
        }
    } catch (const dap::json::exception &e) {
        result.adapters.clear();
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

DebugAdapters DebugAdapters::fromFiles(const QStringList &fileNames) {
    for (auto const &fileName : fileNames) {
        auto file = QFile(fileName);
        if (!file.open(QIODevice::ReadOnly)) {
            continue;
        }
        auto result = fromJson(file.readAll());
        if (!result.error.isEmpty()) {
            result.error = QDir::toNativeSeparators(fileName) + ": " + result.error;
        }
        return result;
    }
    return {};
}

QList<DebugAdapter> DebugAdapters::forProgram(const QString &program) const {
    // Visual Studio saves the debug information next to the program. All the others keep it inside.
    auto info = QFileInfo(program);
    auto pdb = info.completeBaseName() + ".pdb";
    // For my-app.exe, Rust creates my_app.pdb
    auto rustPdb = QString(pdb).replace('-', '_');
    auto hasPdb = info.dir().exists(pdb) || info.dir().exists(rustPdb);
    auto format = hasPdb ? QStringLiteral("pdb") : QStringLiteral("dwarf");

    auto result = QList<DebugAdapter>();
    for (auto const &adapter : adapters) {
        if (adapter.debugInfo.contains(format)) {
            result.append(adapter);
        }
    }
    return result;
}
