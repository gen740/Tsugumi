// The worker's data connection: frames, packed descriptors and the call
// message. Private to the worker runtime.
#pragma once

#include <chrono>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "packed_memory.hh"
#include "tsugumi/card_abi.h"
#include "tsugumi/protocol/worker_generated.h"
#include "tsugumi/rpc/trace.hh"
#include "tsugumi/workerd/worker_proc.hh"

namespace tsugumi::workerd {

namespace W = Tsugumi::Worker;

using Deadline = std::optional<std::chrono::steady_clock::time_point>;

// A read-only mapping of one packed result, shared by the outputs read from
// it and passed on as a later call's input descriptor.
class SharedBuffer {
 public:
  explicit SharedBuffer(PackedDescriptor reader)
      : reader_(std::move(reader)), mapping_(reader_.get(), PROT_READ) {}

  auto bytes() const -> std::string_view {
    return {reinterpret_cast<const char*>(mapping_.data()),
            TSUGUMI_MESSAGE_MAX};
  }
  auto descriptor() const -> int { return reader_.get(); }

 private:
  PackedDescriptor reader_;
  PackedMapping mapping_;
};

// A private shared-memory result: the worker's writable descriptor and the
// core's read-only mapping.
auto allocate_shared_result()
    -> std::pair<PackedDescriptor, std::shared_ptr<const SharedBuffer>>;
// Passes one descriptor with SCM_RIGHTS, waiting while the socket is full.
auto send_packed_descriptor(int socket, int descriptor, std::stop_token cancel,
                            Deadline deadline) -> void;
// Send the prefix and payload together without copying the payload.
auto send_frame(trace::Link& link, int fd, std::string_view frame,
                std::stop_token cancel, Deadline deadline, bool observe = true)
    -> void;
// The WorkerCall message; `shared_inputs` name the ports whose bytes travel
// in packed mappings instead of in the frame.
auto build_worker_call(
    uint64_t call_id, const WorkerProc::CallInputs& invocation,
    const std::vector<W::WorkerSharedInput>* shared_inputs = nullptr)
    -> flatbuffers::DetachedBuffer;

}  // namespace tsugumi::workerd
