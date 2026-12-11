# SPDX-FileCopyrightText: 2008 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

CMAKE_MINIMUM_REQUIRED(VERSION 3.25)

SET(CMAKE_CXX_STANDARD 14)

LIST(APPEND CMAKE_MODULE_PATH
	"${CMAKE_SOURCE_DIR}/cmake"
	"${CMAKE_SOURCE_DIR}/cmake/modules/"
)

INCLUDE(Validations)
INCLUDE(Helpers)

# skip verbose make install output
SET(CMAKE_INSTALL_MESSAGE "NEVER")

CACHE_BUILD_TYPE()

if(CMAKE_BUILD_TYPE MATCHES "Rel.*")
	# On Release builds cmake automatically defines NDEBUG,
	# so we explicitly undefine it:
	# This matches stripped (Release) and nonstripped (RelWithDebInfo) builds
	ADD_DEFINITIONS("-UNDEBUG")
endif()

SET(CMAKE_PROJECT_INCLUDE_BEFORE
	"${CMAKE_SOURCE_DIR}/cmake/IncludeBeforeProject.cmake"
)


PROJECT(gemrb)
IF(APPLE)
	enable_language(OBJC OBJCXX)
ENDIF()

OPTION(USE_LTO "Enable link-time optimization" ON)

# check_ipo_supported() needs a working compiler for the language it tests, which only exists once
# PROJECT() has run
# Note: causes linking errors in some toolchains, so use -DUSE_LTO=OFF
if(CMAKE_BUILD_TYPE MATCHES "Rel.*" AND USE_LTO)
	ENABLE_LINK_TIME_OPTIMIZATIONS()
endif()

# use relative rpaths for build relocation / reproducibility
SET(CMAKE_BUILD_RPATH_USE_ORIGIN ON)

# Options list
SET(SDL_BACKEND_DESCRIPTION "libSDL version (possible values: Auto, SDL or SDL2)")
SET(SDL_BACKEND "Auto" CACHE STRING ${SDL_BACKEND_DESCRIPTION})
SET_PROPERTY(CACHE SDL_BACKEND PROPERTY STRINGS Auto SDL SDL2)

SET(OPENGL_BACKEND "None" CACHE STRING "OpenGL support (requires SDL2, possible values: None, OpenGL, GLES)")
SET_PROPERTY(CACHE OPENGL_BACKEND PROPERTY STRINGS None OpenGL GLES)

SET(PYTHON_VERSION "Auto" CACHE STRING "Python version to use (e.g.: Auto, 3, 3.6)")
SET(SANITIZE "None" CACHE STRING "Sanitizer to use (possible values: None, address, thread, memory, undefined)")

OPTION(USE_SDLMIXER "Enable SDL_mixer support" ON)
OPTION(USE_OPENAL "Enable OpenAL support" ON)
OPTION(USE_LIBVLC "Enable LibVLC support" ON)
OPTION(USE_FREETYPE "Enable FreeType support" ON)
OPTION(USE_PNG "Enable LibPNG support" ON)
OPTION(USE_TESTS "Enable building and running of tests" OFF)
OPTION(USE_VORBIS "Enable Vorbis support" ON)
OPTION(DISABLE_WERROR "Do not treat warnings as errors" OFF)
OPTION(USE_TRACY "Build with Tracy support" OFF)
# fork/ARCHITECTURE.md, S5: the core, the plugins the simulation needs and gemrb-sim, without SDL,
# Python, audio or image libraries (also what the WebAssembly build in platforms/wasm uses)
OPTION(SIM_ONLY "Build only the headless simulation runner (gemrb-sim)" OFF)
IF(SIM_ONLY)
	FOREACH(option USE_SDLMIXER USE_OPENAL USE_LIBVLC USE_FREETYPE USE_PNG USE_VORBIS)
		SET(${option} OFF CACHE BOOL "" FORCE)
	ENDFOREACH()
ENDIF()
# fork/CLIENT.md, M5: with SIM_ONLY for WASI, also the Valhalla client module (client.wasm): the
# GUI's plugins, the "fb" software video driver and GUIScript on a static CPython for WASI
# (platforms/wasm/build-cpython.sh builds it in CPYTHON_WASI_DIR)
OPTION(VALHALLA_CLIENT "Build the Valhalla client module (SIM_ONLY WASI builds)" OFF)
SET(CPYTHON_WASI_DIR "" CACHE PATH "build-cpython.sh's directory (VALHALLA_CLIENT)")
SET(CLIENT_LIBS_DIR "" CACHE PATH "build-client-libs.sh's clientlibs directory (VALHALLA_CLIENT)")

