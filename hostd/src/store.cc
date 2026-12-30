#include "host/store.hh"

#include <sys/stat.h>

namespace tsugumi::host {
namespace {
auto HostSchema(sql::Db& db) -> void {
  db.exec(
      "CREATE TABLE IF NOT EXISTS mcp_clients(id TEXT PRIMARY KEY, resource "
      "TEXT NOT NULL,"
      "redirects TEXT NOT NULL, method TEXT NOT NULL, secret TEXT NOT NULL, "
      "used INTEGER NOT NULL);"
      "CREATE TABLE IF NOT EXISTS mcp_grants(id TEXT PRIMARY KEY, client TEXT "
      "NOT NULL,"
      "redirect TEXT NOT NULL, match_code TEXT UNIQUE, handle TEXT UNIQUE, "
      "state TEXT, challenge TEXT,"
      "status TEXT NOT NULL, code TEXT UNIQUE, access TEXT UNIQUE, refresh "
      "TEXT UNIQUE,"
      "access_until INTEGER, expires INTEGER NOT NULL);"
      "CREATE TABLE IF NOT EXISTS mcp_spent(token TEXT PRIMARY KEY, grant_id "
      "TEXT NOT NULL);");
  db.exec(
      "CREATE TABLE IF NOT EXISTS mcp_handoffs(project TEXT NOT NULL, seq "
      "INTEGER NOT NULL, "
      "id TEXT NOT NULL, created INTEGER NOT NULL, kind TEXT NOT NULL, cards "
      "TEXT NOT NULL, "
      "PRIMARY KEY(project,seq));"
      "CREATE TABLE IF NOT EXISTS mcp_calls(session TEXT NOT NULL, id TEXT NOT "
      "NULL, "
      "digest TEXT NOT NULL, state TEXT NOT NULL, result TEXT NOT NULL, "
      "error INTEGER NOT NULL, project TEXT NOT NULL, tool TEXT NOT NULL, "
      "operation TEXT NOT NULL, "
      "PRIMARY KEY(session,id));"
      "CREATE INDEX IF NOT EXISTS mcp_pending ON mcp_calls(session,digest) "
      "WHERE state='sent';");
  db.exec(
      "CREATE TABLE IF NOT EXISTS identifiers(scope TEXT NOT NULL, id TEXT "
      "NOT NULL, PRIMARY KEY(scope,id))");
  db.exec(
      "CREATE TABLE IF NOT EXISTS skill_trust(path TEXT NOT NULL, "
      "recursive INTEGER NOT NULL, device INTEGER NOT NULL, "
      "inode INTEGER NOT NULL, decision INTEGER NOT NULL, "
      "PRIMARY KEY(path,recursive))");
  db.exec(
      "CREATE TABLE IF NOT EXISTS projects(id TEXT PRIMARY KEY, endpoint "
      "TEXT NOT NULL, token TEXT NOT NULL, title TEXT NOT NULL);"
      "CREATE TABLE IF NOT EXISTS folders(id TEXT PRIMARY KEY, project TEXT "
      "NOT NULL, path TEXT NOT NULL, title TEXT NOT NULL, "
      "UNIQUE(project,path));"
      "CREATE TABLE IF NOT EXISTS decisions(id TEXT PRIMARY KEY, "
      "project TEXT NOT NULL, conversation TEXT NOT NULL, call TEXT NOT "
      "NULL, digest TEXT NOT NULL, approval BLOB NOT NULL, state TEXT NOT "
      "NULL, UNIQUE(conversation,call));");
  db.exec(
      "CREATE TABLE IF NOT EXISTS host_path_bindings(project TEXT NOT NULL, "
      "scope TEXT NOT NULL, name TEXT NOT NULL, path TEXT NOT NULL, "
      "PRIMARY KEY(project,scope,name));"
      "CREATE TABLE IF NOT EXISTS host_device_bindings(project TEXT NOT NULL, "
      "scope TEXT NOT NULL, name TEXT NOT NULL, kind TEXT NOT NULL, "
      "device TEXT NOT NULL, PRIMARY KEY(project,scope,name));"
      "CREATE TABLE IF NOT EXISTS setting_values(scope TEXT NOT NULL, "
      "key TEXT NOT NULL, value BLOB NOT NULL, PRIMARY KEY(scope,key));"
      "CREATE TABLE IF NOT EXISTS settings_revision(revision INTEGER NOT "
      "NULL,"
      "store TEXT NOT NULL);"
      "INSERT INTO settings_revision SELECT 0,lower(hex(randomblob(16))) "
      "WHERE NOT EXISTS "
      "(SELECT 1 FROM settings_revision);"
      "CREATE TABLE IF NOT EXISTS secrets(id TEXT PRIMARY KEY, value TEXT "
      "NOT NULL)");
  db.exec(
      "CREATE TABLE IF NOT EXISTS environment_projects(key TEXT PRIMARY KEY, "
      "project TEXT NOT NULL);"
      "CREATE TABLE IF NOT EXISTS project_attached_roots(project TEXT NOT "
      "NULL, "
      "path TEXT NOT NULL, execution_path TEXT NOT NULL, PRIMARY "
      "KEY(project,path));"
      "CREATE TABLE IF NOT EXISTS project_paths(id TEXT PRIMARY KEY, path "
      "TEXT NOT NULL);");
}
}  // namespace
HostStore::HostStore(const std::filesystem::path& directory, Open mode)
    : db((directory / "host.sqlite").string()) {
  ::chmod((directory / "host.sqlite").c_str(), 0600);
  db.exec("PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;");
  if (mode == Open::Initialize) Initialize();
}
auto HostStore::Initialize(const std::vector<std::string>& discard) -> void {
  db.initialize(HostSchema, discard);
}
}  // namespace tsugumi::host
