# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# the client side of the presentation split (fork/CLIENT.md)
# gemrb_client_link: the link protocol, the client world (no engine objects, only the view
# decoders) and the link's server end; tests link it
ADD_LIBRARY(gemrb_client_link STATIC ClientProtocol.cpp ClientWorld.cpp ClientLink.cpp ValhallaDisplay.cpp)
target_compile_definitions(gemrb_client_link PRIVATE _USE_MATH_DEFINES)
TARGET_INCLUDE_DIRECTORIES(gemrb_client_link PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
TARGET_LINK_LIBRARIES(gemrb_client_link gemrb_valhalla)

FUNCTION(link_client_target target)
	target_compile_definitions(${target} PRIVATE _USE_MATH_DEFINES)
	IF(STATIC_LINK)
		TARGET_LINK_LIBRARIES(${target} ${ARGN} gemrb_client_link gemrb_valhalla -Wl,--whole-archive gemrb_core ${plugins} -Wl,--no-whole-archive ${Iconv_LIBRARY})
	ELSE()
		TARGET_LINK_LIBRARIES(${target} ${ARGN} gemrb_client_link gemrb_valhalla gemrb_core ${CMAKE_DL_LIBS})
	ENDIF()
	TARGET_LINK_LIBRARIES(${target} Threads::Threads)
	IF(WIN32)
		TARGET_LINK_LIBRARIES(${target} shlwapi ws2_32)
	ENDIF()
ENDFUNCTION()

IF(NOT SIM_ONLY)
# gemrb-client: GemRB showing a gemrb-server's game (the presenter and the engine's client)
ADD_EXECUTABLE(gemrb-client GemRBClient.cpp ClientPresenter.cpp ClientPlay.cpp)
link_client_target(gemrb-client)

# gemrb-server: the simulation serving clients over TCP
ADD_EXECUTABLE(gemrb-server GemRBServer.cpp)
link_client_target(gemrb-server)

INSTALL(TARGETS gemrb-client gemrb-server DESTINATION ${BIN_DIR})

# the cross-process check: a lockstep server and a headless client that walks, attacks and
# pauses through the GUI's functions and compares its mirror with every view; then the
# recorded commands fed straight to a server must give the same state hashes
IF(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING AND UNIX)
	ADD_TEST(NAME gemrb-client-server
		COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/client-server-check.sh $<TARGET_FILE:gemrb-server> $<TARGET_FILE:gemrb-client>
			${CMAKE_BINARY_DIR}/tester.cfg ${CMAKE_CURRENT_BINARY_DIR}/check 120 $<TARGET_FILE:gemrb-valhalla-client-smoke>
		WORKING_DIRECTORY $<TARGET_FILE_DIR:gemrb_core>
	)
	# the same with the dialogue window: talking to the riddler, answering, the dialogue closing
	ADD_TEST(NAME gemrb-client-dialogue
		COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/client-server-check.sh $<TARGET_FILE:gemrb-server> $<TARGET_FILE:gemrb-client>
			${CMAKE_BINARY_DIR}/tester.cfg ${CMAKE_CURRENT_BINARY_DIR}/check-dialogue 200 - dialogue
		WORKING_DIRECTORY $<TARGET_FILE_DIR:gemrb_core>
	)
	# a player's tap to walk and nothing else, as on a fresh start: the party member walks in the mirror
	ADD_TEST(NAME gemrb-client-walk
		COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/client-server-check.sh $<TARGET_FILE:gemrb-server> $<TARGET_FILE:gemrb-client>
			${CMAKE_BINARY_DIR}/tester.cfg ${CMAKE_CURRENT_BINARY_DIR}/check-walk 60 - walk
		WORKING_DIRECTORY $<TARGET_FILE_DIR:gemrb_core>
	)
	# a party in two areas: the views carry both, the mirror holds each actor on its own map
	ADD_TEST(NAME gemrb-client-split-party
		COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/split-party-check.sh $<TARGET_FILE:gemrb-server> $<TARGET_FILE:gemrb-valhalla-client-smoke>
			${CMAKE_BINARY_DIR}/tester.cfg ${CMAKE_CURRENT_BINARY_DIR}/check-split 60
		WORKING_DIRECTORY $<TARGET_FILE_DIR:gemrb_core>
	)
ENDIF()
ENDIF() # NOT SIM_ONLY

# the Valhalla client module's engine side (M5) and its smoke driver, natively and for wasm
ADD_EXECUTABLE(gemrb-valhalla-client-smoke ValhallaClientSmoke.cpp ValhallaClient.cpp ClientPresenter.cpp)
link_client_target(gemrb-valhalla-client-smoke)
TARGET_INCLUDE_DIRECTORIES(gemrb-valhalla-client-smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sim)

IF(NOT SIM_ONLY AND NOT CMAKE_SYSTEM_NAME STREQUAL "WASI" AND UNIX)
	# client.wasm's exports built natively under a scripted host (display size, pointer, frames):
	# the display checks below, and the module's frame profiled natively
	ADD_EXECUTABLE(gemrb-valhalla-client-host ValhallaClientHost.cpp ValhallaClientExports.cpp ClientPresenter.cpp Gfx2dReference.cpp)
	link_client_target(gemrb-valhalla-client-host)
	TARGET_INCLUDE_DIRECTORIES(gemrb-valhalla-client-host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sim)
	IF(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
		ADD_TEST(NAME gemrb-valhalla-client-display
			COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/display-check.sh $<TARGET_FILE:gemrb-sim> $<TARGET_FILE:gemrb-valhalla-smoke>
				$<TARGET_FILE:gemrb-valhalla-client-host>
				${CMAKE_BINARY_DIR}/tester.cfg ${CMAKE_SOURCE_DIR}/platforms/wasm/valhalla/manifest.toml
				${CMAKE_CURRENT_BINARY_DIR}/check-display
			WORKING_DIRECTORY $<TARGET_FILE_DIR:gemrb_core>
		)
		# the same through gfx2d (the host's reference renderer, Gfx2dReference.cpp)
		ADD_TEST(NAME gemrb-valhalla-client-display-gfx2d
			COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/display-check.sh $<TARGET_FILE:gemrb-sim> $<TARGET_FILE:gemrb-valhalla-smoke>
				$<TARGET_FILE:gemrb-valhalla-client-host>
				${CMAKE_BINARY_DIR}/tester.cfg ${CMAKE_SOURCE_DIR}/platforms/wasm/valhalla/manifest.toml
				${CMAKE_CURRENT_BINARY_DIR}/check-display-gfx2d gfx2d
			WORKING_DIRECTORY $<TARGET_FILE_DIR:gemrb_core>
		)
	ENDIF()
ENDIF()

IF(CMAKE_SYSTEM_NAME STREQUAL "WASI" AND VALHALLA_CLIENT)
	# client.wasm: GemRB with its GUI; no main, the Valhalla client imports stay undefined (wasm
	# imports). CPython wants its 8 MiB stack (as its own python.wasm).
	ADD_EXECUTABLE(gemrb-valhalla-client ValhallaClientExports.cpp ClientPresenter.cpp)
	link_client_target(gemrb-valhalla-client -Wl,--whole-archive ${client_plugins} -Wl,--no-whole-archive ${PYTHON_LIBRARIES})
	TARGET_INCLUDE_DIRECTORIES(gemrb-valhalla-client PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sim)
	target_link_options(gemrb-valhalla-client PRIVATE -mexec-model=reactor -z stack-size=8388608
		-Wl,--export=valhalla_init,--export=valhalla_update,--export=valhalla_render)
ENDIF()