#VCPKG dll deployment is circumvented because it doesn't currently work for gemrb
IF(WIN32 AND _VCPKG_INSTALLED_DIR)
	OPTION(VCPKG_AUTO_DEPLOY "Fix VCPKG dependency DLL locations" ON)
	# This variable disables the built in VCPKG deployment script,
	# which makes copies of the DLL files in places they are not ever found by the game
	SET(VCPKG_APPLOCAL_DEPS OFF)
ENDIF()

READ_GEMRB_VERSION()
CONFIGURE_DIRECTORY_LAYOUT()

# convert the slashes for windows' users' convenience
file(TO_NATIVE_PATH "${PLUGIN_DIR}" DEFAULT_PLUGINS_DIR)
file(TO_NATIVE_PATH ./Cache2/ DEFAULT_CACHE_DIR)
if(APPIMAGE)
	file(RELATIVE_PATH DATA_DIR "/" "${DATA_DIR}")
endif()

CHECK_IS_RELEASE_VERSION()
# install pre-commit hook and set up git blame
IF(IS_DIRECTORY "${CMAKE_SOURCE_DIR}/.git" AND NOT EXISTS "${CMAKE_SOURCE_DIR}/.git/hooks/pre-commit")
  message(STATUS "Installing git pre-commit hook and .git-blame-ignore-revs file")
  file(COPY admin/pre-commit DESTINATION "${CMAKE_SOURCE_DIR}/.git/hooks")
  execute_process(COMMAND git "config" "--add" "blame.ignoreRevsFile" ".git-blame-ignore-revs")
ENDIF()

IF(NOT STATIC_LINK)
	# prevent static libraries from being selected by FIND_LIBRARY
	LIST(REMOVE_ITEM CMAKE_FIND_LIBRARY_SUFFIXES ".a")
ENDIF()

# the platform directories are lowercase (platforms/windows): CMAKE_SYSTEM_NAME is not, which only
# case-insensitive file systems forgive (cross-compiling for Windows from Linux does not)
STRING(TOLOWER "${CMAKE_SYSTEM_NAME}" PLATFORM_DIR_NAME)
INCLUDE_DIRECTORIES(
	${CMAKE_CURRENT_BINARY_DIR}
	gemrb/includes
	gemrb/core
	platforms/${PLATFORM_DIR_NAME}
)

CONFIGURE_LINKING()
CONFIGURE_COMPILER()
IF(VALHALLA_CLIENT)
	# CPython for WASI, static: the interpreter, its built-in modules and their libraries
	IF(NOT EXISTS "${CPYTHON_WASI_DIR}/host/libpython3.13.a")
		MESSAGE(FATAL_ERROR "VALHALLA_CLIENT needs CPYTHON_WASI_DIR (run platforms/wasm/build-cpython.sh)")
	ENDIF()
	SET_INTERNAL(PYTHON_INCLUDE_DIRS "${CPYTHON_WASI_DIR}/Python-3.13.18/Include;${CPYTHON_WASI_DIR}/host/include")
	SET_INTERNAL(PYTHON_LIBRARIES "${CPYTHON_WASI_DIR}/host/libpython3.13.a;${CPYTHON_WASI_DIR}/host/Modules/_decimal/libmpdec/libmpdec.a;${CPYTHON_WASI_DIR}/host/Modules/expat/libexpat.a;${CPYTHON_WASI_DIR}/host/Modules/_hacl/libHacl_Hash_SHA2.a;-lwasi-emulated-signal;-lwasi-emulated-getpid;-lwasi-emulated-process-clocks")
	# libpng, FreeType, libogg and libvorbis for WASI, static (platforms/wasm/build-client-libs.sh)
	IF(NOT EXISTS "${CLIENT_LIBS_DIR}/lib/libpng16.a")
		MESSAGE(FATAL_ERROR "VALHALLA_CLIENT needs CLIENT_LIBS_DIR (run platforms/wasm/build-client-libs.sh)")
	ENDIF()
	SET(PNG_FOUND TRUE)
	SET(PNG_INCLUDE_DIRS "${CLIENT_LIBS_DIR}/include")
	SET(PNG_LIBRARIES "${CLIENT_LIBS_DIR}/lib/libpng16.a;-lsetjmp")
	SET(FREETYPE_INCLUDE_DIRS "${CLIENT_LIBS_DIR}/include")
	SET(FREETYPE_LIBRARIES "${CLIENT_LIBS_DIR}/lib/libfreetype.a;-lsetjmp")
	SET(VORBIS_FILE "${CLIENT_LIBS_DIR}/include/vorbis")
	SET(VORBIS_LIBRARY "${CLIENT_LIBS_DIR}/lib/libvorbisfile.a;${CLIENT_LIBS_DIR}/lib/libvorbis.a;${CLIENT_LIBS_DIR}/lib/libogg.a")
