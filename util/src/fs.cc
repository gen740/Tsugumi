#include "tsugumi/util/fs.hh"

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/clonefile.h>
#endif

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>

#include "tsugumi/util/crypto.hh"
#include "tsugumi/util/sparse.hh"
#include "tsugumi/util/text.hh"

namespace tsugumi::fs {

namespace {

void write_all(int fd, const char* p, size_t n, const stdfs::path& what) {
  while (n > 0) {
    ssize_t w = ::write(fd, p, n);
    if (w < 0) {
      if (errno == EINTR) continue;
      throw Error("write " + what.string() + ": " + std::strerror(errno));
    }
    p += w;
    n -= static_cast<size_t>(w);
  }
}

}  // namespace

bool valid_relative_path(std::string_view p, bool allow_root) {
  if (p.empty()) return false;
  if (p == ".") return allow_root;
  if (!text::valid_utf8(p)) return false;
  if (p.contains('\0') || p.contains('\\')) return false;
  if (p.front() == '/' || p.back() == '/') return false;
  size_t start = 0;
  while (start <= p.size()) {
    size_t end = p.find('/', start);
    if (end == std::string_view::npos) end = p.size();
    std::string_view seg = p.substr(start, end - start);
    if (seg.empty() || seg == "." || seg == "..") return false;
    start = end + 1;
    if (end == p.size()) break;
  }
  return true;
}

namespace {
struct CloseFile {
  int fd;
  ~CloseFile() { ::close(fd); }
};
}  // namespace

std::optional<std::string> read_range(const stdfs::path& p, uint64_t offset,
                                      uint64_t size) {
  int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    if (errno == ENOENT || errno == ENOTDIR) return std::nullopt;
    throw Error("open " + p.string() + ": " + std::strerror(errno));
  }
  CloseFile close{fd};
  std::string out(size, '\0');
  size_t got = 0;
  while (got < size) {
    ssize_t r = ::pread(fd, out.data() + got, size - got,
                        static_cast<off_t>(offset + got));
    if (r < 0) {
      if (errno == EINTR) continue;
      int e = errno;
      throw Error("read " + p.string() + ": " + std::strerror(e));
    }
    if (r == 0) break;
    got += static_cast<size_t>(r);
  }
  out.resize(got);
  return out;
}

std::string sha256_file(const stdfs::path& p) {
  int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) throw Error("open " + p.string() + ": " + std::strerror(errno));
  CloseFile close{fd};
  crypto::Sha256 h;
  std::string buf(1u << 20, '\0');
  while (true) {
    ssize_t r = ::read(fd, buf.data(), buf.size());
    if (r < 0) {
      if (errno == EINTR) continue;
      int e = errno;
      throw Error("read " + p.string() + ": " + std::strerror(e));
    }
    if (r == 0) break;
    h.update(buf.data(), static_cast<size_t>(r));
  }
  return h.finish_hex();
}

std::optional<std::string> read_file(const stdfs::path& p) {
  int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    if (errno == ENOENT || errno == ENOTDIR) return std::nullopt;
    throw Error("open " + p.string() + ": " + std::strerror(errno));
  }
  CloseFile close{fd};
  std::string out;
  // A hint only: procfs can report zero, and a file may grow or shrink.
  struct stat st{};
  if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 &&
      static_cast<uint64_t>(st.st_size) <= out.max_size())
    out.reserve(static_cast<size_t>(st.st_size));
  char buf[65536];
  while (true) {
    ssize_t r = ::read(fd, buf, sizeof buf);
    if (r < 0) {
      if (errno == EINTR) continue;
      int e = errno;
      throw Error("read " + p.string() + ": " + std::strerror(e));
    }
    if (r == 0) break;
    out.append(buf, static_cast<size_t>(r));
  }
  return out;
}

std::string read_file_or_throw(const stdfs::path& p) {
  auto r = read_file(p);
  if (!r) throw Error("missing file " + p.string());
  return *std::move(r);
}

void fsync_dir(const stdfs::path& dir) {
  int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0)
    throw Error("open dir " + dir.string() + ": " + std::strerror(errno));
  int result;
  do {
    result = ::fsync(fd);
  } while (result < 0 && errno == EINTR);
  const int error = errno;
  ::close(fd);
  if (result < 0)
    throw Error("fsync dir " + dir.string() + ": " + std::strerror(error));
}

