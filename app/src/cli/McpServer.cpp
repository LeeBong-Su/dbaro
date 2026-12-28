#include "McpServer.h"

#include "ai/AiNoteStore.h"
#include "ai/AiSettings.h"
#include "core/ConnectSpec.h"
#include "core/ConnectionStore.h"
#include "core/SecretStore.h"
#include "ipc/EngineClient.h"
#include "ui/AiBridge.h"
#include "ui/AiDbTools.h"
#include "ui/AiPanel.h"
#include "ui/AiResultTools.h"
#include "ui/Language.h"
#include "ui/MetadataService.h"
#include "ui/QuerySession.h"

#include <QCborArray>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPointer>
#include <QProcess>
#include <QThread>
#include <QUuid>

#include <algorithm>
#include <cstdio>
#include <iostream>
#include <string>

#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#endif

namespace {

// 알고 있는 MCP 버전 (최신 먼저). 클라이언트가 이 중 하나를 원하면 그대로, 아니면 맨 앞 것
const QStringList kProtocolVersions{QStringLiteral("2025-11-25"), QStringLiteral("2025-06-18"), QStringLiteral("2025-03-26"),
                                    QStringLiteral("2024-11-05")};

void writeError(const QString &text)
{
    const QByteArray bytes = text.toUtf8();
    std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stderr);
    std::fflush(stderr);
}

QJsonObject stringProperty(const QString &description)
{
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}, {QStringLiteral("description"), description}};
}

constexpr int kReadTimeoutMs = 60 * 1000;
constexpr int kAskTimeoutMs = 10 * 60 * 1000; // 사용자가 DBaro 창에서 답할 때까지

bool isWindowTool(const QString &name)
{
    return name == u"read_editor" || name == u"read_result" || name == u"show_chart" || name == u"save_note";
}

QString dbaroNotRunning()
{
    return QStringLiteral("DBaro is not running (or is an older version). Ask the user to open DBaro, then try again.");
}

// 정해 둔 질문. DBaro의 AI 도우미 단추와 같은 일이고, SQL과 결과는 도구로 읽는다
struct Prompt
{
    QString name;
    QString title;
    QString description;
    QString text;
};

const QList<Prompt> &prompts()
{
    static const QList<Prompt> list{
        {QStringLiteral("explain_sql"), QStringLiteral("Explain SQL"), QStringLiteral("Explain the SQL in my DBaro editor"),
         QStringLiteral("Read the SQL in my DBaro editor with read_editor and explain what it does, step by step, in plain words.")},
        {QStringLiteral("tune_sql"), QStringLiteral("Tune SQL"), QStringLiteral("Find out how to make the SQL in my DBaro editor faster"),
         QStringLiteral("Read the SQL in my DBaro editor with read_editor and review it for performance: look at its estimated plan and the "
                        "indexes and statistics of the tables, then suggest concrete changes (rewrite or index) and why. Open the rewritten "
                        "SQL with open_in_dbaro.")},
        {QStringLiteral("fix_error"), QStringLiteral("Fix Error"), QStringLiteral("Find out why the last statement in DBaro failed and fix it"),
         QStringLiteral("The last statement I ran in DBaro failed. Read it and the error with read_editor, find the cause (check the tables and "
                        "columns it uses) and open a fixed version with open_in_dbaro.")},
        {QStringLiteral("summarize_result"), QStringLiteral("Summarize Result"), QStringLiteral("Summarize the query result I have open in DBaro"),
         AiResultTools::question(QStringLiteral("summarize"))},
        {QStringLiteral("unusual_values"), QStringLiteral("Find Unusual Values"), QStringLiteral("Look for unusual values in the query result I have open in DBaro"),
         AiResultTools::question(QStringLiteral("unusual"))},
        {QStringLiteral("suggest_chart"), QStringLiteral("Suggest a Chart"), QStringLiteral("Draw the query result I have open in DBaro as a fitting chart"),
         AiResultTools::question(QStringLiteral("chart"))},
        {QStringLiteral("why_slow"), QStringLiteral("Why Is It Slow?"), QStringLiteral("Find out what is loading the database right now"),
         QStringLiteral("The database feels slow. Find out why: look at the sessions and lock waits now, then at the heaviest statements and the "
                        "plans they use. Tell me the main cause first, how sure you are, and what to do about it.")},
        {QStringLiteral("health_check"), QStringLiteral("Health Check"), QStringLiteral("Check the database and list what to fix first"),
         QStringLiteral("Run health_check on the schema I work in. List what to fix first and why, leave out what does not matter, and open the fix "
                        "SQL I should review with open_in_dbaro.")},
    };
    return list;
}

QString environmentNote(const ConnectionProfile &profile)
{
    return profile.environment == Environment::None ? QString() : Env::name(profile.environment);
}

} // namespace

