// Yeria - Model Context Protocol (MCP) server over stdio.
// Exposes PDF tools to AI assistants (Claude Desktop, Claude Code, ...).
// Security: file access can be confined to allowed root folders, outputs never
// overwrite existing files unless explicitly requested, documents' JavaScript
// is never executed, and signing is intentionally not exposed (needs the user's PIN).
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

namespace yeria {

class McpServer {
public:
    McpServer();
    void setAllowedRoots(const QStringList& roots);
    void setReadOnly(bool ro) { m_readOnly = ro; }

    // Runs the stdio loop until stdin closes. Returns process exit code.
    int runStdio();

    // Handles one JSON-RPC message; returns the response (empty for notifications).
    QJsonObject handle(const QJsonObject& msg);

    QJsonArray toolList() const;
    // Calls a tool directly (used by the CLI). Returns MCP "CallToolResult".
    QJsonObject callTool(const QString& name, const QJsonObject& args);

private:
    QString checkPath(const QString& path, bool forWrite, bool* ok, QString* error) const;
    QStringList m_roots;
    bool m_readOnly = false;
};

}  // namespace yeria
