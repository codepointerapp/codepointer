/**
 * \file test_dap_session.cpp
 * \brief Tests for DapSession and DebugAdapters
 * \author Diego Iastrubni diegoiast@gmail.com
 *
 * This program is also the debug adapter: it runs itself with "--adapter".
 */

// SPDX-License-Identifier: MIT

#include <cstdio>
#include <iostream>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include "plugins/Debugger/DapSession.hpp"

using State = DapSession::State;

/// Pretends to debug: stops at line 10, and each step goes to the next line. Writes the commands
/// it gets as output events.
static int runAdapter(const std::string &mode) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (mode == "broken") {
        std::cerr << "python311.dll is missing\n";
        return 1;
    }

    auto send = [](const dap::json &message) {
        auto text = message.dump();
        std::cout << "Content-Length: " << text.size() << "\r\n\r\n" << text << std::flush;
    };
    auto event = [&](const std::string &name, const dap::json &body) {
        send({{"type", "event"}, {"event", name}, {"body", body}});
    };
    auto line = 10;
    auto source = std::string();
    auto launch = dap::json();
    std::cout << "Running from kit\r\n";

    auto header = std::string();
    while (std::getline(std::cin, header)) {
        auto text = std::string(std::stoul(header.substr(header.find(':') + 1)), ' ');
        std::getline(std::cin, header);
        std::cin.read(text.data(), static_cast<std::streamsize>(text.size()));
        auto request = dap::json::parse(text);
        auto command = request["command"].get<std::string>();
        auto arguments = request.value("arguments", dap::json::object());
        auto respond = [&](const dap::json &body, bool success = true) {
            send({{"type", "response"},
                  {"request_seq", request["seq"]},
                  {"command", command},
                  {"success", success},
                  {"message", "refused"},
                  {"body", body}});
        };
        if (command != "stackTrace") {
            event("output", {{"output", "<" + command + ">"}});
        }

        if (command == "initialize") {
            respond({{"supportsConfigurationDoneRequest", true}});
        } else if (command == "launch") {
            if (mode == "refuse") {
                respond({}, false);
                continue;
            }
            // Like gdb, the response is sent after "configurationDone"
            launch = request;
            source = arguments["program"].get<std::string>();
            event("initialized", dap::json::object());
        } else if (command == "setBreakpoints") {
            auto list = dap::json::array();
            for (auto const &item : arguments["breakpoints"]) {
                list.push_back({{"id", item["line"]}, {"verified", item["line"] < 100}});
                event("output", {{"output", "line " + item["line"].dump()}});
            }
            respond({{"breakpoints", list}});
        } else if (command == "configurationDone") {
            respond({});
            send({{"type", "response"},
                  {"request_seq", launch["seq"]},
                  {"command", "launch"},
                  {"success", true}});
            event("stopped", {{"reason", "breakpoint"}, {"threadId", 7}});
        } else if (command == "stackTrace") {
            auto frames = dap::json::array();
            frames.push_back({{"id", 1}, {"name", "abort"}, {"line", 0}, {"column", 0}});
            frames.push_back({{"id", 2},
                              {"name", "main"},
                              {"line", line},
                              {"column", 1},
                              {"source", {{"path", source}}}});
            respond({{"stackFrames", frames}});
        } else if (command == "next") {
            respond({});
            ++line;
            event("stopped", {{"reason", "step"}, {"threadId", 7}});
        } else if (command == "stepOut") {
            respond({}, false);
        } else if (command == "continue") {
            respond({});
            if (mode == "crash") {
                return 1;
            }
            event("exited", {{"exitCode", 3}});
            event("terminated", dap::json::object());
        } else if (command == "disconnect") {
            respond({});
            return 0;
        }
    }
    return 0;
}

class TestDapSession : public QObject {
    Q_OBJECT

    QTemporaryDir dir;
    QString program;
    QString text;

    std::unique_ptr<DapSession> create(const QString &mode, const BreakpointStore &store = {}) {
        auto adapter = DebugAdapter();
        adapter.name = "fake";
        adapter.binary = QCoreApplication::applicationFilePath();
        adapter.arguments = QStringList({"--adapter", mode});
        adapter.launch = {{"program", "${executable}"}};
        auto target = DebugTarget();
        target.program = program;
        target.runDirectory = dir.path();
        auto session = std::make_unique<DapSession>(adapter, target, store);
        text.clear();
        connect(session.get(), &DapSession::output, this,
                [this](const QString &output) { text += output; });
        return session;
    }

  private slots:
    void initTestCase() {
        // The fake adapter says that this file is also the source
        program = dir.filePath("program.exe");
        auto file = QFile(program);
        QVERIFY(file.open(QIODevice::WriteOnly));
    }

