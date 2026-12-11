# SPDX-FileCopyrightText: 2020 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# MessageWindow.py - scripts and GUI for main (walk) window

###################################################

import GemRB

def EnterGame():
	# the party size and the protagonist mode are the core's (Interface::EnterGame(), gemrb.ini)

	import MessageWindow
	MessageWindow.OnLoad()
	GemRB.GamePause (0, 0)

def GameExpansion():
	pass