McpServer::McpServer(QObject *parent)
    : QObject(parent)
{
    m_writer = [](const QByteArray &line) {
        std::fwrite(line.constData(), 1, size_t(line.size()), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
    };
}

McpServer::~McpServer()
{
    qDeleteAll(m_tools);
    m_tools.clear();
}

QString McpServer::usage()
{
    return tr("dbaro-cli mcp [options]\n"
              "  Serve DBaro's database tools to Claude Code or Claude Desktop (MCP over standard input/output).\n"
              "  Uses the connections saved in DBaro and their saved passwords.\n\n"
              "  -c, --connection <name>   Offer only this connection (repeat for more). Default: all saved connections\n"
              "  --allow-production        Run queries on connections marked Production without asking.\n"
              "                            Default: DBaro asks you before each one (it must be open)\n"
              "  --max-rows <n>            Rows run_query returns at most (default 100, up to 1000)\n"
              "  --no-rows                 run_query returns column names and row counts only, no values\n"
              "  --connections-file <path> Use this connections file instead of DBaro's\n\n"
              "  Claude Code:  claude mcp add --transport stdio --scope user dbaro -- \"<path>\\dbaro-cli.exe\" mcp\n");
}

int McpServer::run(const QStringList &arguments)
{
    QCommandLineParser parser;
    const QCommandLineOption connectionOption({QStringLiteral("c"), QStringLiteral("connection")}, {}, QStringLiteral("name"));
    const QCommandLineOption productionOption(QStringLiteral("allow-production"), {});
    const QCommandLineOption maxRowsOption(QStringLiteral("max-rows"), {}, QStringLiteral("n"));
    const QCommandLineOption noRowsOption(QStringLiteral("no-rows"), {});
    const QCommandLineOption storeOption(QStringLiteral("connections-file"), {}, QStringLiteral("path"));
    const QCommandLineOption helpOption({QStringLiteral("h"), QStringLiteral("help"), QStringLiteral("?")}, {});
    parser.addOptions({connectionOption, productionOption, maxRowsOption, noRowsOption, storeOption, helpOption});
    if (!parser.parse(QStringList{QStringLiteral("dbaro-cli mcp")} + arguments)) {
        writeError(parser.errorText() + QStringLiteral("\n\n") + usage());
        return 2;
    }
    if (parser.isSet(helpOption)) {
        writeError(usage());
        return 0;
    }
    Options options;
    options.connections = parser.values(connectionOption);
    options.allowProduction = parser.isSet(productionOption);
    options.sendRows = !parser.isSet(noRowsOption);
    options.connectionsFile = parser.value(storeOption);
    if (parser.isSet(maxRowsOption)) {
        bool ok = false;
        options.maxRows = parser.value(maxRowsOption).toInt(&ok);
        if (!ok || options.maxRows < 1) {
            writeError(tr("--max-rows needs a number from 1 to 1000\n"));
            return 2;
        }
    }
    QString error;
    if (!setUp(options, &error)) {
        writeError(error + u'\n');
        return 2;
    }

#ifdef Q_OS_WIN
    // 줄 끝을 바꾸지 않는다 (JSON-RPC 메시지는 \n으로 끝난다)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    // 표준 입력은 막히는 읽기라 따로 읽고 줄마다 이벤트 루프로 넘긴다
    QPointer<McpServer> self(this);
    QThread *reader = QThread::create([self] {
        std::string line;
        while (std::getline(std::cin, line)) {
            const QByteArray bytes = QByteArray::fromStdString(line);
            QMetaObject::invokeMethod(QCoreApplication::instance(), [self, bytes] {
                if (self)
                    self->handleLine(bytes);
            }, Qt::QueuedConnection);
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [] { QCoreApplication::quit(); }, Qt::QueuedConnection);
    });
    reader->start();
    writeError(tr("DBaro MCP server: %n connection(s). Waiting for the client on standard input.\n", nullptr, int(m_profiles.size())));
    const int code = QCoreApplication::exec();
    reader->wait();
    delete reader;
    return code;
}

bool McpServer::setUp(const Options &options, QString *error)
{
    m_options = options;
    m_options.maxRows = qBound(1, options.maxRows, 1000);
    m_store = options.connectionsFile.isEmpty() ? std::make_unique<ConnectionStore>()
                                                : std::make_unique<ConnectionStore>(options.connectionsFile);
    QString loadError;
    if (!m_store->load(&loadError)) {
        *error = tr("Could not read the connections (%1): %2").arg(QDir::toNativeSeparators(m_store->filePath()), loadError);
        return false;
    }
    m_profiles.clear();
    if (options.connections.isEmpty()) {
        m_profiles = m_store->profiles();
    } else {
        for (const QString &key : options.connections) {
            const ConnectionProfile *found = nullptr;
            for (const ConnectionProfile &profile : m_store->profiles()) {
                if (profile.id == key || profile.name.compare(key, Qt::CaseInsensitive) == 0) {
                    found = &profile;
                    break;
                }
            }
            if (!found) {
                *error = tr("No saved connection named \"%1\".").arg(key);
                return false;
            }
            m_profiles.append(*found);
        }
    }
    if (m_profiles.isEmpty()) {
        *error = tr("There are no saved connections. Add one in DBaro first.");
        return false;
    }

    m_engine = new EngineClient(this);
    m_metadata = new MetadataService(m_engine, this);
    m_metadata->setProfiles(m_profiles);
    m_metadata->setSpecProvider([this](const ConnectionProfile &profile, ConnectSpec *spec, bool) {
        QString password, ignored;
        if (!passwordFor(profile, &password, &ignored))
            return false;
        *spec = ConnectSpec::fromProfile(profile, password, true);
        return true;
    });
    return true;
}

QString McpServer::instructions() const
{
    return QStringLiteral(
        "DBaro database tools: read the user's databases through the connections saved in DBaro (Oracle, PostgreSQL, "
        "MySQL, MariaDB, Tibero). Everything runs on the user's PC.\n"
        "- Call list_connections first, then pass `connection` to the other tools. Write SQL in that connection's dialect.\n"
        "- Look before you write SQL: list_tables, describe_table and get_ddl give the real names, keys and comments "
        "(comments are often in Korean and explain what columns mean).\n"
        "- list_notes gives what the user noted in DBaro about a connection (what words and codes mean, which tables matter, how "
        "they like SQL). Read it before the first question about a connection that has notes (list_connections says so).\n"
        "- run_query runs ONE read-only statement in a read-only session and returns a limited number of rows. "
        "Keep it light on big tables. explain_query shows the estimated plan without running the statement.\n"
        "- [masked 3] in a result is personal data the user keeps from you; equal numbers are equal values. Do not try to get "
        "around it (renaming, cutting or converting the column). If the user needs those values, give them the query with open_in_dbaro.\n"
        "- The user works in DBaro at the same time. \"This SQL\" or \"this error\" is what read_editor returns, \"this result\" is what "
        "read_result returns (statistics of every column over all loaded rows, and the first rows); show_chart draws that result in "
        "DBaro. They read the window the user used last and need DBaro to be open.\n"
        "- save_note suggests a note about a connection for later conversations; the user decides in DBaro.\n"
        "- On connections marked Production, DBaro asks the user before each run_query. Say why you need the query before you call it.\n"
        "- To find out why a database is slow or what is wrong with it: list_sessions and lock_waits (now), top_sql (heaviest "
        "statements) and sql_plan (the plan a statement really uses), table_stats, list_parameters, space_usage, list_jobs, and "
        "health_check (what to fix in a schema, with fix SQL). They only read system views.\n"
        "- Never try to change data or structure with these tools. For INSERT, UPDATE, DELETE, DDL or a finished query "
        "the user should keep, call open_in_dbaro: it opens the SQL in a new DBaro query tab, where the user reviews and runs it.")
           + (hasDatabases() ? QStringLiteral("\n- PostgreSQL: a connection opens one database. list_databases shows the others on the "
                                              "same server; pass `database` to any tool to use one of them.")
                             : QString());
}

bool McpServer::hasDatabases() const
{
    return std::any_of(m_profiles.cbegin(), m_profiles.cend(),
                       [](const ConnectionProfile &profile) { return Db::canSwitchDatabase(profile.type); });
}

QJsonArray McpServer::toolDefinitions() const
{
    const bool single = m_profiles.size() == 1;
    const QJsonObject connection =
        stringProperty(single ? QStringLiteral("Connection name (optional: there is only one)")
                              : QStringLiteral("Connection name from list_connections"));
    const QJsonObject schema = stringProperty(QStringLiteral("Schema (database on MySQL/MariaDB) to resolve unqualified names in. "
                                                             "Omit for the connection's default."));
    const QJsonObject readOnly{{QStringLiteral("readOnlyHint"), true}, {QStringLiteral("openWorldHint"), false}};
    // PostgreSQL 연결이 있을 때만: 같은 서버의 다른 DB
    const bool databases = hasDatabases();
    const QJsonObject database = stringProperty(QStringLiteral("PostgreSQL only: another database on the same server "
                                                               "(see list_databases). Omit for the connection's database."));

    QJsonArray tools;
    tools.append(QJsonObject{
        {QStringLiteral("name"), QStringLiteral("list_connections")},
        {QStringLiteral("description"),
         QStringLiteral("List the database connections saved in DBaro: name, DBMS, database, environment (Production is "
                        "marked) and whether the tools can use it. Call this first.")},
        {QStringLiteral("inputSchema"), QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}, {QStringLiteral("properties"), QJsonObject()}}},
        {QStringLiteral("annotations"), readOnly},
    });
    {
        QJsonObject input{{QStringLiteral("type"), QStringLiteral("object")},
                          {QStringLiteral("properties"), QJsonObject{{QStringLiteral("connection"), connection}}}};
        if (!single)
            input.insert(QStringLiteral("required"), QJsonArray{QStringLiteral("connection")});
        tools.append(QJsonObject{
            {QStringLiteral("name"), QStringLiteral("list_notes")},
            {QStringLiteral("description"),
             QStringLiteral("The notes the user keeps in DBaro about a connection and for every connection: what words and codes mean, "
                            "which tables matter, how they like SQL. The user edits them in DBaro (AI Assistant, Notes).")},
            {QStringLiteral("inputSchema"), input},
            {QStringLiteral("annotations"), readOnly},
        });
    }
    if (databases) {
        QJsonObject input{{QStringLiteral("type"), QStringLiteral("object")},
                          {QStringLiteral("properties"), QJsonObject{{QStringLiteral("connection"), connection}}}};
        if (!single)
            input.insert(QStringLiteral("required"), QJsonArray{QStringLiteral("connection")});
        tools.append(QJsonObject{
            {QStringLiteral("name"), QStringLiteral("list_databases")},
            {QStringLiteral("description"),
             QStringLiteral("PostgreSQL: list the databases on the connection's server. Pass one as `database` to the other "
                            "tools to read it (the connection's own database is the default).")},
            {QStringLiteral("inputSchema"), input},
            {QStringLiteral("annotations"), readOnly},
        });
    }
    for (const QJsonValue &value : AiDbTools::definitions()) {
        const QJsonObject definition = value.toObject();
        const QString name = definition.value(QStringLiteral("name")).toString();
        if (name == u"propose_sql")
            continue; // open_in_dbaro가 대신한다
        QJsonObject input = definition.value(QStringLiteral("input_schema")).toObject();
        QJsonObject properties = input.value(QStringLiteral("properties")).toObject();
        properties.insert(QStringLiteral("connection"), connection);
        if (databases)
            properties.insert(QStringLiteral("database"), database);
        if (name == u"run_query" || name == u"explain_query")
            properties.insert(QStringLiteral("schema"), schema);
        input.insert(QStringLiteral("properties"), properties);
        if (!single) {
            QJsonArray required = input.value(QStringLiteral("required")).toArray();
            required.prepend(QStringLiteral("connection"));
            input.insert(QStringLiteral("required"), required);
        }
        QString description = definition.value(QStringLiteral("description")).toString();
        description.replace(QStringLiteral("propose_sql"), QStringLiteral("open_in_dbaro"));
        tools.append(QJsonObject{{QStringLiteral("name"), name},
                                 {QStringLiteral("description"), description},
                                 {QStringLiteral("inputSchema"), input},
                                 {QStringLiteral("annotations"), readOnly}});
    }
    // 실행 중인 DBaro의 창에서 읽는 도구. connection은 골라도 되고 안 골라도 된다 (마지막에 쓴 창)
    const QJsonObject showsInDbaro{{QStringLiteral("readOnlyHint"), false}, {QStringLiteral("destructiveHint"), false},
                                   {QStringLiteral("openWorldHint"), false}};
    const QJsonObject windowOf = stringProperty(QStringLiteral("Connection whose DBaro window to use. Omit for the window the user used last."));
    tools.append(QJsonObject{
        {QStringLiteral("name"), QStringLiteral("read_editor")},
        {QStringLiteral("description"),
         QStringLiteral("Read what the user has in front of them in DBaro: the connection and current schema, the SQL in the query tab (the "
                        "selected part if they selected some) and the last statement that failed there with its error. Call this when the user "
                        "talks about \"this SQL\", \"my query\" or \"this error\" without pasting it.")},
        {QStringLiteral("inputSchema"),
         QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                     {QStringLiteral("properties"),
                      QJsonObject{{QStringLiteral("connection"), windowOf},
                                  {QStringLiteral("all"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")},
                                                                      {QStringLiteral("description"),
                                                                       QStringLiteral("Return the whole editor even when a part is selected")}}}}}}},
        {QStringLiteral("annotations"), readOnly},
    });
    for (const QJsonValue &value : AiResultTools::definitions()) {
        const QJsonObject definition = value.toObject();
        QJsonObject input = definition.value(QStringLiteral("input_schema")).toObject();
        const bool reads = definition.value(QStringLiteral("name")) == QStringLiteral("read_result");
        if (reads) {
            QJsonObject properties = input.value(QStringLiteral("properties")).toObject();
            properties.insert(QStringLiteral("connection"), windowOf);
            input.insert(QStringLiteral("properties"), properties);
        }
        tools.append(QJsonObject{{QStringLiteral("name"), definition.value(QStringLiteral("name"))},
                                 {QStringLiteral("description"), definition.value(QStringLiteral("description"))},
                                 {QStringLiteral("inputSchema"), input},
                                 {QStringLiteral("annotations"), reads ? readOnly : showsInDbaro}});
    }
    {
        const QJsonObject definition = AiPanel::noteTool();
        QJsonObject input = definition.value(QStringLiteral("input_schema")).toObject();
        QJsonObject properties = input.value(QStringLiteral("properties")).toObject();
        properties.insert(QStringLiteral("connection"), connection);
        input.insert(QStringLiteral("properties"), properties);
        if (!single) {
            QJsonArray required = input.value(QStringLiteral("required")).toArray();
            required.prepend(QStringLiteral("connection"));
            input.insert(QStringLiteral("required"), required);
        }
        tools.append(QJsonObject{
            {QStringLiteral("name"), definition.value(QStringLiteral("name"))},
            {QStringLiteral("description"), definition.value(QStringLiteral("description"))},
            {QStringLiteral("inputSchema"), input},
            {QStringLiteral("annotations"), showsInDbaro},
        });
    }
    QJsonObject openProperties{
        {QStringLiteral("sql"), stringProperty(QStringLiteral("The SQL script"))},
        {QStringLiteral("title"), stringProperty(QStringLiteral("A short title for the query tab"))},
        {QStringLiteral("connection"), connection},
    };
    if (databases)
        openProperties.insert(QStringLiteral("database"), database);
    QJsonArray openRequired{QStringLiteral("sql")};
    if (!single)
        openRequired.append(QStringLiteral("connection"));
    tools.append(QJsonObject{
        {QStringLiteral("name"), QStringLiteral("open_in_dbaro")},
        {QStringLiteral("description"),
         QStringLiteral("Open SQL in a new query tab of DBaro on a connection, without running it. Use this for every "
                        "statement that changes data or structure (INSERT, UPDATE, DELETE, MERGE, CREATE, ALTER, DROP ...) "
                        "and for a finished query the user should review, run and keep.")},
        {QStringLiteral("inputSchema"),
         QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}, {QStringLiteral("properties"), openProperties},
                     {QStringLiteral("required"), openRequired}}},
        {QStringLiteral("annotations"), showsInDbaro},
    });
    return tools;
}

