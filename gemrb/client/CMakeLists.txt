# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# the client side of the presentation split (fork/CLIENT.md): the link protocol, the client
# world (no engine dependency beyond the view decoders) and the link's server end
ADD_LIBRARY(gemrb_client_link STATIC ClientProtocol.cpp ClientWorld.cpp ClientLink.cpp)
target_compile_definitions(gemrb_client_link PRIVATE _USE_MATH_DEFINES)
TARGET_INCLUDE_DIRECTORIES(gemrb_client_link PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
TARGET_LINK_LIBRARIES(gemrb_client_link gemrb_valhalla)
