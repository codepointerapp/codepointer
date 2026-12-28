
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QChar>
#include <QCoreApplication>
#include <QFile>
#include <QFontDatabase>
#include <QMainWindow>
#include <QMessageBox>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QStringListModel>
#include <QUrl>

#include <CommandPaletteWidget/commandpalette.h>
#include <qmdiactiongroup.h>
#include <qmdihost.h>
#include <qmdiserver.h>

#include "AnsiToHTML.hpp"
#include "GlobalCommands.hpp"
#include "fontutils.h"
#include "texteditor_plg.h"
#include "widgets/HistoryLineEdit.h"
#include "widgets/codeeditorfactory.h"
#include "widgets/qmdieditor.h"

TextEditorPlugin::TextEditorPlugin() {
    name = "TextEditorPlugin";
    author = tr("Diego Iastrubni <diegoiast@gmail.com>");
    iVersion = 0;
    sVersion = "0.0.1";
    autoEnabled = true;
    alwaysEnabled = false;
    historyModel = new SharedHistoryModel(this);

    config.pluginName = tr("Text editor");
    config.description = tr("Default text editor, based on QutePart");
    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setDisplayName(tr("Show toolbar"))
                                     .setDescription(tr("Show a toolbar above the text editor"))
                                     .setKey(Config::ShowToolbarKey)
                                     .setType(qmdiConfigItem::Bool)
                                     .setDefaultValue(false)
                                     .build());
    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setDisplayName(tr("Trim spaces"))
                                     .setDescription(tr("Remove spaces from end of lines, on save"))
                                     .setKey(Config::TrimSpacesKey)
                                     .setType(qmdiConfigItem::Bool)
                                     .setDefaultValue(false)
                                     .build());
    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setDisplayName(tr("Wrap lines"))
                                     .setDescription(tr("Wrap lines at window size"))
                                     .setKey(Config::WrapLinesKey)
                                     .setType(qmdiConfigItem::Bool)
                                     .setDefaultValue(false)
                                     .build());
    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setDisplayName(tr("Auto reload"))
                                     .setDescription(tr("Reload text when file changes on disk"))
                                     .setKey(Config::AutoReloadKey)
                                     .setType(qmdiConfigItem::Bool)
                                     .setDefaultValue(true)
                                     .build());
    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setDisplayName(tr("Smart home/end"))
                                     .setDescription(tr("Move cursor to logical/physical home/end"))
                                     .setKey(Config::SmartHomeKey)
                                     .setType(qmdiConfigItem::Bool)
                                     .setDefaultValue(true)
                                     .build());
    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setDisplayName(tr("Show white space"))
                                     .setDescription(tr("Display marks above tabs, and spaces"))
                                     .setKey(Config::ShowWhiteKey)
                                     .setType(qmdiConfigItem::Bool)
                                     .setDefaultValue(true)
                                     .build());
    config.configItems.push_back(
        qmdiConfigItem::Builder()
            .setDisplayName(tr("Draw indentations"))
            .setDescription(tr("Display marks on first indentations of lines"))
            .setKey(Config::ShowIndentationsKey)
            .setType(qmdiConfigItem::Bool)
            .setDefaultValue(true)
            .build());
    config.configItems.push_back(
        qmdiConfigItem::Builder()
            .setDisplayName(tr("Highlight brackets"))
            .setDescription(tr("Draws a background around matching brakcet"))
            .setKey(Config::HighlightBracketsKey)
            .setType(qmdiConfigItem::Bool)
            .setDefaultValue(true)
            .build());
    config.configItems.push_back(
        qmdiConfigItem::Builder()
            .setDisplayName(tr("Auto preview"))
            .setDescription(tr("Opens a preview panel for supported files"))
            .setKey(Config::AutoPreviewKey)
            .setType(qmdiConfigItem::Bool)
            .setDefaultValue(true)
            .build());
    config.configItems.push_back(
        qmdiConfigItem::Builder()
            .setDisplayName(tr("Mark current word"))
            .setDescription(tr("Select the word under cursor in the whole document"))
            .setKey(Config::MarkCurrentWordKey)
            .setType(qmdiConfigItem::Bool)
            .setDefaultValue(true)
            .build());
    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setDisplayName(tr("Show line numbers"))
                                     .setDescription("Show or hide the line numbers panel")
                                     .setKey(Config::ShowLineKey)
                                     .setType(qmdiConfigItem::Bool)
                                     .setDefaultValue(true)
                                     .build());

    auto values = QStringList() << tr("Unix end of line") << tr("Windows end of line")
                                << tr("Keep original end of line");
    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setDisplayName(tr("End of line style"))
                                     .setDescription(tr("Which line ends to use when saving"))
                                     .setKey(Config::LineEndingSaveKey)
                                     .setType(qmdiConfigItem::OneOf)
                                     .setPossibleValue(values)
                                     .setDefaultValue(EndLineStyle::KeepOriginalEndline)
                                     .build());
    config.configItems.push_back(
        qmdiConfigItem::Builder()
            .setDisplayName(tr("Enable soft wrapping"))
            .setDescription(
                tr("When reaching the margin position, word continues on the next line"))
            .setKey(Config::SoftWrappingKey)
            .setType(qmdiConfigItem::Bool)
            .setDefaultValue(false)
            .build());
    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setDisplayName(tr("Show right margin"))
                                     .setDescription("Shows a a margin at the end of line")
                                     .setKey(Config::MarginKey)
                                     .setType(qmdiConfigItem::Bool)
                                     .setDefaultValue(true)
                                     .build());
    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setDisplayName(tr("Margin position"))
                                     .setDescription(tr("Character at which the margin is drawn"))
                                     .setKey(Config::MarginOffsetKey)
                                     .setType(qmdiConfigItem::UInt16)
                                     .setDefaultValue(80)
                                     .build());

    auto monospacedFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    monospacedFont.setFixedPitch(true);

    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setDisplayName(tr("Display font"))
                                     .setKey(Config::FontKey)
                                     .setType(qmdiConfigItem::Font)
                                     .setDefaultValue(monospacedFont.toString())
                                     .setValue(monospacedFont.toString())
                                     .build());
    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setKey(Config::ThemeKey)
                                     .setType(qmdiConfigItem::Font)
                                     .setDefaultValue("")
                                     .setUserEditable(false)
                                     .build());
    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setKey(Config::SeachHistoryKey)
                                     .setType(qmdiConfigItem::StringList)
                                     .setDefaultValue(QStringList())
                                     .setUserEditable(false)
                                     .build());

    auto values2 = QStringList() << tr("Never format") << tr("Always format")
                                 << tr("When file is in a project");

    config.configItems.push_back(qmdiConfigItem::Builder()
                                     .setDisplayName(tr("Format on save"))
                                     .setKey(Config::FormatBehaviourKey)
                                     .setType(qmdiConfigItem::OneOf)
                                     .setPossibleValue(values2)
                                     .setDefaultValue(FormatCodeOnSave::InProjects)
                                     .build());
}