void McpServer::handleLine(const QByteArray &line)
{
    const QByteArray trimmed = line.trimmed();
    if (trimmed.isEmpty())
        return;
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(trimmed, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        replyError(QJsonValue::Null, -32700, QStringLiteral("Parse error"));
        return;
    }
    const QJsonObject message = document.object();
    const QString method = message.value(QStringLiteral("method")).toString();
    const bool isRequest = message.contains(QStringLiteral("id"));
    const QJsonValue id = message.value(QStringLiteral("id"));
    const QJsonObject params = message.value(QStringLiteral("params")).toObject();
    if (method.isEmpty()) {
        if (isRequest && !message.contains(QStringLiteral("result")) && !message.contains(QStringLiteral("error")))
            replyError(id, -32600, QStringLiteral("Invalid request"));
        return; // 클라이언트가 보낸 응답(이 서버는 요청하지 않는다)은 버린다
    }
    if (!isRequest) {
        if (method == u"notifications/cancelled") {
            // 기다리는 호출이면 빼고, 실행 중이면 답을 보내지 않는다 (조회는 취소한다)
            const QJsonValue cancelled = params.value(QStringLiteral("requestId"));
            for (qsizetype i = 0; i < m_queue.size(); ++i) {
                if (m_queue.at(i).id == cancelled) {
                    m_queue.removeAt(i);
                    return;
                }
            }
            if (!m_busy || m_running != cancelled)
                return; // 이미 끝난 호출
            if (m_bridgeCall)
                m_bridgeCall->cancel(); // DBaro가 묻던 창도 닫힌다
            for (AiDbTools *tools : std::as_const(m_tools)) {
                if (tools->session())
                    tools->session()->interrupt();
            }
        }
        return; // 알림에는 답하지 않는다
    }

    if (method == u"initialize") {
        const QString requested = params.value(QStringLiteral("protocolVersion")).toString();
        reply(id, QJsonObject{
                      {QStringLiteral("protocolVersion"), kProtocolVersions.contains(requested) ? requested : kProtocolVersions.first()},
                      {QStringLiteral("capabilities"), QJsonObject{{QStringLiteral("tools"), QJsonObject{{QStringLiteral("listChanged"), false}}},
                                                                   {QStringLiteral("prompts"), QJsonObject{{QStringLiteral("listChanged"), false}}}}},
                      {QStringLiteral("serverInfo"), QJsonObject{{QStringLiteral("name"), QStringLiteral("dbaro")},
                                                                 {QStringLiteral("title"), QStringLiteral("DBaro")},
                                                                 {QStringLiteral("version"), QCoreApplication::applicationVersion()}}},
                      {QStringLiteral("instructions"), instructions()},
                  });
    } else if (method == u"ping") {
        reply(id, QJsonObject());
    } else if (method == u"tools/list") {
        reply(id, QJsonObject{{QStringLiteral("tools"), toolDefinitions()}});
    } else if (method == u"prompts/list") {
        reply(id, QJsonObject{{QStringLiteral("prompts"), promptDefinitions()}});
    } else if (method == u"prompts/get") {
        getPrompt(id, params);
    } else if (method == u"tools/call") {
        const QString name = params.value(QStringLiteral("name")).toString();
        bool known = false;
        for (const QJsonValue &tool : toolDefinitions())
            known = known || tool.toObject().value(QStringLiteral("name")).toString() == name;
        if (!known) {
            replyError(id, -32602, QStringLiteral("Unknown tool: %1").arg(name));
            return;
        }
        m_queue.append({id, name, params.value(QStringLiteral("arguments")).toObject()});
        startNext();
    } else {
        replyError(id, -32601, QStringLiteral("Method not found: %1").arg(method));
    }
}

