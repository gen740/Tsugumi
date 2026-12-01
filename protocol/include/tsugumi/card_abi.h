#ifndef TSUGUMI_CARD_ABI_H
#define TSUGUMI_CARD_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TSUGUMI_ABI_VERSION 0u

#define TSUGUMI_MESSAGE_MAX (1u << 24)
typedef struct tsugumi_bytes { const uint8_t* data; size_t size; } tsugumi_bytes;
typedef struct tsugumi_input {
  const char* name;    /* NUL-terminated */
  const char* schema;  /* NUL-terminated, or NULL if absent */
  tsugumi_bytes bytes;
} tsugumi_input;
typedef struct { uint8_t bytes[16]; } tsugumi_artifact_id;
#define TSUGUMI_ARTIFACT_KEEP 1u
typedef struct { uint8_t bytes[16]; } tsugumi_view_session;
typedef struct { uint8_t bytes[16]; } tsugumi_route;
typedef struct {
  uint32_t kind;                 /* 0 message, 1 close */
  tsugumi_route route;
  tsugumi_view_session session;
  tsugumi_bytes data;            /* empty on close */
} tsugumi_view_event;

enum {
  TSUGUMI_VIEW_PANEL = 0,
  TSUGUMI_VIEW_WINDOW = 1,
  TSUGUMI_VIEW_FULLSCREEN = 2,
};

enum {
  TSUGUMI_VIEW_HIDE_CURSOR = 1u << 0,
  TSUGUMI_VIEW_LOCK_POINTER = 1u << 1,
  /* WINDOW: no title bar or frame. The window stays resizable at its edges
   * and closes (minimizes) with the UI's key; the view says where it can be
   * dragged. */
  TSUGUMI_VIEW_UNDECORATED = 1u << 2,
  /* WINDOW: place the window at x, y. */
  TSUGUMI_VIEW_PLACE = 1u << 3,
};

/* How a view opens. Mode, flags, size and place apply only when a new session
 * opens. PANEL and FULLSCREEN ignore size, place and UNDECORATED. Unknown flag
 * bits are an error. */
typedef struct {
  uint32_t mode;          /* PANEL, WINDOW or FULLSCREEN */
  uint32_t flags;         /* TSUGUMI_VIEW_* flags */
  uint32_t width, height; /* WINDOW: initial content size in logical pixels;
                             0,0 lets the UI choose, both or neither */
  float x, y;             /* WINDOW with PLACE: fractions 0..1 of the visible
                             area (the Mac: the screen of the project window;
                             the Web: the page). The window's own point at the
                             same fractions goes there, so 0,0 is flush top
                             left, 1,1 flush bottom right and 0.5,0.5 centred,
                             and the window never leaves the area. */
} tsugumi_view_options;

#define TSUGUMI_VIEW_WINDOW_CLOSED (-2)

typedef struct tsugumi_effects {
  /* View effects are valid from any thread for the life of the process. */
  /* Open a declared view and return its session and a new route. A live
   * session is reused for the same run, Card path, view name and run-list
   * entry (by label if present, by index otherwise). Mode, flags and size
   * apply only when opening a new session. After a close, the next open
   * creates a new session. A headless session is presented on its next
   * open after a UI subscribes. Sends before presentation are dropped.
   * Between calls, use the last invocation's run and run-list entry.
   * 0 ok, <0 error (an unknown mode or flag, a size with one side 0, or
   * x, y outside 0..1 with PLACE). See tsugumi_view_options. */
  int (*view_open)(void* host, const char* view,
                   const tsugumi_view_options* options, tsugumi_route* route,
                   tsugumi_view_session* session);
  /* Close a window by session UUID. 0 ok (including an already closed
   * window), <0 error. Every live route receives a close event. */
  int (*view_close)(void* host, const tsugumi_view_session* session);
  /* Register a mailbox for a session. 0 ok, TSUGUMI_VIEW_WINDOW_CLOSED
   * if the window is gone, <0 other error. Unregister drops a route. */
  int (*route_register)(void* host, const tsugumi_view_session* session,
                        tsugumi_route* route);
  int (*route_unregister)(void* host, const tsugumi_route* route);
  /* 0 ok (including a closed window), <0 error. Blocks, cancellably, while
   * the next hop has no room for one max-size message. Oversize is an error. */
  int (*send)(void* host, const tsugumi_view_session* to, const uint8_t* bytes,
              size_t size);
  /* 0 event, 1 timeout, 2 cancelled, <0 error. A negative timeout waits
   * indefinitely. Event bytes are valid until the next recv on this thread. */
  int (*recv)(void* host, tsugumi_view_event* out, int64_t timeout_ms);
  /* The rest are valid only during the call. */
  int (*cancelled)(void* host);
  int64_t (*remaining_ms)(void* host);            /* -1 = no deadline */
  int (*artifact_create)(void* host, uint32_t flags, tsugumi_artifact_id* id, tsugumi_bytes* path);
      /* new writable directory for this call under a new random id, sealed read-only when the call returns; path is NUL-terminated, valid during the call. flags: TSUGUMI_ARTIFACT_KEEP keeps the artifact after its run; without it the artifact exists only while its run runs (later Cards of the same run can open it) and is removed, with its record, when the run ends. Unknown flag bits are an error. 0 ok, <0 error. */
  int (*artifact_open)(void* host, const tsugumi_artifact_id* id, tsugumi_bytes* path);
      /* read-only directory of a sealed artifact of this project; knowing the id is enough. 0 ok, <0 error: unknown id, not sealed yet, not kept after its run, or deleted. */
  /* Lend a writable result buffer, aligned for FlatBuffers. Returns NULL on
   * failure. At most one successful allocation is allowed per call. */
  uint8_t* (*result_alloc)(void* host, size_t size);
} tsugumi_effects;
typedef struct tsugumi_call {
  uint32_t abi_version;
  const tsugumi_input* inputs;
  size_t input_count;
  void* host;
  const tsugumi_effects* effects;
} tsugumi_call;
/* Inputs and their fields are borrowed for the call. Return the base pointer
 * from result_alloc and the number of initialized bytes. After return the
 * allocation belongs to the host, regardless of status. The Card must never
 * free the buffer, or access it after return. */
typedef int (*tsugumi_main_fn)(const tsugumi_call* call, tsugumi_bytes* result);
int tsugumi_main(const tsugumi_call* call, tsugumi_bytes* result);

#ifdef __cplusplus
}
#endif

#endif /* TSUGUMI_CARD_ABI_H */