CodeEditorFactory *TextEditorPlugin::chooseFactory(const QString &fileName) const {
    auto *manager = dynamic_cast<PluginManager *>(getManager());
    if (!manager) {
        return nullptr;
    }

    CodeEditorFactory *best = nullptr;
    auto bestScore = 0;
    for (auto plugin : manager->enabledPlugins()) {
        auto factory = dynamic_cast<CodeEditorFactory *>(plugin);
        if (!factory) {
            continue;
        }
        if (auto score = factory->score(fileName); score > bestScore) {
            best = factory;
            bestScore = score;
        }
    }
    return best;
}

qmdiEditor *TextEditorPlugin::createEditor(CodeEditorFactory *factory) {
    auto *editor = new qmdiEditor(dynamic_cast<QMainWindow *>(mdiServer), factory);
    QPointer<qmdiEditor> safeEditor = editor;

    connect(editor, &qmdiEditor::fileNameChanged, this, [this, safeEditor](const QString &newName) {
        if (safeEditor) {
            adviseReopen(safeEditor.data(), newName);
        }
    });
    connect(editor, &qmdiEditor::reopenRequested, this, [this, safeEditor]() {
        if (safeEditor) {
            reopenWithBestPlugin(safeEditor.data());
        }
    });
    return editor;
}

