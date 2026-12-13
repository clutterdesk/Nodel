cmake_minimum_required(VERSION 3.12.0)

project(Nodel
    VERSION 0.1.0
    DESCRIPTION "Fast Dynamic Object with Optional Data Source"
    LANGUAGES C CXX)

enable_testing()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_PREFIX_PATH deps)
set(CMAKE_EXPORT_COMPILE_COMMANDS OFF)

# WORKAROUND for tsl-ordered-map
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

option(NODEL_DUMP_VARS "Print all CMake variables at configure time" OFF)

include(FetchContent)

# Give files extracted from a URL download the time of extraction
if (POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

#----------------------------------------------------------------------------
# Dependency: cpptrace
#----------------------------------------------------------------------------
if(NOT WIN32)
    set(CPPTRACE_GET_SYMBOLS_WITH_LIBDWARF ON)
else()
    set(CPPTRACE_GET_SYMBOLS_WITH_LIBDWARF OFF)
endif()
set(CPPTRACE_BUILD_SHARED OFF)

FetchContent_Declare(
  cpptrace
  GIT_REPOSITORY https://github.com/jeremy-rifkin/cpptrace.git
  GIT_TAG        v1.0.4
)

#----------------------------------------------------------------------------
# Dependency: libdwarf (only for non-Windows)
#----------------------------------------------------------------------------
if(NOT WIN32)
    FetchContent_Declare(
      libdwarf
      GIT_REPOSITORY https://github.com/davea42/libdwarf-code.git
      GIT_TAG        v2.3.0
    )
endif()

#----------------------------------------------------------------------------
# Dependency: fmtlib
#----------------------------------------------------------------------------
FetchContent_Declare(
  fmtlib
  GIT_REPOSITORY https://github.com/fmtlib/fmt.git
  GIT_TAG        12.1.0
)

#----------------------------------------------------------------------------
# Dependency: Tesseil/ordered-map
#----------------------------------------------------------------------------
FetchContent_Declare(
  tsl-ordered-map
  GIT_REPOSITORY https://github.com/Tessil/ordered-map.git
  GIT_TAG        v1.1.0
)

#----------------------------------------------------------------------------
# Dependency: googletest
#----------------------------------------------------------------------------
FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        v1.17.0
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)

if(NOT WIN32)
    FetchContent_MakeAvailable(cpptrace fmtlib tsl-ordered-map googletest libdwarf)
else()
    FetchContent_MakeAvailable(cpptrace fmtlib tsl-ordered-map googletest)
endif()

# googletest builds with warnings-as-errors under MSVC, and clang >= 21 warns about
# char8_t -> char32_t conversions in gtest-printers.h
if (MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 21)
    target_compile_options(gtest PRIVATE -Wno-character-conversion)
endif()

# clang-cl warns about third-party code we don't control: fmt discards a [[nodiscard]]
# result in base.h, and CMake passes -TP when scanning cpptrace's C++20 module, which is unused
if (MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    target_compile_options(fmt PRIVATE -Wno-unused-result)
    target_compile_options(cpptrace-lib PRIVATE -Wno-unused-command-line-argument)
endif()

#----------------------------------------------------------------------------
# Dependency: zlib (system, if found; otherwise fetched and statically linked)
#----------------------------------------------------------------------------
if (NOT CMAKE_CROSSCOMPILING)
    find_package(ZLIB)
endif()

if (ZLIB_FOUND)
    message(STATUS "zlib: using system zlib ${ZLIB_VERSION_STRING}")
    add_library(nodel_zlib INTERFACE)
    target_link_libraries(nodel_zlib INTERFACE ZLIB::ZLIB)
    set(NODEL_ZLIB_INCLUDE ${ZLIB_INCLUDE_DIRS})
    set(NODEL_ZLIB_LIB_PATH "")
    set(NODEL_ZLIB_LIB_NAME z)
    set(NODEL_ZLIB_DEPENDS "")
else()
    message(STATUS "zlib: system zlib not found, fetching it")
    set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
      zlib
      GIT_REPOSITORY https://github.com/madler/zlib.git
      GIT_TAG        v1.3.1
    )
    FetchContent_MakeAvailable(zlib)
    # only the static library is used
    set_target_properties(zlib PROPERTIES EXCLUDE_FROM_ALL ON)
    set_target_properties(zlibstatic PROPERTIES POSITION_INDEPENDENT_CODE ON)

    # zconf.h is generated in the binary directory
    add_library(nodel_zlib INTERFACE)
    target_include_directories(nodel_zlib INTERFACE ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})
    target_link_libraries(nodel_zlib INTERFACE zlibstatic)
    set(NODEL_ZLIB_INCLUDE ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})
    set(NODEL_ZLIB_LIB_PATH $<TARGET_FILE_DIR:zlibstatic>)
    set(NODEL_ZLIB_LIB_NAME $<TARGET_FILE_BASE_NAME:zlibstatic>)
    set(NODEL_ZLIB_DEPENDS zlibstatic)