QJsonArray McpServer::promptDefinitions()
{
    const QJsonArray arguments{QJsonObject{{QStringLiteral("name"), QStringLiteral("connection")},
                                           {QStringLiteral("description"), QStringLiteral("Connection name (default: the DBaro window used last)")},
                                           {QStringLiteral("required"), false}}};
    QJsonArray list;
    for (const Prompt &prompt : prompts()) {
        list.append(QJsonObject{{QStringLiteral("name"), prompt.name},
                                {QStringLiteral("title"), prompt.title},
                                {QStringLiteral("description"), prompt.description},
                                {QStringLiteral("arguments"), arguments}});
    }
    return list;
}

void McpServer::getPrompt(const QJsonValue &id, const QJsonObject &params)
{
    const QString name = params.value(QStringLiteral("name")).toString();
    const auto found = std::find_if(prompts().cbegin(), prompts().cend(), [&](const Prompt &prompt) { return prompt.name == name; });
    if (found == prompts().cend())
        return replyError(id, -32602, QStringLiteral("Unknown prompt: %1").arg(name));
    QString text = found->text;
    const QString connection = params.value(QStringLiteral("arguments")).toObject().value(QStringLiteral("connection")).toString().simplified();
    text += connection.isEmpty() ? QStringLiteral(" If you are not told which connection, use the one read_editor names.")
                                 : QStringLiteral(" Use the DBaro connection \"%1\".").arg(connection);
    if (const QString language = Language::englishName(Language::saved()); !language.isEmpty())
        text += QStringLiteral(" Answer in %1.").arg(language); // 질문은 영어지만 사용자는 DBaro를 이 언어로 쓴다
    reply(id, QJsonObject{{QStringLiteral("description"), found->description},
                          {QStringLiteral("messages"),
                           QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                                  {QStringLiteral("content"), QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                                                                          {QStringLiteral("text"), text}}}}}}});
}

