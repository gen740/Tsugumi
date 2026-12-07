# extra: further paths of a package that builds its own targets in this tree.
{
  lib,
  extra ? [ ],
}:
lib.fileset.toSource {
  root = ../.;
  fileset = lib.fileset.unions (
    [
      ../VERSION
      ../CMakeLists.txt
      ../cmake
      ../workerd
      ../ui/shared/i18n/en.json
      ../util
      ../rpc
      ../tsugumid
      ../hostd/CMakeLists.txt
      ../hostd/cmake
      ../hostd/src
      ../hostd/cache
      ../hostd/private
      ../hostd/agent/src
      ../hostd/agent/private
      ../vm/guest/CMakeLists.txt
      ../vm/guest/src
      ../client/CMakeLists.txt
      ../client/cmake
      ../client/include
      ../client/src
      ../cli/CMakeLists.txt
      ../cli/src
      ../nix/card-entry.nix
      ../nix/worker.nix
      # Documentation tooling does not affect the native runtime.
      ../protocol/CMakeLists.txt
      ../protocol/include
      ../protocol/trace_codec.cc
      (lib.fileset.fileFilter (file: file.hasExt "fbs") ../protocol)
      ../hostd/agent/Shared/system-prompt.md
      ../hostd/agent/Shared/guide-prompt.md
      ../hostd/agent/Shared/compaction-prompt.md
      ../hostd/agent/Shared/demo-skill.md
      ../hostd/agent/Shared/helpers-skill.md
      ../hostd/agent/Shared/research-skills
      ../hostd/agent/Shared/review-skill.md
      ../hostd/agent/Shared/rerun-compare-skill.md
      ../hostd/agent/Shared/project-files.md
      ../hostd/agent/Shared/start.md
      ../hostd/agent/Shared/cards.md
      ../hostd/agent/Shared/card-settings.md
      ../hostd/agent/Shared/agent.json
      ../hostd/agent/Shared/tool-schemas
      ../hostd/agent/Shared/guide-script.json
      ../hostd/agent/Shared/guide-script.en.json
    ]
    ++ extra
  );
}