endif()

#----------------------------------------------------------------------------
# Optional Dependency: rocksdb (pre-installed)
#----------------------------------------------------------------------------
if (NOT CMAKE_CROSSCOMPILING)
    find_package(rocksdb CONFIG)
endif()
if (rocksdb_FOUND)
    get_target_property(ROCKSDB_INCLUDE RocksDB::rocksdb INTERFACE_INCLUDE_DIRECTORIES)
    get_target_property(ROCKSDB_LIBRARY RocksDB::rocksdb LOCATION)

    # Prebuilt RocksDB packages (e.g. Homebrew) can export absolute paths into the SDK they were
    # built with, such as .../MacOSX14.sdk/usr/lib/libbz2.tbd. Link missing ones by name instead,
    # so the linker resolves them from the current SDK.
    get_target_property(ROCKSDB_LINK_LIBS RocksDB::rocksdb INTERFACE_LINK_LIBRARIES)
    if (ROCKSDB_LINK_LIBS)
        set(ROCKSDB_FIXED_LINK_LIBS)
        foreach(lib IN LISTS ROCKSDB_LINK_LIBS)
            if (IS_ABSOLUTE "${lib}" AND NOT EXISTS "${lib}")
                get_filename_component(lib_name "${lib}" NAME_WE)
                string(REGEX REPLACE "^lib" "" lib_name "${lib_name}")
                message(STATUS "RocksDB: ${lib} does not exist, linking '${lib_name}' instead")
                set(lib "${lib_name}")
            endif()
            list(APPEND ROCKSDB_FIXED_LINK_LIBS "${lib}")
        endforeach()
        set_target_properties(RocksDB::rocksdb PROPERTIES INTERFACE_LINK_LIBRARIES "${ROCKSDB_FIXED_LINK_LIBS}")
    endif()
endif()

#----------------------------------------------------------------------------
# Optional Dependencies: libssh ("sftp" scheme) and libsmb2 ("smb" scheme)
# - Both are LGPL-2.1, so they are always linked dynamically.
# - Set PKG_CONFIG_PATH to find copies outside the default search path.
# - libssh is fetched and built, as a shared library, if it is not installed.
#   Its crypto library, mbedTLS (Apache-2.0), is fetched with it and linked
#   statically into it.  Set NODEL_FETCH_LIBSSH=OFF to prevent this.
# - libsmb2 must be version 6.0.0 or later.  It is fetched and built, as a
#   shared library, if it is not installed, or the installed copy is older
#   (Homebrew doesn't have it).  Set NODEL_FETCH_LIBSMB2=OFF to prevent this.
#----------------------------------------------------------------------------
option(NODEL_FETCH_LIBSSH "Fetch and build libssh if it is not installed" ON)
option(NODEL_FETCH_LIBSMB2 "Fetch and build libsmb2 if it is not installed" ON)

if (NOT CMAKE_CROSSCOMPILING)
    find_package(PkgConfig QUIET)
endif()
if (PkgConfig_FOUND)
    pkg_check_modules(LIBSSH IMPORTED_TARGET libssh)
    pkg_check_modules(LIBSMB2 IMPORTED_TARGET libsmb2>=6.0.0)
endif()

set(NODEL_LIBSSH_DEPENDS "")
set(NODEL_LIBSSH_RPATH "")
if (LIBSSH_FOUND)
    set(NODEL_LIBSSH_TARGET PkgConfig::LIBSSH)