void McpServer::reply(const QJsonValue &id, const QJsonObject &result)
{
    m_writer(QJsonDocument(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), id},
                                       {QStringLiteral("result"), result}})
                 .toJson(QJsonDocument::Compact));
}

void McpServer::replyError(const QJsonValue &id, int code, const QString &message)
{
    m_writer(QJsonDocument(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), id},
                                       {QStringLiteral("error"), QJsonObject{{QStringLiteral("code"), code}, {QStringLiteral("message"), message}}}})
                 .toJson(QJsonDocument::Compact));
}

void McpServer::startNext()
{
    if (m_busy || m_queue.isEmpty())
        return;
    m_busy = true;
    const Call call = m_queue.takeFirst();
    m_running = call.id;
    QPointer<McpServer> self(this);
    auto answered = std::make_shared<bool>(false);
    runTool(call, [self, call, answered](const QString &text, bool isError) {
        if (!self || *answered)
            return;
        *answered = true;
        QJsonObject result{{QStringLiteral("content"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                                                              {QStringLiteral("text"), text}}}}};
        if (isError)
            result.insert(QStringLiteral("isError"), true);
        self->reply(call.id, result);
        self->m_busy = false;
        self->m_callSchema.clear();
        QMetaObject::invokeMethod(self, &McpServer::startNext, Qt::QueuedConnection);
    });
}