ENDIF()
IF(NOT SIM_ONLY)
	CONFIGURE_PYTHON()
	CONFIGURE_SDL(${SDL_BACKEND})
	CONFIGURE_OPENGL(${OPENGL_BACKEND} ${SDL_BACKEND})
ENDIF()
INCLUDE(FindDependencies)
CONFIGURE_FOR_SANITIZE(${SANITIZE})
CONFIGURE_TARGET_PLATFORM_SPECIFICS()
CONFIGURE_FMT()
# last, since config.h also holds results of the steps above
INCLUDE(config)

# The engine does not work without threads, enable them globally. The headless simulation runs
# without any (wasm32-wasip1 has none).
IF(SIM_ONLY)
	FIND_PACKAGE(Threads)
	IF(NOT TARGET Threads::Threads)
		ADD_LIBRARY(Threads::Threads INTERFACE IMPORTED)
	ENDIF()
ELSE()
	FIND_PACKAGE(Threads REQUIRED)
ENDIF()

# Tests (need init'd before subdirectories)
IF (USE_TESTS)
	LIST(APPEND CMAKE_FIND_LIBRARY_SUFFIXES ".a") # readd, perhaps was removed above
	FIND_PACKAGE(GTest REQUIRED)
	INCLUDE(CTest)
	ENABLE_TESTING()
	LIST(APPEND CMAKE_CTEST_ARGUMENTS "--output-on-failure")
ENDIF()

IF(USE_TRACY)
	INCLUDE(FetchContent)

	IF (NOT STATIC_LINK)
		SET(CMAKE_POSITION_INDEPENDENT_CODE ON)
	ENDIF()

	FETCHCONTENT_DECLARE(
		tracy
		GIT_REPOSITORY https://github.com/wolfpld/tracy.git
		GIT_TAG v0.12.2
		GIT_SHALLOW TRUE
		GIT_PROGRESS TRUE
	)
	FETCHCONTENT_MAKEAVAILABLE(tracy)

	ADD_DEFINITIONS("-DUSE_TRACY")
	INCLUDE_DIRECTORIES(${tracy_SOURCE_DIR}/public)
ENDIF()

ADD_SUBDIRECTORY(gemrb)
INSTALL_APP_RESOURCES()
MAKE_UNINSTALL_TARGET()
MAKE_DIST_TARGET()
MAKE_APPIMAGE_TARGET()

message(STATUS "")
message(STATUS "These are the configured paths:")
message(STATUS "  PREFIX: ${CMAKE_INSTALL_PREFIX}")
message(STATUS "  LIB_DIR: ${LIB_DIR}")
message(STATUS "  PLUGIN_DIR: ${PLUGIN_DIR}")
message(STATUS "  BIN_DIR: ${BIN_DIR}")
message(STATUS "  DATA_DIR: ${DATA_DIR}")
message(STATUS "  MAN_DIR: ${MAN_DIR}")
message(STATUS "  SYSCONF_DIR: ${SYSCONF_DIR}")
message(STATUS "  DOC_DIR: ${DOC_DIR}")
message(STATUS "  ICON_DIR: ${ICON_DIR}")
message(STATUS "  SVG_DIR: ${SVG_DIR}")
message(STATUS "  MENU_DIR: ${MENU_DIR}")
message(STATUS "  EXAMPLE_CONF_DIR: ${EXAMPLE_CONF_DIR}")
message(STATUS "  FONTS_DIR: ${FONTS_DIR}")
message(STATUS "  METAINFO_DIR: ${METAINFO_DIR}")
message(STATUS "")
message(STATUS "Options:")
PRINT_OPTION(LAYOUT)
PRINT_OPTION(STATIC_LINK)
PRINT_OPTION(INSOURCEBUILD)
PRINT_OPTION(DISABLE_WERROR)
PRINT_OPTION(SDL_BACKEND)
PRINT_OPTION(PYTHON_VERSION)
PRINT_OPTION(OPENGL_BACKEND)
PRINT_OPTION(SANITIZE)
PRINT_OPTION(USE_TESTS)
PRINT_OPTION(USE_TRACY)
PRINT_OPTION(USE_LTO)
PRINT_OPTION(SIM_ONLY)
PRINT_OPTION(VALHALLA_CLIENT)
message(STATUS "")
message(STATUS "Build type: ${CMAKE_BUILD_TYPE}")
message(STATUS "Target bitness: ${CMAKE_SIZEOF_VOID_P}*8")
message(STATUS "")
IF((NOT DISABLE_WERROR) AND (NOT IS_RELEASE_VERSION))
	message(STATUS "Compiler warnings are fatal.")
	message(STATUS "If you hit one, let us know and rerun cmake with -DDISABLE_WERROR=1 to continue.")
	message(STATUS "")
ENDIF()
