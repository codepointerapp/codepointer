/**
 * \file GitPlugin.hpp
 * \brief Git plugin for CodePointer
 * \author Diego Iastrubni diegoiast@gmail.com
 */

// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "iplugin.h"
#include <QFuture>
#include <tuple>

namespace Ui {
class GitCommandsForm;
}

class GitPlugin : public IPlugin {
    Q_OBJECT
    struct Config {
        CONFIG_DEFINE(GitBinary, QString)
        CONFIG_DEFINE(GitHomepage, QString)
        CONFIG_DEFINE(GitLastCommand, QString)
        CONFIG_DEFINE(GitLastDir, QString)
        CONFIG_DEFINE(GitLastActiveItem, QString)
        qmdiPluginConfig *config;
    };
    Config &getConfig() {
        static Config configObject{&this->config};
        return configObject;
    }

    enum class GitLog { File, Project };

  public:
    GitPlugin();
    ~GitPlugin();

    // IPlugin interface
    virtual void on_client_merged(qmdiHost *host) override;
    virtual void on_client_unmerged(qmdiHost *host) override;
    virtual void loadConfig(QSettings &settings) override;
    virtual int canOpenFile(const QString &fileName) override;
    virtual qmdiClient *openFile(const QString &fileName, int line = -1, int column = -1,
                                 int extra = -1) override;

  public slots:
    void logFileHandler();
    void logProjectHandler();
    void diffFileHandler();
    void revertFileHandler();
    void refreshBranchesHandler();
    void newBranchHandler();
    void deleteBranchHandler();
    void commitDisplayHandler(const QModelIndex &mi);
    void commitHandler();
    void checkoutHandler();
    void commitAmendHandler();
    void logHandler(GitPlugin::GitLog log, const QString &filename);
    void on_gitCommitClicked(const QModelIndex &mi);
    void on_gitCommitDoubleClicked(const QModelIndex &mi);

  public slots:
    QFuture<std::tuple<QString, int>> runGit(const QStringList &args);
    QFuture<std::tuple<QString, int>> detectRepoRoot(const QString &path);
    QFuture<std::tuple<QString, int>> getDiff(const QString &path);
    QFuture<std::tuple<QString, int>> getRawCommit(const QString &sha1);
    void restoreGitLog();

  private:
    QAction *diffFile = nullptr;
    QAction *logFile = nullptr;
    QAction *logProject = nullptr;
    QAction *revert = nullptr;
    QAction *commit = nullptr;
    QAction *commitAmend = nullptr;
    QAction *stash = nullptr;
    QString gitBinary = "git";
    QDockWidget *gitDock = nullptr;
    Ui::GitCommandsForm *form = nullptr;
};