void McpServer::runTool(const Call &call, Done done)
{
    if (call.name == u"list_connections")
        return listConnections(done);

    const QString key = call.arguments.value(QStringLiteral("connection")).toString().trimmed();
    QString error;
    const ConnectionProfile *profile = nullptr;
    if (key.isEmpty()) {
        if (isWindowTool(call.name) && call.name != u"save_note")
            return runWindowTool(call, nullptr, done);
        if (m_profiles.size() != 1)
            return done(tr("Which connection? Pass `connection` (see list_connections)."), true);
        profile = &m_profiles.first();
    } else if (!(profile = findProfile(key, &error))) {
        return done(error, true);
    }
    if (isWindowTool(call.name))
        return runWindowTool(call, profile, done);

    // PostgreSQL: 같은 서버의 다른 DB. 접속 설정의 DB와 같으면 기본으로 본다
    QString database = call.arguments.value(QStringLiteral("database")).toString().trimmed();
    if (!database.isEmpty() && !Db::canSwitchDatabase(profile->type)) {
        return done(profile->type == DbType::MySQL || profile->type == DbType::MariaDB
                        ? tr("`database` is for PostgreSQL. On %1 a database is a schema: pass it as `schema` (see list_schemas).")
                              .arg(Db::typeName(profile->type))
                        : tr("`database` is for PostgreSQL. A %1 connection opens one database; use list_schemas.")
                              .arg(Db::typeName(profile->type)),
                    true);
    }
    if (database == profile->database)
        database.clear();
    if (call.name == u"open_in_dbaro")
        return openInDbaro(*profile, database, call.arguments, done);
    if (call.name == u"list_databases")
        return listDatabases(*profile, done);
    if (call.name == u"list_notes") {
        const AiNoteStore::Notes notes = AiNoteStore().load(profile->id, &error);
        if (!error.isEmpty())
            return done(error, true);
        return done(notes.isEmpty() ? QStringLiteral("There are no notes for \"%1\".").arg(profile->name) : AiNoteStore::promptText(notes), false);
    }

    QString password;
    if (!passwordFor(*profile, &password, &error))
        return done(error, true);

    // 실행할 수 없는 SQL은 접속하기 전에 돌려보낸다
    QString sql = call.arguments.value(QStringLiteral("sql")).toString().trimmed();
    while (sql.endsWith(u';'))
        sql.chop(1);
    const SqlDialect dialect = sqlDialectFor(profile->type);
    if (call.name == u"run_query") {
        if (const QString problem = AiDbTools::readOnlyProblem(sql, dialect); !problem.isEmpty())
            return done(QString(problem).replace(QStringLiteral("propose_sql"), QStringLiteral("open_in_dbaro")), true);
    } else if (call.name == u"explain_query") {
        if (const QString problem = AiDbTools::explainProblem(sql, dialect); !problem.isEmpty())
            return done(problem, true);
    }

    if (call.name == u"run_query" && profile->environment == Environment::Production && !m_options.allowProduction) {
        const ConnectionProfile chosen = *profile;
        QPointer<McpServer> self(this);
        approveQuery(chosen, database, sql, [self, call, chosen, database, done](const QString &problem) {
            if (!self)
                return;
            if (!problem.isEmpty())
                return done(problem, true);
            self->runDatabaseTool(call, chosen, database, done);
        });
        return;
    }
    runDatabaseTool(call, *profile, database, done);
}

void McpServer::approveQuery(const ConnectionProfile &profile, const QString &database, const QString &sql,
                             std::function<void(const QString &problem)> done)
{
    const QJsonObject request{{QStringLiteral("op"), QStringLiteral("approve_query")},
                              {QStringLiteral("connections"), QJsonArray{profile.id}},
                              {QStringLiteral("database"), database},
                              {QStringLiteral("sql"), sql}};
    askDbaro(request, kAskTimeoutMs, [name = profile.name, done](bool reached, const QJsonObject &reply) {
        if (!reached)
            return done(tr("\"%1\" is a production connection: DBaro asks the user before each query on it, and DBaro is not running (or is an "
                           "older version). Ask the user to open DBaro, use describe_table, get_ddl or explain_query, or give the user the "
                           "query with open_in_dbaro. (Adding --allow-production to the dbaro-cli mcp command turns the question off.)")
                            .arg(name));
        done(reply.value(QStringLiteral("approved")).toBool() ? QString() : reply.value(QStringLiteral("text")).toString(QStringLiteral("DBaro gave no answer.")));
    });
}

void McpServer::askDbaro(QJsonObject request, int timeoutMs, std::function<void(bool reached, const QJsonObject &reply)> done)
{
    if (!request.contains(QStringLiteral("connections"))) {
        QJsonArray ids;
        for (const ConnectionProfile &profile : std::as_const(m_profiles))
            ids.append(profile.id);
        request.insert(QStringLiteral("connections"), ids);
    }
    m_bridgeCall = new AiBridge::Call(request, timeoutMs, this, std::move(done));
}

void McpServer::runWindowTool(const Call &call, const ConnectionProfile *profile, Done done)
{
    QJsonObject input = call.arguments;
    input.remove(QStringLiteral("connection"));
    QJsonObject request{{QStringLiteral("op"), call.name}, {QStringLiteral("input"), input}};
    if (profile)
        request.insert(QStringLiteral("connections"), QJsonArray{profile->id});
    bool asks = call.name == u"save_note";
    if (call.name == u"show_chart") {
        if (m_readResult == 0)
            return done(QStringLiteral("Read the result with read_result first."), true);
        request.insert(QStringLiteral("result"), m_readResult);
    } else if (call.name == u"read_result") {
        // 다른 행을 더 볼 때는 전에 읽은 결과를 (그 사이에 사용자가 탭을 바꿨어도)
        if (input.contains(QStringLiteral("from_row")) && m_readResult != 0)
            request.insert(QStringLiteral("result"), m_readResult);
        request.insert(QStringLiteral("maxRows"), m_options.maxRows);
        request.insert(QStringLiteral("sendRows"), m_options.sendRows);
        request.insert(QStringLiteral("allowProduction"), m_options.allowProduction);
        asks = !m_options.allowProduction; // 운영 연결의 결과면 묻는다
    }
    askDbaro(request, asks ? kAskTimeoutMs : kReadTimeoutMs, [this, name = call.name, done](bool reached, const QJsonObject &reply) {
        if (!reached)
            return done(dbaroNotRunning(), true);
        const bool isError = reply.value(QStringLiteral("isError")).toBool(true);
        if (name == u"read_result" && !isError)
            m_readResult = reply.value(QStringLiteral("result")).toDouble();
        done(reply.value(QStringLiteral("text")).toString(QStringLiteral("DBaro gave no answer.")), isError);
    });
}