CodeEditor::LanguageInfo TextEditorPlugin::languageForFile(const QString &fileName) const {
    auto *factory = chooseFactory(fileName);
    if (!factory) {
        return {};
    }
    return factory->languageForFile(fileName);
}

void TextEditorPlugin::adviseReopen(qmdiEditor *editor, const QString &fileName) {
    auto *manager = dynamic_cast<PluginManager *>(getManager());
    if (!manager || !editor) {
        return;
    }

    auto *bestPlugin = manager->bestPluginForFile(fileName);
    if (!bestPlugin) {
        return;
    }

    if (bestPlugin != this) {
        showReopenBanner(editor,
                         tr("This file is handled better by %1.").arg(bestPlugin->getName()));
        return;
    }

    auto *current = editor->factory();
    auto *best = chooseFactory(fileName);
    if (current && best && best != current && best->score(fileName) > current->score(fileName)) {
        showReopenBanner(editor, tr("This file is handled better by %1.").arg(best->displayName()));
    }
}

void TextEditorPlugin::showReopenBanner(qmdiEditor *editor, const QString &reason) {
    auto message = QStringLiteral("%1 <a href=':reopen-here' title='%2'>%3</a>")
                       .arg(reason, tr("Reopen this file with the suggested viewer"),
                            tr("Click here to reopen"));
    editor->displayBannerMessage(message, -1);
}

void TextEditorPlugin::reopenWithBestPlugin(qmdiEditor *editor) {
    auto *manager = getManager();
    if (!manager || !mdiServer || !editor) {
        return;
    }

    if (!editor->doSave()) {
        return;
    }

    auto state = editor->getState();
    auto const fileName = editor->mdiClientFileName();
    auto const oldIndex = mdiServer->getClientIndex(editor);
    QPointer<qmdiEditor> safeEditor = editor;
    mdiServer->tryCloseClient(oldIndex);
    if (safeEditor) {
        // Closing was vetoed, so there is nothing to reopen.
        return;
    }

    auto *client = manager->openFile(fileName);
    if (!client) {
        return;
    }

    client->setState(state);
    auto const newIndex = mdiServer->getClientIndex(client);
    if (newIndex >= 0 && oldIndex >= 0 && newIndex != oldIndex) {
        mdiServer->moveClient(newIndex, oldIndex);
    }
    if (oldIndex >= 0) {
        mdiServer->setCurrentClientIndex(oldIndex);
    }
}