elseif (NODEL_FETCH_LIBSSH AND NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
    set(NODEL_LIBSSH_VERSION 0.12.2)
    set(NODEL_MBEDTLS_VERSION 3.6.8)
    message(STATUS "libssh: not installed, fetching ${NODEL_LIBSSH_VERSION} with mbedTLS ${NODEL_MBEDTLS_VERSION}")
    FetchContent_Declare(
      mbedtls
      URL      https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-${NODEL_MBEDTLS_VERSION}/mbedtls-${NODEL_MBEDTLS_VERSION}.tar.bz2
      URL_HASH SHA256=bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b
    )
    FetchContent_Declare(
      libssh
      URL      https://www.libssh.org/files/0.12/libssh-${NODEL_LIBSSH_VERSION}.tar.xz
      URL_HASH SHA256=49560f677d96e3706a904ac2de1116e25f3680937d51e5c92198fcba4a1c1e9f
    )

    # As for libsmb2 (below), policy CMP0077 lets these normal variables
    # set the options of mbedTLS and libssh without creating cache entries.
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)

    # mbedTLS: a static library, compiled for linking into libssh's, with
    # threading enabled, as libssh requires.  The configuration header is a
    # public compile definition of the mbedTLS targets, so libssh sees it.
    set(MBEDTLS_USER_CONFIG_FILE ${CMAKE_SOURCE_DIR}/cmake/mbedtls_user_config.h CACHE FILEPATH "" FORCE)
    mark_as_advanced(MBEDTLS_USER_CONFIG_FILE)
    set(LINK_WITH_PTHREAD ON)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    set(ENABLE_PROGRAMS OFF)
    set(ENABLE_TESTING OFF)
    set(MBEDTLS_FATAL_WARNINGS OFF)
    set(USE_SHARED_MBEDTLS_LIBRARY OFF)
    set(USE_STATIC_MBEDTLS_LIBRARY ON)
    FetchContent_MakeAvailable(mbedtls)

    # libssh: a shared library, client only.  Its FindMbedTLS module looks
    # for an installed mbedTLS, so its results are given ahead of time: the
    # headers and the targets of the fetched copy.  find_path and
    # find_library keep a result that is already set.
    set(MBEDTLS_INCLUDE_DIR ${mbedtls_SOURCE_DIR}/include CACHE PATH "" FORCE)
    set(MBEDTLS_SSL_LIBRARY MbedTLS::mbedtls CACHE STRING "" FORCE)
    set(MBEDTLS_CRYPTO_LIBRARY MbedTLS::mbedcrypto CACHE STRING "" FORCE)
    set(MBEDTLS_X509_LIBRARY MbedTLS::mbedx509 CACHE STRING "" FORCE)
    mark_as_advanced(MBEDTLS_INCLUDE_DIR MBEDTLS_SSL_LIBRARY MBEDTLS_CRYPTO_LIBRARY MBEDTLS_X509_LIBRARY)
    set(BUILD_SHARED_LIBS ON)
    set(WITH_MBEDTLS ON)
    set(WITH_SERVER OFF)
    set(WITH_GSSAPI OFF)
    set(WITH_ZLIB OFF)
    set(WITH_PCAP OFF)
    set(WITH_NACL OFF)
    set(WITH_EXAMPLES OFF)
    set(WITH_SYMBOL_VERSIONING OFF)
    set(UNIT_TESTING OFF)
    set(CLIENT_TESTING OFF)
    set(SERVER_TESTING OFF)
    FetchContent_MakeAvailable(libssh)

    unset(CMAKE_POLICY_DEFAULT_CMP0077)
    unset(LINK_WITH_PTHREAD)
    unset(CMAKE_POSITION_INDEPENDENT_CODE)
    unset(ENABLE_PROGRAMS)
    unset(ENABLE_TESTING)
    unset(MBEDTLS_FATAL_WARNINGS)
    unset(USE_SHARED_MBEDTLS_LIBRARY)
    unset(USE_STATIC_MBEDTLS_LIBRARY)
    unset(BUILD_SHARED_LIBS)
    unset(WITH_MBEDTLS)
    unset(WITH_SERVER)
    unset(WITH_GSSAPI)
    unset(WITH_ZLIB)
    unset(WITH_PCAP)
    unset(WITH_NACL)
    unset(WITH_EXAMPLES)
    unset(WITH_SYMBOL_VERSIONING)
    unset(UNIT_TESTING)
    unset(CLIENT_TESTING)
    unset(SERVER_TESTING)

    # libssh's public headers include the generated libssh_version.h
    add_library(nodel_libssh INTERFACE)
    target_include_directories(nodel_libssh INTERFACE ${libssh_SOURCE_DIR}/include ${libssh_BINARY_DIR}/include)
    target_link_libraries(nodel_libssh INTERFACE ssh)

    set(LIBSSH_FOUND TRUE)
    set(LIBSSH_VERSION "${NODEL_LIBSSH_VERSION} (fetched)")
    set(LIBSSH_INCLUDE_DIRS ${libssh_SOURCE_DIR}/include ${libssh_BINARY_DIR}/include)
    set(LIBSSH_LIBRARY_DIRS $<TARGET_FILE_DIR:ssh>)
    set(NODEL_LIBSSH_TARGET nodel_libssh)
    set(NODEL_LIBSSH_DEPENDS ssh)
    set(NODEL_LIBSSH_RPATH $<TARGET_FILE_DIR:ssh>)  # the library is not installed