namespace {

auto create_directories_durable(const stdfs::path& dir) -> void {
  if (dir.empty() || stdfs::is_directory(dir)) return;
  const auto parent = dir.parent_path();
  create_directories_durable(parent);
  stdfs::create_directory(dir);
  fsync_dir(parent.empty() ? stdfs::path(".") : parent);
}

template <class Write>
auto write_atomic_using(const stdfs::path& p, unsigned mode, Write write)
    -> void {
  create_directories_durable(p.parent_path());
  stdfs::path tmp = p;
  tmp += ".tsugumi-tmp-" + crypto::random_token(6);
  int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
  if (fd < 0)
    throw Error("create " + tmp.string() + ": " + std::strerror(errno));
  try {
    write(fd, tmp);
    int synced;
    do {
      synced = ::fsync(fd);
    } while (synced < 0 && errno == EINTR);
    if (synced != 0)
      throw Error("fsync " + tmp.string() + ": " + std::strerror(errno));
  } catch (...) {
    ::close(fd);
    ::unlink(tmp.c_str());
    throw;
  }
  ::close(fd);
  if (::rename(tmp.c_str(), p.c_str()) != 0) {
    int e = errno;
    ::unlink(tmp.c_str());
    throw Error("rename " + p.string() + ": " + std::strerror(e));
  }
  fsync_dir(p.has_parent_path() ? p.parent_path() : stdfs::path("."));
}

}  // namespace

void write_atomic(const stdfs::path& p, std::string_view data, unsigned mode) {
  write_atomic_using(p, mode, [&](int fd, const stdfs::path& tmp) {
    write_all(fd, data.data(), data.size(), tmp);
  });
}

void remove_file_durable(const stdfs::path& p) {
  auto dir = p.parent_path();
  if (::unlink(p.c_str()) != 0) {
    if (errno != ENOENT)
      throw Error("unlink " + p.string() + ": " + std::strerror(errno));
    // Replaying a deletion may find that its empty parent was removed too.
    while (!dir.empty() && !stdfs::exists(dir)) dir = dir.parent_path();
  }
  fsync_dir(dir.empty() ? stdfs::path(".") : dir);
}

namespace {
auto inside(const std::string& root, const std::string& path) -> bool {
  return path.size() > root.size() && path.compare(0, root.size(), root) == 0 &&
         (root.back() == '/' || path[root.size()] == '/');
}

// Where an open descriptor's file is, symlinks resolved.
auto descriptor_path(int fd) -> std::optional<std::string> {
#ifdef F_GETPATH
  char path[PATH_MAX];
  if (::fcntl(fd, F_GETPATH, path) != 0) return std::nullopt;
  return std::string(path);
#else
  std::error_code ec;
  auto path =
      stdfs::read_symlink("/proc/self/fd/" + std::to_string(fd), ec).string();
  if (ec || path.empty() || path.front() != '/') return std::nullopt;
  return path;
#endif
}
}  // namespace

std::optional<ContainedRange> read_range_inside(const stdfs::path& root,
                                                const stdfs::path& p,
                                                uint64_t offset,
                                                uint64_t limit) {
  std::error_code ec;
  const auto resolved_root = stdfs::canonical(root, ec).string();
  if (ec || !p.is_absolute()) return std::nullopt;
  // O_NONBLOCK: a FIFO in place of the file must not hang the open.
  int fd = ::open(p.c_str(), O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
  if (fd < 0) {
    if (errno == ENOENT || errno == ENOTDIR || errno == ELOOP ||
        errno == EACCES || errno == ENXIO)
      return std::nullopt;
    throw Error("open " + p.string() + ": " + std::strerror(errno));
  }
  CloseFile close{fd};
  struct stat st{};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) return std::nullopt;
  const auto location = descriptor_path(fd);
  if (!location || !inside(resolved_root, *location)) return std::nullopt;
  ContainedRange out{.size = static_cast<uint64_t>(st.st_size), .bytes = {}};
  if (offset > out.size) return out;
  const auto size = std::min<uint64_t>(limit, out.size - offset);
  out.bytes.resize(size);
  size_t got = 0;
  while (got < size) {
    ssize_t r = ::pread(fd, out.bytes.data() + got, size - got,
                        static_cast<off_t>(offset + got));
    if (r < 0) {
      if (errno == EINTR) continue;
      throw Error("read " + p.string() + ": " + std::strerror(errno));
    }
    if (r == 0) break;
    got += static_cast<size_t>(r);
  }
  out.bytes.resize(got);
  return out;
}

