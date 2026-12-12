# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# gemrb-sim, the headless simulation runner (fork/ARCHITECTURE.md, S5)
ADD_EXECUTABLE(gemrb-sim GemRBSim.cpp)
target_compile_definitions(gemrb-sim PRIVATE _USE_MATH_DEFINES)
TARGET_INCLUDE_DIRECTORIES(gemrb-sim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

IF(STATIC_LINK)
	# the plugins register themselves from static initialisers: keep every object
	TARGET_LINK_LIBRARIES(gemrb-sim -Wl,--whole-archive gemrb_core ${plugins} -Wl,--no-whole-archive ${Iconv_LIBRARY})
ELSE()
	TARGET_LINK_LIBRARIES(gemrb-sim gemrb_core)
ENDIF()
TARGET_LINK_LIBRARIES(gemrb-sim Threads::Threads)
IF(WIN32)
	TARGET_LINK_LIBRARIES(gemrb-sim shlwapi ws2_32)
ENDIF()

INSTALL(TARGETS gemrb-sim DESTINATION ${BIN_DIR})

# the golden scenarios through the runner, with a cache of its own (tests may run in parallel)
IF(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
	ADD_TEST(NAME gemrb-sim
		COMMAND gemrb-sim -c ${CMAKE_BINARY_DIR}/tester.cfg -s CachePath=${CMAKE_CURRENT_BINARY_DIR}/cache
		WORKING_DIRECTORY $<TARGET_FILE_DIR:gemrb_core>
	)
	# the same with the cache on disk, and a real (demo) game started without the GUI scripts
	ADD_TEST(NAME gemrb-sim-diskcache
		COMMAND gemrb-sim -c ${CMAKE_BINARY_DIR}/tester.cfg -s CachePath=${CMAKE_CURRENT_BINARY_DIR}/cache-disk -s CacheInMemory=0
		WORKING_DIRECTORY $<TARGET_FILE_DIR:gemrb_core>
	)
	ADD_TEST(NAME gemrb-sim-newgame
		COMMAND gemrb-sim -c ${CMAKE_BINARY_DIR}/tester.cfg -s CachePath=${CMAKE_CURRENT_BINARY_DIR}/cache-new
			--new-game --party protagon,protagon --ticks 100 --hash-every 50
		WORKING_DIRECTORY $<TARGET_FILE_DIR:gemrb_core>
	)
ENDIF()

# the Valhalla session server around the simulation (fork/VALHALLA.md): the native API
# (gemrb_valhalla, also linked by the tests), the smoke driver that runs the exports against a
# fake host, and for wasm32-wasip1 the server module itself (a reactor importing "valhalla")
ADD_LIBRARY(gemrb_valhalla STATIC ValhallaServer.cpp ValhallaView2.cpp ValhallaDecode.cpp)
target_compile_definitions(gemrb_valhalla PRIVATE _USE_MATH_DEFINES)
TARGET_INCLUDE_DIRECTORIES(gemrb_valhalla PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
IF(NOT STATIC_LINK)
	TARGET_LINK_LIBRARIES(gemrb_valhalla gemrb_core)
ENDIF()

FUNCTION(link_valhalla_target target)
	target_compile_definitions(${target} PRIVATE _USE_MATH_DEFINES)
	IF(STATIC_LINK)
		TARGET_LINK_LIBRARIES(${target} gemrb_valhalla -Wl,--whole-archive gemrb_core ${plugins} -Wl,--no-whole-archive ${Iconv_LIBRARY})
	ELSE()
		TARGET_LINK_LIBRARIES(${target} gemrb_valhalla gemrb_core)
	ENDIF()
	TARGET_LINK_LIBRARIES(${target} Threads::Threads)
	IF(WIN32)
		TARGET_LINK_LIBRARIES(${target} shlwapi ws2_32)
	ENDIF()
ENDFUNCTION()

ADD_EXECUTABLE(gemrb-valhalla-smoke ValhallaSmoke.cpp ValhallaExports.cpp)
link_valhalla_target(gemrb-valhalla-smoke)

IF(CMAKE_SYSTEM_NAME STREQUAL "WASI")
	# server.wasm: no main, the Valhalla imports stay undefined (wasm imports)
	ADD_EXECUTABLE(gemrb-valhalla-server ValhallaExports.cpp)
	link_valhalla_target(gemrb-valhalla-server)
	target_link_options(gemrb-valhalla-server PRIVATE -mexec-model=reactor
		-Wl,--export=valhalla_server_init,--export=valhalla_server_tick)
ENDIF()

IF(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
	FOREACH(scenario party combat)
		ADD_TEST(NAME gemrb-valhalla-smoke-${scenario}
			COMMAND gemrb-valhalla-smoke --quiet --scenario ${scenario} -s GameType=demo
				-s GamePath=${CMAKE_SOURCE_DIR}/demo -s GemRBPath=${CMAKE_SOURCE_DIR}/gemrb
				-s PluginsPath=${CMAKE_BINARY_DIR}/gemrb/plugins
				-s CachePath=${CMAKE_CURRENT_BINARY_DIR}/cache-valhalla-${scenario}
			WORKING_DIRECTORY $<TARGET_FILE_DIR:gemrb_core>
		)
	ENDFOREACH()
	# the demo packed into BIFs behind a chitin.key, one over Valhalla's chunking threshold, one
	# BIFC, one zlib BIF: the golden scenarios on it, natively (platforms/wasm runs it in wasm
	# and under Valhalla too)
	FIND_PROGRAM(BASH_PROGRAM bash)
	FIND_PROGRAM(PYTHON3_PROGRAM python3)
	IF(BASH_PROGRAM AND PYTHON3_PROGRAM AND NOT WIN32)
		ADD_TEST(NAME gemrb-sim-large-install
			COMMAND ${BASH_PROGRAM} ${CMAKE_SOURCE_DIR}/platforms/wasm/large-install/run-large-install-test.sh ${CMAKE_BINARY_DIR}
		)
		SET_TESTS_PROPERTIES(gemrb-sim-large-install PROPERTIES ENVIRONMENT "VALHALLA=")
	ENDIF()
ENDIF()
