#include "host/store.hh"

#include <sys/stat.h>

namespace tsugumi::host {
namespace {
auto HostSchema(sql::Db& db) -> void {
  db.exec(
      "CREATE TABLE IF NOT EXISTS mcp_clients(id TEXT PRIMARY KEY, resource TEXT NOT NULL,"
      "redirects TEXT NOT NULL, method TEXT NOT NULL, secret TEXT NOT NULL, used INTEGER NOT NULL);"
      "CREATE TABLE IF NOT EXISTS mcp_grants(id TEXT PRIMARY KEY, client TEXT NOT NULL,"
      "redirect TEXT NOT NULL, match_code TEXT UNIQUE, handle TEXT UNIQUE, state TEXT, challenge TEXT,"
      "status TEXT NOT NULL, code TEXT UNIQUE, access TEXT UNIQUE, refresh TEXT UNIQUE,"
      "access_until INTEGER, expires INTEGER NOT NULL);"
      "CREATE TABLE IF NOT EXISTS mcp_spent(token TEXT PRIMARY KEY, grant_id TEXT NOT NULL);");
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
      "NULL, UNIQUE(conversation,call));"
      "CREATE TABLE IF NOT EXISTS providers(conversation TEXT PRIMARY KEY, "
      "record BLOB NOT NULL);");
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
      "CREATE TABLE IF NOT EXISTS accounts(profile TEXT,id TEXT,record BLOB "
      "NOT NULL,PRIMARY KEY(profile,id));"
      "CREATE TABLE IF NOT EXISTS oauth_hosts(profile TEXT PRIMARY KEY,id "
      "TEXT NOT NULL);"
      "CREATE TABLE IF NOT EXISTS credentials(id TEXT PRIMARY KEY, record "
      "BLOB NOT NULL);"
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
      "TEXT NOT NULL);"
      "CREATE TABLE IF NOT EXISTS skill_catalogs(conversation TEXT PRIMARY "
      "KEY, path TEXT NOT NULL, folders BLOB NOT NULL);"
      "CREATE TABLE IF NOT EXISTS model_lists(id TEXT NOT NULL, profile TEXT "
      "NOT NULL, account_profile TEXT NOT NULL, models BLOB NOT NULL, "
      "PRIMARY KEY(id,profile,account_profile));");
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