bool resolves_inside(const stdfs::path& root, const stdfs::path& p) {
  std::error_code ec;
  auto r = stdfs::weakly_canonical(root, ec);
  if (ec) return false;
  auto c = stdfs::weakly_canonical(p, ec);
  if (ec) return false;
  auto rs = r.string();
  auto cs = c.string();
  return cs == rs ||
         (cs.size() > rs.size() && cs.compare(0, rs.size(), rs) == 0 &&
          cs[rs.size()] == '/');
}

Listing list_tree(const stdfs::path& root) {
  Listing out;
  std::error_code ec;
  if (!stdfs::is_directory(root, ec)) return out;
  for (auto it = stdfs::recursive_directory_iterator(
           root, stdfs::directory_options::none, ec);
       it != stdfs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    auto rel = stdfs::relative(it->path(), root).generic_string();
    if (it->is_symlink()) {
      out.links.push_back(rel);
      it.disable_recursion_pending();
    } else if (it->path().filename() == ".tsugumi" && it->is_directory()) {
      it.disable_recursion_pending();  // a project's own state (an external's),
                                       // never a source
    } else if (it->is_regular_file()) {
      if (!rel.contains(".tsugumi-tmp-")) out.files.push_back(rel);
    }
  }
  std::ranges::sort(out.files);
  std::ranges::sort(out.links);
  return out;
}