endif()

set(NODEL_LIBSMB2_DEPENDS "")
set(NODEL_LIBSMB2_RPATH "")
if (LIBSMB2_FOUND)
    set(NODEL_LIBSMB2_TARGET PkgConfig::LIBSMB2)
elseif (NODEL_FETCH_LIBSMB2 AND NOT CMAKE_CROSSCOMPILING AND NOT WIN32)
    set(NODEL_LIBSMB2_TAG v6.0.0)
    message(STATUS "libsmb2: 6.0.0 or later is not installed, fetching ${NODEL_LIBSMB2_TAG}")
    FetchContent_Declare(
      libsmb2
      GIT_REPOSITORY https://github.com/sahlberg/libsmb2.git
      GIT_TAG        ${NODEL_LIBSMB2_TAG}
    )

    # libsmb2 declares BUILD_SHARED_LIBS with option(), which would create a
    # cache entry that also makes the other dependencies shared.  With policy
    # CMP0077, option() uses this normal variable instead, which is removed
    # once libsmb2 is added.
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(BUILD_SHARED_LIBS ON)

    # On macOS, libsmb2 enables Kerberos when the SDK has krb5/krb5.h, but it
    # builds its Kerberos support only on Linux, so linking fails.  Defining
    # the result of its header check disables Kerberos, leaving NTLM.
    if (APPLE)
        set(HAVE_LIBKRB5 OFF)
    endif()

    FetchContent_MakeAvailable(libsmb2)
    unset(BUILD_SHARED_LIBS)
    unset(CMAKE_POLICY_DEFAULT_CMP0077)
    unset(HAVE_LIBKRB5)

    add_library(nodel_libsmb2 INTERFACE)
    target_include_directories(nodel_libsmb2 INTERFACE ${libsmb2_SOURCE_DIR}/include)
    target_link_libraries(nodel_libsmb2 INTERFACE smb2)

    set(LIBSMB2_FOUND TRUE)
    set(LIBSMB2_VERSION "${NODEL_LIBSMB2_TAG} (fetched)")
    set(LIBSMB2_INCLUDE_DIRS ${libsmb2_SOURCE_DIR}/include)
    set(LIBSMB2_LIBRARY_DIRS $<TARGET_FILE_DIR:smb2>)
    set(NODEL_LIBSMB2_TARGET nodel_libsmb2)
    set(NODEL_LIBSMB2_DEPENDS smb2)
    set(NODEL_LIBSMB2_RPATH $<TARGET_FILE_DIR:smb2>)  # the library is not installed
endif()

if (LIBSSH_FOUND)
    message(STATUS "libssh ${LIBSSH_VERSION}: enabling the sftp scheme")
else()
    message(STATUS "libssh not found: the sftp scheme is disabled")
