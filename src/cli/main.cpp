// yeria-cli - command line and MCP server for Yeria.
//
//   yeria-cli mcp [--root <folder>]... [--read-only]
//   yeria-cli list-tools
//   yeria-cli <tool> --key value ...      (same tools as the MCP server)
//   e.g. yeria-cli pdf_merge --inputs a.pdf;b.pdf --output c.pdf
#include "core/McpServer.h"
#include "core/Pdfium.h"
#include "core/RenderWorker.h"

#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include <cstdio>
#include <windows.h>

static void out(const QString& s) {
    QByteArray b = s.toUtf8();
    fwrite(b.constData(), 1, size_t(b.size()), stdout);
    fflush(stdout);
}

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    // Headless: no windows are ever created.
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("Yeria"));
    QGuiApplication::setOrganizationName(QStringLiteral("Yeria"));
    yeria::initPdfium();

    QStringList args = app.arguments().mid(1);
    yeria::McpServer server;
    if (args.isEmpty() || args[0] == "--help" || args[0] == "-h" || args[0] == "help") {
        out(QStringLiteral("Yeria %1 - PDF command line and MCP server\n\n"
                           "  yeria-cli mcp [--root <folder>]... [--read-only]   run as MCP server over stdio\n"
                           "  yeria-cli list-tools                               show available tools\n"
                           "  yeria-cli <tool> --key value ...                   run a tool, e.g.\n"
                           "      yeria-cli pdf_info --path C:\\docs\\a.pdf\n"
                           "      yeria-cli pdf_merge --inputs \"a.pdf;b.pdf\" --output c.pdf\n")
                .arg(YERIA_VERSION));
        return 0;
    }
    int rc = 0;
    if (args[0] == "mcp") {
        QStringList roots;
        for (int i = 1; i < args.size(); ++i) {
            if (args[i] == "--root" && i + 1 < args.size()) roots << args[++i];
            else if (args[i] == "--read-only") server.setReadOnly(true);
        }
        server.setAllowedRoots(roots);
        rc = server.runStdio();
    } else if (args[0] == "list-tools") {
        for (const auto& t : server.toolList()) {
            QJsonObject o = t.toObject();
            out(QStringLiteral("%1\n    %2\n").arg(o["name"].toString(), -24).arg(o["description"].toString()));
            QJsonObject props = o["inputSchema"].toObject()["properties"].toObject();
            for (auto it = props.begin(); it != props.end(); ++it)
                out(QStringLiteral("      --%1  %2\n").arg(it.key()).arg(it.value().toObject()["description"].toString()));
        }
    } else {
        QString tool = args[0];
        QJsonObject schemaProps;
        for (const auto& t : server.toolList())
            if (t.toObject()["name"].toString() == tool) schemaProps = t.toObject()["inputSchema"].toObject()["properties"].toObject();
        QJsonObject a;
        for (int i = 1; i < args.size(); ++i) {
            if (!args[i].startsWith("--")) continue;
            QString key = args[i].mid(2);
            QString val = (i + 1 < args.size() && !args[i + 1].startsWith("--")) ? args[++i] : QStringLiteral("true");
            QString type = schemaProps.value(key).toObject().value("type").toString();
            if (type == "integer") a[key] = val.toInt();
            else if (type == "number") a[key] = val.toDouble();
            else if (type == "boolean") a[key] = (val == "true" || val == "1" || val == "yes");
            else if (type == "array") a[key] = QJsonArray::fromStringList(val.split(';', Qt::SkipEmptyParts));
            else if (type == "object") {  // JSON, or @file with JSON in it
                QByteArray json = val.toUtf8();
                if (val.startsWith('@')) {
                    QFile f(val.mid(1));
                    json = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
                }
                a[key] = QJsonDocument::fromJson(json).object();
            }
            else a[key] = val;
        }
        QJsonObject r = server.callTool(tool, a);
        for (const auto& c : r["content"].toArray()) out(c.toObject()["text"].toString() + "\n");
        rc = r["isError"].toBool() ? 1 : 0;
    }
    yeria::RenderWorker::shutdown();
    return rc;
}
