find_package(flatbuffers CONFIG REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SQLITE3 REQUIRED IMPORTED_TARGET sqlite3)
pkg_check_modules(ZSTD REQUIRED IMPORTED_TARGET libzstd)
# The macOS app's host uses the system SQLite instead (hostd/tools/build-macos.sh).
set(TSUGUMI_HOST_SQLITE_LIBRARY "" CACHE FILEPATH "SQLite library used by the native host service")
add_library(native_sqlite INTERFACE)
if(TSUGUMI_HOST_SQLITE_LIBRARY)
  target_link_libraries(native_sqlite INTERFACE ${TSUGUMI_HOST_SQLITE_LIBRARY})
else()
  target_link_libraries(native_sqlite INTERFACE PkgConfig::SQLITE3)
endif()
# A project's versions are a git repository (tsugumid/runtime/src/version_git.cc).
pkg_check_modules(LIBGIT2 REQUIRED IMPORTED_TARGET libgit2)
# The embedded Nix evaluator: the same Nix version as the environment's daemon.
pkg_check_modules(NIX REQUIRED IMPORTED_TARGET nix-expr nix-store nix-fetchers nix-flake nix-util)
# Nix's pkg-config files name the standard Nix was built with (-std=c++23),
# which would override the project's C++26 on every target linking Nix.
get_target_property(_nix_options PkgConfig::NIX INTERFACE_COMPILE_OPTIONS)
list(FILTER _nix_options EXCLUDE REGEX "^-std=")
set_target_properties(PkgConfig::NIX PROPERTIES INTERFACE_COMPILE_OPTIONS "${_nix_options}")
# Hashing: CommonCrypto on macOS, OpenSSL's libcrypto elsewhere.
if(NOT APPLE)
  pkg_check_modules(CRYPTO REQUIRED IMPORTED_TARGET libcrypto)
endif()
find_package(Threads REQUIRED)
# An explicit libcurl (the macOS system one) is set up by rpc/cmake/transport-native.cmake.
if(NOT TSUGUMI_CLIENT_CURL_LIBRARY)
  find_package(CURL REQUIRED)
endif()
find_package(OpenSSL 3 REQUIRED)