void McpServer::runDatabaseTool(const Call &call, const ConnectionProfile &chosen, const QString &database, Done done)
{
    m_callSchema = call.arguments.value(QStringLiteral("schema")).toString().trimmed();
    QJsonObject input = call.arguments;
    input.remove(QStringLiteral("connection"));
    input.remove(QStringLiteral("database"));
    QPointer<McpServer> self(this);
    withDefaultSchema(Db::metadataId(chosen.id, database), [self, chosen, database, name = call.name, input, done] {
        if (!self)
            return;
        self->toolsFor(chosen, database)->run(name, input, [done](QString result, bool isError) {
            // GUI 도구의 propose_sql은 여기서는 open_in_dbaro다
            done(result.replace(QStringLiteral("propose_sql"), QStringLiteral("open_in_dbaro")), isError);
        });
    });
}

void McpServer::withDefaultSchema(const QString &metadataId, std::function<void()> next)
{
    // 스키마를 주지 않은 호출은 접속했을 때의 스키마 (Oracle 사용자, PostgreSQL search_path, MySQL 데이터베이스)
    if (m_defaultSchemas.contains(metadataId)) {
        next();
        return;
    }
    QPointer<McpServer> self(this);
    m_metadata->request(metadataId, QStringLiteral("metaSchemas"), {}, [self, metadataId, next](const QCborMap &result, const QString &error) {
        if (!self)
            return;
        if (error.isEmpty())
            self->m_defaultSchemas.insert(metadataId, result.value(QStringLiteral("current")).toString());
        next(); // 접속하지 못했으면 도구가 같은 오류를 돌려준다
    });
}

AiDbTools *McpServer::toolsFor(const ConnectionProfile &profile, const QString &database)
{
    // 다른 DB는 그 DB로 따로 접속하는 도구 (메타데이터 서비스도 DB마다 따로 캐시한다)
    const QString key = Db::metadataId(profile.id, database);
    if (AiDbTools *tools = m_tools.value(key))
        return tools;
    const QString id = profile.id;
    AiDbTools::Context context;
    context.metadata = m_metadata;
    context.engine = m_engine;
    context.metadataId = [key] { return key; };
    context.currentSchema = [this, key] { return m_callSchema.isEmpty() ? m_defaultSchemas.value(key) : m_callSchema; };
    context.connectSpec = [this, id, database](ConnectSpec *spec) {
        QString error, password;
        const ConnectionProfile *p = findProfile(id, &error);
        if (!p || !passwordFor(*p, &password, &error))
            return false;
        ConnectionProfile target = *p;
        if (!database.isEmpty())
            target.database = database;
        *spec = ConnectSpec::fromProfile(target, password, true);
        return true;
    };
    context.profile = [this, id, database] {
        QString error;
        const ConnectionProfile *p = findProfile(id, &error);
        ConnectionProfile target = p ? *p : ConnectionProfile();
        if (p && !database.isEmpty())
            target.database = database;
        return target;
    };
    context.policy = [this] {
        AiDbTools::Context::QueryPolicy policy;
        policy.maxRows = m_options.maxRows;
        policy.sendRows = m_options.sendRows;
        // 개인 정보 가리기는 DBaro의 AI 도우미 설정을 따른다 (바꾸면 다음 호출부터)
        const AiSettings settings = AiSettings::load();
        policy.maskPersonal = settings.maskPersonal;
        policy.sensitiveColumns = settings.sensitiveColumns;
        return policy;
    };
    // 운영 연결은 runTool에서 DBaro로 물었다. 그 밖의 확인은 Claude Code가 도구를 쓸 때마다 사용자에게 묻는다
    context.approve = [](const QString &, QString *) { return true; };
    auto *tools = new AiDbTools(context);
    m_tools.insert(key, tools);
    return tools;
}

void McpServer::listDatabases(const ConnectionProfile &profile, Done done)
{
    if (!Db::canSwitchDatabase(profile.type)) {
        return done(profile.type == DbType::MySQL || profile.type == DbType::MariaDB
                        ? tr("On %1 a database is a schema: use list_schemas and pass it as `schema`.").arg(Db::typeName(profile.type))
                        : tr("A %1 connection opens one database (%2). Use list_schemas.")
                              .arg(Db::typeName(profile.type), profile.database.isEmpty() ? tr("as configured") : profile.database),
                    false);
    }
    QString password, error;
    if (!passwordFor(profile, &password, &error))
        return done(error, true);
    m_metadata->request(profile.id, QStringLiteral("metaDatabases"), {}, [done, profile](const QCborMap &result, const QString &error) {
        if (!error.isEmpty())
            return done(error, true);
        QStringList names;
        for (const QCborValue &value : result.value(QStringLiteral("names")).toArray())
            names << value.toString();
        if (names.isEmpty())
            return done(QStringLiteral("No databases are visible to this user."), false);
        QStringList lines{QStringLiteral("%1 database(s) on the server of \"%2\":").arg(names.size()).arg(profile.name)};
        for (const QString &name : std::as_const(names))
            lines << QStringLiteral("- %1%2").arg(name, name == profile.database ? QStringLiteral(" (the connection's database, the default)") : QString());
        lines << QStringLiteral("Pass `database` to the other tools to read another one.");
        done(lines.join(u'\n'), false);
    });
}

