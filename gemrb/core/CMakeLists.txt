# SPDX-FileCopyrightText: 2008 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

FILE(GLOB gemrb_core_LIB_SRCS
	Animation.cpp
	AnimationFactory.cpp
	AreaAnimation.cpp
	Audio/Ambient.cpp
	Audio/AmbientMgr.cpp
	Audio/AudioBackend.cpp
	Audio/AudioPlaybackConfig.cpp
	Audio/AudioSettings.cpp
	Audio/MusicLoop.cpp
	Audio/Playback.cpp
	Audio/SpatialMonitor.cpp
	CacheDir.cpp
	Calendar.cpp
	Campaign.cpp
	CharAnimations.cpp
	Command.cpp
	CommandApply.cpp
	CommandCombat5e.cpp
	CommandEffects.cpp
	CommandSpells.cpp
	CommandGame.cpp
	CommandItems.cpp
	CommandPeer.cpp
	Core.cpp
	Debug.cpp
	DetMath.cpp
	Determinism.cpp
	Dialog.cpp
	DialogHandler.cpp
	DisplayMessage.cpp
	Effect.cpp
	EffectQueue.cpp
	Factory.cpp
	FogRenderer.cpp
	FontManager.cpp
	Game.cpp
	GameData.cpp
	Geometry.cpp
	GlobalTimer.cpp
	ImageFactory.cpp
	ImageMgr.cpp
	IniSpawn.cpp
	Interface.cpp
	InterfaceConfig.cpp
	Inventory.cpp
	Item.cpp
	ItemMgr.cpp
	KeyMap.cpp
	Light.cpp
	Logging/Logger.cpp
	Logging/Loggers/Stdio.cpp
	Logging/Logging.cpp
	Map.cpp
	MapReverb.cpp
	MoviePlayer.cpp
	MurmurHash.cpp
	Net/NetMessage.cpp
	Net/NetPlay.cpp
	Net/NetSession.cpp
	Net/NetTransport.cpp
	Palette.cpp
	PalettedImageMgr.cpp
	Particles.cpp
	PathFinder.cpp
	PathFinderScheduler.cpp
	PluginMgr.cpp
	Polygon.cpp
	PresentationEvents.cpp
	Projectile.cpp
	ProjectileServer.cpp
	Region.cpp
	ResourceDesc.cpp
	ResourceManager.cpp
	Rules5e.cpp
	Combat5e.cpp
	Features5e.cpp
	Unique5e.cpp
	TurnBased5e.cpp
	SaveGameAREExtractor.cpp
	SaveGameIterator.cpp
	Chargen5e.cpp
	SessionCharGen.cpp
	SessionAssets.cpp
	SessionLevelUp.cpp
	ScriptEngine.cpp
	ScriptedAnimation.cpp
	SimulationSave.cpp
	SoundMgr.cpp
	Spell.cpp
	Spellbook.cpp
	Sprite2D.cpp
	SpriteCover.cpp
	SrcMgr.cpp
	StateHash.cpp
	Store.cpp
	TileMap.cpp
	TileOverlay.cpp
	TileProps.cpp
	TraversabilityCache.cpp
	VEFObject.cpp
	WorldMap.cpp
	GameScript/Actions.cpp
	GameScript/GSUtils.cpp
	GameScript/GameScript.cpp
	GameScript/Matching.cpp
	GameScript/Objects.cpp
	GameScript/ParseBCS.cpp
	GameScript/ParseText.cpp
	GameScript/Targets.cpp
	GameScript/Triggers.cpp
	GUI/GUIScriptInterface.cpp
	GUI/Button.cpp
	GUI/Console.cpp
	GUI/Control.cpp
	GUI/EventMgr.cpp
	GUI/GUIAnimation.cpp
	GUI/GUIFactory.cpp
	GUI/GameControl.cpp
	GUI/Label.cpp
	GUI/MapControl.cpp
	GUI/Progressbar.cpp
	GUI/ScrollBar.cpp
	GUI/ScrollView.cpp
	GUI/Slider.cpp
	GUI/TextArea.cpp
	GUI/TextEdit.cpp
	GUI/TextSystem/Font.cpp
	GUI/TextSystem/GemMarkup.cpp
	GUI/TextSystem/TextContainer.cpp
	GUI/Tooltip.cpp
	GUI/View.cpp
	GUI/Window.cpp
	GUI/WindowManager.cpp
	GUI/WorldMapControl.cpp
	Input/ControllerBindings.cpp
	Input/ControllerMode.cpp
	Input/HostInput.cpp
	Input/PadNavigation.cpp
	Input/RadialMenu.cpp
	Input/SeatMap.cpp
	RNG.cpp
	Scriptable/Actor.cpp
	Scriptable/CombatInfo.cpp
	Scriptable/Container.cpp
	Scriptable/Door.cpp
	Scriptable/Highlightable.cpp
	Scriptable/InfoPoint.cpp
	Scriptable/Movable.cpp
	Scriptable/OverHeadText.cpp
	Scriptable/Scriptable.cpp
	Scriptable/Selectable.cpp
	Scriptable/PCStatStruct.cpp
	Scriptable/TileObject.cpp
	Archive/BIFArchive.cpp
	Streams/ByteSource.cpp
	Streams/DataStream.cpp
	Streams/FileCache.cpp
	Streams/FileStream.cpp
	Streams/MemoryStream.cpp
	Streams/PosixFile.cpp
	Streams/SlicedStream.cpp
	Strings/UTF8Comparison.cpp
	Strings/String.cpp
	Strings/StringConversion.cpp
	Strings/StringMap.cpp
	System/swab.cpp
	System/VFS.cpp
	Video/Pixels.cpp
	Video/Video.cpp
	)

