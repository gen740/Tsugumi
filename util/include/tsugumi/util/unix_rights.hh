// Descriptors passed with bytes over a Unix stream socket (SCM_RIGHTS).
#pragma once

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

namespace tsugumi::unix_rights {

inline constexpr size_t kMaxDescriptors = 4;

#ifdef MSG_NOSIGNAL
inline constexpr int kNoSignal = MSG_NOSIGNAL;
#else
inline constexpr int kNoSignal = 0;
#endif

// Sends all of `data`; its first byte carries `fds`. False on any failure.
inline auto Send(int socket, const std::string& data,
                 const std::vector<int>& fds) -> bool {
  if (data.empty() || fds.size() > kMaxDescriptors) return false;
  alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * kMaxDescriptors)]{};
  size_t sent = 0;
  while (sent < data.size()) {
    iovec part{const_cast<char*>(data.data() + sent), data.size() - sent};
    msghdr message{};
    message.msg_iov = &part;
    message.msg_iovlen = 1;
    if (sent == 0 && !fds.empty()) {
      message.msg_control = control;
      message.msg_controllen = CMSG_SPACE(sizeof(int) * fds.size());
      auto* header = CMSG_FIRSTHDR(&message);
      header->cmsg_level = SOL_SOCKET;
      header->cmsg_type = SCM_RIGHTS;
      header->cmsg_len = CMSG_LEN(sizeof(int) * fds.size());
      std::memcpy(CMSG_DATA(header), fds.data(), sizeof(int) * fds.size());
    }
    const auto count = ::sendmsg(socket, &message, kNoSignal);
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return false;
    sent += static_cast<size_t>(count);
  }
  return true;
}

// Reads exactly `size` bytes, adding descriptors that arrive with them to
// `fds` (close-on-exec; any beyond kMaxDescriptors are closed and make the
// read fail). False on end of stream, an error or too many descriptors.
inline auto Receive(int socket, char* data, size_t size, std::vector<int>& fds)
    -> bool {
  size_t received = 0;
  bool ok = true;
  while (received < size) {
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int) * kMaxDescriptors)]{};
    iovec part{data + received, size - received};
    msghdr message{};
    message.msg_iov = &part;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof control;
#ifdef MSG_CMSG_CLOEXEC
    const auto count = ::recvmsg(socket, &message, MSG_CMSG_CLOEXEC);
#else
    const auto count = ::recvmsg(socket, &message, 0);
#endif
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return false;
    for (auto* header = CMSG_FIRSTHDR(&message); header;
         header = CMSG_NXTHDR(&message, header)) {
      if (header->cmsg_level != SOL_SOCKET || header->cmsg_type != SCM_RIGHTS)
        continue;
      const auto count_fds =
          (header->cmsg_len - CMSG_LEN(0)) / sizeof(int);
      for (size_t i = 0; i < count_fds; ++i) {
        int fd;
        std::memcpy(&fd, CMSG_DATA(header) + i * sizeof(int), sizeof fd);
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        if (fds.size() < kMaxDescriptors)
          fds.push_back(fd);
        else {
          ::close(fd);
          ok = false;
        }
      }
    }
    if (message.msg_flags & MSG_CTRUNC) ok = false;
    received += static_cast<size_t>(count);
  }
  return ok;
}

}  // namespace tsugumi::unix_rights