void McpServer::listConnections(Done done)
{
    QStringList lines{tr("%n connection(s):", nullptr, int(m_profiles.size()))};
    for (const ConnectionProfile &profile : std::as_const(m_profiles)) {
        QStringList notes;
        if (const QString environment = environmentNote(profile); !environment.isEmpty())
            notes << environment;
        if (profile.environment == Environment::Production && !m_options.allowProduction)
            notes << QStringLiteral("DBaro asks the user before each run_query");
        if (profile.readOnly)
            notes << QStringLiteral("read-only connection");
        if (Db::canSwitchDatabase(profile.type))
            notes << QStringLiteral("other databases on the server: list_databases");
        if (const int count = AiNoteStore().load(profile.id).count(); count > 0)
            notes << QStringLiteral("%1 note(s): list_notes").arg(count);
        QString password, error;
        if (!passwordFor(profile, &password, &error))
            notes << QStringLiteral("unavailable: password not saved in DBaro");
        QString line = QStringLiteral("- %1: %2").arg(profile.name, Db::typeName(profile.type));
        if (!profile.database.isEmpty())
            line += QStringLiteral(", database %1").arg(profile.database);
        if (!notes.isEmpty())
            line += QStringLiteral(" [%1]").arg(notes.join(QStringLiteral("; ")));
        lines << line;
    }
    done(lines.join(u'\n'), false);
}

void McpServer::openInDbaro(const ConnectionProfile &profile, const QString &database, const QJsonObject &arguments, Done done)
{
    const QString sql = arguments.value(QStringLiteral("sql")).toString().trimmed();
    if (sql.isEmpty())
        return done(tr("sql is required."), true);
    QString title = arguments.value(QStringLiteral("title")).toString().simplified().left(60);
    if (title.isEmpty())
        title = QStringLiteral("Claude");
    // 명령줄 길이에 걸리지 않게 SQL은 임시 파일로 넘긴다. DBaro가 읽고 지운다
    const QString path = QDir::temp().filePath(QStringLiteral("dbaro-sql-%1.sql").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(sql.toUtf8() + '\n') < 0) {
        return done(tr("Could not write %1: %2").arg(QDir::toNativeSeparators(path), file.errorString()), true);
    }
    file.close();
    QString error;
    QStringList launchArguments{QStringLiteral("--connection"), profile.id, QStringLiteral("--open-sql"), path,
                                QStringLiteral("--title"), title};
    // PostgreSQL: SQL을 쓴 DB로 탭을 연다 (주지 않았으면 접속 설정의 DB. 창에서 고른 DB가 아니다)
    if (const QString tabDatabase = database.isEmpty() ? profile.database : database;
        Db::canSwitchDatabase(profile.type) && !tabDatabase.isEmpty())
        launchArguments << QStringLiteral("--database") << tabDatabase;
    const bool ok = m_launcher ? m_launcher(launchArguments, &error) : launchDbaro(launchArguments, &error);
    if (!ok) {
        QFile::remove(path);
        return done(error, true);
    }
    done(tr("Opened in a new DBaro query tab on \"%1\" (titled \"%2\"). It has not been run: the user reviews and runs it.")
             .arg(database.isEmpty() ? profile.name : tr("%1\", database \"%2").arg(profile.name, database), title),
         false);
}

bool McpServer::launchDbaro(const QStringList &arguments, QString *error) const
{
#ifdef Q_OS_WIN
    const QString program = QCoreApplication::applicationDirPath() + QStringLiteral("/dbaro.exe");
#else
    const QString program = QCoreApplication::applicationDirPath() + QStringLiteral("/dbaro");
#endif
    // DBaro가 떠 있으면 그 프로세스가 받는다 (단일 실행)
    if (!QFileInfo::exists(program)) {
        *error = tr("DBaro was not found next to dbaro-cli (%1).").arg(QDir::toNativeSeparators(program));
        return false;
    }
    if (!QProcess::startDetached(program, arguments)) {
        *error = tr("Could not start %1.").arg(QDir::toNativeSeparators(program));
        return false;
    }
    return true;
}

const ConnectionProfile *McpServer::findProfile(const QString &key, QString *error) const
{
    for (const ConnectionProfile &profile : m_profiles) {
        if (profile.id == key)
            return &profile;
    }
    for (const ConnectionProfile &profile : m_profiles) {
        if (profile.name.compare(key, Qt::CaseInsensitive) == 0)
            return &profile;
    }
    QStringList names;
    for (const ConnectionProfile &profile : m_profiles)
        names << profile.name;
    *error = tr("No connection named \"%1\". Connections: %2").arg(key, names.join(QStringLiteral(", ")));
    return nullptr;
}

bool McpServer::passwordFor(const ConnectionProfile &profile, QString *password, QString *error) const
{
    if (profile.savePassword) {
        if (const std::optional<QString> saved = SecretStore::loadPassword(profile.id)) {
            *password = *saved;
            return true;
        }
    }
    const QByteArray fromEnvironment = qgetenv("DBARO_PASSWORD");
    if (!fromEnvironment.isEmpty()) {
        *password = QString::fromUtf8(fromEnvironment);
        return true;
    }
    *error = tr("The password of \"%1\" is not saved, so these tools cannot connect. In DBaro, edit the connection, "
                "check Save password and connect once.")
                 .arg(profile.name);
    return false;
}