void TextEditorPlugin::on_client_merged(qmdiHost *) {
    auto manager = getManager();
    chooseTheme = new QAction(tr("Choose theme"), manager);
    menus[tr("Se&ttings")]->addAction(chooseTheme);

    manager->connect(manager, &PluginManager::newFileRequested, [this]() { fileNew(); });

    connect(chooseTheme, &QAction::triggered, this, [this]() {
        auto static newThemeSelected = false;

        auto current = getManager()->currentClient();
        auto editor = dynamic_cast<qmdiEditor *>(current);
        if (!editor) {
            return;
        }

        newThemeSelected = false;
        chooseTheme->setDisabled(true);

        auto themeFiles = editor->themes();
        auto list = QStringList(tr("System colors"));
        for (auto const &themeFile : std::as_const(themeFiles)) {
            list.append(editor->themeDisplayName(themeFile));
        }
        list.sort(Qt::CaseSensitive);

        auto model = new QStringListModel(list, getManager());
        auto p = new CommandPalette(getManager());
        p->setDataModel(model);
        p->show();

        connect(p, &CommandPalette::didSelectItem, this,
                [editor, this, themeFiles](auto index, auto *) {
                    auto themeDescription = index.data(Qt::DisplayRole).toString();
                    pendingThemeFile.clear();
                    if (themeDescription != tr("System colors")) {
                        for (auto const &themeFile : std::as_const(themeFiles)) {
                            if (editor->themeDisplayName(themeFile) == themeDescription) {
                                pendingThemeFile = themeFile;
                                break;
                            }
                        }
                    }
                    editor->setEditorThemeFile(pendingThemeFile);
                });
        connect(p, &CommandPalette::didChooseItem, this, [p, editor, this]() {
            // we do need to save it
            newThemeSelected = true;
        });
        connect(p, &CommandPalette::didHide, this, [p, this, editor]() {
            if (!newThemeSelected) {
                // Restore current editor's theme from the Plugin's theme
                editor->setEditorThemeFile(this->currentThemeFile);
                editor->setEditorHighlighter(editor->getSyntaxID());
            } else {
                this->currentThemeFile = this->pendingThemeFile;
                getConfig().setTheme(this->currentThemeFile);

                // Theme - apply it globally
                for (auto i = 0; i < mdiServer->getClientsCount(); i++) {
                    auto client = mdiServer->getClient(i);
                    auto e = dynamic_cast<qmdiEditor *>(client);
                    if (!e) {
                        continue;
                    }
                    e->setEditorThemeFile(this->currentThemeFile);
                }
            }
            p->deleteLater();
            editor->setFocus();
            chooseTheme->setEnabled(true);
        });
    });
}

void TextEditorPlugin::showAbout() {
    QMessageBox::information(dynamic_cast<QMainWindow *>(mdiServer), "About",
                             "This plugin gives a QtSourceView based text editor");
}

void TextEditorPlugin::loadConfig(QSettings &settings) {
    IPlugin::loadConfig(settings);

    // A font description written by a different Qt version may not
    // parse under this one (see fontutils.h). Rewrite it in the current
    // format - salvaging family/size, or falling back to the system
    // monospace font - so the editor, the settings dialog and the
    // next save all see a valid font instead of a default Sans Serif.
    const auto storedFont = getConfig().getFont();
    const auto repairedFont = fontFromString(storedFont, systemMonospacedFont());
    if (repairedFont.toString() != storedFont) {
        qDebug() << "TextEditorPlugin: repairing font description" << storedFont << "->"
                 << repairedFont.toString();
        getConfig().setFont(repairedFont.toString());
    }

    auto themeFileName = getConfig().getTheme();
    if (!themeFileName.isEmpty() && !QFile::exists(themeFileName)) {
        qDebug() << "Failed loading theme " << themeFileName;
        themeFileName.clear();
        getConfig().setTheme(themeFileName);
    }
    currentThemeFile = themeFileName;
    auto history = getConfig().getSeachHistory();
    historyModel->setHistory(history);
}

void TextEditorPlugin::saveConfig(QSettings &settings) {
    auto history = historyModel->getHistory();
    getConfig().setSeachHistory(history);
    IPlugin::saveConfig(settings);
}

int TextEditorPlugin::canHandleAsyncCommand(const QString &command, const CommandArgs &) const {
    if (command == GlobalCommands::DisplayText) {
        return true;
    }
    return false;
}