    void stopsStepsAndEnds() {
        auto store = BreakpointStore();
        store.setLines(program, {9, 199});
        auto session = create("normal", store);
        auto stopped = QSignalSpy(session.get(), &DapSession::stoppedAt);
        auto ended = QSignalSpy(session.get(), &DapSession::ended);

        session->start();
        QVERIFY(stopped.wait());
        QCOMPARE(session->state(), State::Stopped);
        QCOMPARE(stopped[0][0].toString(), program);
        QCOMPARE(stopped[0][1].toInt(), 9);
        QVERIFY(text.contains("line 10"));
        QVERIFY(text.indexOf("<setBreakpoints>") < text.indexOf("<configurationDone>"));
        QVERIFY(!text.contains("Running from kit"));

        session->stepOver();
        QCOMPARE(session->state(), State::Running);
        QVERIFY(stopped.wait());
        QCOMPARE(stopped[1][1].toInt(), 10);

        // The program did not move, as the adapter refused
        session->stepOut();
        QTRY_COMPARE(session->state(), State::Stopped);
        QVERIFY(text.contains("refused"));

        session->resume();
        QVERIFY(ended.wait());
        QCOMPARE(session->state(), State::Ended);
        QCOMPARE(ended.size(), 1);
        QVERIFY(text.contains("code 3"));
        // Line 200 was never found
        QVERIFY(text.contains(QDir::toNativeSeparators(program) + ":200"));
        QVERIFY(!text.contains(QDir::toNativeSeparators(program) + ":10\n"));
    }

    void breakpointsChangeWhileDebugging() {
        auto session = create("normal");
        auto stopped = QSignalSpy(session.get(), &DapSession::stoppedAt);
        session->start();
        QVERIFY(stopped.wait());
        QVERIFY(!text.contains("<setBreakpoints>"));
        session->setBreakpoints(program, {20});
        QTRY_VERIFY(text.contains("line 21"));
        text.clear();
        session->setBreakpoints(program, {20});
        session->setBreakpoints(program, {});
        QTRY_COMPARE(text.count("<setBreakpoints>"), 1);
    }

    void stop() {
        auto session = create("normal");
        auto stopped = QSignalSpy(session.get(), &DapSession::stoppedAt);
        auto ended = QSignalSpy(session.get(), &DapSession::ended);
        session->start();
        QVERIFY(stopped.wait());
        session->stop();
        QVERIFY(ended.wait());
        QVERIFY(text.contains("<disconnect>"));
        QVERIFY(!text.contains("stopped working"));
    }

    void adapterWhichDoesNotStart_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<QString>("binary");
        QTest::addColumn<QString>("reason");
        QTest::newRow("exits") << "broken" << QString() << "python311.dll is missing";
        QTest::newRow("missing") << "" << "no-such-debugger" << QString();
    }

    void adapterWhichDoesNotStart() {
        QFETCH(QString, mode);
        QFETCH(QString, binary);
        QFETCH(QString, reason);
        auto adapter = DebugAdapter();
        adapter.binary = binary.isEmpty() ? QCoreApplication::applicationFilePath() : binary;
        adapter.arguments = QStringList({"--adapter", mode});
        auto session = DapSession(adapter, {program, dir.path(), {}, {}, {}}, {});
        auto failed = QSignalSpy(&session, &DapSession::adapterFailed);
        auto ended = QSignalSpy(&session, &DapSession::ended);
        session.start();
        QTRY_COMPARE(ended.size(), 1);
        QCOMPARE(failed.size(), 1);
        QVERIFY(!failed[0][0].toString().isEmpty());
        QVERIFY(failed[0][0].toString().contains(reason));
    }

    void programWhichDoesNotStart() {
        auto session = create("refuse");
        auto failed = QSignalSpy(session.get(), &DapSession::adapterFailed);
        auto ended = QSignalSpy(session.get(), &DapSession::ended);
        session->start();
        QVERIFY(ended.wait());
        QCOMPARE(failed.size(), 0);
        QVERIFY(text.contains("refused"));
    }

    void adapterWhichCrashes() {
        auto session = create("crash");
        auto stopped = QSignalSpy(session.get(), &DapSession::stoppedAt);
        auto ended = QSignalSpy(session.get(), &DapSession::ended);
        session->start();
        QVERIFY(stopped.wait());
        session->resume();
        QVERIFY(ended.wait());
        QVERIFY(text.contains("fake stopped working"));
    }

    void adaptersFromJson() {
        auto file = QFile(DEBUG_ADAPTERS_JSON);
        QVERIFY(file.open(QIODevice::ReadOnly));
        auto all = DebugAdapters::fromJson(file.readAll());
        QCOMPARE(all.error, QString());

        auto names = [&]() {
            auto result = QStringList();
            for (auto const &adapter : all.forProgram(program)) {
                result.append(adapter.name);
            }
            return result;
        };
        QCOMPARE(names(), QStringList({"gdb", "lldb-dap"}));
        auto pdb = QFile(dir.filePath("program.pdb"));
        QVERIFY(pdb.open(QIODevice::WriteOnly));
        QCOMPARE(names(), QStringList({"dbg-dap", "lldb-dap"}));

        auto arguments = all.adapters[0].launchArguments({"C:\\a b\\c.exe", "D:\\run", {}, {}, {}});
        QCOMPARE(arguments, dap::json({{"program", "C:\\a b\\c.exe"}, {"cwd", "D:\\run"}}));

        QVERIFY(!DebugAdapters::fromJson("[{\"name\": 1}]").error.isEmpty());
        QVERIFY(!DebugAdapters::fromJson("[{").error.isEmpty());
    }
};

int main(int argc, char *argv[]) {
    if (argc > 2 && std::string(argv[1]) == "--adapter") {
        return runAdapter(argv[2]);
    }
    auto app = QCoreApplication(argc, argv);
    auto test = TestDapSession();
    return QTest::qExec(&test, argc, argv);
}

#include "test_dap_session.moc"
