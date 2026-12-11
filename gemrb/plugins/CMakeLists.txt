# SPDX-FileCopyrightText: 2008 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# ADD_GEMRB_PLUGIN appends each static plugin to this cached list: start afresh on every configure
# run, or a reconfigure lists (and links) every plugin twice
SET(plugins "" CACHE INTERNAL "")

IF(SIM_ONLY)
	# what the headless simulation loads (fork/ARCHITECTURE.md, S5): resource importers for rules,
	# creatures, areas and their walkability maps, the effect opcodes, the null drivers. No video,
	# audio decoding, fonts, PNG, movies or GUI scripts. BMPWriter writes the portraits and preview
	# of a save, so a save made headless is a complete save folder.
	FOREACH(plugin
		2DAImporter AREImporter BAMImporter BIFImporter BMPImporter BMPWriter CHUImporter CREImporter
		DLGImporter DirectoryImporter EFFImporter FXOpcodes GAMImporter IDSImporter INIImporter
		ITMImporter IWDOpcodes KEYImporter MUSImporter NullSound NullSource NullVideo PROImporter
		PSTOpcodes SAVImporter SPLImporter STOImporter TISImporter TLKImporter WEDImporter
		WMPImporter ZLibManager)
		ADD_SUBDIRECTORY(${plugin})
	ENDFOREACH()
	SET(sim_plugins ${plugins})
	SET(plugins "" CACHE INTERNAL "")
	IF(VALHALLA_CLIENT)
		# what the client module draws, plays and runs the GUI with (fork/CLIENT.md, M5); only
		# client.wasm links them, the simulation's modules stay as they are
		FOREACH(plugin
			ACMReader BIKPlayer FBVideo GUIScript MixerAudio MOSImporter MVEPlayer OGGReader PLTImporter
			PNGImporter PVRZImporter TTFImporter WAVReader)
			ADD_SUBDIRECTORY(${plugin})
		ENDFOREACH()
	ENDIF()
	SET(client_plugins ${plugins} PARENT_SCOPE)
	SET(plugins ${sim_plugins} CACHE INTERNAL "")
	SET(plugins ${sim_plugins} PARENT_SCOPE)
	RETURN()
ENDIF()

ADD_SUBDIRECTORY( 2DAImporter )
ADD_SUBDIRECTORY( ACMReader )
ADD_SUBDIRECTORY( AREImporter )
ADD_SUBDIRECTORY( BAMImporter )
ADD_SUBDIRECTORY( BIFImporter )
ADD_SUBDIRECTORY( BIKPlayer )
ADD_SUBDIRECTORY( BMPImporter )
ADD_SUBDIRECTORY( BMPWriter )
ADD_SUBDIRECTORY( CHUImporter )
ADD_SUBDIRECTORY( CREImporter )
ADD_SUBDIRECTORY( DLGImporter )
ADD_SUBDIRECTORY( DirectoryImporter )
ADD_SUBDIRECTORY( EFFImporter )
ADD_SUBDIRECTORY( FBVideo )
ADD_SUBDIRECTORY( FXOpcodes )
ADD_SUBDIRECTORY( GAMImporter )
ADD_SUBDIRECTORY( GUIScript )
ADD_SUBDIRECTORY( IDSImporter )
ADD_SUBDIRECTORY( INIImporter )
ADD_SUBDIRECTORY( ITMImporter )
ADD_SUBDIRECTORY( IWDOpcodes )
ADD_SUBDIRECTORY( KEYImporter )
ADD_SUBDIRECTORY( MixerAudio )
ADD_SUBDIRECTORY( MOSImporter )
ADD_SUBDIRECTORY( MUSImporter )
ADD_SUBDIRECTORY( MVEPlayer )
ADD_SUBDIRECTORY( NullSound )
ADD_SUBDIRECTORY( NullSource )
ADD_SUBDIRECTORY( NullVideo )
ADD_SUBDIRECTORY( OGGReader )
ADD_SUBDIRECTORY( OpenALAudio )
ADD_SUBDIRECTORY( PLTImporter )
ADD_SUBDIRECTORY( PNGImporter )
ADD_SUBDIRECTORY( PROImporter )
ADD_SUBDIRECTORY( PVRZImporter )
ADD_SUBDIRECTORY( PSTOpcodes )
ADD_SUBDIRECTORY( SAVImporter )
ADD_SUBDIRECTORY( SDLAudio )
ADD_SUBDIRECTORY( SDLVideo )
ADD_SUBDIRECTORY( SPLImporter )
ADD_SUBDIRECTORY( STOImporter )
ADD_SUBDIRECTORY( TISImporter )
ADD_SUBDIRECTORY( TLKImporter )
ADD_SUBDIRECTORY( TTFImporter )
ADD_SUBDIRECTORY( VLCPlayer )
ADD_SUBDIRECTORY( WAVReader )
ADD_SUBDIRECTORY( WEDImporter )
ADD_SUBDIRECTORY( WMPImporter )
ADD_SUBDIRECTORY( ZLibManager )

if (STATIC_LINK)
	SET(plugins ${plugins} PARENT_SCOPE)
endif (STATIC_LINK)
