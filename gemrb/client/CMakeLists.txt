# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# the client side of the presentation split (fork/CLIENT.md)
# gemrb_client_link: the link protocol, the client world (no engine objects, only the view
# decoders) and the link's server end; tests link it
ADD_LIBRARY(gemrb_client_link STATIC ClientProtocol.cpp ClientWorld.cpp ClientLink.cpp)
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
			${CMAKE_BINARY_DIR}/tester.cfg ${CMAKE_CURRENT_BINARY_DIR}/check 120
		WORKING_DIRECTORY $<TARGET_FILE_DIR:gemrb_core>
	)
ENDIF()