namespace {

// An fd of `rel` below `root`, walking each component with O_NOFOLLOW.
int open_beneath(const stdfs::path& root, const stdfs::path& rel, int flags) {
  if (rel.is_absolute()) throw Error("file path must be relative to its root");
  auto directory = root.lexically_normal();
  while (directory != directory.root_path() && directory.filename().empty())
    directory = directory.parent_path();
  int dir = ::open(directory.c_str(),
                   O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dir < 0)
    throw Error("open " + root.string() + ": " + std::strerror(errno));
  std::vector<std::string> parts;
  for (const auto& c : rel.lexically_normal())
    if (!c.empty() && c != ".") parts.push_back(c.string());
  for (size_t i = 0; i < parts.size(); ++i) {
    if (parts[i] == "..") {
      ::close(dir);
      throw Error(rel.string() + " leaves " + root.string());
    }
    bool last = i + 1 == parts.size();
    int fd = ::openat(
        dir, parts[i].c_str(),
        (last ? flags : (O_RDONLY | O_DIRECTORY)) | O_NOFOLLOW | O_CLOEXEC);
    int err = errno;
    ::close(dir);
    if (fd < 0)
      throw Error("open " + (root / rel).string() + ": " + std::strerror(err));
    dir = fd;
  }
  return dir;
}

void list_fd(int dir, const std::string& prefix, Listing& out,
             size_t& remaining) {
  DIR* d = ::fdopendir(dir);
  if (!d) {
    ::close(dir);
    throw Error("list: " + std::string(std::strerror(errno)));
  }
  struct CloseDir {
    DIR* dir;
    ~CloseDir() { ::closedir(dir); }
  } close{d};
  std::vector<std::string> subdirs;
  while (auto* e = ::readdir(d)) {
    std::string name = e->d_name;
    if (name == "." || name == "..") continue;
    if (remaining == 0)
      throw Error("directory exceeds its transfer entry limit");
    --remaining;
    struct stat st{};
    if (::fstatat(::dirfd(d), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0)
      continue;
    if (S_ISLNK(st.st_mode))
      out.links.push_back(prefix + name);
    else if (S_ISDIR(st.st_mode)) {
      subdirs.push_back(name);
      out.directories.push_back(prefix + name);
    } else if (S_ISREG(st.st_mode))
      out.files.push_back(prefix + name);
    else
      out.special.push_back(prefix + name);
  }
  for (const auto& s : subdirs) {
    int fd = ::openat(::dirfd(d), s.c_str(),
                      O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
      out.links.push_back(prefix + s);  // replaced since it was read
    else
      list_fd(fd, prefix + s + "/", out, remaining);
  }
}

}  // namespace

std::string read_beneath(const stdfs::path& root, const stdfs::path& rel) {
  std::string out;
  stream_beneath(root, rel, UINT64_MAX,
                 [&](std::string_view chunk) { out.append(chunk); });
  return out;
}

auto stream_beneath(const stdfs::path& root, const stdfs::path& rel,
                    uint64_t limit,
                    const std::function<void(std::string_view)>& consume)
    -> uint64_t {
  const int fd = open_beneath(root, rel, O_RDONLY | O_NONBLOCK);
  CloseFile close{fd};
  struct stat st{};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
    throw Error((root / rel).string() + " is not a regular file");
  if (st.st_size < 0 || static_cast<uint64_t>(st.st_size) > limit)
    throw Error("file exceeds its transfer limit");
  uint64_t size = 0;
  char buf[1 << 16];
  for (;;) {
    ssize_t n = ::read(fd, buf, sizeof buf);
    if (n < 0) {
      if (errno == EINTR) continue;
      int err = errno;
      throw Error("read " + (root / rel).string() + ": " + std::strerror(err));
    }
    if (n == 0) break;
    if (static_cast<uint64_t>(n) > limit - size)
      throw Error("file exceeds its transfer limit");
    consume({buf, static_cast<size_t>(n)});
    size += static_cast<uint64_t>(n);
  }
  if (size != static_cast<uint64_t>(st.st_size))
    throw Error("file size changed during transfer " + (root / rel).string() +
                ": expected " + std::to_string(st.st_size) + " bytes, read " +
                std::to_string(size));
  return size;
}

auto copy_beneath(const stdfs::path& root, const stdfs::path& rel,
                  const stdfs::path& destination,
                  const std::function<void(std::string_view)>& on_chunk)
    -> uint64_t {
  const int source = open_beneath(root, rel, O_RDONLY | O_NONBLOCK);
  struct Close {
    int fd;
    ~Close() { ::close(fd); }
  } close{source};
  struct stat status{};
  if (::fstat(source, &status) != 0)
    throw Error("fstat " + rel.string() + ": " + std::strerror(errno));
  if (!S_ISREG(status.st_mode))
    throw NotRegularFile(rel, S_ISDIR(status.st_mode));
  uint64_t size = 0;
  write_atomic_using(
      destination, 0644, [&](int fd, const stdfs::path& temporary) {
        size = copy_sparse_file(source, fd, rel, temporary, on_chunk);
      });
  return size;
}

auto link_beneath(const stdfs::path& root, const stdfs::path& rel,
                  const stdfs::path& destination) -> std::optional<uint64_t> {
#ifdef __linux__
  const int source = open_beneath(root, rel, O_RDONLY | O_NONBLOCK);
  struct Close {
    int fd;
    ~Close() { ::close(fd); }
  } close{source};
  struct stat status{};
  if (::fstat(source, &status) != 0)
    throw Error("fstat " + rel.string() + ": " + std::strerror(errno));
  if (!S_ISREG(status.st_mode))
    throw NotRegularFile(rel, S_ISDIR(status.st_mode));
  // Follow the kernel's reference to this open inode. A path replaced after
  // validation must never be the file that ends up in the input mount.
  const auto pinned = "/proc/self/fd/" + std::to_string(source);
  if (::linkat(AT_FDCWD, pinned.c_str(), AT_FDCWD, destination.c_str(),
               AT_SYMLINK_FOLLOW) == 0)
    return static_cast<uint64_t>(status.st_size);
  const int error = errno;
  if (error != EXDEV && error != EPERM && error != EACCES && error != EMLINK &&
      error != EOPNOTSUPP && error != ENOENT)
    throw Error("link " + rel.string() + ": " + std::strerror(error));
#else
  (void)root;
  (void)rel;
  (void)destination;
#endif
  return std::nullopt;
}

auto clone_beneath(const stdfs::path& root, const stdfs::path& rel,
                   const stdfs::path& destination) -> std::optional<uint64_t> {
#ifdef __APPLE__
  const int source = open_beneath(root, rel, O_RDONLY | O_NONBLOCK);
  struct Close {
    int fd;
    ~Close() { ::close(fd); }
  } close{source};
  struct stat status{};
  if (::fstat(source, &status) != 0)
    throw Error("fstat " + rel.string() + ": " + std::strerror(errno));
  if (!S_ISREG(status.st_mode))
    throw NotRegularFile(rel, S_ISDIR(status.st_mode));
  // A clone of the open inode: its own file, sharing blocks until written.
  if (::fclonefileat(source, AT_FDCWD, destination.c_str(), 0) == 0)
    return static_cast<uint64_t>(status.st_size);
  const int error = errno;
  if (error != ENOTSUP && error != EXDEV)
    throw Error("clone " + rel.string() + ": " + std::strerror(error));
#else
  (void)root;
  (void)rel;
  (void)destination;
#endif
  return std::nullopt;
}

Listing list_beneath(const stdfs::path& root, const stdfs::path& rel,
                     size_t max_entries) {
  Listing out;
  list_fd(open_beneath(root, rel, O_RDONLY | O_DIRECTORY), "", out,
          max_entries);
  std::ranges::sort(out.files);
  std::ranges::sort(out.links);
  std::ranges::sort(out.directories);
  std::ranges::sort(out.special);
  return out;
}

std::string sha256_tree(const stdfs::path& p,
                        std::map<std::string, HashedFile>* members) {
  const auto listing = list_beneath(p, "");
  crypto::Sha256 hash;
  const auto entry = [&](std::string_view kind, const std::string& name,
                         std::string_view digest = {}) {
    hash.update(kind);
    hash.update(std::string_view(name.c_str(), name.size() + 1));
    hash.update(digest);
    hash.update(std::string_view("\n", 1));
  };
  for (const auto& name : listing.directories) entry("d", name);
  for (const auto& name : listing.files) {
    crypto::Sha256 file;
    const auto size = stream_beneath(p, name, UINT64_MAX, [&](std::string_view chunk) {
      file.update(chunk);
    });
    auto digest = file.finish_hex();
    entry("f", name, digest);
    if (members) members->emplace(name, HashedFile{std::move(digest), size});
  }
  for (const auto& name : listing.links) entry("l", name);
  for (const auto& name : listing.special) entry("s", name);
  return hash.finish_hex();
}

FileLock::~FileLock() {
  if (fd_ >= 0) ::close(fd_);
}

FileLock FileLock::acquire(const stdfs::path& p) {
  return std::move(open(p, true).value());
}

std::optional<FileLock> FileLock::try_acquire(const stdfs::path& p) {
  return open(p, false);
}

std::optional<FileLock> FileLock::open(const stdfs::path& p, bool wait) {
  stdfs::create_directories(p.parent_path());
  int fd = ::open(p.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (fd < 0)
    throw Error("open lock " + p.string() + ": " + std::strerror(errno));
  int result;
  do {
    result = ::flock(fd, wait ? LOCK_EX : LOCK_EX | LOCK_NB);
  } while (result < 0 && errno == EINTR);
  if (result < 0) {
    int e = errno;
    ::close(fd);
    if (e == EWOULDBLOCK) return std::nullopt;
    throw Error("flock " + p.string() + ": " + std::strerror(e));
  }
  FileLock l;
  l.fd_ = fd;
  return l;
}

uint64_t directory_size(const stdfs::path& p) {
  uint64_t total = 0;
  std::error_code ec;
  if (!stdfs::exists(p, ec)) return 0;
  for (auto it = stdfs::recursive_directory_iterator(p, ec);
       it != stdfs::recursive_directory_iterator(); it.increment(ec)) {
    if (ec) break;
    if (it->is_regular_file(ec) && !it->is_symlink(ec))
      total += it->file_size(ec);
  }
  return total;
}

}  // namespace tsugumi::fs