QFuture<CommandArgs> TextEditorPlugin::handleCommandAsync(const QString &command,
                                                          const CommandArgs &args) {
    if (command != GlobalCommands::DisplayText) {
        return {};
    }

    auto fileName = args[GlobalArguments::FileName].toString();
    auto content = args[GlobalArguments::Content].toString();
    auto isReadOnly = args[GlobalArguments::ReadOnly].toBool();
    auto shouldFold = args[GlobalArguments::FoldTopLevel].toBool();
    auto sourceDir = args[GlobalArguments::SourceDirectory].toString();
    auto ok = false;
    auto clientPosition = args[GlobalArguments::Position].toInt(&ok);
    if (!ok) {
        clientPosition = -1;
    }

    auto *factory = chooseFactory(fileName);
    auto editor = createEditor(factory);
    auto langInfo = factory ? factory->languageForFile(fileName) : CodeEditor::LanguageInfo{};
    if (langInfo.isValid()) {
        editor->setEditorHighlighter(langInfo.id);
    }
    // auto shouldAutoPreview = editor->autoPreview;
    // auto canOpenPreview = editor->hasPreview();
    editor->loadFile(fileName);
    editor->setPreviewEnabled(true);
    editor->setPreviewVisible(true);
    editor->setHistoryModel(historyModel);
    editor->setPlainText(content);
    editor->setReadOnly(isReadOnly);
    editor->updateInternalMappings(sourceDir);
    applySettings(editor);
    mdiServer->addClient(editor, clientPosition);
    if (shouldFold) {
        editor->foldTopLevel();
    }
    auto promise = new QPromise<CommandArgs>();
    auto future = promise->future();
    promise->finish();
    return promise->future();
}

QStringList TextEditorPlugin::myExtensions() {
    auto s = QStringList();
    s << tr("Sources C++", "EditorPlugin::myExtensions") +
             " (*.c *.cpp *.cxx *.h *.hpp *.hxx *.inc CMakeLists.txt *.toml *.moc conanfile.txt)";
    s << tr("Headers", "EditorPlugin::myExtensions") + " (*.h *.hpp *.hxx *.inc)";
    s << tr("Sources, other", "EditorPlugin::myExtensions") +
             " (*.py *.java *.js *.rb *.inc *.rust *.rb *.swift *.kot *.sh *.pas *.bas)";
    s << tr("Text files", "EditorPlugin::myExtensions") + " (*.txt)";
    s << tr("Projects", "EditorPlugin::myExtensions") +
             " (CMakeLists.txt cargo.toml go.mod meson.build *.desktop *.iss *.xml *.yml *.json "
             "Makefile*)";
    s << tr("Text images", "EditorPlugin::myExtensions") + " (*.svg *.xpm)";
    s << tr("All files", "EditorPlugin::myExtensions") + " (*.*)";
    return s;
}

int TextEditorPlugin::canOpenFile(const QString &fileName) {
    if (fileName.isEmpty()) {
        return 5;
    }
    auto u = QUrl(fileName);

    // if the scheme is a single line, lets assume this is a windows drive
    if (u.scheme().length() != 1) {
        if ((u.scheme().toLower() != "file") && (!u.scheme().isEmpty())) {
            return -2;
        }
    }

    // TODO - list should be synced with myExtensions() somehow
    static const QStringList extensions = {
        ".c",
        ".cpp",
        ".cxx",
        ".cc",
        ".h",
        ".hpp",
        ".hxx",
        ".inc",
        ".pro",
        ".pri",
        ".txt",
        ".inc",
        ".java",
        ".js",
        ".py",
        ".rb",
        ".go",
        ".pas",
        ".bas",
        ".swift",
        ".mk",
        ".bat",
        ".sh",
        ".md",
        ".user",
        ".txt",
        ".text",
        ".dox",
        ".desktop",
        ".old",
        ".bak",
        ".mk",
        ".svg",
        ".xpm"
        ".sh",
        ".desktop",
        ".qrc",
        ".rc",
        ".json",
        ".iss",
        ".lic",
        ".xml",
        ".json",
        "license",
        "readme",
        "copying",
        "Makefile",
        "Doxyfile"
        "CMakeLists.txt",
        "*.moc",
        "conanfile.txt",
    };
    for (const auto &ext : extensions) {
        if (fileName.endsWith(ext, Qt::CaseInsensitive)) {
            return 5;
        }
    }

    if (fileName.startsWith(".")) {
        return 5;
    }

    auto file = QFile(fileName);
    if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        auto in = QTextStream(&file);
        QString firstLines = in.readLine();
        firstLines.append(in.readLine());
        firstLines.append(in.readLine());
        firstLines.append(in.readLine());
        firstLines.append(in.readLine());
        file.close();
        if (isPlainText(firstLines)) {
            return 5;
        }
    }
    if (file.size() == 0) {
        return 5;
    }

    return 1;
}