endif()
if (LIBSMB2_FOUND)
    message(STATUS "libsmb2 ${LIBSMB2_VERSION}: enabling the smb scheme")
else()
    message(STATUS "libsmb2 not found: the smb scheme is disabled")
endif()


#----------------------------------------------------------------------------
#-- Nodel Unit Test
#----------------------------------------------------------------------------
file(GLOB NODEL_TEST_SRC
    nodel/**/*.hxx
    nodel/**/*.cxx
    test/main.cxx
    test/test_codec.cxx
    test/test_csv.cxx
    test/test_filesystem.cxx
    test/test_hashtable.cxx
    test/test_htable_db.cxx
    test/test_intern.cxx
    test/test_json.cxx
    test/test_key.cxx
    test/test_lcs.cxx
    test/test_object.cxx
    test/test_pow2_blocks.cxx
    test/test_query.cxx
    test/test_ref.cxx
    test/test_tar.cxx
    test/test_uri.cxx
    test/test_zip.cxx
)

if (rocksdb_FOUND)
    file(GLOB NODEL_TEST_SRC_ROCKSDB test/test_kvdb.cxx)
    set(NODEL_TEST_SRC ${NODEL_TEST_SRC} ${NODEL_TEST_SRC_ROCKSDB})
endif()

if (LIBSSH_FOUND)
    list(APPEND NODEL_TEST_SRC test/test_sftp.cxx)
endif()

if (LIBSMB2_FOUND)
    list(APPEND NODEL_TEST_SRC test/test_smb.cxx)
endif()

find_package(Threads REQUIRED)

add_executable(nodel_test ${NODEL_TEST_SRC})
target_compile_features(nodel_test PRIVATE cxx_std_20)
if (NOT MSVC)
    target_compile_options(nodel_test PRIVATE ${NODEL_WFLAGS})
endif()

if (rocksdb_FOUND)
    target_include_directories(nodel_test PRIVATE ${ROCKSDB_INCLUDE})
    target_link_libraries(nodel_test PRIVATE RocksDB::rocksdb)
endif()

if (LIBSSH_FOUND)
    target_link_libraries(nodel_test PRIVATE ${NODEL_LIBSSH_TARGET})
endif()

if (LIBSMB2_FOUND)
    target_link_libraries(nodel_test PRIVATE ${NODEL_LIBSMB2_TARGET})
endif()

target_include_directories(nodel_test PRIVATE
    ${Nodel_SOURCE_DIR}
    ${tsl-ordered-map_SOURCE_DIR}/include
    ${gtest_SOURCE_DIR}/include
)

target_link_libraries(nodel_test PRIVATE
    nodel_zlib
    cpptrace::cpptrace
    fmt::fmt
    gtest
    Threads::Threads
)

#----------------------------------------------------------------------------
# Copy test_data/ directory
#----------------------------------------------------------------------------
add_custom_command(
    TARGET nodel_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/test_data/ $<TARGET_FILE_DIR:nodel_test>/test_data/
)

# ObjectBug.* holds the regression tests for open issues, which fail until each is fixed
add_test(
    NAME nodel_test
    COMMAND nodel_test --gtest_filter=-ObjectBug.*
    WORKING_DIRECTORY $<TARGET_FILE_DIR:nodel_test>
)


#----------------------------------------------------------------------------
#-- Table viewer (curses)
#----------------------------------------------------------------------------
if (NOT WIN32 AND NOT CMAKE_CROSSCOMPILING)
    set(CURSES_NEED_WIDE TRUE)
    find_package(Curses QUIET)
    if (NOT CURSES_FOUND)
        # macOS ships wide-character support in the plain ncurses library
        unset(CURSES_NEED_WIDE)
        unset(CURSES_INCLUDE_PATH CACHE)
        find_package(Curses)
    endif()
endif()