# WASI preview 1 can neither open sockets nor resolve names: the TCP transport reports an error there
IF(WASI)
	LIST(APPEND gemrb_core_LIB_SRCS Net/SocketTransportNone.cpp)
ELSE()
	LIST(APPEND gemrb_core_LIB_SRCS Net/SocketTransport.cpp)
ENDIF()

IF(SUPPORTS_MEMSTREAM)
	SET(gemrb_core_LIB_SRCS
		${gemrb_core_LIB_SRCS}
		Streams/MappedFileMemoryStream.cpp
	)
ENDIF()

IF(NOT STATIC_LINK)
	SET(gemrb_core_LIB_SRCS
		${gemrb_core_LIB_SRCS}
		PluginLoader.cpp
	)
ENDIF()

IF(WIN32)
	SET(gemrb_core_LIB_SRCS
		${gemrb_core_LIB_SRCS}
		../../platforms/windows/CodepageToIconv.cpp
		../../platforms/windows/CodepageToIconvMap.cpp
		../../platforms/windows/WindowsFile.cpp
	)
ENDIF()

INCLUDE_DIRECTORIES(${Iconv_INCLUDE_DIR} ${ZLIB_INCLUDE_DIR})

if (STATIC_LINK)
	ADD_LIBRARY(gemrb_core STATIC ${gemrb_core_LIB_SRCS})
else (STATIC_LINK)
	ADD_LIBRARY(gemrb_core SHARED ${gemrb_core_LIB_SRCS})
	TARGET_LINK_LIBRARIES(gemrb_core ${CMAKE_DL_LIBS} ${COREFOUNDATION_LIBRARY} ${Iconv_LIBRARY} ${CMAKE_THREAD_LIBS_INIT})
	IF(WIN32)
	  SET_TARGET_PROPERTIES(gemrb_core PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gemrb )
	  INSTALL(TARGETS gemrb_core RUNTIME DESTINATION ${LIB_DIR})
	ELSE(WIN32)
	  INSTALL(TARGETS gemrb_core LIBRARY DESTINATION ${LIB_DIR})
	ENDIF(WIN32)
endif (STATIC_LINK)

# the KEY/BIF readers (Archive/BIFArchive.cpp) inflate compressed BIFs by block
TARGET_LINK_LIBRARIES(gemrb_core ${ZLIB_LIBRARY})

IF(WIN32)
	TARGET_LINK_LIBRARIES(gemrb_core shlwapi ws2_32)
ENDIF()

IF(USE_TRACY)
  TARGET_LINK_LIBRARIES(gemrb_core Tracy)
ENDIF()

target_compile_definitions(gemrb_core PRIVATE _USE_MATH_DEFINES)
# S4 (fork/ARCHITECTURE.md): the simulation needs strict IEEE-754 arithmetic to give the same bits
# on every platform: no fast-math, no FMA contraction (see CONFIGURE_COMPILER), here per target as
# well so that flags added on the command line cannot take it away (target options come last)
IF(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND NOT VITA)
	target_compile_options(gemrb_core PRIVATE -fno-fast-math -ffp-contract=off)
ELSEIF(MSVC)
	target_compile_options(gemrb_core PRIVATE /fp:precise)
ENDIF()
GENERATE_EXPORT_HEADER(gemrb_core BASE_NAME GEM EXPORT_FILE_NAME ../includes/gem-core-export.h CUSTOM_CONTENT_FROM_VARIABLE EXTENDED_EXPORTS)

# make lintian happy
SET_TARGET_PROPERTIES(gemrb_core PROPERTIES
	VERSION "${GEMRB_VERSION}"
	SOVERSION "${GEMRB_VERSION}"
)

IF (APPLE)
	SET_TARGET_PROPERTIES(gemrb_core PROPERTIES
		INSTALL_NAME_DIR ${LIB_DIR}
		LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/gemrb/${PROJECT_NAME}.app/Contents/Frameworks
	)

	IF (BUILD_TESTING)
		ADD_CUSTOM_COMMAND(TARGET gemrb_core POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:gemrb_core> ${CMAKE_BINARY_DIR}/Frameworks/$<TARGET_FILE_NAME:gemrb_core>
		)
	ENDIF()
ENDIF (APPLE)
