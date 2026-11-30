/**
 * \file texteditor_plg
 * \brief Definition of
 * \author Diego Iastrubni diegoiast@gmail.com
 * License GPL 2008
 * \see class name
 */

#pragma once

#include "iplugin.h"
#include "widgets/endlinestyle.h"

class CodeEditorFactory;
class qmdiEditor;
class SharedHistoryModel;

namespace CodeEditor {
struct LanguageInfo;
}

class TextEditorPlugin : public IPlugin {
    struct Config {
        CONFIG_DEFINE(ShowToolbar, bool)
        CONFIG_DEFINE(TrimSpaces, bool)
        CONFIG_DEFINE(SmartHome, bool)
        CONFIG_DEFINE(WrapLines, bool)
        CONFIG_DEFINE(AutoReload, bool)
        CONFIG_DEFINE(ShowWhite, bool)
        CONFIG_DEFINE(ShowIndentations, bool)
        CONFIG_DEFINE(HighlightBrackets, bool)
        CONFIG_DEFINE(MarkCurrentWord, bool)
        CONFIG_DEFINE(Margin, bool)
        CONFIG_DEFINE(ShowLine, bool)
        CONFIG_DEFINE(SoftWrapping, bool)
        CONFIG_DEFINE(MarginOffset, int)
        CONFIG_DEFINE(LineEndingSave, EndLineStyle)
        CONFIG_DEFINE(Font, QString)
        CONFIG_DEFINE(Theme, QString)
        CONFIG_DEFINE(AutoPreview, bool)
        CONFIG_DEFINE(SeachHistory, QStringList)
        CONFIG_DEFINE(FormatBehaviour, FormatCodeOnSave)
        qmdiPluginConfig *config;
    };
    Config &getConfig() {
        static Config configObject{&this->config};
        return configObject;
    }
    QString currentThemeFile;

    Q_OBJECT
  public:
    explicit TextEditorPlugin();
    ~TextEditorPlugin() override = default;

    virtual void on_client_merged(qmdiHost *host) override;
    virtual void showAbout() override;
    virtual void loadConfig(QSettings &settings) override;
    virtual void saveConfig(QSettings &settings) override;
    virtual int canHandleAsyncCommand(const QString &command,
                                      const CommandArgs &args) const override;
    virtual QFuture<CommandArgs> handleCommandAsync(const QString &command,
                                                    const CommandArgs &args) override;

    QStringList myExtensions() override;
    int canOpenFile(const QString &fileName) override;
    qmdiClient *openFile(const QString &fileName, int line = -1, int column = -1,
                         int extra = -1) override;
    qmdiClient *navigateFile(qmdiClient *client, int line, int column, int extra) override;
    void applySettings(qmdiEditor *editor);
    CodeEditor::LanguageInfo languageForFile(const QString &fileName) const;

  public slots:
    virtual void configurationHasBeenModified() override;
    void fileNew();
    qmdiClient *fileNewEditor(const QString &fileName);

  private:
    CodeEditorFactory *chooseFactory(const QString &fileName = {}) const;
    qmdiEditor *createEditor(CodeEditorFactory *factory);
    void adviseReopen(qmdiEditor *editor, const QString &fileName);
    void showReopenBanner(qmdiEditor *editor, const QString &reason);
    void reopenWithBestPlugin(qmdiEditor *editor);

    QAction *chooseTheme;
    SharedHistoryModel *historyModel;
    QString pendingThemeFile;
};