if (CURSES_FOUND)
    # library name for the Python extension, e.g. "ncursesw" from /usr/lib/libncursesw.so
    list(GET CURSES_LIBRARIES 0 _curses_lib)
    get_filename_component(NODEL_CURSES_LIB_NAME "${_curses_lib}" NAME_WE)
    string(REGEX REPLACE "^lib" "" NODEL_CURSES_LIB_NAME "${NODEL_CURSES_LIB_NAME}")
    set(NODEL_PYEXT_TVIEW 1)

    add_executable(nodel_tview tools/tview/main.cxx)
    target_compile_features(nodel_tview PRIVATE cxx_std_20)
    target_include_directories(nodel_tview PRIVATE
        ${Nodel_SOURCE_DIR}
        ${tsl-ordered-map_SOURCE_DIR}/include
        ${CURSES_INCLUDE_DIRS}
    )
    target_link_libraries(nodel_tview PRIVATE
        ${CURSES_LIBRARIES}
        cpptrace::cpptrace
        fmt::fmt
        Threads::Threads
    )
else()
    set(NODEL_PYEXT_TVIEW 0)
    message(STATUS "Curses not found: skipping nodel_tview")
endif()

#----------------------------------------------------------------------------
#-- Dump All Vars
#----------------------------------------------------------------------------
if (NODEL_DUMP_VARS)
    get_cmake_property(_variableNames VARIABLES)
    list (SORT _variableNames)
    foreach (_variableName ${_variableNames})
        message(STATUS "${_variableName}=${${_variableName}}")
    endforeach()
endif()

#----------------------------------------------------------------------------
#-- Python C-API Extension
#----------------------------------------------------------------------------
if (NOT CMAKE_CROSSCOMPILING)
    find_package (Python3 COMPONENTS Interpreter Development)
endif()

set(NODEL_PYEXT_VERSION 0.2.0)

