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
