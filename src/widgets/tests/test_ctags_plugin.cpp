#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>

#include "GlobalCommands.hpp"
#include "pluginmanager.h"
#include "plugins/CTags/CTagsPlugin.hpp"

// Has a higher priority than CTags, like the LSP plugin
class FakePlugin : public IPlugin {
  public:
    FakePlugin() { autoEnabled = true; }
    int canHandleAsyncCommand(const QString &, const CommandArgs &) const override {
        return CommandPriority::HighPriority;
    }
};

static void writeTags(const QString &fileName, int count) {
    auto file = QFile(fileName);
    QVERIFY(file.open(QIODevice::WriteOnly));
    for (auto i = 0; i < count; i++) {
        file.write(QString("symbol%1\tsource_file.cpp\t%2;\"\tf\n").arg(i).arg(i + 1).toUtf8());
    }
}

class CTagsPluginTest : public QObject {
    Q_OBJECT

  private slots:
    // The LSP plugin has a higher priority, and used to hide projects from CTags.
    // Only one CTagsPlugin can be created per process, as its config is static.
    void ctagsLearnsAboutProjects() {
        QTemporaryDir dir;
        PluginManager manager;
        auto ctags = new CTagsPlugin;
        manager.addPlugin(ctags);
        manager.addPlugin(new FakePlugin);

        auto findSymbol = [&](const QString &project) {
            auto fileName = QDir::toNativeSeparators(project + "/a.cpp");
            auto future = ctags->handleCommandAsync(
                GlobalCommands::VariableInfo, {
                                                  {GlobalArguments::FileName, fileName},
                                                  {GlobalArguments::RequestedSymbol, "symbol3"},
                                                  {GlobalArguments::ExactMatch, true},
                                              });
            // CTags starts the promise in another thread, result() may not wait for it
            if (!QTest::qWaitFor([&]() { return future.isFinished(); })) {
                return qsizetype(-1);
            }
            return future.result()[GlobalArguments::Tags].toList().size();
        };

        // The IDE loads all the projects of the last session at once
        QSignalSpy loaded(ctags, &CTagsPlugin::tagsLoaded);
        auto projects = QList<CommandArgs>();
        for (auto i = 0; i < 50; i++) {
            auto project = dir.filePath(QString("project%1x").arg(i));
            QVERIFY(QDir().mkpath(project));
            writeTags(project + "/demo.tags", 10);
            projects.append({
                {GlobalArguments::ProjectName, "demo"},
                {GlobalArguments::SourceDirectory, project},
                {GlobalArguments::BuildDirectory, project},
            });
            manager.broadcastCommand(GlobalCommands::ProjectLoaded, projects.last());
        }
        QTRY_COMPARE(loaded.count(), projects.size());

        for (auto const &project : projects) {
            auto sourceDir = project[GlobalArguments::SourceDirectory].toString();
            QCOMPARE(findSymbol(sourceDir), 1);
            manager.broadcastCommand(GlobalCommands::ProjectRemoved, project);
            // Searches while the tags are being cleared in another thread
            QTRY_COMPARE(findSymbol(sourceDir), 0);
        }
        QThreadPool::globalInstance()->waitForDone();
    }
};

QTEST_MAIN(CTagsPluginTest)
#include "test_ctags_plugin.moc"
