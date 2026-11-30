// Checkpoint Cards: the notification text template, the sounds a checkpoint
// may name, and the short text of a value. The core expands the text once, so
// the UIs and the run history show the same words.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tsugumi/document/types.hh"

namespace tsugumi::checkpoint {

inline constexpr size_t kTitleMax = 256;
inline constexpr size_t kBodyMax = 4096;
// The longest text one `${input...}` expands to, in bytes, before "…".
inline constexpr size_t kFieldTextMax = 200;
// Values larger than this are not decoded: their fields expand to "".
inline constexpr size_t kDecodeMax = size_t{4} << 20;

// The preset sounds every UI ships, by name (ui/shared/sounds).
inline constexpr std::string_view kPresetSounds[] = {"dekita", "kirari",
                                                     "pokon", "fuwari",
                                                     "tonton"};
inline constexpr std::string_view kDefaultSound = "dekita";
auto preset_sound(std::string_view name) -> bool;
// A project-relative path with a sound file extension the UIs play
// (.wav, .aif, .aiff, .caf, .mp3, .m4a).
auto sound_path(std::string_view path) -> bool;
// The folder of a project's own sounds, versioned with it like templates/.
// A project sound is named by its project-relative path, "sounds/...".
inline constexpr std::string_view kSoundsFolder = "sounds/";
// A sound path inside sounds/: a candidate for a project sound.
auto project_sound(std::string_view path) -> bool;

// One `${input}` or `${input.a.b}` of a template; `field` is empty for the
// whole input. Anything else in the text, including other `${...}`, is
// literal.
struct Reference {
  std::string text;  // as written, for diagnostics
  std::vector<std::string> field;
};
auto references(std::string_view text) -> std::vector<Reference>;

// The references none of the candidate types has, each as written. Without
// candidates (an unwired or unresolved input) nothing is reported.
auto unknown_references(std::string_view text,
                        const std::vector<types::TypeRef>& candidates)
    -> std::vector<std::string>;

// The value as compact JSON text (default scalars included), or nullopt when
// it is too large or does not decode with its type.
auto value_json(const types::Type& type, std::string_view bytes)
    -> std::optional<std::string>;

// The text cut to at most `limit` bytes at a UTF-8 boundary, marked "…".
auto shorten(std::string text, size_t limit) -> std::string;

// Expands the template against a value's JSON text. Unknown fields, and every
// field when the value is absent, expand to "". The result is at most
// kBodyMax bytes of valid UTF-8.
auto expand(std::string_view text, const std::optional<std::string>& value)
    -> std::string;

}  // namespace tsugumi::checkpoint