qmdiClient *TextEditorPlugin::openFile(const QString &fileName, int line, int column, int extra) {
    auto *factory = chooseFactory(fileName);
    auto editor = createEditor(factory);

    // `extra` is used as a font size. Assume font sizes bigger than 500 are not
    // really existent.
    if (0 < extra && extra < 1000000) {
        auto f = editor->font();
        f.setPointSize(extra);
        editor->setFont(f);
    }

    auto langInfo = factory ? factory->languageForFile(fileName) : CodeEditor::LanguageInfo{};
    if (langInfo.isValid()) {
        editor->setEditorHighlighter(langInfo.id);
    }

    applySettings(editor);
    auto shouldAutoPreview = editor->autoPreview;
    auto canOpenPreview = editor->hasPreview();
    editor->loadFile(fileName);
    editor->setPreviewEnabled(canOpenPreview);
    editor->setPreviewVisible(canOpenPreview && shouldAutoPreview);
    editor->setHistoryModel(historyModel);
    mdiServer->addClient(editor);
    if (line >= 0 || column >= 0) {
        editor->loadContent(true);
        editor->goTo(line, column);
    }
    return editor;
}

qmdiClient *TextEditorPlugin::navigateFile(qmdiClient *client, int line, int column, int extra) {
    Q_UNUSED(extra);
    auto *editor = dynamic_cast<qmdiEditor *>(client);
    if (editor) {
        editor->goTo(line, column);
    }
    return editor;
}

void TextEditorPlugin::applySettings(qmdiEditor *editor) {
    if (getConfig().getWrapLines()) {
        editor->setLineWrapMode(CodeEditor::WrapMode::WidgetWidth);
    } else {
        editor->setLineWrapMode(CodeEditor::WrapMode::NoWrap);
    }

    auto newFont = fontFromString(getConfig().getFont(), systemMonospacedFont());

    editor->setLocalToolbarVisible(getConfig().getShowToolbar());
    editor->setDrawAnyWhitespace(getConfig().getShowWhite());
    editor->setDrawIndentations(getConfig().getShowIndentations());
    editor->setBracketHighlightingEnabled(getConfig().getHighlightBrackets());
    editor->setEditorMarkWord(getConfig().getMarkCurrentWord());
    editor->setSoftLineWrapping(getConfig().getSoftWrapping());
    editor->setLineNumbersVisible(getConfig().getShowLine());
    editor->setSmartHomeEnd(getConfig().getSmartHome());
    editor->setDrawSolidEdge(getConfig().getMargin());
    editor->setLineLengthEdge(getConfig().getMarginOffset());
    editor->endLineStyle = getConfig().getLineEndingSave();
    editor->trimSpacesOnSave = getConfig().getTrimSpaces();
    editor->autoPreview = getConfig().getAutoPreview();
    editor->autoReload = getConfig().getAutoReload();
    editor->formatOnSave = getConfig().getFormatBehaviour();
    editor->setEditorFont(newFont);
    editor->repaint();

    if (editor->editorThemeFile() != currentThemeFile) {
        editor->setEditorThemeFile(currentThemeFile);
    }
}

void TextEditorPlugin::configurationHasBeenModified() {
    for (auto i = 0; i < mdiServer->getClientsCount(); i++) {
        auto client = mdiServer->getClient(i);
        auto editor = dynamic_cast<qmdiEditor *>(client);
        if (!editor) {
            continue;
        }
        applySettings(editor);
    }
}

void TextEditorPlugin::fileNew() {
    auto editor = fileNewEditor("");
    mdiServer->addClient(editor);
}

/// Create an editor for a virtual file name; used to select a backend by score.
qmdiClient *TextEditorPlugin::fileNewEditor(const QString &fileName) {
    auto editor = createEditor(chooseFactory(fileName));
    editor->setHistoryModel(historyModel);
    applySettings(editor);
    return editor;
}
