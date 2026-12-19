{
  lib,
  stdenv,
  qt6,
  cmake,
  ninja,
  flatbuffers,
  libarchive,
  demos,
  makeFontsConf,
  dejavu_fonts,
  cli,
}:
stdenv.mkDerivation {
  pname = "tsugumi-qt";
  version = lib.fileContents ../VERSION;
  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [
      ../ui/qt
      ../hostd/agent/Shared/agent.json
      ../util/src/wire_geometry.cc
      ../util/include/tsugumi/util/wire_geometry.hh
      ../ui/shared/i18n/en.json
      ../protocol/layout_document.fbs
      ../docs/assets/tsugumi-icon.svg
    ];
  };
  cmakeDir = "../ui/qt";
  cmakeFlags = [
    "-DBUILD_TESTING=ON"
  ]
  ++ lib.optional stdenv.hostPlatform.isDarwin "-DCMAKE_OSX_DEPLOYMENT_TARGET=14.4";
  nativeBuildInputs = [
    cmake
    ninja
    qt6.wrapQtAppsHook
  ];
  buildInputs = [
    qt6.qtbase
    qt6.qtdeclarative
    qt6.qtsvg
    qt6.qtimageformats
    flatbuffers
    libarchive
  ] ++ lib.optional stdenv.hostPlatform.isLinux qt6.qtwebengine;
  postInstall = lib.optionalString stdenv.hostPlatform.isDarwin ''
    mkdir -p "$out/bin"
    ln -s ../Applications/tsugumi-qt.app/Contents/MacOS/tsugumi-qt "$out/bin/tsugumi-qt"
  '';
  preFixup = ''
    qtWrapperArgs+=(--set-default TSUGUMI_DEMOS_DIR ${demos})
    qtWrapperArgs+=(--set-default TSUGUMI_CLI ${cli}/bin/tsugumi)
  '';
  doInstallCheck = true;
  installCheckPhase = ''
    runHook preInstallCheck
    export QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software
    export LC_ALL=${if stdenv.hostPlatform.isDarwin then "en_US.UTF-8" else "C.UTF-8"}
    ${lib.optionalString stdenv.hostPlatform.isLinux ''
      export FONTCONFIG_FILE=${makeFontsConf { fontDirectories = [ dejavu_fonts ]; }}
    ''}
    export HOME=$TMPDIR XDG_RUNTIME_DIR=$TMPDIR/runtime
    mkdir -m 700 "$XDG_RUNTIME_DIR"
    makeQtWrapper "$PWD/tsugumi-qt-check" "$TMPDIR/check"
    TSUGUMI_DEMOS_DIR=${demos} "$TMPDIR/check" ${demos}
    "$out/bin/tsugumi-qt" --language ja --snapshot "$TMPDIR/home.png"
    "$out/bin/tsugumi-qt" --language en --snapshot "$TMPDIR/report.png" ${demos}/en/report
    runHook postInstallCheck
  '';
  meta = {
    description = "Qt Quick desktop client for Tsugumi";
    mainProgram = "tsugumi-qt";
  };
}
