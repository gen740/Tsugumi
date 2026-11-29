// The Web UI: its origin (WebEdge, served whenever hostd runs with a built
// page) and the attached UIs: pages that reported on a Host connection what
// they show (a Web page, a window of the Mac app). Other Host clients are not
// pages.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>

#include "host/web_edge.hh"
#include "tsugumi/protocol/host_generated.h"
#include "tsugumi/rpc/transport.hh"

namespace tsugumi::host {

/** What Home shows of this host. */
struct WebHome {
  std::filesystem::path tsugumid;
  std::filesystem::path worker;
  std::filesystem::path nix_dir;
  std::filesystem::path repo_root;
  bool vm = false;
};

class WebPages {
 public:
  // publish: to every Host connection.
  WebPages(TransportServer* host, TransportServer* agent, std::string user_token,
           std::function<void(const std::string&)> publish, WebHome home);
  ~WebPages();

  static auto Handles(Tsugumi::Host::RequestPayload type) -> bool;
  auto Handle(const RequestIn& request, const Tsugumi::Host::Request& r) -> std::string;
  auto Disconnected(ConnId connection) -> void;
  auto Stop() -> void;

  /** Starts serving when it does not yet. Throws when the port is taken. */
  auto Serve(const std::filesystem::path& root, int port, bool port_chosen,
             const std::string& key) -> void;
  /** The origin, without the key; empty while not serving. */
  auto Url() -> std::string;
  /** Opens the page in the default browser. False if not serving or the launcher cannot start. */
  auto OpenBrowser(const std::string& project = {}) -> bool;

  struct Shown {
    bool shown = false;   // a page shows it now
    bool opened = false;  // a browser window was asked to open it
  };
  /** Shows a project (empty: Home) without taking another page's away: a
   *  page that shows it already (it comes forward), or one on Home is told
   *  to; else a browser window opens it when browser is set. */
  auto Show(const std::string& project, const std::string& card, bool browser) -> Shown;
  /** Whether a page shows the project folder. */
  auto Shows(const std::string& project) -> bool;
  /** Whether a connection outside except has a page open (or Home). */
  auto OpenExcept(const std::set<ConnId>& except) -> bool;
  /** The URL that opens a page with the key: for the user alone. */
  auto PageUrl(const std::string& project = {}) -> std::string;

 private:
  struct Page {
    std::string project;
    bool detached = false;
  };
  // A connection and the name its page gave itself (one connection may hold
  // several: the Mac app's windows).
  using PageId = std::pair<ConnId, std::string>;
  auto Tell(const PageId& page, const std::string& project, const std::string& card) -> void;
  TransportServer* host_;
  TransportServer* agent_;
  std::string user_token_;
  std::function<void(const std::string&)> publish_;
  WebHome home_;
  std::mutex mutex_;
  std::unique_ptr<WebEdge> edge_;
  std::map<PageId, Page> pages_;
};

}  // namespace tsugumi::host