if (CMAKE_CROSSCOMPILING AND WIN32)
    # setuptools can't cross-compile, so build the extension as a CMake module against the
    # headers and import library from the official NuGet CPython package
    set(NODEL_WIN_PYTHON_VERSION "3.12.10" CACHE STRING "Windows CPython version to build the extension for")
    string(REGEX MATCH "^([0-9]+)\\.([0-9]+)" _ "${NODEL_WIN_PYTHON_VERSION}")
    set(NODEL_WIN_PYTHON_ABI "${CMAKE_MATCH_1}${CMAKE_MATCH_2}")

    FetchContent_Declare(
      win_python
      URL https://www.nuget.org/api/v2/package/python/${NODEL_WIN_PYTHON_VERSION}
      DOWNLOAD_NAME python.zip
      DOWNLOAD_EXTRACT_TIMESTAMP ON
    )
    FetchContent_MakeAvailable(win_python)

    # pyconfig.h links python3XX.lib itself via #pragma comment(lib), so only the search path is needed
    add_library(nodel_win_python INTERFACE)
    target_include_directories(nodel_win_python INTERFACE ${win_python_SOURCE_DIR}/tools/include)
    target_link_directories(nodel_win_python INTERFACE ${win_python_SOURCE_DIR}/tools/libs)

    file(GLOB NODEL_PYEXT_SRC ${CMAKE_SOURCE_DIR}/pyext/*.cxx)
    list(FILTER NODEL_PYEXT_SRC EXCLUDE REGEX "/tview\\.cxx$")  # no curses on Windows
    add_library(nodel_pyext MODULE ${NODEL_PYEXT_SRC})
    set_target_properties(nodel_pyext PROPERTIES OUTPUT_NAME _nodel PREFIX "" SUFFIX ".pyd")
    target_compile_features(nodel_pyext PRIVATE cxx_std_20)
    target_compile_definitions(nodel_pyext PRIVATE PYNODEL_ROCKSDB=0 PYNODEL_TVIEW=0)
    target_include_directories(nodel_pyext PRIVATE
        ${Nodel_SOURCE_DIR}
        ${tsl-ordered-map_SOURCE_DIR}/include
    )
    target_link_libraries(nodel_pyext PRIVATE
        nodel_zlib
        cpptrace::cpptrace
        fmt::fmt
        nodel_win_python
    )

    # pack the module into a wheel using a host Python
    find_program(NODEL_HOST_PYTHON NAMES python3 python)
    if (NOT NODEL_HOST_PYTHON)
        message(WARNING "Host Python not found. Unable to package the Python C-API extension wheel.")
    else()
        set(NODEL_PYEXT_TAG "cp${NODEL_WIN_PYTHON_ABI}-cp${NODEL_WIN_PYTHON_ABI}-win_amd64")
        set(NODEL_WHEEL_STAGE ${CMAKE_BINARY_DIR}/wheel/nodel-${NODEL_PYEXT_VERSION})
        set(NODEL_WHEEL_DIST_INFO ${NODEL_WHEEL_STAGE}/nodel-${NODEL_PYEXT_VERSION}.dist-info)
        configure_file(${CMAKE_SOURCE_DIR}/pyext/wheel/METADATA.in ${NODEL_WHEEL_DIST_INFO}/METADATA @ONLY)
        configure_file(${CMAKE_SOURCE_DIR}/pyext/wheel/WHEEL.in ${NODEL_WHEEL_DIST_INFO}/WHEEL @ONLY)

        set(NODEL_HOST_VENV_PYTHON ${CMAKE_BINARY_DIR}/venv-host/bin/python)
        add_custom_target(
            pyext_win_wheel ALL
            DEPENDS nodel_pyext
            COMMAND ${NODEL_HOST_PYTHON} -m venv ${CMAKE_BINARY_DIR}/venv-host
            COMMAND ${NODEL_HOST_VENV_PYTHON} -m pip install --quiet wheel
            COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/pyext/src/nodel ${NODEL_WHEEL_STAGE}/nodel
            COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:nodel_pyext> ${NODEL_WHEEL_STAGE}/nodel/
            COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/dist
            COMMAND ${NODEL_HOST_VENV_PYTHON} -m wheel pack ${NODEL_WHEEL_STAGE} -d ${CMAKE_BINARY_DIR}/dist
            COMMENT "Packaging Python C-API extension wheel (${NODEL_PYEXT_TAG})"
        )
    endif()

elseif (CMAKE_CROSSCOMPILING)
    message(STATUS "Cross-compiling: skipping Python C-API extension.")

elseif (NOT Python3_FOUND)
    message(WARNING "Python3 not found. Unable to build Python C-API extension.")

else()

    set(NODEL_PYEXT_INCLUDE
        ${Nodel_SOURCE_DIR}
        ${NODEL_ZLIB_INCLUDE}
        ${cpptrace_SOURCE_DIR}/include
        ${fmtlib_SOURCE_DIR}/include
        ${tsl-ordered-map_SOURCE_DIR}/include
    )

    set(NODEL_PYEXT_LIB_PATH
        ${Nodel_SOURCE_DIR}/build/_deps/cpptrace-build
        ${Nodel_SOURCE_DIR}/build/_deps/fmtlib-build
        ${NODEL_ZLIB_LIB_PATH}
    )

    if(NOT WIN32)
        list(APPEND NODEL_PYEXT_LIB_PATH
            ${libdwarf_BINARY_DIR}/src/lib/libdwarf
            ${zstd_BINARY_DIR}/lib
        )
    endif()

    if (rocksdb_FOUND)
        set(NODEL_PYEXT_INCLUDE ${NODEL_PYEXT_INCLUDE} ${ROCKSDB_INCLUDE})
        get_filename_component(ROCKSDB_LIB_PATH ${ROCKSDB_LIBRARY} DIRECTORY)
        set(NODEL_PYEXT_LIB_PATH ${NODEL_PYEXT_LIB_PATH} ${ROCKSDB_LIB_PATH})
    endif()

    if (LIBSSH_FOUND)
        list(APPEND NODEL_PYEXT_INCLUDE ${LIBSSH_INCLUDE_DIRS})
        list(APPEND NODEL_PYEXT_LIB_PATH ${LIBSSH_LIBRARY_DIRS})
        set(NODEL_PYEXT_SFTP 1)
    else()
        set(NODEL_PYEXT_SFTP 0)
    endif()

    if (LIBSMB2_FOUND)
        list(APPEND NODEL_PYEXT_INCLUDE ${LIBSMB2_INCLUDE_DIRS})
        list(APPEND NODEL_PYEXT_LIB_PATH ${LIBSMB2_LIBRARY_DIRS})
        set(NODEL_PYEXT_SMB 1)
    else()
        set(NODEL_PYEXT_SMB 0)
    endif()

    if (WIN32)
        set(NODEL_VENV_PYTHON ${CMAKE_BINARY_DIR}/venv/Scripts/python.exe)
    else()
        set(NODEL_VENV_PYTHON ${CMAKE_BINARY_DIR}/venv/bin/python)
    endif()

    add_custom_target(
        pyext ALL
        DEPENDS nodel_test ${NODEL_ZLIB_DEPENDS} ${NODEL_LIBSSH_DEPENDS} ${NODEL_LIBSMB2_DEPENDS}
                ${CMAKE_SOURCE_DIR}/pyext/setup.py
                ${CMAKE_SOURCE_DIR}/pyext/setup.cfg
                ${CMAKE_SOURCE_DIR}/pyext/src/nodel/__init__.py
                ${CMAKE_SOURCE_DIR}/pyext/src/nodel/ipython.py
                ${CMAKE_SOURCE_DIR}/pyext/tview.cxx
                ${CMAKE_SOURCE_DIR}/nodel/tview/TableViewer.hxx
        COMMAND ${Python3_EXECUTABLE} -m venv ${CMAKE_BINARY_DIR}/venv
        COMMAND ${NODEL_VENV_PYTHON} -m pip install setuptools build
        COMMAND ${CMAKE_COMMAND} -E env
            NODEL_PYEXT_INCLUDE="${NODEL_PYEXT_INCLUDE}"
            NODEL_PYEXT_LIB_PATH="${NODEL_PYEXT_LIB_PATH}"
            NODEL_PYEXT_ROCKSDB_FOUND="${rocksdb_FOUND}"
            NODEL_PYEXT_SFTP_FOUND="${NODEL_PYEXT_SFTP}"
            NODEL_PYEXT_SMB_FOUND="${NODEL_PYEXT_SMB}"
            NODEL_PYEXT_RPATH="${NODEL_LIBSSH_RPATH};${NODEL_LIBSMB2_RPATH}"
            NODEL_PYEXT_TVIEW="${NODEL_PYEXT_TVIEW}"
            NODEL_PYEXT_CURSES="${NODEL_CURSES_LIB_NAME}"
            NODEL_PYEXT_ZLIB="${NODEL_ZLIB_LIB_NAME}"
            ${NODEL_VENV_PYTHON} -m build
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/pyext/
        COMMENT "Building Python C-API extension"
    )

    # install the wheel built by the pyext target into the venv, then run each test module
    add_test(
        NAME pyext_install
        COMMAND ${NODEL_VENV_PYTHON} -m pip install --force-reinstall --no-deps
                --no-index --only-binary :all: --find-links ${CMAKE_SOURCE_DIR}/pyext/dist nodel
    )
    set_tests_properties(pyext_install PROPERTIES FIXTURES_SETUP pyext)

    file(GLOB NODEL_PYEXT_TESTS ${CMAKE_SOURCE_DIR}/pyext/test/test_*.py)
    foreach(test_file ${NODEL_PYEXT_TESTS})
        get_filename_component(test_module ${test_file} NAME_WE)
        add_test(
            NAME pyext_${test_module}
            COMMAND ${NODEL_VENV_PYTHON} -m unittest -v ${test_module}
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/pyext/test
        )
        set_tests_properties(pyext_${test_module} PROPERTIES FIXTURES_REQUIRED pyext)
    endforeach()
endif()


#----------------------------------------------------------------------------
#-- Documentation with Doxygen
#----------------------------------------------------------------------------
find_package(Doxygen)
if(NOT DOXYGEN_FOUND)
    message(STATUS "Doxygen not found: 'docs' target unavailable.")
else()
    set(DOXYGEN_IN ${CMAKE_CURRENT_SOURCE_DIR}/Doxyfile.in)
    set(DOXYGEN_OUT ${CMAKE_CURRENT_SOURCE_DIR}/Doxyfile)
    configure_file(${DOXYGEN_IN} ${DOXYGEN_OUT} @ONLY)

    add_custom_target(docs
        COMMAND ${DOXYGEN_EXECUTABLE} ${DOXYGEN_OUT}
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT "Build Documentation"
        VERBATIM)
endif()
