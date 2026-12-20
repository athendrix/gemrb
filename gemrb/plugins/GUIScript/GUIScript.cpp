// SPDX-FileCopyrightText: 2003 Contributors to the GemRB project <https://gemrb.org>
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include "GUIScript.h"

#include "ie_stats.h"

#include "CacheDir.h"
#include "Campaign.h"
#include "CharAnimations.h"
#include "Chargen5e.h"
#include "Command.h"
#include "CommandVerbs.h"
#include "DataFileMgr.h"
#include "DisplayMessage.h"
#include "EffectQueue.h"
#include "Features5e.h"
#include "Game.h"
#include "GameData.h"
#include "ImageMgr.h"
#include "Interface.h"
#include "Item.h"
#include "KeyMap.h"
#include "Map.h"
#include "MusicMgr.h"
#include "Palette.h"
#include "PalettedImageMgr.h"
#include "PluginMgr.h"
#include "PresentationClient.h"
#include "PythonCallbacks.h"
#include "PythonConversions.h"
#include "PythonErrors.h"
#include "RNG.h"
#include "SaveGameIterator.h"
#include "SessionAssets.h"
#include "SessionCharGen.h"
#include "SessionLevelUp.h"
#include "Spell.h"
#include "TileMap.h"
#include "Timer.h"
#include "WorldMap.h"

#include "GUI/Button.h"
#include "GUI/Console.h"
#include "GUI/EventMgr.h"
#include "GUI/GUIScriptInterface.h"
#include "GUI/GameControl.h"
#include "GUI/Label.h"
#include "GUI/MapControl.h"
#include "GUI/ScrollBar.h"
#include "GUI/Slider.h"
#include "GUI/TextArea.h"
#include "GUI/TextEdit.h"
#include "GUI/WindowManager.h"
#include "GUI/WorldMapControl.h"
#include "GameScript/GSUtils.h" //checkvariable
#include "Input/ControllerMode.h"
#include "Input/RadialMenu.h"
#include "Scriptable/Container.h"
#include "Scriptable/Door.h"
#include "Scriptable/InfoPoint.h"
#include "Streams/FileStream.h"
#include "Streams/MemoryStream.h"
#include "System/FileFilters.h"
#include "Video/Video.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <map>

using namespace GemRB;

GUIScript* GemRB::gs = nullptr;

// a shorthand for declaring methods in method table
#define METHOD(name, args) \
	{ \
		#name, GemRB_##name, args, GemRB_##name##__doc \
	}

//bit used in SetCreatureStat to access some fields
#define EXTRASETTINGS 0x1000

using stat_t = Actor::stat_t;
#define IS_SWINGOFFSET 2 // offset to the swing sound columns

static std::vector<SpellDescType> SpecialItems;

//4 action button indices are packed on a single ieDword, there are 32 actions max.
//there are additional fake action buttons
using EventNameType = FixedSizeString<16>;
static std::array<ieDword, 100> GUIAction { ~0U };
static std::array<ieStrRef, GUIAction.size()> GUITooltip;
static std::array<ResRef, GUIAction.size()> GUIResRef;
static std::array<EventNameType, GUIAction.size()> GUIEvent;

static EffectRef fx_learn_spell_ref = { "Spell:Learn", -1 };


#define GET_GAME() \
	Game* game = core->GetGame(); \
	if (!game) { \
		return RuntimeError("No game loaded!\n"); \
	}

#define GET_MAP() \
	Map* map = game->GetCurrentArea(); \
	if (!map) { \
		return RuntimeError("No current area!"); \
	}

#define GET_GAMECONTROL() \
	GameControl* gc = core->GetGameControl(); \
	if (!gc) { \
		return RuntimeError("Can't find GameControl!"); \
	}

#define GET_ACTOR_GLOBAL() \
	Actor* actor; \
	if (globalID > 1000) { \
		actor = game->GetActorByGlobalID(globalID); \
	} else { \
		actor = game->FindPC(globalID); \
	} \
	if (!actor) { \
		return RuntimeError("Actor not found!\n"); \
	}

#define PARSE_ARGS(args, fmt, ...) \
	if (!PyArg_ParseTuple(args, fmt, __VA_ARGS__)) { \
		return nullptr; \
	}

#define ABORT_IF_NULL(thing) \
	if (thing == nullptr) return RuntimeError(#thing " cannot be null.")

#define RETURN_BOOL(boolean) \
	if (boolean) { \
		Py_RETURN_TRUE; \
	} else { \
		Py_RETURN_FALSE; \
	}

const ScriptingRefBase* GUIScript::GetScriptingRef(PyObject* obj) const
{
	if (!obj || obj == Py_None) {
		return nullptr;
	}

	PyObject* attr = PyObject_GetAttrString(obj, "ID");
	if (!attr) {
		RuntimeError("Invalid Scripting reference, must have ID attribute.");
		return nullptr;
	}
	ScriptingId id = (ScriptingId) PyLong_AsUnsignedLongLong(attr);
	Py_DecRef(attr);

	attr = PyObject_GetAttrString(obj, "SCRIPT_GROUP");
	if (!attr) {
		RuntimeError("Invalid Scripting reference, must have SCRIPT_GROUP attribute.");
		return nullptr;
	}

	ScriptingGroup_t group = ASCIIStringFromPy<ScriptingGroup_t>(attr);
	Py_DecRef(attr);

	return ScriptEngine::GetScriptingRef(group, id);
}

template<class RETURN = View>
static RETURN* GetView(PyObject* obj)
{
	auto ref = gs->GetScriptingRef(obj);
	if (!ref) {
		PyErr_Clear();
		return nullptr;
	}
	return ScriptingRefCast<RETURN>(ref);
}

static bool StatIsASkill(unsigned int StatID)
{
	// traps, lore, stealth, lockpicking, pickpocket
	if (StatID >= IE_LORE && StatID <= IE_PICKPOCKET) return true;

	// alchemy, animals, bluff, concentration, diplomacy, intimidate, search, spellcraft, magicdevice
	// NOTE: change if you want to use IE_PROFICIENCYCLUB or IE_EXTRAPROFICIENCY2 etc., as they use the same values
	if (StatID >= IE_ALCHEMY && StatID <= IE_MAGICDEVICE) return true;

	// Hide, Wilderness_Lore
	if (StatID == IE_HIDEINSHADOWS || StatID == IE_TRACKING) return true;

	return false;
}

static int64_t GetCreatureStat(const Actor* actor, unsigned int StatID, int Mod)
{
	//this is a hack, if more PCStats fields are needed, improve it
	if (StatID & EXTRASETTINGS) {
		const auto& ps = actor->PCStats;
		if (!ps) {
			RuntimeError("Creature does not have the PCStats struct!");
			return 0;
		}
		StatID &= 15;
		return ps->ExtraSettings[StatID];
	}
	if (Mod) {
		if (core->HasFeature(GFFlags::RULES_3ED) && StatIsASkill(StatID)) {
			return actor->GetSkill(StatID);
		} else {
			return actor->GetStat(StatID);
		}
	}
	return actor->GetBase(StatID);
}

// Player changes of the game are commands, applied at the start of the next simulation tick
// (fork/ARCHITECTURE.md, S3); the GUI refreshes when they have applied (EF_COMMANDS). Without
// a running game (character generation before the game starts) no tick would apply them, so
// they apply at once.
// A command batch (GemRB.BeginCommandBatch/EndCommandBatch): the player commands in between
// become one Batch command (level-up). Locally they apply one by one at once, so the GUI reads
// their results, and the batch is recorded as applied; networked, the batch is queued.
static bool commandBatchOpen = false;
static std::vector<Command> commandBatch;
static int RunPlayerCommand(Command cmd);

static void SubmitPlayerCommand(Command cmd)
{
	Game* game = core->GetGame();
	if (!game) return;
	if (!core->GetGameControl() || commandBatchOpen) {
		RunPlayerCommand(std::move(cmd));
		return;
	}
	game->SubmitCommand(std::move(cmd));
}

// GUI-synchronous player commands (inventory, spellbook, stores, stats): the GUI reads their
// result at once. They apply at once in a local session and are queued in a networked one,
// where the result is a prediction and the GUI refreshes on EF_COMMANDS (Game::RunCommand,
// CommandQueue::AppliesAtOnce, fork/ARCHITECTURE.md S3). Without a running game (character
// generation) they apply at once, as no tick would.
static int RunPlayerCommand(Command cmd)
{
	Game* game = core->GetGame();
	if (!game) return 0;
	CommandQueue& queue = game->GetCommandQueue();
	int value = 0;
	if (!core->GetGameControl()) {
		cmd.seat = queue.localSeat;
		ApplyCommand(*game, cmd, &value);
		return value;
	}
	if (commandBatchOpen) {
		commandBatch.push_back(cmd);
		if (queue.AppliesAtOnce()) {
			cmd.seat = queue.localSeat;
			cmd.tick = game->RealTime;
			ApplyCommand(*game, cmd, &value);
		} else {
			value = PredictCommand(*game, cmd);
		}
		return value;
	}
	return game->RunCommand(std::move(cmd));
}

static Command ActorCommand(CommandVerb verb, const Actor* actor, int32_t i0 = 0, int32_t i1 = 0, int32_t i2 = 0, int32_t i3 = 0)
{
	Command cmd(verb);
	cmd.actors.push_back(actor->GetGlobalID());
	cmd.ints = { i0, i1, i2, i3 };
	return cmd;
}

// the seat's bag beside the store (CommandVerb::Bag): the server's, shown, in a presentation
// client; else the game's (stores are cached, so it is a lookup)
static Store* RightHandStore()
{
	if (core->GetPresentationClient()) return core->GetPresentedRighthandStore();
	const Game* game = core->GetGame();
	if (!game) return nullptr;
	const Game::OpenBag* bag = game->GetOpenBag(game->GetCommandQueue().localSeat);
	return bag && !bag->inventory ? gamedata->GetStore(bag->store) : nullptr;
}

PyDoc_STRVAR(GemRB_BeginCommandBatch__doc,
	     "===== BeginCommandBatch =====\n\
\n\
**Prototype:** GemRB.BeginCommandBatch ()\n\
\n\
**Description:** Starts collecting the player commands of the following GemRB \n\
calls (SetPlayerStat, LearnSpell, ...) into one composite command, which \n\
EndCommandBatch submits (level-up). In a local game they still apply at once.\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [EndCommandBatch](EndCommandBatch.md)");

static PyObject* GemRB_BeginCommandBatch(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();
	if (commandBatchOpen) {
		return RuntimeError("A command batch is already open!");
	}
	// the commands due by now apply before the batch's parts, as they will on a replay
	if (core->GetGameControl() && game->GetCommandQueue().AppliesAtOnce()) {
		game->GetCommandQueue().FlushDue(*game, game->RealTime);
	}
	commandBatchOpen = true;
	commandBatch.clear();
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_EndCommandBatch__doc,
	     "===== EndCommandBatch =====\n\
\n\
**Prototype:** GemRB.EndCommandBatch ()\n\
\n\
**Description:** Ends a command batch (see BeginCommandBatch) and submits it \n\
as one composite command.\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [BeginCommandBatch](BeginCommandBatch.md)");

static PyObject* GemRB_EndCommandBatch(PyObject* /*self*/, PyObject* /*args*/)
{
	commandBatchOpen = false;
	std::vector<Command> parts = std::move(commandBatch);
	commandBatch.clear();
	Game* game = core->GetGame();
	if (!game || parts.empty()) {
		Py_RETURN_NONE;
	}
	if (!core->GetGameControl()) {
		Py_RETURN_NONE; // applied at once, no tick to record them for
	}
	// a batch's text is limited (4 KiB): split long ones
	CommandQueue& queue = game->GetCommandQueue();
	size_t first = 0;
	while (first < parts.size()) {
		size_t last = first + 1;
		std::vector<uint8_t> bytes = SerializeCommands({ parts.begin() + first, parts.begin() + last });
		while (last < parts.size()) {
			std::vector<uint8_t> more = SerializeCommands({ parts.begin() + first, parts.begin() + last + 1 });
			if (more.size() > 4000) break;
			bytes = std::move(more);
			++last;
		}
		Command batch(CommandVerb::Batch);
		batch.actors = parts[first].actors;
		batch.text.assign(bytes.begin(), bytes.end());
		if (queue.AppliesAtOnce()) {
			queue.StampApplied(std::move(batch), game->RealTime);
		} else {
			game->SubmitCommand(std::move(batch));
		}
		first = last;
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetGameString__doc,
	     "===== GetGameString =====\n\
\n\
**Prototype:** GemRB.GetGameString (Index)\n\
\n\
**Description:** Returns a system variable of string type referenced by Index.\n\
\n\
**Parameters:** Index\n\
  * 0 - returns the loading picture's name (MOS resref)\n\
  * 1 - returns the current area's name (ARE resref)\n\
  * 2 - returns the table name for the text screen (2DA resref)\n\
\n\
**Return value:** string - the referenced system variable\n\
\n\
**See also:** [GetSystemVariable](GetSystemVariable.md), [GetToken](GetToken.md)");

static PyObject* GemRB_GetGameString(PyObject*, PyObject* args)
{
	int Index = -1;
	PARSE_ARGS(args, "i", &Index);

	switch (Index & 0xf0) {
		case 0: //game strings
			const Game* game = core->GetGame();
			if (!game) {
				return PyString_FromString("");
			}
			switch (Index & 15) {
				case 0: // STR_LOADMOS
					return PyString_FromResRef(game->LoadMos);
				case 1: // STR_AREANAME
					return PyString_FromResRef(game->CurrentArea);
				case 2: // STR_TEXTSCREEN
					return PyString_FromResRef(game->TextScreen);
			}
	}

	return nullptr;
}

PyDoc_STRVAR(GemRB_LoadGame__doc,
	     "===== LoadGame =====\n\
\n\
**Prototype:** GemRB.LoadGame (index[, version, local])\n\
\n\
**Description:**\n\
Loads a saved game. This must be done before party creation. \n\
You must set the variable called PlayMode before loading a game (see SetVar). \n\
The game won't be loaded before the current GUIScript function returns!\n\
In a session's client the server loads it for everyone (a command) and sends it \n\
back; local = 1 loads it in this client only (ValhallaJoin.py).\n\
\n\
**Parameters:**\n\
  * index - the saved game's index, -1 means new game.\n\
  * version - optional version to override some buggy default savegame versions\n\
  * local - 1: never send it to a session's server\n\
  * PlayMode (variable) - 0 (single player), 1 (tutorial), 2 (multi player)\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:**\n\
\n\
    GemRB.SetVar ('PlayMode', 0)\n\
    GemRB.LoadGame (-1, 22)\n\
\n\
**See also:** [EnterGame](EnterGame.md), [CreatePlayer](CreatePlayer.md), [SetVar](SetVar.md), [SaveGame](SaveGame.md)\n\
");

// a session client asked its server to load a save: the GUI's EnterGame waits for it
static bool sessionLoadRequested = false;

static PyObject* GemRB_LoadGame(PyObject*, PyObject* args)
{
	PyObject* obj = nullptr;
	int VersionOverride = 0;
	int local = 0;
	if (PyArg_ParseTuple(args, "O|ii", &obj, &VersionOverride, &local)) {
		Holder<SaveGame> save = CObject<SaveGame>(obj);
		PresentationClient* client = core->GetPresentationClient();
		if (save && !local && client) {
			// the server owns the saves (fork/VALHALLA.md, "Saves"): it loads this one for every
			// seat and sends it back, and ValhallaJoin.py loads it here
			Command cmd(CommandVerb::LoadGame);
			cmd.text = save->GetSlotName();
			if (!client->SendSessionCommand(cmd)) {
				Log(ERROR, "GUIScript", "this session cannot load {}", cmd.text);
			}
			sessionLoadRequested = true;
			Py_RETURN_NONE;
		}
		core->SetupLoadGame(save, static_cast<GAMVersion>(VersionOverride));
		Py_RETURN_NONE;
	}
	return nullptr;
}

PyDoc_STRVAR(GemRB_EnterGame__doc,
	     "===== EnterGame =====\n\
\n\
**Prototype:** GemRB.EnterGame ()\n\
\n\
**Description:** Starts new game and enters it. \n\
It destroys all existing windows, and creates a GameControl window as the 0th \n\
window (the GameControl object will be the games 0th control). \n\
You should already have loaded a game using LoadGame(), otherwise the engine \n\
may terminate. The game won't be entered until the execution of the current \n\
script ends, but a LoadGame() may precede EnterGame() in the same function\n\
(SetNextScript too).\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [QuitGame](QuitGame.md), [LoadGame](LoadGame.md), [SetNextScript](SetNextScript.md)");

static PyObject* GemRB_EnterGame(PyObject*, PyObject* /*args*/)
{
	if (sessionLoadRequested) {
		// nothing loaded here yet: the server's save arrives later (see LoadGame)
		sessionLoadRequested = false;
		Py_RETURN_NONE;
	}
	core->QuitFlag |= QF_ENTERGAME;
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_QuitGame__doc,
	     "===== QuitGame =====\n\
\n\
**Prototype:** GemRB.QuitGame ()\n\
\n\
**Description:** Ends the current game session. \n\
To go back to the main screen, you must call SetNextScript. \n\
Automatically unloads all existing windows and resets the window variables\n\
used by HideGUI().\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [EnterGame](EnterGame.md), [Quit](Quit.md), [SetNextScript](SetNextScript.md), [HideGUI](HideGUI.md)\n\
");
static PyObject* GemRB_QuitGame(PyObject*, PyObject* /*args*/)
{
	core->QuitFlag = QF_QUITGAME;
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_TextArea_SetChapterText__doc,
	     "===== TextArea_SetChapterText =====\n\
\n\
**Prototype:** GemRB.SetChapterText (Win, Ctrl, Text)\n\
\n\
**Metaclass Prototype:** SetChapterText (Text)\n\
\n\
**Description:**\n\
Sets up a TextArea for scrolling the chapter text from below the TextArea \n\
to beyond the top.\n\
\n\
**Parameters:** \n\
  * Win - window id\n\
  * Ctrl - textarea id\n\
  * Text - The text to set in the TA\n\
\n\
**Examples:**\n\
\n\
    TextArea = ChapterWindow.GetControl (5)\n\
    TextArea.SetChapterText (text)\n\
\n\
**Return value:** N/A\n\
\n\
**See also:**");

static PyObject* GemRB_TextArea_SetChapterText(PyObject* self, PyObject* args)
{
	PyObject* text = nullptr;
	PARSE_ARGS(args, "OO", &self, &text);

	TextArea* ta = GetView<TextArea>(self);
	ABORT_IF_NULL(ta);

	ta->ClearText();

	// insert enough newlines to push the text offscreen
	auto margins = ta->GetMargins();
	int rowHeight = ta->LineHeight();
	int h = ta->Frame().h - (margins.top + margins.bottom);
	int w = ta->Frame().w - (margins.left + margins.right);
	int newlines = CeilDiv(h, rowHeight);
	ta->AppendText(String(newlines - 1, L'\n'));
	ta->AppendText(PyString_AsStringObj(text));
	// append again (+1 since there may not be a trailing newline) after the chtext so it will scroll out of view
	ta->AppendText(String(newlines + 1, L'\n'));

	ta->SetFlags(View::IgnoreEvents, BitOp::OR);
	int lines = ta->ContentHeight() / rowHeight;
	float heightScale = 12.0f / float(rowHeight); // scale based on text size so smaller text scrolls more slowly
	float widthScale = 640.0f / float(w); // scale based on width to become more slow as we get wider
	float textSpeed = static_cast<float>(gamedata->GetTextSpeed());
	int ticksPerLine = int(11.0f * heightScale * widthScale * textSpeed);
	ta->ScrollToY(-ta->ContentHeight(), lines * ticksPerLine);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetString__doc,
	     "===== GetString =====\n\
\n\
**Prototype:** GemRB.GetString (Strref[, Flags])\n\
\n\
**Description:** Returns string for given strref. Usually, you don't need to \n\
resolve a string before use, as you can use SetText with a strref parameter. \n\
This command lets you alter the string. For example, if you want to add a \n\
level value without a token, you'll need this.\n\
\n\
**Parameters:** \n\
  * Strref - a string reference from the dialog.tlk table\n\
  * Flags - a bitfield:\n\
    * 1   - display strrefs on\n\
    * 2   - play attached sound\n\
    * 4   - speech (stop previous sound)\n\
    * 256 - strref off (overrides cfg)\n\
\n\
**Return value:** A string with resolved tokens.\
\n\
**Examples:**\n\
\n\
     Level = GemRB.GetPlayerStat (pc, IE_LEVEL) # 1 at character generation\n\
     Label.SetText (GemRB.GetString(12137) + str(Level)) \n\
\n\
The above example will display 'Level: 1' in the addressed label.\n\
\n\
**See also:** [Control_SetText](Control_SetText.md)\n\
");

static PyObject* GemRB_GetString(PyObject* /*self*/, PyObject* args)
{
	PyObject* strref = nullptr;
	int flags = 0;
	PARSE_ARGS(args, "O|i", &strref, &flags);

	String text = core->GetString(StrRefFromPy(strref), STRING_FLAGS(flags));
	return PyString_FromStringObj(text);
}

PyDoc_STRVAR(GemRB_GetTextScreen__doc,
	     "===== GetTextScreen =====\n\
\n\
**Prototype:** GemRB.GetTextScreen ()\n\
\n\
**Description:** The serial of the open text screen (chapter text, dream): \n\
DismissTextScreen closes it by that serial.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** int, 0 when none is open\n\
\n\
**See also:** [DismissTextScreen](DismissTextScreen.md)\n\
");

static PyObject* GemRB_GetTextScreen(PyObject* /*self*/, PyObject* /*args*/)
{
	const Game* game = core->GetGame();
	return PyLong_FromLong(game ? long(game->OpenTextScreen()) : 0);
}

PyDoc_STRVAR(GemRB_DismissTextScreen__doc,
	     "===== DismissTextScreen =====\n\
\n\
**Prototype:** GemRB.DismissTextScreen (serial)\n\
\n\
**Description:** Closes the text screen serial (GetTextScreen at its start) \n\
and lifts the pause it made, if it is still the open one: a late or second \n\
Done does nothing (fork/CLIENT.md 8a). A command.\n\
\n\
**Parameters:**\n\
  * serial - the text screen's serial\n\
\n\
**Return value:** N/A\n\
");

static PyObject* GemRB_DismissTextScreen(PyObject* /*self*/, PyObject* args)
{
	int serial = 0;
	PARSE_ARGS(args, "i", &serial);
	if (serial > 0 && core->GetGame()) {
		Command cmd(CommandVerb::DismissTextScreen);
		cmd.ints[0] = serial;
		RunPlayerCommand(cmd);
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetSessionSeats__doc,
	     "===== GetSessionSeats =====\n\
\n\
**Prototype:** GemRB.GetSessionSeats ()\n\
\n\
**Description:** The player seats of a multi-seat session (a Valhalla or \n\
native client; fork/CLIENT.md 10a): this machine's seat and the seats in the \n\
session now. Seat 0 is the host, who commands every party member it has not \n\
handed to another seat.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** None outside a session (single player), else a dict: \n\
'Seat' (this machine's), 'Seats' (a list of the seats in the session, \n\
ascending), 'Host' (True if this machine is the host)\n\
\n\
**See also:** [GetPlayerSeat](GetPlayerSeat.md), [AssignPlayerSeat](AssignPlayerSeat.md)\n\
");

static PyObject* GemRB_GetSessionSeats(PyObject* /*self*/, PyObject* /*args*/)
{
	const Game* game = core->GetGame();
	if (!game || !game->GetCommandQueue().sessionSeats) Py_RETURN_NONE;
	const CommandQueue& queue = game->GetCommandQueue();
	PyObject* seats = PyList_New(0);
	for (uint8_t seat = 0; seat < 16; ++seat) {
		if (!(queue.sessionSeats & (1u << seat))) continue;
		PyObject* n = PyLong_FromLong(seat);
		PyList_Append(seats, n);
		Py_DECREF(n);
	}
	PyObject* dict = PyDict_New();
	PyDict_SetItemString(dict, "Seats", seats);
	Py_DECREF(seats);
	PyObject* own = PyLong_FromLong(queue.sessionSeat);
	PyDict_SetItemString(dict, "Seat", own);
	Py_DECREF(own);
	PyDict_SetItemString(dict, "Host", queue.sessionSeat == Game::HostSeat ? Py_True : Py_False);
	return dict;
}

// --- a new game in a session (fork/VALHALLA.md, "A new game") ------------------------------

static PyObject* SessionText(const std::string& utf8)
{
	return PyUnicode_DecodeUTF8(utf8.data(), Py_ssize_t(utf8.size()), "replace");
}

static void SetDictLong(PyObject* dict, const char* key, long value)
{
	PyObject* n = PyLong_FromLong(value);
	PyDict_SetItemString(dict, key, n);
	Py_DECREF(n);
}

static PyObject* SessionCommand(Command cmd)
{
	PresentationClient* client = core->GetPresentationClient();
	if (!client || !client->GetSessionInfo()) return RuntimeError("not in a session");
	if (!client->SendSessionCommand(cmd)) return RuntimeError("too many session requests at once");
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetSessionInfo__doc,
	     "===== GetSessionInfo =====\n\
\n\
**Prototype:** GemRB.GetSessionInfo ()\n\
\n\
**Description:** What a session client knows of its session's start (the \n\
server's Session events; ValhallaStart.py): its phase, the party, the saves \n\
to continue, this seat's latest ability roll.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** None outside a session or before the server said anything, \n\
else a dict: 'Phase' (0 playing, 1 lobby, 2 character creation), 'Campaign' \n\
(0 none, 1 Shadows of Amn, 2 Throne of Bhaal), 'Seat', 'Host' (True for the \n\
host's seat), 'PartySize', 'PartyMax', 'Owners' and 'Pending' (seat bit \n\
masks), 'HasCharacter' (this seat has a party member or one waiting), \n\
'Saves' (folder names, newest first), 'RollSerial', 'Roll' (6 scores), \n\
'RollStrExtra', 'RollTotal', 'JoinWaiting', 'Rejection', 'Rejections', \n\
'Serial' (the session state's), 'UploadLeft' and 'UploadTotal' (the parts of \n\
this seat's portrait and voice set uploads: SessionOfferPortrait)\n\
\n\
**See also:** [SessionNewGame](SessionNewGame.md), [SessionSubmitCharacter](SessionSubmitCharacter.md)\n\
");

static PyObject* GemRB_GetSessionInfo(PyObject* /*self*/, PyObject* /*args*/)
{
	const PresentationClient* client = core->GetPresentationClient();
	const SessionInfo* info = client ? client->GetSessionInfo() : nullptr;
	if (!info || !info->known) Py_RETURN_NONE;
	PyObject* dict = PyDict_New();
	SetDictLong(dict, "Phase", info->phase);
	SetDictLong(dict, "Campaign", info->campaign);
	SetDictLong(dict, "Seat", info->seat);
	PyDict_SetItemString(dict, "Host", info->seat == info->hostSeat ? Py_True : Py_False);
	SetDictLong(dict, "PartySize", info->partySize);
	SetDictLong(dict, "PartyMax", info->partyMax);
	SetDictLong(dict, "Owners", info->owners);
	SetDictLong(dict, "Pending", info->pendingSeats);
	SetDictLong(dict, "Converted", info->convertedSeats);
	const uint16_t bit = info->seat >= 0 && info->seat < 16 ? uint16_t(1u << info->seat) : 0;
	PyDict_SetItemString(dict, "HasCharacter", ((info->owners | info->pendingSeats) & bit) ? Py_True : Py_False);
	PyObject* saves = PyTuple_New(Py_ssize_t(info->saves.size()));
	for (size_t i = 0; i < info->saves.size(); ++i) {
		PyTuple_SetItem(saves, Py_ssize_t(i), SessionText(info->saves[i])); // steals
	}
	PyDict_SetItemString(dict, "Saves", saves);
	Py_DECREF(saves);
	SetDictLong(dict, "RollSerial", long(info->rollSerial));
	PyObject* roll = PyTuple_New(6);
	for (size_t i = 0; i < 6; ++i) {
		PyTuple_SetItem(roll, Py_ssize_t(i), PyLong_FromLong(info->roll[i]));
	}
	PyDict_SetItemString(dict, "Roll", roll);
	Py_DECREF(roll);
	SetDictLong(dict, "RollStrExtra", info->rollStrExtra);
	SetDictLong(dict, "RollTotal", info->rollTotal);
	PyDict_SetItemString(dict, "JoinWaiting", info->joinWaiting ? Py_True : Py_False);
	PyObject* rejection = SessionText(info->rejection);
	PyDict_SetItemString(dict, "Rejection", rejection);
	Py_DECREF(rejection);
	SetDictLong(dict, "Rejections", long(info->rejections));
	SetDictLong(dict, "Serial", long(info->serial));
	PyObject* value = nullptr;
	SetDictLong(dict, "UploadLeft", long(info->uploadLeft));
	SetDictLong(dict, "UploadTotal", long(info->uploadTotal));
	// this seat's latest import conversion (SessionConvertImport)
	SetDictLong(dict, "ConversionSerial", long(info->conversionSerial));
	SetDictLong(dict, "ConversionKind", info->conversionKind);
	value = SessionText(info->conversionFile);
	PyDict_SetItemString(dict, "ConversionFile", value);
	Py_DECREF(value);
	value = SessionText(info->conversionText);
	PyDict_SetItemString(dict, "ConversionText", value);
	Py_DECREF(value);
	return dict;
}

PyDoc_STRVAR(GemRB_SessionNewGame__doc,
	     "===== SessionNewGame =====\n\
\n\
**Prototype:** GemRB.SessionNewGame (campaign)\n\
\n\
**Description:** The host asks its session's server for a new game of a \n\
campaign; every seat then creates its character.\n\
\n\
**Parameters:**\n\
  * campaign - 0 Shadows of Amn, 1 Throne of Bhaal, 2 Baldur's Gate, \n\
    3 Siege of Dragonspear (the last two on EET or BG:EE)\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_SessionNewGame(PyObject* /*self*/, PyObject* args)
{
	int campaign = 0;
	const char* options = nullptr;
	PARSE_ARGS(args, "i|s", &campaign, &options);
	if (campaign < 0 || campaign > 3) return RuntimeError("unknown campaign");
	Command cmd(CommandVerb::NewGame);
	cmd.ints[0] = campaign;
	// the host's 5e game options, as GetGameOptions5e's text
	if (options) {
		cmd.text = options;
		if (!FifthEditionRules::HostOptions().Decode(cmd.text)) return RuntimeError("invalid 5e game options");
	}
	return SessionCommand(std::move(cmd));
}

PyDoc_STRVAR(GemRB_SessionStartGame__doc,
	     "===== SessionStartGame =====\n\
\n\
**Prototype:** GemRB.SessionStartGame ()\n\
\n\
**Description:** The host starts the session's new game once its \n\
protagonist exists; the other seats may create theirs later.\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_SessionStartGame(PyObject* /*self*/, PyObject* /*args*/)
{
	return SessionCommand(Command(CommandVerb::StartGame));
}

PyDoc_STRVAR(GemRB_SessionContinue__doc,
	     "===== SessionContinue =====\n\
\n\
**Prototype:** GemRB.SessionContinue (folder)\n\
\n\
**Description:** The host asks its session's server to load one of its \n\
saves (GetSessionInfo's 'Saves').\n\
\n\
**Parameters:**\n\
  * folder - the savegame folder's name\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_SessionContinue(PyObject* /*self*/, PyObject* args)
{
	PyObject* folder = nullptr;
	PARSE_ARGS(args, "U", &folder);
	Command cmd(CommandVerb::LoadGame);
	cmd.text = MBStringFromString(PyString_AsStringObj(folder));
	if (cmd.text.empty() || cmd.text.size() > 80) return RuntimeError("bad savegame folder name");
	return SessionCommand(std::move(cmd));
}

PyDoc_STRVAR(GemRB_SessionRollAbilities__doc,
	     "===== SessionRollAbilities =====\n\
\n\
**Prototype:** GemRB.SessionRollAbilities (race, class, kit)\n\
\n\
**Description:** Asks the session's server for an ability roll (GUICG4's \n\
reroll): the server rolls from the simulation's random numbers and keeps the \n\
roll, which GetSessionInfo shows once 'RollSerial' grows.\n\
\n\
**Parameters:**\n\
  * race - the racetext.2da row name\n\
  * class - the classes.2da row name\n\
  * kit - the kitlist.2da row\n\
\n\
**Return value:** the RollSerial the new roll will exceed");

static PyObject* GemRB_SessionRollAbilities(PyObject* /*self*/, PyObject* args)
{
	PyObject* race = nullptr;
	PyObject* cls = nullptr;
	int kit = 0;
	PARSE_ARGS(args, "UUi", &race, &cls, &kit);
	const PresentationClient* client = core->GetPresentationClient();
	const SessionInfo* info = client ? client->GetSessionInfo() : nullptr;
	Command cmd(CommandVerb::RollAbilities);
	cmd.text = MBStringFromString(PyString_AsStringObj(race)) + "," + MBStringFromString(PyString_AsStringObj(cls));
	cmd.ints[0] = kit;
	PyObject* sent = SessionCommand(std::move(cmd));
	if (!sent) return nullptr;
	Py_DECREF(sent);
	return PyLong_FromLong(info ? long(info->rollSerial) : 0);
}

static Actor* SessionPC(int slot)
{
	Game* game = core->GetGame();
	return game ? game->FindPC(unsigned(slot)) : nullptr;
}

PyDoc_STRVAR(GemRB_SessionDescribe__doc,
	     "===== SessionDescribe =====\n\
\n\
**Prototype:** GemRB.SessionDescribe (slot, class)\n\
\n\
**Description:** The character being created in a party slot, as the \n\
CreateCharacter command describes it to a session's server (the \n\
SessionCharGen description, from the actor and the chargen tokens).\n\
\n\
**Parameters:**\n\
  * slot - the party slot\n\
  * class - the classes.2da row name (GUICommon.GetClassRowName)\n\
\n\
**Return value:** the description text");

static PyObject* GemRB_SessionDescribe(PyObject* /*self*/, PyObject* args)
{
	int slot = 0;
	PyObject* cls = nullptr;
	PARSE_ARGS(args, "iU", &slot, &cls);
	const Actor* actor = SessionPC(slot);
	if (!actor) return RuntimeError("no character in that slot");
	SessionCharGen::Description description;
	std::string why;
	if (!SessionCharGen::Describe(*actor, MBStringFromString(PyString_AsStringObj(cls)), description, &why)) return RuntimeError(why);
	return SessionText(SessionCharGen::Encode(description));
}

PyDoc_STRVAR(GemRB_SessionSubmitCharacter__doc,
	     "===== SessionSubmitCharacter =====\n\
\n\
**Prototype:** GemRB.SessionSubmitCharacter (slot, class)\n\
\n\
**Description:** Sends the character made in a party slot of this \n\
client's scratch game to the session's server, which checks it against the \n\
rules and its rolls and makes it for this seat (CharGenEnd.py in a session). \n\
A portrait or voice set this machine has as loose files goes first \n\
(SessionOfferPortrait, SessionOfferVoiceSet; GetSessionInfo's 'UploadLeft').\n\
\n\
**Parameters:**\n\
  * slot - the party slot\n\
  * class - the classes.2da row name\n\
\n\
**Return value:** N/A");

// What this player picked on their own machine (Valhalla's players' own files, SPEC §20.11),
// by the name the session knows it by (SessionAssets: named by content): sent to the server with
// the character that uses it (SessionSubmitCharacter), as loose files are
struct PickedFiles {
	std::map<std::string, std::vector<uint8_t>> characters; // #xxxxxxc -> CHR
	std::map<std::string, std::vector<uint8_t>> portraits; // #xxxxxxl, #xxxxxxs -> BMP
	std::map<std::string, std::map<char, std::vector<uint8_t>>> voiceSets; // #xxxxxx -> clips
};

static PickedFiles& Picked()
{
	static PickedFiles picked;
	return picked;
}

static std::string LowerText(std::string text)
{
	std::transform(text.begin(), text.end(), text.begin(), [](char ch) { return char(std::tolower(uint8_t(ch))); });
	return text;
}

static bool OfferPortrait(const std::string& ref, bool large, std::string& name, std::string* why);
static bool SendUpload(PresentationClient* client, const std::vector<SessionAssets::Chunk>& chunks);
static bool OfferVoiceSet(const std::string& set, std::string& name, std::string* why);

static PyObject* GemRB_SessionSubmitCharacter(PyObject* /*self*/, PyObject* args)
{
	int slot = 0;
	PyObject* cls = nullptr;
	PARSE_ARGS(args, "iU", &slot, &cls);
	const Actor* actor = SessionPC(slot);
	if (!actor) return RuntimeError("no character in that slot");
	SessionCharGen::Description description;
	std::string why;
	if (!SessionCharGen::Describe(*actor, MBStringFromString(PyString_AsStringObj(cls)), description, &why)) return RuntimeError(why);
	// an imported character file the player picked goes first: the server reads its identity from it
	if (SessionAssets::IsCharacterFileName(description.importFrom)) {
		const auto at = Picked().characters.find(LowerText(description.importFrom));
		PresentationClient* client = core->GetPresentationClient();
		if (at == Picked().characters.end() || !client) return RuntimeError("the imported character's file is gone: import it again");
		if (!SendUpload(client, SessionAssets::Chunks(SessionAssets::Kind::CharacterFile, at->second))) return RuntimeError("too much to upload at once");
	}
	// a portrait or voice set only this machine has goes to the server first, by its content's name
	std::string large;
	std::string small;
	std::string sound;
	if (!OfferPortrait(description.portraitLarge.c_str(), true, large, &why) || !OfferPortrait(description.portraitSmall.c_str(), false, small, &why) ||
	    !OfferVoiceSet(description.sound, sound, &why)) {
		return RuntimeError(why);
	}
	description.portraitLarge = ResRef(large);
	description.portraitSmall = ResRef(small);
	description.sound = sound;
	Command cmd(CommandVerb::CreateCharacter);
	cmd.text = SessionCharGen::Encode(description);
	if (cmd.text.size() > MaxCharacterDescription) return RuntimeError("the character's description is too long");
	return SessionCommand(std::move(cmd));
}

PyDoc_STRVAR(GemRB_SessionCreateLocal__doc,
	     "===== SessionCreateLocal =====\n\
\n\
**Prototype:** GemRB.SessionCreateLocal (slot, description, tob[, start])\n\
\n\
**Description:** Makes a described character in a free party slot of the \n\
local game as a session's server does (tests: the server's character next \n\
to the one single player chargen made; it replaces a character in that slot). \n\
It is not checked against the rules.\n\
\n\
**Parameters:**\n\
  * slot - a free party slot\n\
  * description - SessionDescribe's text\n\
  * tob - 1 for a Throne of Bhaal start\n\
  * start - 1: also what the start of the game gives the character \n\
(SessionCharGen::EnterNewGame: the Throne of Bhaal items and innates, the \n\
weapon equipped, a sorcerer's spells charged, the campaign's experience)\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_SessionCreateLocal(PyObject* /*self*/, PyObject* args)
{
	int slot = 0;
	PyObject* text = nullptr;
	int tob = 0;
	int start = 0;
	PARSE_ARGS(args, "iU|ii", &slot, &text, &tob, &start);
	GET_GAME();
	SessionCharGen::Description description;
	std::string why;
	if (!SessionCharGen::Decode(MBStringFromString(PyString_AsStringObj(text)), description, &why)) return RuntimeError(why);
	SessionCharGen::Campaign campaign;
	campaign.tob = tob != 0;
	// a test's helper: it replaces what the slot held
	const int index = game->FindPlayer(unsigned(slot));
	if (index >= 0) {
		Actor* old = game->GetPC(size_t(index), false);
		if (old && old->GetCurrentArea()) old->GetCurrentArea()->RemoveActor(old);
		game->DelPC(unsigned(index), true);
	}
	Actor* actor = SessionCharGen::Create(*game, description, unsigned(slot), campaign, &why);
	if (!actor) return RuntimeError(why);
	if (start) {
		if (campaign.tob && game->Expansion < 5) SessionCharGen::FixToBCharacter(*game, *actor);
		SessionCharGen::FinishCharacter(*game, *actor, campaign);
		SessionCharGen::GrantStartExperience(*game, *actor, campaign);
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SessionCharacterFiles__doc,
	     "===== SessionCharacterFiles =====\n\
\n\
**Prototype:** GemRB.SessionCharacterFiles ()\n\
\n\
**Description:** The characters a session may import: the .chr files of the \n\
game's own characters folder (which the session's server reads too; not the \n\
user's profile), with names of at most 8 letters, digits, _, - or #, and the \n\
player's own files picked or pre-generated in this run (sent with the character).\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** a sorted list of names (without .chr)");

static PyObject* GemRB_SessionCharacterFiles(PyObject* /*self*/, PyObject* /*args*/)
{
	PyObject* list = PyList_New(0);
	for (const std::string& name : SessionCharGen::CharacterFiles()) {
		PyObject* item = SessionText(name);
		PyList_Append(list, item);
		Py_DECREF(item);
	}
	// the player's own files picked or pre-generated in this run (SavePregenerated5e)
	for (const auto& picked : Picked().characters) {
		PyObject* item = SessionText(picked.first);
		PyList_Append(list, item);
		Py_DECREF(item);
	}
	return list;
}

// A player's own files (fork/VALHALLA.md, "Portraits and voice sets"): loose files of the game's
// characters/, portraits/ and sounds/ folders and of the profile's (Valhalla request 29 will add
// the files a player picks); the bytes of the game's archives every machine has need no upload.
static std::vector<path_t> LooseFolders(bool sounds)
{
	std::vector<path_t> out;
	const path_t profile = PathJoin(UserProfilePath(), core->config.GameProfile);
	for (const char* folder : { sounds ? "sounds" : "portraits", "characters" }) {
		out.push_back(PathJoin(core->config.GamePath, folder));
		out.push_back(PathJoin(profile, folder));
	}
	return out;
}

// name (lower case) -> path of the first folder's file with it
static std::map<std::string, path_t> LooseFiles(bool sounds, const std::string& stem, size_t length, const char* ext)
{
	std::map<std::string, path_t> out;
	for (const path_t& folder : LooseFolders(sounds)) {
		DirectoryIterator dir(folder);
		if (!dir) continue;
		dir.SetFlags(DirectoryIterator::Files);
		do {
			std::string file = dir.GetName();
			std::transform(file.begin(), file.end(), file.begin(), [](char ch) { return char(std::tolower(uint8_t(ch))); });
			if (file.size() != length + 4 || file.compare(0, stem.size(), stem) != 0 || file.compare(length, 4, ext) != 0) continue;
			out.emplace(file, PathJoin(folder, dir.GetName()));
		} while (++dir);
	}
	return out;
}

static bool ReadLoose(const path_t& path, size_t max, std::vector<uint8_t>& bytes)
{
	FileStream file;
	if (!file.Open(path) || file.Size() <= 0 || size_t(file.Size()) > max) return false;
	bytes.resize(size_t(file.Size()));
	return file.Read(bytes.data(), bytes.size()) == static_cast<strret_t>(bytes.size());
}

static bool KeepLocal(const std::string& file, const std::vector<uint8_t>& bytes)
{
	std::unique_ptr<DataStream> out { core->GetCache().Create(file) };
	return out && out->Write(bytes.data(), bytes.size()) == static_cast<strret_t>(bytes.size());
}

static bool SendUpload(PresentationClient* client, const std::vector<SessionAssets::Chunk>& chunks)
{
	std::vector<Command> commands;
	for (const SessionAssets::Chunk& chunk : chunks) {
		Command cmd(CommandVerb::CharacterAsset);
		cmd.ints = { chunk.kind, chunk.offset, chunk.total, chunk.clip };
		cmd.text = chunk.bytes;
		commands.push_back(std::move(cmd));
	}
	return !commands.empty() && client->SendSessionUpload(commands);
}

PyDoc_STRVAR(GemRB_SessionOfferPortrait__doc,
	     "===== SessionOfferPortrait =====\n\
\n\
**Prototype:** GemRB.SessionOfferPortrait (ResRef, Large)\n\
\n\
**Description:** In a session, a portrait the player has as a loose file \n\
(the game's or the profile's portraits/ or characters/ folder) goes to the \n\
server in CharacterAsset commands, under the name of its content, which this \n\
client's cache keeps too. Portraits of the game's own archives need nothing.\n\
\n\
**Parameters:**\n\
  * ResRef - the portrait's name\n\
  * Large - 1 the large portrait, 0 the small one\n\
\n\
**Return value:** the name the character's description uses: the upload's \n\
(#xxxxxxl, #xxxxxxs) or ResRef itself; a RuntimeError when the file is no \n\
portrait the server takes (SessionAssets::CheckPortrait)");

// the name a character's description uses for portrait ref (the upload's, or ref); false and why
static bool OfferPortrait(const std::string& ref, bool large, std::string& name, std::string* why)
{
	name = ref;
	PresentationClient* client = core->GetPresentationClient();
	if (!client || !client->GetSessionInfo() || ref.empty() || ref.size() > 8) return true;
	if (SessionAssets::IsPortraitName(ref)) {
		// one the player picked goes now; any other such name the server has already
		const auto at = Picked().portraits.find(LowerText(ref));
		if (at == Picked().portraits.end()) return true;
		if (LowerText(ref).back() != (large ? 'l' : 's')) {
			*why = "a picked portrait in the wrong place";
			return false;
		}
		const SessionAssets::Kind kind = large ? SessionAssets::Kind::LargePortrait : SessionAssets::Kind::SmallPortrait;
		if (!SendUpload(client, SessionAssets::Chunks(kind, at->second))) {
			*why = "too much to upload at once";
			return false;
		}
		name = at->first;
		return true;
	}
	std::string stem = ref;
	std::transform(stem.begin(), stem.end(), stem.begin(), [](char ch) { return char(std::tolower(uint8_t(ch))); });
	const std::map<std::string, path_t> files = LooseFiles(false, stem, stem.size(), ".bmp");
	if (files.empty()) return true;
	std::vector<uint8_t> bytes;
	std::string problem;
	if (!ReadLoose(files.begin()->second, SessionAssets::MaxPortrait, bytes)) {
		*why = "the portrait " + ref + " is over 256 KiB";
		return false;
	}
	if (!SessionAssets::CheckPortrait(bytes.data(), bytes.size(), large, &problem)) {
		*why = "the portrait " + ref + ": " + problem;
		return false;
	}
	const std::string upload = SessionAssets::PortraitName(bytes, large);
	const SessionAssets::Kind kind = large ? SessionAssets::Kind::LargePortrait : SessionAssets::Kind::SmallPortrait;
	if (!KeepLocal(upload + ".bmp", bytes) || !SendUpload(client, SessionAssets::Chunks(kind, bytes))) {
		*why = "too much to upload at once";
		return false;
	}
	name = upload;
	return true;
}

static PyObject* GemRB_SessionOfferPortrait(PyObject* /*self*/, PyObject* args)
{
	const char* ref = nullptr;
	int large = 1;
	PARSE_ARGS(args, "si", &ref, &large);
	std::string name;
	std::string why;
	if (!OfferPortrait(ref, large != 0, name, &why)) return RuntimeError(why);
	return SessionText(name);
}

PyDoc_STRVAR(GemRB_SessionOfferVoiceSet__doc,
	     "===== SessionOfferVoiceSet =====\n\
\n\
**Prototype:** GemRB.SessionOfferVoiceSet (Name)\n\
\n\
**Description:** In a session, a voice set the player has as loose files \n\
(<Name><suffix>.wav in the game's or the profile's sounds/ or characters/ \n\
folder) goes to the server as SessionOfferPortrait's portraits do. The game's \n\
own sets (its archives, lang/<language>/sounds) need nothing.\n\
\n\
**Parameters:**\n\
  * Name - the voice set (at most 7 characters)\n\
\n\
**Return value:** the name the character uses: the upload's (#xxxxxx) or \n\
Name itself; a RuntimeError when a file is no sound the server takes");

static bool OfferVoiceSet(const std::string& set, std::string& name, std::string* why)
{
	name = set;
	PresentationClient* client = core->GetPresentationClient();
	if (!client || !client->GetSessionInfo() || set.empty() || set.size() > 7) return true;
	if (SessionAssets::IsVoiceSetName(set)) {
		// one the player picked goes now; any other such name the server has already
		const auto at = Picked().voiceSets.find(LowerText(set));
		if (at == Picked().voiceSets.end()) return true;
		std::vector<SessionAssets::Chunk> chunks;
		for (const auto& clip : at->second) {
			std::vector<SessionAssets::Chunk> part = SessionAssets::Chunks(SessionAssets::Kind::VoiceClip, clip.second, clip.first, at->second.size());
			chunks.insert(chunks.end(), part.begin(), part.end());
		}
		if (!SendUpload(client, chunks)) {
			*why = "too much to upload at once";
			return false;
		}
		name = at->first;
		return true;
	}
	std::string stem = set;
	std::transform(stem.begin(), stem.end(), stem.begin(), [](char ch) { return char(std::tolower(uint8_t(ch))); });
	std::map<char, std::vector<uint8_t>> clips;
	size_t total = 0;
	for (const auto& file : LooseFiles(true, stem, stem.size() + 1, ".wav")) {
		const char suffix = file.first[stem.size()];
		if (!std::strchr(SessionAssets::ClipSuffixes, suffix) || clips.count(suffix)) continue;
		std::vector<uint8_t> bytes;
		std::string problem;
		if (!ReadLoose(file.second, SessionAssets::MaxClip, bytes)) {
			*why = "the voice set's " + file.first + " is over 192 KiB";
			return false;
		}
		if (!SessionAssets::CheckClip(bytes.data(), bytes.size(), &problem)) {
			*why = "the voice set's " + file.first + ": " + problem;
			return false;
		}
		total += bytes.size();
		if (total > SessionAssets::MaxVoiceSet) {
			*why = "the voice set " + set + " is over 2 MiB";
			return false;
		}
		clips[suffix] = std::move(bytes);
	}
	if (clips.empty()) return true;
	const std::string upload = SessionAssets::VoiceSetName(clips);
	std::vector<SessionAssets::Chunk> chunks;
	for (const auto& clip : clips) {
		if (!KeepLocal(upload + std::string(1, clip.first) + ".wav", clip.second)) {
			*why = "the voice set cannot be kept";
			return false;
		}
		std::vector<SessionAssets::Chunk> part = SessionAssets::Chunks(SessionAssets::Kind::VoiceClip, clip.second, clip.first, clips.size());
		chunks.insert(chunks.end(), part.begin(), part.end());
	}
	if (!SendUpload(client, chunks)) {
		*why = "too much to upload at once";
		return false;
	}
	name = upload;
	return true;
}

static PyObject* GemRB_SessionOfferVoiceSet(PyObject* /*self*/, PyObject* args)
{
	const char* set = nullptr;
	PARSE_ARGS(args, "s", &set);
	std::string name;
	std::string why;
	if (!OfferVoiceSet(set, name, &why)) return RuntimeError(why);
	return SessionText(name);
}

PyDoc_STRVAR(GemRB_SessionExportCharacter__doc,
	     "===== SessionExportCharacter =====\n\
\n\
**Prototype:** GemRB.SessionExportCharacter (globalID, Name)\n\
\n\
**Description:** In a Valhalla session, exports one of this seat's own party \n\
members as Name.chr and its portraits to the player's own device: the host asks \n\
where to keep each file (file_save). The character is the server's copy. The \n\
outcome shows in the message window.\n\
\n\
**Parameters:**\n\
  * globalID - the party member's global ID (or party slot)\n\
  * Name - the file's name (letters, digits, spaces, '-' and '_' are kept)\n\
\n\
**Return value:** None if the export started; a text saying why not; False \n\
outside a session (export with SaveCharacter then)");

static PyObject* GemRB_SessionExportCharacter(PyObject* /*self*/, PyObject* args)
{
	int globalID = 0;
	PyObject* name = nullptr;
	PARSE_ARGS(args, "iO", &globalID, &name);
	PresentationClient* client = core->GetPresentationClient();
	if (!client || !client->GetSessionInfo()) Py_RETURN_FALSE;
	GET_GAME();
	GET_ACTOR_GLOBAL();
	globalID = int(actor->GetGlobalID());
	std::string why;
	const StringView view = PyString_AsStringView(name);
	if (client->ExportCharacter(ieDword(globalID), std::string(view.c_str(), view.length()), &why)) Py_RETURN_NONE;
	return PyString_FromStringObj(why.empty() ? std::string("this game cannot export characters here") : why);
}

PyDoc_STRVAR(GemRB_SessionRequestFile__doc,
	     "===== SessionRequestFile =====\n\
\n\
**Prototype:** GemRB.SessionRequestFile (Kind)\n\
\n\
**Description:** In a Valhalla session, asks the player for a file of \n\
their own (the host shows its file prompt): 'character' a .chr exported \n\
from another game, 'portrait' a picture (.bmp, .png), 'voice' a voice set \n\
as one .zip. SessionPickedFile gives the answer.\n\
\n\
**Parameters:**\n\
  * Kind - 'character', 'portrait' or 'voice'\n\
\n\
**Return value:** True if asked; False where the host takes no such files");

static PyObject* GemRB_SessionRequestFile(PyObject* /*self*/, PyObject* args)
{
	const char* kind = nullptr;
	PARSE_ARGS(args, "s", &kind);
	PresentationClient* client = core->GetPresentationClient();
	const std::string k = kind;
	if (!client || !client->GetSessionInfo() || (k != "character" && k != "portrait" && k != "voice")) Py_RETURN_FALSE;
	if (client->RequestPlayerFile(k)) Py_RETURN_TRUE;
	Py_RETURN_FALSE;
}

// a picture the player picked as this game's portraits: the large one the size of the game's
// own (NOPORTMD/NOPORTLG, BG2:EE's 169x266) and the small one (NOPORTLS/NOPORTSM, 54x84)
static bool PickedPortrait(const std::vector<uint8_t>& bytes, std::string& large, std::string& small, std::string* why)
{
	if (bytes.size() < 8) return (*why = "not a picture"), false;
	const bool png = std::memcmp(bytes.data(), "\x89PNG", 4) == 0;
	if (!png && (bytes[0] != 'B' || bytes[1] != 'M')) return (*why = "not a .bmp or .png picture"), false;
	// images are resources, not importer plugins: the image importer registered for the extension
	ResourceHolder<ImageMgr> image;
	for (const ResourceDesc& desc : PluginMgr::Get()->GetResourceDesc(&ImageMgr::ID)) {
		if (desc.GetExt() != (png ? "png" : "bmp")) continue;
		void* copy = malloc(bytes.size());
		if (!copy) return (*why = "out of memory"), false;
		std::memcpy(copy, bytes.data(), bytes.size());
		image = std::static_pointer_cast<ImageMgr>(desc.Create(new MemoryStream("picked", copy, strpos_t(bytes.size()))));
		break;
	}
	if (!image) return (*why = "the picture cannot be read"), false;
	const Size size = image->GetSize();
	if (size.w <= 0 || size.h <= 0 || size.w > 4096 || size.h > 4096) return (*why = "the picture is larger than 4096x4096"), false;
	Holder<Sprite2D> sprite = image->GetSprite2D();
	if (!sprite) return (*why = "the picture cannot be read"), false;
	std::vector<uint32_t> rgba(size_t(size.w) * size_t(size.h));
	for (int y = 0; y < size.h; ++y) {
		for (int x = 0; x < size.w; ++x) {
			const Color c = sprite->GetPixel(Point(x, y));
			rgba[size_t(y) * size_t(size.w) + size_t(x)] = uint32_t(c.r) | uint32_t(c.g) << 8 | uint32_t(c.b) << 16 | uint32_t(c.a) << 24;
		}
	}
	const auto sizeOf = [](std::initializer_list<const char*> refs, Size fallback) {
		for (const char* ref : refs) {
			auto im = gamedata->GetResourceHolder<ImageMgr>(ResRef(ref), true);
			if (im && im->GetSize().w >= 16 && im->GetSize().h >= 16 && im->GetSize().w <= 512 && im->GetSize().h <= 512) return im->GetSize();
		}
		return fallback;
	};
	const Size largeSize = sizeOf({ "NOPORTMD", "NOPORTLG" }, Size(169, 266));
	Size smallSize = sizeOf({ "NOPORTLS", "NOPORTSM" }, Size(54, 84));
	smallSize.w = std::min(smallSize.w, 128);
	smallSize.h = std::min(smallSize.h, 160);
	const std::vector<uint8_t> largeBmp = SessionAssets::PortraitBmp(rgba, size.w, size.h, std::max(largeSize.w, 64), std::max(largeSize.h, 64));
	const std::vector<uint8_t> smallBmp = SessionAssets::PortraitBmp(rgba, size.w, size.h, smallSize.w, smallSize.h);
	if (!SessionAssets::CheckPortrait(largeBmp.data(), largeBmp.size(), true, why) || !SessionAssets::CheckPortrait(smallBmp.data(), smallBmp.size(), false, why)) return false;
	large = SessionAssets::PortraitName(largeBmp, true);
	small = SessionAssets::PortraitName(smallBmp, false);
	if (!KeepLocal(large + ".bmp", largeBmp) || !KeepLocal(small + ".bmp", smallBmp)) return (*why = "the portrait cannot be kept"), false;
	Picked().portraits[large] = largeBmp;
	Picked().portraits[small] = smallBmp;
	return true;
}

PyDoc_STRVAR(GemRB_SessionPickedFile__doc,
	     "===== SessionPickedFile =====\n\
\n\
**Prototype:** GemRB.SessionPickedFile ()\n\
\n\
**Description:** The answer to SessionRequestFile. A picked file is \n\
checked and kept on this machine under the name of its content; it goes \n\
to the server with the character that uses it (SessionSubmitCharacter), \n\
which checks it again. A character file is imported with \n\
SessionImportCharacter (its 'Character' name); a picture becomes the \n\
game's large and small portraits ('Large', 'Small'); a voice set's clips \n\
become a voice set ('Sound').\n\
\n\
**Return value:** None while the player chooses; else a dict: 'State' \n\
('picked', 'cancelled', 'failed', 'none'), 'Kind', 'FileName' (shown to \n\
this player only), 'Why' (failed), and the names above");

static PyObject* GemRB_SessionPickedFile(PyObject* /*self*/, PyObject* /*args*/)
{
	PresentationClient* client = core->GetPresentationClient();
	PresentationClient::PickedFile file = client ? client->TakePlayerFile() : PresentationClient::PickedFile();
	using State = PresentationClient::PickedFile::State;
	if (file.state == State::Waiting) Py_RETURN_NONE;
	std::string why = file.why;
	std::map<std::string, std::string> names;
	if (file.state == State::Picked) {
		if (file.kind == "character") {
			if (SessionAssets::CheckCharacterFile(file.bytes.data(), file.bytes.size(), &why)) {
				const std::string name = SessionAssets::CharacterFileName(file.bytes);
				Picked().characters[name] = file.bytes;
				names["Character"] = name;
			}
		} else if (file.kind == "portrait") {
			std::string large;
			std::string small;
			if (PickedPortrait(file.bytes, large, small, &why)) {
				names["Large"] = large;
				names["Small"] = small;
			}
		} else if (file.kind == "voice") {
			std::map<char, std::vector<uint8_t>> clips;
			if (SessionAssets::ReadVoiceSetZip(file.bytes, clips, nullptr, &why)) {
				const std::string name = SessionAssets::VoiceSetName(clips);
				bool kept = true;
				for (const auto& clip : clips) {
					kept = kept && KeepLocal(name + std::string(1, clip.first) + ".wav", clip.second);
				}
				if (kept) {
					Picked().voiceSets[name] = std::move(clips);
					names["Sound"] = name;
				} else {
					why = "the voice set cannot be kept";
				}
			}
		}
		if (names.empty()) file.state = State::Failed;
	}
	const char* state = file.state == State::Picked ? "picked" : file.state == State::Cancelled ? "cancelled" :
		file.state == State::Failed                                                         ? "failed" :
												      "none";
	PyObject* dict = PyDict_New();
	const auto set = [dict](const char* key, const std::string& value) {
		PyObject* item = SessionText(value);
		PyDict_SetItemString(dict, key, item);
		Py_DECREF(item);
	};
	set("State", state);
	set("Kind", file.kind);
	set("FileName", file.name);
	set("Why", file.state == State::Failed ? (why.empty() ? std::string("the file cannot be used") : why) : std::string());
	for (const auto& name : names) {
		set(name.first.c_str(), name.second);
	}
	return dict;
}

PyDoc_STRVAR(GemRB_SessionImportCharacter__doc,
	     "===== SessionImportCharacter =====\n\
\n\
**Prototype:** GemRB.SessionImportCharacter (slot, name, tob)\n\
\n\
**Description:** A session's character import (ImportFile.py): reads \n\
characters/<name>.chr of the game folder, checks that its sex, race, class, \n\
kit, alignment and abilities make a legal new character, and makes party slot \n\
slot of the local scratch game the chargen base creature with them (the \n\
campaign's starting experience and levels), its colours and sound set. The \n\
player then picks skills, proficiencies and spells as for a new character; \n\
the description names the file (the ValhallaImport token), and the server \n\
compares it with its own copy.\n\
\n\
**Parameters:**\n\
  * slot - the party slot\n\
  * name - a name of SessionCharacterFiles\n\
  * tob - 1 for a Throne of Bhaal game\n\
  * converted - 1: the server's conversion of the file (SessionConvertImport) \n\
    instead of its own race, kit, scores and background\n\
\n\
**Return value:** a dict: 'Name', 'SmallPortrait', 'LargePortrait' (empty \n\
if the game has no such portraits), 'Sound' (the voice set, empty for none)");

PyDoc_STRVAR(GemRB_IsConverted5e__doc,
	     "===== IsConverted5e =====\n\
\n\
**Prototype:** GemRB.IsConverted5e (globalID)\n\
\n\
**Description:** Whether a character was converted from one made elsewhere \n\
(SessionConvertImport) when it joined: the record and the lobby say so.\n\
\n\
**Return value:** bool");

static PyObject* GemRB_IsConverted5e(PyObject* /*self*/, PyObject* args)
{
	int globalID = 0;
	PARSE_ARGS(args, "i", &globalID);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	return PyBool_FromLong(SessionCharGen::IsConverted(*actor));
}

PyDoc_STRVAR(GemRB_SessionConvertImport__doc,
	     "===== SessionConvertImport =====\n\
\n\
**Prototype:** GemRB.SessionConvertImport (name)\n\
\n\
**Description:** Asks the session's server to convert a character file to \n\
this 5e game's rules (docs/import-conversion.md): GetSessionInfo shows its \n\
answer once 'ConversionSerial' grows: 'ConversionKind' 0 converted \n\
('ConversionText' the preview), 1 the file needs no conversion, 2 refused \n\
('ConversionText' why).\n\
\n\
**Parameters:**\n\
  * name - a name of SessionCharacterFiles, or of a file the player picked\n\
\n\
**Return value:** the ConversionSerial the answer will exceed");

static PyObject* GemRB_SessionConvertImport(PyObject* /*self*/, PyObject* args)
{
	PyObject* pyName = nullptr;
	PARSE_ARGS(args, "U", &pyName);
	const PresentationClient* client = core->GetPresentationClient();
	const SessionInfo* info = client ? client->GetSessionInfo() : nullptr;
	Command cmd(CommandVerb::ConvertImport);
	cmd.text = MBStringFromString(PyString_AsStringObj(pyName));
	if (!SessionCharGen::ValidImportName(cmd.text)) return RuntimeError("bad character file name");
	// a file the player picked goes first: the server converts the bytes it received, never the client's reading
	if (SessionAssets::IsCharacterFileName(cmd.text)) {
		const auto at = Picked().characters.find(LowerText(cmd.text));
		PresentationClient* sender = core->GetPresentationClient();
		if (at == Picked().characters.end() || !sender) return RuntimeError("the character's file is gone: pick it again");
		if (!SendUpload(sender, SessionAssets::Chunks(SessionAssets::Kind::CharacterFile, at->second))) return RuntimeError("too much to upload at once");
	}
	PyObject* sent = SessionCommand(std::move(cmd));
	if (!sent) return nullptr;
	Py_DECREF(sent);
	return PyLong_FromLong(info ? long(info->conversionSerial) : 0);
}

static PyObject* GemRB_SessionImportCharacter(PyObject* /*self*/, PyObject* args)
{
	int slot = 0;
	PyObject* pyName = nullptr;
	int tob = 0;
	int converted = 0;
	PARSE_ARGS(args, "iU|ii", &slot, &pyName, &tob, &converted);
	GET_GAME();
	const std::string name = MBStringFromString(PyString_AsStringObj(pyName));
	SessionCharGen::Description identity;
	SessionCharGen::Campaign campaign;
	campaign.tob = tob != 0;
	std::string why;
	// a file the player picked (SessionPickedFile), or one of the game's characters folder
	const auto picked = Picked().characters.find(LowerText(name));
	const std::vector<uint8_t>* bytes = picked == Picked().characters.end() ? nullptr : &picked->second;
	if (!SessionCharGen::ReadCharacterFile(name, identity, &why, bytes)) return RuntimeError(why);
	if (converted) {
		// the server's conversion of this file (SessionConvertImport): its race, kit, scores and background
		const PresentationClient* client = core->GetPresentationClient();
		const SessionInfo* info = client ? client->GetSessionInfo() : nullptr;
		if (!info || info->conversionKind != 0 || LowerText(info->conversionFile) != LowerText(name)) return RuntimeError("no conversion of this character arrived");
		identity.race = info->conversionRace;
		identity.kit = info->conversionKit;
		identity.abilities = info->conversionScores;
		identity.strExtra = info->conversionStrExtra;
		if (!Chargen5e::ParseChoice(info->conversionBackground, identity.background, &why)) return RuntimeError(why);
		identity.converted = true;
	}
	if (!SessionCharGen::ValidateIdentity(identity, campaign, &why)) return RuntimeError(why);
	if (!SessionCharGen::PrepareImport(*game, identity, unsigned(slot), campaign, &why)) return RuntimeError(why);
	core->GetTokenDictionary()["ValhallaConverted"] = StringFromUtf8(converted ? "1" : "");
	PyObject* dict = PyDict_New();
	PyObject* value = SessionText(identity.name);
	PyDict_SetItemString(dict, "Name", value);
	Py_DECREF(value);
	value = SessionText(identity.portraitSmall.c_str());
	PyDict_SetItemString(dict, "SmallPortrait", value);
	Py_DECREF(value);
	value = SessionText(identity.portraitLarge.c_str());
	PyDict_SetItemString(dict, "LargePortrait", value);
	Py_DECREF(value);
	value = SessionText(identity.sound);
	PyDict_SetItemString(dict, "Sound", value);
	Py_DECREF(value);
	return dict;
}

PyDoc_STRVAR(GemRB_SessionLevelUp__doc,
	     "===== SessionLevelUp =====\n\
\n\
**Prototype:** GemRB.SessionLevelUp (globalID, profs, skills)\n\
\n\
**Description:** Levels a character up with the simulation's rules \n\
(SessionLevelUp: hit points, THAC0, saves, lore, levels, spell slots, priest \n\
spells worked out as LevelUp.py does): a command, which in a session goes to \n\
the server and opens the level-up's batch (the spells and HLAs picked follow). \n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor\n\
  * profs - {weapprof.2da row: new stars} of the proficiencies raised\n\
  * skills - {skills.2da row name: points spent}\n\
\n\
**Return value:** 1 when applied at once, 0 otherwise (or queued)");

static PyObject* GemRB_SessionLevelUp(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PyObject* profs = nullptr;
	PyObject* skills = nullptr;
	PARSE_ARGS(args, "iOO", &globalID, &profs, &skills);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	if (!PyDict_Check(profs) || !PyDict_Check(skills)) return RuntimeError("SessionLevelUp: two dicts expected");
	SessionLevelUp::Choices choices;
	PyObject* key = nullptr;
	PyObject* value = nullptr;
	Py_ssize_t pos = 0;
	while (PyDict_Next(profs, &pos, &key, &value)) {
		choices.profs.emplace_back(int(PyLong_AsLong(key)), int(PyLong_AsLong(value)));
	}
	pos = 0;
	while (PyDict_Next(skills, &pos, &key, &value)) {
		const int points = int(PyLong_AsLong(value));
		if (!PyUnicode_Check(key)) return RuntimeError("SessionLevelUp: skill names are text");
		if (points > 0) choices.skills.emplace_back(MBStringFromString(PyString_AsStringObj(key)), points);
	}
	if (PyErr_Occurred()) return nullptr;
	std::sort(choices.profs.begin(), choices.profs.end());
	std::sort(choices.skills.begin(), choices.skills.end());
	Command cmd = ActorCommand(CommandVerb::LevelUp, actor);
	cmd.text = SessionLevelUp::Encode(choices);
	return PyLong_FromLong(RunPlayerCommand(std::move(cmd)));
}

PyDoc_STRVAR(GemRB_SessionLevelUpInfo__doc,
	     "===== SessionLevelUpInfo =====\n\
\n\
**Prototype:** GemRB.SessionLevelUpInfo (globalID)\n\
\n\
**Description:** What SessionLevelUp works out for the character now, before \n\
its hit point roll: the levels, the HLAs, proficiency and skill points to \n\
spend and the saving throws, THAC0 and lore after it.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor\n\
\n\
**Return value:** a dict (Levels, LevelDiffs, HLACount, ProfPoints, \n\
SkillPoints, Saves, Thac0, Lore), or None if it can't level up so");

static PyObject* GemRB_SessionLevelUpInfo(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	SessionLevelUp::Offer offer;
	SessionLevelUp::Preview preview;
	if (!SessionLevelUp::Offered(*actor, offer, nullptr) || !SessionLevelUp::PreviewOf(*actor, preview, nullptr)) Py_RETURN_NONE;
	PyObject* dict = PyDict_New();
	auto set = [dict](const char* name, PyObject* item) {
		PyDict_SetItemString(dict, name, item);
		Py_DECREF(item);
	};
	set("Levels", Py_BuildValue("(iii)", offer.levels[0], offer.levels[1], offer.levels[2]));
	set("LevelDiffs", Py_BuildValue("(iii)", offer.diffs[0], offer.diffs[1], offer.diffs[2]));
	set("HLACount", PyLong_FromLong(offer.hlaCount));
	set("ProfPoints", PyLong_FromLong(offer.profPoints));
	set("SkillPoints", PyLong_FromLong(offer.skillPoints));
	set("Saves", Py_BuildValue("(lllll)", preview.saves[0], preview.saves[1], preview.saves[2], preview.saves[3], preview.saves[4]));
	set("Thac0", PyLong_FromLong(preview.thac0));
	set("Lore", PyLong_FromLong(preview.lore));
	return dict;
}

PyDoc_STRVAR(GemRB_SessionHold__doc,
	     "===== SessionHold =====\n\
\n\
**Prototype:** GemRB.SessionHold (hold)\n\
\n\
**Description:** While held, the game a session's server sends waits (the \n\
start screen and character creation stay up); releasing it loads one that \n\
came meanwhile (ValhallaJoin.py).\n\
\n\
**Parameters:**\n\
  * hold - 0 to release\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_SessionHold(PyObject* /*self*/, PyObject* args)
{
	int hold = 0;
	PARSE_ARGS(args, "i", &hold);
	if (PresentationClient* client = core->GetPresentationClient()) client->HoldJoin(hold != 0);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetPlayerSeat__doc,
	     "===== GetPlayerSeat =====\n\
\n\
**Prototype:** GemRB.GetPlayerSeat (partyID)\n\
\n\
**Description:** The seat commanding a party member: 0 (the host) unless the \n\
host handed it to another seat (AssignPlayerSeat).\n\
\n\
**Parameters:**\n\
  * partyID - party ID or global ID of the actor\n\
\n\
**Return value:** int\n\
");

static PyObject* GemRB_GetPlayerSeat(PyObject* /*self*/, PyObject* args)
{
	int globalID = 0;
	PARSE_ARGS(args, "i", &globalID);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	return PyLong_FromLong(game->SeatOf(actor));
}

PyDoc_STRVAR(GemRB_AssignPlayerSeat__doc,
	     "===== AssignPlayerSeat =====\n\
\n\
**Prototype:** GemRB.AssignPlayerSeat (partyID, seat)\n\
\n\
**Description:** The host hands a party member to a seat (0: back to the \n\
host). A command (AssignSeat), refused from every seat but the host's; the \n\
portraits show the change when it has applied.\n\
\n\
**Parameters:**\n\
  * partyID - party ID or global ID of the party member\n\
  * seat - the seat (0 the host)\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetSessionSeats](GetSessionSeats.md)\n\
");

static PyObject* GemRB_AssignPlayerSeat(PyObject* /*self*/, PyObject* args)
{
	int globalID = 0;
	int seat = 0;
	PARSE_ARGS(args, "ii", &globalID, &seat);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	if (seat < 0 || seat >= Game::MaxSeats || !actor->InParty) return RuntimeError("No such seat or party member!\n");
	Command cmd(CommandVerb::AssignSeat);
	cmd.actors.push_back(actor->GetGlobalID());
	cmd.ints[0] = seat;
	SubmitPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetSeatPermissions__doc,
	     "===== GetSeatPermissions =====\n\
\n\
**Prototype:** GemRB.GetSeatPermissions (seat)\n\
\n\
**Description:** What a seat may do in a session (fork/CLIENT.md 10b), as \n\
SeatPermission bits: 1 spend the party's gold in stores, 2 move the party to \n\
another area, 4 start conversations, 8 view other seats' characters' sheets, \n\
16 pause, 32 level up and change its own characters, 64 move the items of \n\
other seats' characters. The host's seat (0) has them all.\n\
\n\
**Parameters:**\n\
  * seat - the seat (0 the host)\n\
\n\
**Return value:** int\n\
\n\
**See also:** [SetSeatPermissions](SetSeatPermissions.md)\n\
");

static PyObject* GemRB_GetSeatPermissions(PyObject* /*self*/, PyObject* args)
{
	int seat = 0;
	PARSE_ARGS(args, "i", &seat);
	GET_GAME();
	if (seat < 0 || seat >= Game::MaxSeats) return RuntimeError("No such seat!\n");
	return PyLong_FromLong(game->SeatPermissions(uint8_t(seat)));
}

PyDoc_STRVAR(GemRB_SetSeatPermissions__doc,
	     "===== SetSeatPermissions =====\n\
\n\
**Prototype:** GemRB.SetSeatPermissions (seat, bits)\n\
\n\
**Description:** The host sets what a player's seat may do (see \n\
GetSeatPermissions). A command (SetPermissions), refused from every seat but \n\
the host's and for the host's own seat; it shows once it has applied.\n\
\n\
**Parameters:**\n\
  * seat - a player's seat (1 or more)\n\
  * bits - the SeatPermission bits\n\
\n\
**Return value:** N/A\n\
");

static PyObject* GemRB_SetSeatPermissions(PyObject* /*self*/, PyObject* args)
{
	int seat = 0;
	int bits = 0;
	PARSE_ARGS(args, "ii", &seat, &bits);
	GET_GAME();
	if (seat <= 0 || seat >= Game::MaxSeats || bits < 0 || bits > int(SeatPermission::All)) return RuntimeError("No such seat or permissions!\n");
	Command cmd(CommandVerb::SetPermissions);
	cmd.ints[0] = seat;
	cmd.ints[1] = bits;
	SubmitPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_EndCutSceneMode__doc,
	     "===== EndCutSceneMode =====\n\
\n\
**Prototype:** GemRB.EndCutSceneMode ()\n\
\n\
**Description:** Exits the CutScene Mode. It is similar to the gamescript \n\
command of the same name. It gives back the cursor and shows the game GUI \n\
windows hidden by the CutSceneMode() gamescript action. \n\
This is mainly a debugging command.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** N/A\n\
");

static PyObject* GemRB_EndCutSceneMode(PyObject* /*self*/, PyObject* /*args*/)
{
	// a command, host only in a session (fork/CLIENT.md §10); at once in a local game, and
	// without a game (the death window of a game being torn down) as before
	if (core->GetGame()) {
		RunPlayerCommand(Command(CommandVerb::EndCutScene));
	} else {
		core->SetCutSceneMode(false);
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_LoadWindow__doc,
	     "===== LoadWindow =====\n\
\n\
**Prototype:** GemRB.LoadWindow (WindowID, windowPack[, position])\n\
\n\
**Description:** Returns a Window. You must call LoadWindowPack before using \n\
this command. The window won't be displayed. If LoadWindowPack() set nonzero \n\
natural screen size with Width and Height parameters, the loaded window is \n\
then moved by (screen size - winpack size) / 2\n\
\n\
**Parameters:**\n\
  * a window ID, see the .chu file specification\n\
  * windowPack: which window pack (.chu) to take the window from\n\
  * position: where to place it on screen (defaults to WINDOW_CENTER, see GUIDefines.py)\n\
\n\
**Return value:** GWindow\n\
\n\
**See also:** [LoadWindowPack](LoadWindowPack.md), [Window_GetControl](Window_GetControl.md), [Window_ShowModal](Window_ShowModal.md)");

static PyObject* GemRB_LoadWindow(PyObject* /*self*/, PyObject* args)
{
	int WindowID = -1;
	Window::WindowPosition pos = Window::PosCentered;
	char* ref = nullptr;
	PARSE_ARGS(args, "is|i", &WindowID, &ref, &pos);

	Window* win = core->GetWindowManager()->LoadWindow(WindowID, ScriptingGroup_t(ref), pos);
	ABORT_IF_NULL(win);
	win->SetFlags(Window::AlphaChannel, BitOp::OR);
	return gs->ConstructObjectForScriptable(win->GetScriptingRef());
}

PyDoc_STRVAR(GemRB_EnableCheatKeys__doc,
	     "===== EnableCheatKeys =====\n\
\n\
**Prototype:** GemRB.EnableCheatKeys (flag)\n\
\n\
**Description:** Turns the debug keys on or off. \n\
They are currently turned on by default.\n\
\n\
**Parameters:** flag - boolean\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** GameControl.cpp for actual cheat key functions");

static PyObject* GemRB_EnableCheatKeys(PyObject* /*self*/, PyObject* args)
{
	int Flag = core->CheatEnabled();
	PARSE_ARGS(args, "i", &Flag);
	core->EnableCheatKeys(Flag);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_LoadTable__doc,
	     "===== LoadTable =====\n\
\n\
**Prototype:** GemRB.LoadTable (2DAResRef[, ignore_error=0, silent=0])\n\
\n\
**Description:** Loads a 2DA Table. In case it was already loaded, it \n\
will return the table's existing reference (won't load it again).\n\
\n\
**Parameters:** \n\
  * 2DAResRef    - the table's name (.2da resref)\n\
  * ignore_error - boolean, if set, handle missing files gracefully\n\
  * silent - boolean, if set, don't print lookup messages\n\
\n\
**Return value:** GTable\n\
\n\
**See also:** [UnloadTable](UnloadTable.md), [LoadSymbol](LoadSymbol.md)");

static PyObject* GemRB_LoadTable(PyObject* /*self*/, PyObject* args)
{
	PyObject* tablename = nullptr;
	int noerror = 0;
	int silent = 0;
	PARSE_ARGS(args, "O|ii", &tablename, &noerror, &silent);

	auto tab = gamedata->LoadTable(ResRefFromPy(tablename), silent > 0);
	if (tab == nullptr) {
		if (noerror) {
			Py_RETURN_NONE;
		} else {
			return RuntimeError("Can't find resource");
		}
	}

	return PyObject_FromHolder<TableMgr>(std::move(tab));
}

PyDoc_STRVAR(GemRB_Table_GetValue__doc,
	     "===== Table_GetValue =====\n\
\n\
**Prototype:** GemRB.GetTableValue (TableIndex, RowIndex/RowString, ColIndex/ColString, Type)\n\
\n\
**Metaclass Prototype:** GetValue (RowIndex/RowString, ColIndex/ColString[, Type])\n\
\n\
**Description:** Returns a field of a 2DA Table. The row and column indices \n\
must be of same type (either string or numeric), the return value will be \n\
of the same type, unless Type is specified and different.\n\
\n\
**Parameters:**\n\
  * TableIndex - returned by a previous LoadTable command.\n\
  * RowIndex, ColIndex - numeric row/column indices\n\
  * RowString, ColString - the row/column names as written in the 2da file\n\
  * Type - forces a specific return type (GUIDefines.py)\n\
    * -1 - default\n\
    * GTV_STR 0 - string\n\
    * GTV_INT 1 - int\n\
    * GTV_STAT 2 - stat symbol (translated to numeric - value of stat)\n\
    * GTV_REF 3 - string reference (expanded to string)\n\
\n\
**Return value:** numeric or string, based on the indices or Type. If\n\
both the row and column parameters are None, the default table value.\n\
\n\
**Examples:**\n\
\n\
RumourTable = GemRB.LoadTable ('donarumr')\n\
RumourFactor = RumourTable.GetValue ('RUMORRATE', 'VALUE', GTV_INT)\n\
RumourDefault = RumourTable.GetValue (None, None)\n\
\n\
**See also:** [GetSymbolValue](GetSymbolValue.md), [Table_FindValue](Table_FindValue.md), [LoadTable](LoadTable.md)");

static PyObject* GemRB_Table_GetValue(PyObject* self, PyObject* args)
{
	PyObject* row = nullptr;
	PyObject* col = nullptr;
	int type = -1;
	PARSE_ARGS(args, "OOO|i", &self, &row, &col, &type);

	AutoTable tm = CObject<TableMgr, std::shared_ptr>(self);
	ABORT_IF_NULL(tm);

	if (row != Py_None && col != Py_None && !PyObject_TypeCheck(row, Py_TYPE(col))) {
		return AttributeError("RowIndex/RowString and ColIndex/ColString must be the same type.");
	}

	auto GetIndex = [&tm](PyObject* obj, bool isRow) -> TableMgr::index_t {
		if (PyUnicode_Check(obj)) {
			if (isRow) {
				return tm->GetRowIndex(PyString_AsStringView(obj));
			}
			return tm->GetColumnIndex(PyString_AsStringView(obj));
		} else if (PyLong_Check(obj)) {
			return static_cast<TableMgr::index_t>(PyLong_AsLong(obj));
		}
		return -1; // will read default value
	};

	TableMgr::index_t rowIdx = GetIndex(row, true);
	TableMgr::index_t colIdx = GetIndex(col, false);

	std::string ret = tm->QueryField(rowIdx, colIdx);

	switch (type) {
		case 0: // string
			return PyString_FromStringObj(ret);
		case 2:
			return PyLong_FromLong(core->TranslateStat(ret));
		default:
			long val;
			bool valid = valid_signednumber(ret.c_str(), val);
			if (type == 3) {
				String str = core->GetString(ieStrRef(val));
				return PyString_FromStringObj(str);
			}
			if (valid || type == 1) {
				return PyLong_FromLong(val);
			}
			// else return string
			return PyString_FromStringObj(ret);
	}
}

PyDoc_STRVAR(GemRB_Table_FindValue__doc,
	     "===== Table_FindValue =====\n\
\n\
**Prototype:** GemRB.FindTableValue (TableIndex, ColumnIndex, Value[, StartRow])\n\
\n\
**Metaclass Prototype:** FindValue (ColumnIndex, Value[, StartRow])\n\
\n\
**Description:** Returns the first row index of a field value in a 2DA \n\
Table. If StartRow is omitted, the search starts from the beginning.\n\
\n\
**Parameters:**\n\
  * TableIndex - integer, returned by a previous LoadTable command.\n\
  * Column - index or name of the column in which to look for value.\n\
  * Value - value to find in the table\n\
  * StartRow - integer, starting row (offset)\n\
\n\
**Return value:** numeric, None if the value isn't to be found\n\
\n\
**See also:** [LoadTable](LoadTable.md), [Table_GetValue](Table_GetValue.md)");

static PyObject* GemRB_Table_FindValue(PyObject* self, PyObject* args)
{
	int col;
	int start = 0;
	long Value;
	PyObject* colname = nullptr;
	PyObject* strvalue = nullptr;

	if (!PyArg_ParseTuple(args, "Oil|i", &self, &col, &Value, &start)) {
		col = -1;
		if (!PyArg_ParseTuple(args, "OOl|i", &self, &colname, &Value, &start)) {
			col = -2;
			PARSE_ARGS(args, "OOO|i", &self, &colname, &strvalue, &start);
		}
		PyErr_Clear(); //clearing the exception
	}

	AutoTable tm = CObject<TableMgr, std::shared_ptr>(self);
	ABORT_IF_NULL(tm);

	TableMgr::index_t val = TableMgr::npos;
	if (col == -1) {
		val = tm->FindTableValue(PyString_AsStringView(colname), Value, start);
	} else if (col == -2) {
		val = tm->FindTableValue(PyString_AsStringView(colname), PyString_AsStringView(strvalue), start);
	} else {
		val = tm->FindTableValue(col, Value, start);
	}

	if (val == TableMgr::npos) {
		Py_RETURN_NONE;
	}
	return PyLong_FromLong(val);
}

PyDoc_STRVAR(GemRB_Table_GetRowIndex__doc,
	     "===== Table_GetRowIndex =====\n\
\n\
**Prototype:** GemRB.GetTableRowIndex (TableIndex, RowName)\n\
\n\
**Metaclass Prototype:** GetRowIndex (RowName)\n\
\n\
**Description:** Returns the index of a row in a 2DA Table.\n\
\n\
**Parameters:**\n\
  * TableIndex - returned by a previous LoadTable command.\n\
  * RowName - a row label\n\
\n\
**Return value:** numeric, None if row doesn't exist\n\
\n\
**See also:** [LoadTable](LoadTable.md)");

static PyObject* GemRB_Table_GetRowIndex(PyObject* self, PyObject* args)
{
	PyObject* rowname;
	PARSE_ARGS(args, "OO", &self, &rowname);

	AutoTable tm = CObject<TableMgr, std::shared_ptr>(self);
	ABORT_IF_NULL(tm);

	TableMgr::index_t row = tm->GetRowIndex(PyString_AsStringView(rowname));
	if (row == TableMgr::npos) {
		Py_RETURN_NONE;
	}
	return PyLong_FromLong(row);
}

PyDoc_STRVAR(GemRB_Table_GetRowName__doc,
	     "===== Table_GetRowName =====\n\
\n\
**Prototype:** GemRB.GetTableRowName (TableIndex, RowIndex)\n\
\n\
**Metaclass Prototype:** GetRowName (RowIndex)\n\
\n\
**Description:** Returns the name of a Row in a 2DA Table.\n\
\n\
**Parameters:**\n\
  * TableIndex - returned by a previous LoadTable command.\n\
  * RowIndex - the numeric index of the row.\n\
\n\
**Return value:** string\n\
\n\
**See also:** [LoadTable](LoadTable.md), [Table_GetColumnName](Table_GetColumnName.md)");

static PyObject* GemRB_Table_GetRowName(PyObject* self, PyObject* args)
{
	int row;
	PARSE_ARGS(args, "Oi", &self, &row);

	AutoTable tm = CObject<TableMgr, std::shared_ptr>(self);
	ABORT_IF_NULL(tm);

	const std::string& str = tm->GetRowName(row);
	return PyString_FromStringObj(str);
}

PyDoc_STRVAR(GemRB_Table_GetColumnIndex__doc,
	     "===== Table_GetColumnIndex =====\n\
\n\
**Prototype:** GemRB.GetTableColumnIndex (TableIndex, ColumnName)\n\
\n\
**Metaclass Prototype:** GetColumnIndex (ColumnName)\n\
\n\
**Description:** Returns the index of a column in a 2DA Table.\n\
\n\
**Parameters:**\n\
  * TableIndex - returned by a previous LoadTable command.\n\
  * ColumnName - a column label\n\
\n\
**Return value:** numeric, None if column doesn't exist\n\
\n\
**See also:** [LoadTable](LoadTable.md), [Table_GetRowIndex](Table_GetRowIndex.md)");

static PyObject* GemRB_Table_GetColumnIndex(PyObject* self, PyObject* args)
{
	PyObject* colname;
	PARSE_ARGS(args, "OO", &self, &colname);

	AutoTable tm = CObject<TableMgr, std::shared_ptr>(self);
	ABORT_IF_NULL(tm);

	TableMgr::index_t col = tm->GetColumnIndex(PyString_AsStringView(colname));
	if (col == TableMgr::npos) {
		Py_RETURN_NONE;
	}
	return PyLong_FromLong(col);
}

PyDoc_STRVAR(GemRB_Table_GetColumnName__doc,
	     "===== Table_GetColumnName =====\n\
\n\
**Prototype:** GemRB.GetTableColumnName (TableIndex, ColumnIndex)\n\
\n\
**Metaclass Prototype:** GetColumnName (ColumnIndex)\n\
\n\
**Description:** Returns the name of a Column in a 2DA Table.\n\
\n\
**Parameters:**\n\
  * TableIndex - returned by a previous LoadTable command.\n\
  * ColumnIndex - the numeric index of the column.\n\
\n\
**Return value:** string\n\
\n\
**See also:** [LoadTable](LoadTable.md), [Table_GetRowName](Table_GetRowName.md)");

static PyObject* GemRB_Table_GetColumnName(PyObject* self, PyObject* args)
{
	int col;
	PARSE_ARGS(args, "Oi", &self, &col);

	AutoTable tm = CObject<TableMgr, std::shared_ptr>(self);
	ABORT_IF_NULL(tm);

	const char* str = tm->GetColumnName(col).c_str();
	ABORT_IF_NULL(str);

	return PyString_FromString(str);
}

PyDoc_STRVAR(GemRB_Table_GetRowCount__doc,
	     "===== Table_GetRowCount =====\n\
\n\
**Prototype:** GemRB.GetTableRowCount (TableIndex)\n\
\n\
**Metaclass Prototype:** GetRowCount ()\n\
\n\
**Description:** Returns the number of rows in a 2DA Table.\n\
\n\
**Parameters:** TableIndex - returned by a previous LoadTable command.\n\
\n\
**Return value:** numeric\n\
\n\
**See also:** [LoadTable](LoadTable.md), [Table_GetColumnCount](Table_GetColumnCount.md)");

static PyObject* GemRB_Table_GetRowCount(PyObject* self, PyObject* args)
{
	PARSE_ARGS(args, "O", &self);

	AutoTable tm = CObject<TableMgr, std::shared_ptr>(self);
	ABORT_IF_NULL(tm);

	return PyLong_FromLong(tm->GetRowCount());
}

PyDoc_STRVAR(GemRB_Table_GetColumnCount__doc,
	     "===== Table_GetColumnCount =====\n\
\n\
**Prototype:** GemRB.GetTableColumnCount (TableIndex[, Row])\n\
\n\
**Metaclass Prototype:** GetColumnCount ([Row])\n\
\n\
**Description:** Returns the column count of the specified row in a 2DA Table.\n\
\n\
**Parameters:**\n\
  * TableIndex - returned by a previous LoadTable command.\n\
  * Row        - the row of the table, if omitted, defaults to 0\n\
\n\
**Return value:** numeric\n\
\n\
**See also:** [LoadTable](LoadTable.md), [Table_GetRowCount](Table_GetRowCount.md)");

static PyObject* GemRB_Table_GetColumnCount(PyObject* self, PyObject* args)
{
	int row = 0;
	PARSE_ARGS(args, "O|i", &self, &row);

	AutoTable tm = CObject<TableMgr, std::shared_ptr>(self);
	ABORT_IF_NULL(tm);

	return PyLong_FromLong(tm->GetColumnCount(row));
}

PyDoc_STRVAR(GemRB_LoadSymbol__doc,
	     "===== LoadSymbol =====\n\
\n\
**Prototype:** GemRB.LoadSymbol (IDSResRef)\n\
\n\
**Description:** Loads a IDS Symbol List. In case it was already loaded, \n\
it will return the list's existing reference (won't load it again).\n\
\n\
**Parameters:**\n\
  * IDSResRef - the symbol list's name (.ids resref)\n\
\n\
**Return value:** GSymbol object, None if loading failed\n\
\n\
**See also:** [UnloadSymbol](UnloadSymbol.md)\n\
");

static PyObject* GemRB_LoadSymbol(PyObject* /*self*/, PyObject* args)
{
	PyObject* string = nullptr;
	PARSE_ARGS(args, "O", &string);

	int ind = core->LoadSymbol(ResRefFromPy(string));
	if (ind == -1) {
		Py_RETURN_NONE;
	}

	return gs->ConstructObject("Symbol", ind);
}

PyDoc_STRVAR(GemRB_Symbol_GetValue__doc,
	     "===== GetSymbolValue =====\n\
\n\
**Prototype:** GemRB.GetSymbolValue (GSymbol, StringVal|IntVal)\n\
\n\
**Metaclass Prototype:** GetValue (StringVal|IntVal)\n\
\n\
**Description:** Returns a field of a IDS Symbol Table.\n\
\n\
**Parameters:**\n\
  * GSymbol - returned by a previous LoadSymbol command\n\
  * StringVal - name of the symbol to resolve (first column of .ids file)\n\
  * IntVal - value of the symbol to find (second column of .ids file)\n\
\n\
**Return value:**\n\
  * numeric, if the symbol's name was given (the value of the symbol)\n\
  * string, if the value of the symbol was given (the symbol's name)\n\
\n\
**Examples:**\n\
\n\
    align = GemRB.GetPlayerStat (pc, IE_ALIGNMENT)\n\
    ss = GemRB.LoadSymbol ('ALIGN')\n\
    sym = GemRB.GetSymbolValue (ss, align)\n\
\n\
The above example will find the symbolic name of the player's alignment.\n\
\n\
**See also:** [LoadSymbol](LoadSymbol.md), [Table_GetValue](Table_GetValue.md)");

static PyObject* GemRB_Symbol_GetValue(PyObject* self, PyObject* args)
{
	PyObject* sym;

	PARSE_ARGS(args, "OO", &self, &sym);

	auto sm = GetSymbols(self);

	if (!sm) {
		return AttributeError("No such symbols");
	}

	if (PyObject_TypeCheck(sym, &PyUnicode_Type)) {
		long val = sm->GetValue(PyString_AsStringView(sym));
		return PyLong_FromLong(val);
	}
	if (PyObject_TypeCheck(sym, &PyLong_Type)) {
		int symi = static_cast<int>(PyLong_AsLong(sym));
		return PyString_FromStringView(sm->GetValue(symi));
	}

	return RuntimeError("Invalid ags");
}

PyDoc_STRVAR(GemRB_View_AddSubview__doc,
	     "===== View_AddSubview =====\n\
\n\
**Prototype:** View_AddSubview (GView, subview [,siblingView=None, id=-1])\n\
\n\
**Metaclass Prototype:** AddSubview (subview[, siblingView=None, id=-1])\n\
\n\
**Description:** Adds a view to a new superview in front of siblingView (or the back if None), removing it from its previous superview (if any).\n\
\n\
**Parameters:**\n\
  * GView - the control's (superview's) reference\n\
  * subview - View to add\n\
  * siblingView - View to add\n\
  * id - assign this numeric ID to the new view (useful if it's already taken)\n\
\n\
**Examples:**\n\
\n\
    RaceWindow.AddSubview (ScrollBarControl)\n\
\n\
**Return value:** the new View");

static PyObject* GemRB_View_AddSubview(PyObject* self, PyObject* args)
{
	PyObject* pySubview = nullptr;
	PyObject* pySiblingView = Py_None;
	PyObject* pyid = nullptr; // if we were moving a view from one window to another we may need to pass this to avoid conflicts
	PARSE_ARGS(args, "OO|OO", &self, &pySubview, &pySiblingView, &pyid);

	ScriptingId id = pyid ? (ScriptingId) PyLong_AsUnsignedLongLong(pyid) : ScriptingId(-1);

	const ViewScriptingRef* ref = dynamic_cast<const ViewScriptingRef*>(gs->GetScriptingRef(pySubview));
	assert(ref);

	View* superView = GetView<View>(self);
	View* subView = ref->GetObject();
	const View* siblingView = GetView<View>(pySiblingView);
	if (superView && subView) {
		PyObject* attr = PyObject_GetAttrString(pySubview, "SCRIPT_GROUP");

		const Window* oldwin = subView->GetWindow();
		superView->AddSubviewInFrontOfView(subView, siblingView);

		const ControlScriptingRef* cref = dynamic_cast<const ControlScriptingRef*>(ref);

		ScriptingGroup_t grp = ASCIIStringFromPy<ScriptingGroup_t>(attr);
		if (cref == nullptr) {
			// plain old view
			if (id != ScriptingId(-1)) {
				const ViewScriptingRef* newref = subView->AssignScriptingRef(id, "VIEW");
				return gs->ConstructObjectForScriptable(newref);
			}
			// return the ref we already have
			Py_IncRef(pySubview);
			return pySubview;
		} else if (grp == "__DEL__") {
			if (id == ScriptingId(-1)) {
				return RuntimeError("Cannot add deleted view without a valid id parameter.");
			}
			// replace the ref with a new one and return it
			const ControlScriptingRef* newref = RegisterScriptableControl(static_cast<Control*>(subView), id, cref);
			return gs->ConstructObjectForScriptable(newref);
		} else if (!oldwin || id != ScriptingId(-1)) {
			// create a new reference and return it
			ScriptingId sid = (id == ScriptingId(-1)) ? cref->Id : id;
			const ControlScriptingRef* newref = RegisterScriptableControl(static_cast<Control*>(subView), sid);
			return gs->ConstructObjectForScriptable(newref);
		} else {
			// return the ref we already have
			Py_IncRef(pySubview);
			return pySubview;
		}
	}

	return AttributeError("Invalid view parameters.");
}

PyDoc_STRVAR(GemRB_View_AddAlias__doc,
	     "===== View_AddAlias =====\n\
\n\
**Prototype:** View_AddAlias (GView, AliasGroup[, AliasID, Overwrite])\n\
\n\
**Metaclass Prototype:** AddAlias (AliasGroup[, AliasID, Overwrite])\n\
\n\
**Description:** Adds an additional entry to the Scripting engine under\n\
AliasGroup with AliasID and binds it to the view, optionally\n\
overwriting an existing entry.\n\
\n\
**Parameters:**\n\
  * GView - the control's reference\n\
  * AliasGroup - View group\n\
  * AliasID - force to this alias numeric ID\n\
  * Overwrite - overwrite any existing alias\n\
\n\
**Examples:**\n\
\n\
    PortraitWindow.AddAlias ('HIDE_CUT', 3)\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_View_AddAlias(PyObject* self, PyObject* args)
{
	char* cstr = nullptr;
	// default to the lowest valid value (since its optional and we often only want 1 control per alias)
	// the exception being for creating groups such as the GAMEGUI windows for quickly hiding/showing the entire group
	ScriptingId controlId = 0;
	int overwrite = false;
	PARSE_ARGS(args, "Os|li", &self, &cstr, &controlId, &overwrite);

	const ScriptingGroup_t group = ScriptingGroup_t(cstr);
	View* view = GetView<View>(self);
	ABORT_IF_NULL(view);
	if (overwrite) {
		const ViewScriptingRef* delref = static_cast<const ViewScriptingRef*>(ScriptEngine::GetScriptingRef(group, controlId));
		if (delref) {
			delref = delref->GetObject()->RemoveScriptingRef(delref);
			ABORT_IF_NULL(delref);
		}
	}
	const ViewScriptingRef* ref = view->AssignScriptingRef(controlId, group);
	ABORT_IF_NULL(ref);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetView__doc,
	     "===== GetView =====\n\
\n\
**Prototype:** GetView (GView[, ID])\n\
\n\
**Metaclass Prototype:** /\n\
\n\
**Description:** Lookup view from either a window or from an alias.\n\
**Parameters:**\n\
  * GView - the window's reference or a string with the alias\n\
  * ID - look for a view with a specific numeric ID\n\
\n\
**Examples:**\n\
\n\
    GemRB.GetView ('ACTWIN')\n\
\n\
**Return value:** View");

static PyObject* GemRB_GetView(PyObject* /*self*/, PyObject* args)
{
	PyObject* pyid = nullptr;
	PyObject* lookup = nullptr;
	PARSE_ARGS(args, "O|O", &lookup, &pyid);

	// for convenience we allow an alias to default to the lowest valid id
	// the typical use case is typically wanting to specify a string name for a single control
	ScriptingId id = 0;
	if (pyid && pyid != Py_None) {
		id = PyLong_AsUnsignedLong(pyid);
		if (PyErr_Occurred()) {
			return nullptr;
		}
	}

	const View* view = nullptr;
	if (PyUnicode_Check(lookup)) {
		const ScriptingGroup_t group = ASCIIStringFromPy<ScriptingGroup_t>(lookup);
		view = ScriptingRefCast<View>(ScriptEngine::GetScriptingRef(group, id));
	} else {
		const Window* win = GetView<Window>(lookup);
		if (win) {
			view = GetControl(id, win);
		}
	}

	if (view) {
		// return retView->GetScriptingRef() so that Python objects compare correctly (instead of returning the alias ref)
		return gs->ConstructObjectForScriptable(view->GetScriptingRef());
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Scrollable_Scroll__doc,
	     "===== Scrollable_Scroll =====\n\
\n\
**Prototype:** Scrollable_Scroll (GView, x, y[, relative])\n\
\n\
**Metaclass Prototype:** Scroll (x, y[, relative])\n\
\n\
**Description:** Scrolls a scrollable View.\n\
\n\
**Parameters:**\n\
  * GView - the control's reference\n\
  * x - x coordinate of point to scroll to\n\
  * y - y coordinate of point to scroll to\n\
  * relative - optional, set if you don't want an absolute scroll\n\
\n\
**Examples:**\n\
\n\
    WorldMapControl.Scroll (0, 0, False)\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_Scrollable_Scroll(PyObject* self, PyObject* args)
{
	int relative = 0;
	Point p;
	PARSE_ARGS(args, "Oii|i", &self, &p.x, &p.y, &relative);

	View* view = GetView(self);
	View::Scrollable* scroller = dynamic_cast<View::Scrollable*>(view);
	ABORT_IF_NULL(scroller);

	if (relative) {
		scroller->ScrollDelta(p);
	} else {
		scroller->ScrollTo(p);
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Control_SetColor__doc,
	     "===== Control_SetColor =====\n\
\n\
**Metaclass Prototype:** SetColor (Color[, Index])\n\
\n\
**Description:** Set the control's desired text color as a rgb dict.\n\
Specifics depend on control type:\n\
  * text area: set the text color corresponding to the index, which is from GUIDefines:\n\
    * TA_COLOR_NORMAL: text color\n\
    * TA_COLOR_INITIALS: color of the artful initial\n\
    * TA_COLOR_BACKGROUND: text background color\n\
    * TA_COLOR_OPTIONS: color of pick-one selection options\n\
    * TA_COLOR_HOVER: color of options on hover\n\
    * TA_COLOR_SELECTED: color of the selected option\n\
  * button: set the text color (same as passing TA_COLOR_NORMAL)\n\
    * TA_COLOR_BACKGROUND: text background color (only for fonts that have background enabled in fonts.2da)\n\
  * label: set the text color and enable color mode (black background by default)\n\
\n\
**Parameters:**\n\
  * Color - Python dictionary of r,g,b,a color values\n\
  * Index - the COLOR_TYPE\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_Control_SetColor(PyObject* self, PyObject* args)
{
	PyObject* pyColor;
	TextArea::COLOR_TYPE colorType = TextArea::COLOR_NORMAL;
	PARSE_ARGS(args, "OO|i", &self, &pyColor, &colorType);

	const Control* ctrl = GetView<Control>(self);
	ABORT_IF_NULL(ctrl);
	const Color color = ColorFromPy(pyColor);

	if (ctrl->ControlType == IE_GUI_BUTTON) {
		Button* button = GetView<Button>(self);
		button->SetTextColor(color, colorType == TextArea::COLOR_BACKGROUND);
	} else if (ctrl->ControlType == IE_GUI_LABEL) {
		Label* label = GetView<Label>(self);
		label->SetColors(color, ColorBlack);
		label->SetFlags(Label::UseColor, BitOp::OR);
	} else if (ctrl->ControlType == IE_GUI_TEXTAREA) {
		TextArea* textArea = GetView<TextArea>(self);
		textArea->SetColor(color, colorType);
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Control_QueryText__doc,
	     "===== Control_QueryText =====\n\
 \n\
**Metaclass Prototype:** QueryText ()\n\
 \n\
 **Description:** Returns the Text of a TextEdit/TextArea/Label control. \n\
 In case of a TextArea, it will return the selected row, not the entire \n\
 textarea.\n\
 \n\
 **Parameters:** N/A\n\
 \n\
 **Return value:** string, may be empty\n\
 \n\
**Examples:**\n\
\n\
    Name = NameField.QueryText ()\n\
    GemRB.SetToken ('CHARNAME', Name)\n\
\n\
The above example retrieves the character's name typed into the TextEdit control and stores it in a Token (a string variable accessible to gamescripts, the engine core and to the guiscripts too).\n\
\n\
    GemRB.SetToken ('VoiceSet', TextAreaControl.QueryText ())\n\
\n\
The above example sets the VoiceSet token to the value of the selected string in a TextArea control. Later this voiceset could be stored in the character sheet.\n\
\n\
 **See also:** [Control_SetText](Control_SetText.md), [SetToken](SetToken.md)");

static PyObject* GemRB_Control_QueryText(PyObject* self, PyObject* args)
{
	PARSE_ARGS(args, "O", &self);
	const Control* ctrl = GetView<Control>(self);
	ABORT_IF_NULL(ctrl);

	return PyString_FromStringObj(ctrl->QueryText());
}

PyDoc_STRVAR(GemRB_TextEdit_SetBufferLength__doc,
	     "===== TextEdit_SetBufferLength =====\n\
\n\
**Metaclass Prototype:** SetBufferLength (Length)\n\
\n\
**Description:**  Sets the maximum text length of a TextEdit control. It \n\
cannot be more than 65535.\n\
\n\
**Parameters:**\n\
  * Length - the maximum text length\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_TextEdit_SetBufferLength(PyObject* self, PyObject* args)
{
	int length;
	PARSE_ARGS(args, "Oi", &self, &length);

	TextEdit* te = GetView<TextEdit>(self);
	ABORT_IF_NULL(te);

	te->SetBufferLength(length);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Control_SetText__doc,
	     "===== Control_SetText =====\n\
\n\
**Metaclass Prototype:** SetText (String|Strref)\n\
\n\
**Description:** Sets the Text of a control in a Window. In case of \n\
strrefs, any tokens contained by the string will be resolved. (For \n\
example the substring '<CHARNAME>' will be replaced by the 'CHARNAME' \n\
token.) -1 is a special Strref, it will be resolved to the name/version \n\
of the running engine.\n\
\n\
**Parameters:**\n\
  * String - an arbitrary string\n\
  * Strref - a string index from the dialog.tlk table.\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Control_QueryText](Control_QueryText.md), [DisplayString](DisplayString.md), [Window_GetControl](Window_GetControl.md)");

static PyObject* GemRB_Control_SetText(PyObject* self, PyObject* args)
{
	PyObject* str;
	PARSE_ARGS(args, "OO", &self, &str);

	Control* ctrl = GetView<Control>(self);
	if (!ctrl) {
		return RuntimeError("Invalid Control");
	}

	if (PyObject_TypeCheck(str, &PyLong_Type)) { // strref
		ieStrRef StrRef = StrRefFromPy(str);
		ctrl->SetText(core->GetString(StrRef));
	} else if (str == Py_None) {
		// clear the text
		ctrl->SetText(u"");
	} else if (PyObject_TypeCheck(str, &PyByteArray_Type)) { // state font
		static const EncodingStruct enc { "ISO-8859-1", false, false, false }; // ISO-8859-1 is extended ASCII, which we need for state fonts
		const char* tmp = PyByteArray_AS_STRING(str);
		ctrl->SetText(StringFromEncodedView(StringView(tmp), enc));
	} else { // string value of the object
		ctrl->SetText(PyString_AsStringObj(str));
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_TextArea_Append__doc,
	     "===== TextArea_Append =====\n\
\n\
**Metaclass Prototype:** Append (String|Strref [, Row[, Flag]])\n\
\n\
**Description:** Appends the Text to the TextArea Control in the Window. \n\
If row is specified, it can also append text to existing rows.\n\
\n\
**Parameters:**\n\
  * String - literal text, it could have embedded colour codes\n\
  * Strref - a string index from the dialog.tlk table.\n\
  * Row - the row of text to add the text to, if omitted, the text will be added (in a new row) after the last row.\n\
  * Flag - the flags for QueryText (if strref resolution is used)\n\
    * 1 - strrefs displayed (even if not enabled by default)\n\
    * 2 - sound (plays the associated sound)\n\
    * 4 - speech (works only with if sound was set)\n\
    * 256 - strrefs not displayed (even if allowed by default)\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Control_SetText](Control_SetText.md), [Control_QueryText](Control_QueryText.md)");

static PyObject* GemRB_TextArea_Append(PyObject* self, PyObject* args)
{
	PyObject* pystr;
	ieDword flags = 0;
	PARSE_ARGS(args, "OO|i", &self, &pystr, &flags);

	TextArea* ta = GetView<TextArea>(self);
	ABORT_IF_NULL(ta);

	if (PyObject_TypeCheck(pystr, &PyUnicode_Type)) {
		ta->AppendText(PyString_AsStringObj(pystr));
	} else if (PyObject_TypeCheck(pystr, &PyLong_Type)) {
		ta->AppendText(core->GetString(StrRefFromPy(pystr), STRING_FLAGS(flags)));
	}

	Py_RETURN_NONE;
}

static inline void SetViewTooltipFromRef(View* view, ieStrRef ref)
{
	String string = core->GetString(ref);
	if (view) {
		view->SetTooltip(string);
	}
}

PyDoc_STRVAR(GemRB_View_SetTooltip__doc,
	     "===== Control_SetTooltip =====\n\
\n\
**Prototype:** GemRB.SetTooltip (GView, String|Strref[, Function])\n\
\n\
**Metaclass Prototype:** SetTooltip (String|Strref[, Function])\n\
\n\
**Description:** Sets view's tooltip. Any view may have a tooltip.\n\
\n\
The tooltip's visual properties must be set in the gemrb.ini file:\n\
  * TooltipFont - Font used to display tooltips\n\
  * TooltipBack - Sprite displayed behind the tooltip text, if any\n\
  * TooltipMargin - Space between tooltip text and sides of TooltipBack (x2)\n\
\n\
**Parameters:**\n\
  * GView - the view's reference\n\
  * String - an arbitrary string\n\
  * Strref - a string index from the dialog.tlk table.\n\
  * Function - (optional) function key to prepend\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Control_SetText](Control_SetText.md)");

static PyObject* GemRB_View_SetTooltip(PyObject* self, PyObject* args)
{
	PyObject* str;
	PARSE_ARGS(args, "OO", &self, &str);

	View* view = GetView<View>(self);
	if (!view) {
		return RuntimeError("Cannot find view!");
	}

	if (PyObject_TypeCheck(str, &PyUnicode_Type)) {
		view->SetTooltip(PyString_AsStringObj(str));
	} else {
		ieStrRef StrRef = StrRefFromPy(str);
		SetViewTooltipFromRef(view, StrRef);
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Window_Focus__doc,
	     "===== Window_Focus =====\n\
\n\
**Metaclass Prototype:** Focus ([GView])\n\
\n\
**Description:** Brings window to front and makes it visible if it is not already.\n\
Optionally pass a subview to also make that the focused view of the window..\n\
\n\
**Parameters:**\n\
  * GView - the view to focus\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_Window_Focus(PyObject* self, PyObject* args)
{
	PyObject* pyview = nullptr;
	PARSE_ARGS(args, "O|O", &self, &pyview);

	Window* win = GetView<Window>(self);
	ABORT_IF_NULL(win);

	if (pyview) {
		View* view = GetView<View>(pyview);
		if (view && view->GetWindow() != win) {
			return RuntimeError("View must be a subview of the window!");
		}
		win->SetFocused(view);
	} else {
		win->Focus();
	}

	Py_RETURN_NONE;
}

//useful only for ToB and HoW, sets masterscript/worldmap name
PyDoc_STRVAR(GemRB_SetMasterScript__doc,
	     "===== SetMasterScript =====\n\
\n\
**Prototype:** GemRB.SetMasterScript (ScriptResRef, WMPResRef[, WMPResRef2])\n\
\n\
**Description:** Sets the worldmap and master script names. This function \n\
 is required if you want to alter the worldmap or the master script \n\
 (simulating the ToB or HoW expansions).\n\
\n\
**Parameters:** \n\
  * ScriptResRef - the name of the master script (.bcs resref). \n\
  * WMPResRef    - the name of the worldmap (.wmp resref).\n\
  * WMPResRef2   - the name of the extra worldmap (optional).\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [LoadGame](LoadGame.md)\n\
");

static PyObject* GemRB_SetMasterScript(PyObject* /*self*/, PyObject* args)
{
	PyObject* script = nullptr;
	PyObject* worldmap1 = nullptr;
	PyObject* worldmap2 = nullptr;
	PARSE_ARGS(args, "OO|O", &script, &worldmap1, &worldmap2);

	core->GlobalScript = ResRefFromPy(script);
	core->WorldMapName[0] = ResRefFromPy(worldmap1);
	core->WorldMapName[1] = ResRefFromPy(worldmap2);
	core->UpdateMasterScript();
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetCampaigns__doc,
	     "===== GetCampaigns =====\n\
\n\
**Prototype:** GemRB.GetCampaigns ()\n\
\n\
**Description:** The campaigns of the game's campaign.2da (an EET install: \n\
SOA, TOB, BG1, SOD, BP1, BP2, TUT; BG:EE with Siege of Dragonspear: SOD), in \n\
the table's order; none for the vanilla BG2:EE.\n\
\n\
**Return value:** a tuple of names\n\
\n\
**See also:** [SelectCampaign](SelectCampaign.md)\n\
");

static PyObject* GemRB_GetCampaigns(PyObject* /*self*/, PyObject* /*args*/)
{
	const std::vector<Campaign::Row> rows = Campaign::Rows();
	PyObject* tuple = PyTuple_New(Py_ssize_t(rows.size()));
	for (size_t i = 0; i < rows.size(); ++i) {
		PyTuple_SetItem(tuple, Py_ssize_t(i), PyString_FromResRef(rows[i].name));
	}
	return tuple;
}

PyDoc_STRVAR(GemRB_GetCampaign__doc,
	     "===== GetCampaign =====\n\
\n\
**Prototype:** GemRB.GetCampaign ()\n\
\n\
**Description:** The campaign of campaign.2da selected for the new game, or \n\
the loaded game's; '' when none is.\n\
\n\
**Return value:** a name (BG1, SOD, SOA, TOB...) or ''\n\
\n\
**See also:** [SelectCampaign](SelectCampaign.md)\n\
");

static PyObject* GemRB_GetCampaign(PyObject* /*self*/, PyObject* /*args*/)
{
	return PyString_FromResRef(core->SelectedCampaign());
}

PyDoc_STRVAR(GemRB_SelectCampaign__doc,
	     "===== SelectCampaign =====\n\
\n\
**Prototype:** GemRB.SelectCampaign (name)\n\
\n\
**Description:** Chooses the campaign of campaign.2da a new game starts \n\
(after SetMasterScript): its tables replace the default ones (EET's BG1: \n\
BGSTARTA for STARTARE...), its world script and world map are the game's. An \n\
empty name selects none (the default tables).\n\
\n\
**Parameters:**\n\
  * name - the campaign (BG1, SOD, SOA, TOB), or ''\n\
\n\
**Return value:** whether the game has the campaign\n\
\n\
**See also:** [GetCampaigns](GetCampaigns.md), [SetMasterScript](SetMasterScript.md)\n\
");

static PyObject* GemRB_SelectCampaign(PyObject* /*self*/, PyObject* args)
{
	PyObject* name = nullptr;
	PARSE_ARGS(args, "O", &name);
	const ResRef campaign = ResRefFromPy(name);
	const bool ok = core->SelectCampaign(campaign, true);
	if (ok) core->UpdateMasterScript();
	return PyBool_FromLong(ok);
}

PyDoc_STRVAR(GemRB_Window_ShowModal__doc,
	     "===== Window_ShowModal =====\n\
\n\
**Metaclass Prototype:** ShowModal ([Shadow=MODAL_SHADOW_NONE])\n\
\n\
**Description:** Show a Window on Screen setting the Modal Status. If \n\
Shadow is MODAL_SHADOW_GRAY, other windows are grayed. If Shadow is \n\
MODAL_SHADOW_BLACK, they are blacked out.\n\
\n\
**Parameters:**\n\
  * Shadow:\n\
    * MODAL_SHADOW_NONE = 0\n\
    * MODAL_SHADOW_GRAY = 1 (translucent)\n\
    * MODAL_SHADOW_BLACK = 2\n\
\n\
**Return value:** N/A\n\
");

static PyObject* GemRB_Window_ShowModal(PyObject* self, PyObject* args)
{
	Window::ModalShadow Shadow = Window::ModalShadow::None;
	PARSE_ARGS(args, "O|i", &self, &Shadow);

	Window* win = GetView<Window>(self);
	ABORT_IF_NULL(win);
	if (!win->DisplayModal(Shadow)) {
		return RuntimeError("Couldn't display modal window. Window already closed.");
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetTimedEvent__doc,
	     "===== SetTimedEvent =====\n\
\n\
**Prototype:** GemRB.SetTimedEvent (FunctionName, rounds)\n\
\n\
**Description:** Sets a timed event to be called by the Game object. If \n\
there is no game loaded, this command is ignored. If the game is unloaded, \n\
the event won't be called.\n\
\n\
**Parameters:** \n\
  * FunctionName - a python function object\n\
  * rounds       - the delay with which the function should be called\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Control_SetEvent](Control_SetEvent.md)\n\
");

static PyObject* GemRB_SetTimedEvent(PyObject* /*self*/, PyObject* args)
{
	PyObject* function;
	int rounds;
	PARSE_ARGS(args, "Oi", &function, &rounds);

	EventHandler handler = nullptr;
	if (PyCallable_Check(function)) {
		handler = PythonCallback(function);
	} else {
		return RuntimeError(fmt::format("Can't set timed event handler {}!", PyEval_GetFuncName(function)));
	}
	Game* game = core->GetGame();
	if (game) {
		game->SetTimedEvent(std::move(handler), rounds);
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Window_SetAction__doc,
	     "===== Window_SetAction =====\n\
\n\
**Metaclass Prototype:** SetAction (PythonFunction, EventType)\n\
\n\
**Description:** Ties an event of a control to a python function\
\n\
**Parameters:** \n\
  * PythonFunction - a callback for when the event occurs.\n\
  * EventType - the event type to bind to.\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:**\n\
\n\
    Bar.SetAction (OnWindowClose, ACTION_WINDOW_CLOSED)\n\
    ...\n\
    def OnWindowClose (Window):\n\
      ...\n\
\n\
**See also:** [Control_SetAction](Control_SetAction.md)");

static PyObject* GemRB_Window_SetAction(PyObject* self, PyObject* args)
{
	int key = -1;
	PyObject* func = nullptr;
	PARSE_ARGS(args, "OOi", &self, &func, &key);

	Window* win = GetView<Window>(self);
	ABORT_IF_NULL(win);

	Window::WindowEventHandler handler = nullptr;
	if (PyCallable_Check(func)) {
		handler = PythonWindowCallback(func);
	}
	win->SetAction(std::move(handler), static_cast<Window::Action>(key));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Control_SetAction__doc,
	     "===== Control_SetAction =====\n\
\n\
**Metaclass Prototype:** SetAction (PythonFunction, EventType[, Button, Mod, Count])\n\
\n\
**Description:** Ties an event of a control to a python function\
\n\
**Parameters:** \n\
  * PythonFunction - a callback for when the event occurs.\n\
  * EventType - the event type to bind to.\n\
  * Button - the button of the EventType.\n\
  * Mod - the modifier keys (flags).\n\
  * Count - the repeat count of the event.\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:**\n\
\n\
    Bar.OnEndReached (EndLoadScreen)\n\
    ...\n\
    def EndLoadScreen ():\n\
      Skull = LoadScreen.GetControl (1)\n\
      Skull.SetPicture ('GSKULON')\n\
\n\
The above example changes the image on the loadscreen when the progressbar reaches the end.\n\
\n\
  Button.SetAction (Buttons.YesButton, IE_GUI_MOUSE_PRESS, 1, 0, 1)\n\
The above example sets up the 'YesButton' function from the Buttons module to be called when the button is pressed with the left mouse button one time.\n\
\n\
**See also:** [Window_GetControl](Window_GetControl.md), [Control_SetVarAssoc](Control_SetVarAssoc.md), [SetTimedEvent](SetTimedEvent.md)");

static PyObject* GemRB_Control_SetAction(PyObject* self, PyObject* args)
{
	Control::Action type = Control::Click;
	EventButton button = 0;
	Event::EventMods mod = 0;
	short count = 0;
	PyObject* func = nullptr;
	PARSE_ARGS(args, "OOi|bhh", &self, &func, &type, &button, &mod, &count);

	Control* ctrl = GetView<Control>(self);
	if (ctrl) {
		ControlEventHandler handler = nullptr;
		if (PyCallable_Check(func)) {
			handler = PythonControlCallback(func);
		}
		ctrl->SetAction(std::move(handler), type, button, mod, count);

		Py_RETURN_NONE;
	}

	return AttributeError("Invalid Control");
}

PyDoc_STRVAR(GemRB_Control_SetActionInterval__doc,
	     "===== Control_SetActionInterval =====\n\
\n\
**Metaclass Prototype:** SetActionInterval ([interval])\n\
\n\
**Description:** Sets the tick interval between repeating actions such as a held down mouse button\
\n\
**Parameters:** \n\
* interval - the number of ticks between firing actions, default is Control::ActionRepeatDelay\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Control_SetEvent](Control_SetEvent.md)");

static PyObject* GemRB_Control_SetActionInterval(PyObject* self, PyObject* args)
{
	int interval = Control::ActionRepeatDelay;
	PARSE_ARGS(args, "O|i", &self, &interval);

	Control* ctrl = GetView<Control>(self);
	assert(ctrl);

	ctrl->SetActionInterval(interval);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetNextScript__doc,
	     "===== SetNextScript =====\n\
\n\
**Prototype:** GemRB.SetNextScript (scriptname)\n\
\n\
**Description:** Instructs the GUIScript engine to load the script when \n\
this script has terminated.\n\
\n\
**Parameters:**\n\
  * scriptname - name of the python script to be executed. May not exceed 60 characters.\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:**\n\
\n\
    GemRB.SetNextScript ('CharGen')\n\
    return\n\
\n\
**See also:** [QuitGame](QuitGame.md)\n\
");

static PyObject* GemRB_SetNextScript(PyObject* /*self*/, PyObject* args)
{
	const char* funcName;
	PARSE_ARGS(args, "s", &funcName);

	if (!strcmp(funcName, "")) {
		return nullptr;
	}

	core->SetNextScript(funcName);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Control_SetStatus__doc,
	     "===== SetControlStatus =====\n\
\n\
**Metaclass Prototype:** SetStatus (State)\n\
\n\
**Description:** Sets the state of a Control. For buttons, this is the \n\
same as Button_SetState.\n\
For other controls, this command will set the common value of the \n\
control, which has various uses.\n\
\n\
**Parameters:**\n\
  * Button States:**\n\
    * IE_GUI_BUTTON_ENABLED    = 0x00000000, default state\n\
    * IE_GUI_BUTTON_UNPRESSED  = 0x00000000, same as above\n\
    * IE_GUI_BUTTON_PRESSED    = 0x00000001, the button is pressed\n\
    * IE_GUI_BUTTON_SELECTED   = 0x00000002, the button stuck in pressed state\n\
    * IE_GUI_BUTTON_DISABLED   = 0x00000003, the button is disabled \n\
    * IE_GUI_BUTTON_LOCKED     = 0x00000004, the button is inactive (like DISABLED, but processes MouseOver events and draws UNPRESSED bitmap)\n\
    * IE_GUI_BUTTON_FAKEDISABLED = 0x00000005, draws DISABLED bitmap, but it isn't disabled\n\
    * IE_GUI_BUTTON_FAKEPRESSED = 0x00000006, draws PRESSED bitmap, but it isn't shifted\n\
  * Map Control States (add 0x09000000 to these):\n\
    * IE_GUI_MAP_NO_NOTES   =  0, no mapnotes visible\n\
    * IE_GUI_MAP_VIEW_NOTES =  1, view notes (no setting)\n\
    * IE_GUI_MAP_SET_NOTE   =  2, allow setting notes\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Button_SetState](Button_SetState.md)");

static PyObject* GemRB_Control_SetStatus(PyObject* self, PyObject* args)
{
	Button::State status;
	PARSE_ARGS(args, "OB", &self, &status);

	Control* ctrl = GetView<Control>(self);
	if (!ctrl) {
		return RuntimeError("Control is not found.");
	}

	switch (ctrl->ControlType) {
		case IE_GUI_BUTTON:
			//Button
			{
				Button* btn = (Button*) ctrl;
				btn->SetState(status);
			}
			break;
		case IE_GUI_WORLDMAP:
			break;
		default:
			ctrl->SetValue(static_cast<Control::value_t>(status));
			break;
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Control_SetValue__doc,
	     "===== Control_SetValue =====\n\
\n\
**Metaclass Prototype:** SetValue (LongValue)\n\
\n\
**Description:** Set the value of a control. \n\
\n\
**Parameters:**\n\
  * LongValue - numeric, a value associated with the control\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Control_SetVarAssoc](Control_SetVarAssoc.md)");

static PyObject* GemRB_Control_SetValue(PyObject* self, PyObject* args)
{
	PyObject* Value;
	PARSE_ARGS(args, "OO", &self, &Value);

	Control* ctrl = GetView<Control>(self);
	ABORT_IF_NULL(ctrl);

	Control::value_t val = Control::INVALID_VALUE;
	if (PyNumber_Check(Value)) {
		val = static_cast<Control::value_t>(PyLong_AsUnsignedLongMask(Value));
	}
	val = ctrl->SetValue(val);

	gs->AssignViewAttributes(self, ctrl);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Control_SetVarAssoc__doc,
	     "===== Control_SetVarAssoc =====\n\
\n\
**Metaclass Prototype:** SetVarAssoc (VariableName, LongValue)\n\
\n\
**Description:** It associates a variable name and an optionally bounded \n\
value with a control. \n\
The control uses this associated value differently, depending on the \n\
control. See more about this in 'data_exchange'.\n\
\n\
**Parameters:**\n\
  * Variablename - string, a Global Dictionary Name associated with the control\n\
  * LongValue - numeric, a value associated with the control\n\
  * min - numeric, minimum range value (optional)\n\
  * max - numeric, maximum range value (optional)\n\
\n\
**Return value:** N/A\n\
\n\
**Special:** If the 'DialogChoose' variable was set to -1 or 0 during a dialog session, it will terminate (-1) or pick the first available option (0) from the dialog automatically. (0 is used for 'continue', -1 is used for 'end dialogue').\n\
\n\
**See also:** [View_SetFlags](View_SetFlags.md), [SetVar](SetVar.md), [GetVar](GetVar.md)");

static PyObject* GemRB_Control_SetVarAssoc(PyObject* self, PyObject* args)
{
	PyObject* Value;
	PyObject* pyVar = nullptr;
	unsigned int min = Control::INVALID_VALUE;
	unsigned int max = Control::INVALID_VALUE;
	PARSE_ARGS(args, "OOO|II", &self, &pyVar, &Value, &min, &max);

	Control* ctrl = GetView<Control>(self);
	ABORT_IF_NULL(ctrl);

	Control::value_t val = Control::INVALID_VALUE;
	if (PyNumber_Check(Value)) {
		val = static_cast<Control::value_t>(PyLong_AsUnsignedLongMask(Value));
	}

	auto VarName = PyString_AsStringView(pyVar);

	Control::value_t realVal = core->GetDictionary().Get(VarName, 0);
	Control::varname_t varname = Control::varname_t(StringView(VarName));

	ctrl->BindDictVariable(varname, val, Control::ValueRange(min, max));
	// restore variable for sliders, since it's only a multiplier for them
	if (ctrl->ControlType == IE_GUI_SLIDER) {
		ctrl->UpdateState(realVal);
		core->GetDictionary().Set(VarName, val * static_cast<Slider*>(ctrl)->GetPosition());
	}

	gs->AssignViewAttributes(self, ctrl);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_RemoveScriptingRef__doc,
	     "===== View_RemoveScriptingRef =====\n\
\n\
**Prototype:** View_RemoveScriptingRef (GView)\n\
\n\
**Metaclass Prototype:** RemoveScriptingRef ()\n\
\n\
**Description:** Remove the decoded view reference from the scripting engine. You can use this to remove an alias or any other reference.\n\
\n\
**Parameters:**\n\
  * GView - the control's reference\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_RemoveScriptingRef(PyObject* self, PyObject* args)
{
	PARSE_ARGS(args, "O", &self);

	const ViewScriptingRef* ref = dynamic_cast<const ViewScriptingRef*>(gs->GetScriptingRef(self));
	ABORT_IF_NULL(ref);
	auto delref = ref->GetObject()->RemoveScriptingRef(ref);
	ABORT_IF_NULL(delref);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_RemoveView__doc,
	     "===== View_RemoveView =====\n\
\n\
**Prototype:** View_RemoveView (GView[, delete])\n\
\n\
**Metaclass Prototype:** RemoveView ([delete])\n\
\n\
**Description:** Remove a View from its superview and optionally delete it.\n\
\n\
**Parameters:**\n\
  * GView - the control's reference\n\
  * delete - set to non-zero to also delete the View\n\
\n\
**Return value:** None or a new reference to the View");

static PyObject* GemRB_RemoveView(PyObject* /*self*/, PyObject* args)
{
	int del = true;
	PyObject* pyView = nullptr;
	PARSE_ARGS(args, "O|i", &pyView, &del);

	View* view = GetView(pyView);
	if (view) {
		Window* win = dynamic_cast<Window*>(view);
		if (win) {
			win->Close();
			if (win->Flags() & Window::DestroyOnClose) {
				// invalidate the reference
				PyObject_SetAttrString(pyView, "ID", DecRef(PyLong_FromLong, -1));
			}
			Py_RETURN_NONE;
		}

		if (del) {
			// invalidate the reference
			PyObject_SetAttrString(pyView, "ID", DecRef(PyLong_FromLong, -1));
			view->RemoveFromSuperview();
			delete view;
			Py_RETURN_NONE;
		} else {
			// return a new ref for a deleted group
			const ViewScriptingRef* ref = dynamic_cast<const ViewScriptingRef*>(gs->GetScriptingRef(pyView));
			auto delref = view->RemoveScriptingRef(ref);
			assert(delref);
			view->RemoveFromSuperview();

			return gs->ConstructObjectForScriptable(delref);
		}
	}
	return AttributeError("Invalid view");
}

PyDoc_STRVAR(GemRB_CreateView__doc,
	     "===== CreateView =====\n\
\n\
**Prototype:** GemRB.CreateView (ControlID, Type, FrameRect[, OtherArgs])\n\
\n\
**Description:** Creates a new empty view and returns it.\n\
\n\
**Parameters:** \n\
  * ControlID - the desired control ID\n\
  * Type - the View's type\n\
  * FrameRect - a dict with the View's frame (origin and size)\n\
  * OtherArgs - further arguments depending on the View type\n\
\n\
**Examples:**\n\
\n\
    view = CreateView (control, IE_GUI_SCROLLBAR, frame, CreateScrollbarARGs(bam))\n\
\n\
**See also:** [RemoveView](RemoveView.md), [AddSubview](AddSubview.md), [GetFrame](GetFrame.md)\n\
\n\
**Return value:** GView");

static PyObject* GemRB_CreateView(PyObject* /*self*/, PyObject* args)
{
	int type = -1;
	int id = -1;
	PyObject* pyRect;
	PyObject* constructArgs = nullptr;
	PARSE_ARGS(args, "iiO|O",
		   &id, &type,
		   &pyRect, &constructArgs);

	if (type > IE_GUI_INVALID) {
		return AttributeError("type is out of range.");
	}

	Region rgn = RectFromPy(pyRect);
	View* view = nullptr;
	switch (type) {
		case IE_GUI_TEXTAREA:
			{
				PyObject* font;
				PARSE_ARGS(constructArgs, "O", &font);
				view = new TextArea(rgn, core->GetFont(ResRefFromPy(font)));
			}
			break;
		case IE_GUI_LABEL:
			{
				unsigned char alignment;
				PyObject* font;
				PyObject* text;
				PARSE_ARGS(constructArgs, "OOb", &font, &text, &alignment);

				Label* lbl = new Label(rgn, core->GetFont(ResRefFromPy(font)), PyString_AsStringObj(text));

				lbl->SetAlignment(alignment);
				view = lbl;
			}
			break;
		case IE_GUI_SCROLLBAR:
			{
				PyObject* pyRef;
				PyObject* pyImgList = nullptr;
				PARSE_ARGS(constructArgs, "OO", &pyRef, &pyImgList);
				ResRef resRef = ResRefFromPy(pyRef);

				auto af = gamedata->GetFactoryResourceAs<const AnimationFactory>(resRef, IE_BAM_CLASS_ID, true);
				if (!af) {
					return RuntimeError(fmt::format("{} BAM not found!", resRef));
				}

				Holder<Sprite2D> images[ScrollBar::IMAGE_COUNT];
				for (int i = 0; i < ScrollBar::IMAGE_COUNT; i++) {
					PyErr_Clear();
					AnimationFactory::index_t frame = static_cast<AnimationFactory::index_t>(PyLong_AsLong(PyList_GetItem(pyImgList, i)));
					if (PyErr_Occurred()) {
						return AttributeError("Error retrieving image from list");
					}
					images[i] = af->GetFrame(frame);
				}

				view = new ScrollBar(rgn, images);
			}
			break;
		case IE_GUI_MAP:
			{
				PyObject* pylabel = nullptr;
				if (!PyArg_ParseTuple(constructArgs, "O", &pylabel)) {
					PyErr_Clear(); //clearing the exception
				}

				auto flags = gamedata->GetFactoryResourceAs<const AnimationFactory>("FLAG1", IE_BAM_CLASS_ID);
				MapControl* map = new MapControl(rgn, std::move(flags));
				map->LinkedLabel = GetView<Control>(pylabel);

				view = map;
			}
			break;
		case IE_GUI_WORLDMAP:
			{
				PyObject* fontname = nullptr;
				PyObject* anim = nullptr;
				PyObject* pyColorNormal = nullptr;
				PyObject* pyColorSelected = nullptr;
				PyObject* pyColorNotVisited = nullptr;
				PARSE_ARGS(constructArgs, "|OOOOO", &fontname, &anim, &pyColorNormal, &pyColorSelected, &pyColorNotVisited);

				auto font = fontname ? core->GetFont(ResRefFromPy(fontname)) : nullptr;
				WorldMapControl* wmap = nullptr;
				if (pyColorNormal) {
					wmap = new WorldMapControl(rgn, std::move(font), ColorFromPy(pyColorNormal), ColorFromPy(pyColorSelected), ColorFromPy(pyColorNotVisited));
				} else {
					wmap = new WorldMapControl(rgn, std::move(font));
				}

				auto bam = gamedata->GetFactoryResourceAs<AnimationFactory>(ResRefFromPy(anim), IE_BAM_CLASS_ID);
				if (bam) {
					wmap->areaIndicator = bam->GetFrame(0, 0);
				}

				view = wmap;
			}
			break;
		case IE_GUI_BUTTON:
			view = new Button(rgn);
			break;
		case IE_GUI_CONSOLE:
			{
				PyObject* pyta = nullptr;
				if (!PyArg_ParseTuple(constructArgs, "O", &pyta)) {
					PyErr_Clear(); //clearing the exception
				}
				view = new Console(rgn, GetView<TextArea>(pyta));
			}
			break;
		case IE_GUI_INVALID:
			view = core->GetWindowManager()->CreateWindow((unsigned short) id, rgn);
			break;
		default:
			view = new View(rgn);
			break;
	}

	assert(view);

	if (type < IE_GUI_VIEW) {
		// this is a control
		RegisterScriptableControl(static_cast<Control*>(view), id);
	} else {
		// these are getting stuck in a global group instead of under the window group...
		view->AssignScriptingRef(id, "VIEW");
	}

	return gs->ConstructObjectForScriptable(view->GetScriptingRef());
}

PyDoc_STRVAR(GemRB_View_SetEventProxy__doc,
	     "===== View_SetEventProxy =====\n\
\n\
**Prototype:** View_SetEventProxy (GView, ProxyView)\n\
\n\
**Metaclass Prototype:** SetEventProxy (ProxyView)\n\
\n\
**Description:** Set a proxy View that will receive events on behalf of the target View.\n\
\n\
**Parameters:**\n\
  * GView - the control's reference\n\
  * ProxyView - another View\n\
\n\
**Examples:**\n\
\n\
    RaceWindow.SetEventProxy (ScrollBarControl)\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_View_SetEventProxy(PyObject* self, PyObject* args)
{
	PyObject* pyView = nullptr;
	PARSE_ARGS(args, "OO", &self, &pyView);

	View* target = GetView<View>(self);
	ABORT_IF_NULL(target);
	View* proxy = nullptr;
	if (pyView != Py_None) {
		proxy = GetView<View>(pyView);
		ABORT_IF_NULL(proxy);
	}
	target->SetEventProxy(proxy);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_View_GetFrame__doc,
	     "===== View_GetFrame =====\n\
\n\
**Prototype:** View_GetFrame (GView)\n\
\n\
**Metaclass Prototype:** GetFrame ()\n\
\n\
**Description:** Return the View's frame rect.\n\
\n\
**Parameters:** \n\
  * GView - the control's reference\n\
\n\
**Examples:**\n\
\n\
    StartWindow.GetFrame ()\n\
\n\
**See also:** [SetFrame](SetFrame.md)\n\
\n\
**Return value:** a dictionary with members 'x', 'y', 'w', and 'h' representing the View's frame rect");

static PyObject* GemRB_View_GetFrame(PyObject* self, PyObject* args)
{
	PARSE_ARGS(args, "O", &self);
	const View* view = GetView<View>(self);
	ABORT_IF_NULL(view);

	const Region& frame = view->Frame();
	return Py_BuildValue("{s:i,s:i,s:i,s:i}", "x", frame.x, "y", frame.y, "w", frame.w, "h", frame.h);
}

PyDoc_STRVAR(GemRB_View_SetFrame__doc,
	     "===== View_SetFrame =====\n\
\n\
**Prototype:** View_SetFrame (GView, frameRect)\n\
\n\
**Metaclass Prototype:** SetFrame (frameRect)\n\
\n\
**Description:** Set the View's frame to the specified region.\n\
\n\
**Parameters:**\n\
  * GView - the control's reference\n\
  * frameRect - a dict with x, y, w, h keys denoting the frame origin and size\n\
\n\
**Examples:**\n\
\n\
    StartWindow.SetFrame ({ 'x': 0, 'y': 0, 'h': 300, 'w': 300 })\n\
\n\
**See also:** [GetFrame](GetFrame.md)\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_View_SetFrame(PyObject* self, PyObject* args)
{
	PyObject* pyRect = nullptr;
	PARSE_ARGS(args, "OO", &self, &pyRect);

	View* view = GetView<View>(self);
	if (view) {
		view->SetFrame(RectFromPy(pyRect));
		Py_RETURN_NONE;
	}

	return AttributeError("Invalid view");
}

PyDoc_STRVAR(GemRB_View_SetBackground__doc,
	     "===== View_SetBackground =====\n\
\n\
**Prototype:** View_SetBackground (GView, ResRef|Color|None)\n\
\n\
**Metaclass Prototype:** SetBackground (ResRef|Color|None)\n\
\n\
**Description:** Set the background image or color for the View.\n\
\n\
**Parameters:**\n\
  * GView - the control's reference\n\
  * ResRef - name of the image to use\n\
  * Color - a dict with colors to use for a plain fill\n\
  * None - if the None object is passed, the background is cleared\n\
\n\
**Examples:**\n\
\n\
    StartWindow.SetBackground ('STARTOLD')\n\
    consoleOut.SetBackground ({'r' : 0, 'g' : 0, 'b' : 0, 'a' : 128})\n\
    NoteLabel.SetBackground (None)\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_View_SetBackground(PyObject* self, PyObject* args)
{
	PyObject* pybg;
	if (!PyArg_ParseTuple(args, "OO", &self, &pybg)) {
		return nullptr;
	}

	View* view = GetView<View>(self);
	ABORT_IF_NULL(view);

	if (pybg == Py_None) {
		view->SetBackground(nullptr);
	} else if (PyDict_Check(pybg)) {
		const Color color = ColorFromPy(pybg);
		view->SetBackground(nullptr, &color);
	} else {
		Holder<Sprite2D> pic = SpriteFromPy(pybg);

		if (!pic) {
			return RuntimeError("Failed to acquire the picture!\n");
		}
		view->SetBackground(std::move(pic));
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_View_SetFlags__doc,
	     "===== View_SetFlags =====\n\
\n\
**Prototype:** View_SetFlags (GView, Flags[, Operation])\n\
\n\
**Metaclass Prototype:** SetFlags (Flags[, Operation])\n\
\n\
**Description:** Sets the general flags of a View.\n\
\n\
**Parameters:**\n\
  * GView - the control's reference\n\
  * Flags - the bits to enable\n\
  * Operation - the bit operation to use, defaults to SET\n\
\n\
**Examples:**\n\
\n\
    Button.SetFlags (IE_GUI_BUTTON_ALIGN_RIGHT | IE_GUI_BUTTON_ALIGN_BOTTOM, OP_OR)\n\
    Window.SetFlags (WF_ALPHA_CHANNEL, OP_NAND)\n\
\n\
**Return value:** boolean marking success or failure");

static PyObject* GemRB_View_SetFlags(PyObject* self, PyObject* args)
{
	unsigned int Flags;
	BitOp Operation = BitOp::SET;
	PARSE_ARGS(args, "OI|i", &self, &Flags, &Operation);

	// check if we were called by a button, so we can ensure the
	// Disabled state is preserved — also set by SetState
	Button* btn = GetView<Button>(self);
	if (btn && Operation == BitOp::SET) {
		bool wasDisabled = btn->Flags() & View::Disabled;
		bool set = btn->SetFlags(Flags, Operation);
		if (wasDisabled) btn->SetFlags(View::Disabled, BitOp::OR);
		RETURN_BOOL(set);
	}
	View* view = GetView<View>(self);
	ABORT_IF_NULL(view);
	RETURN_BOOL(view->SetFlags(Flags, Operation));
}

PyDoc_STRVAR(GemRB_View_SetResizeFlags__doc,
	     "===== View_SetResizeFlags =====\n\
\n\
**Prototype:** View_SetResizeFlags (GView, Flags[, Operation])\n\
\n\
**Metaclass Prototype:** SetResizeFlags (Flags[, Operation])\n\
\n\
**Description:** Sets the resize flags of a View.\n\
\n\
**Parameters:**\n\
  * GView - the control's reference\n\
  * Flags - the bits to enable\n\
  * Operation - the bit operation to use, defaults to SET\n\
\n\
**Examples:**\n\
\n\
    TextArea.SetResizeFlags (IE_GUI_VIEW_RESIZE_ALL, OR)\n\
\n\
**Return value:** boolean marking success or failure");

static PyObject* GemRB_View_SetResizeFlags(PyObject* self, PyObject* args)
{
	unsigned int flags;
	BitOp op = BitOp::SET;
	PARSE_ARGS(args, "OI|i", &self, &flags, &op);

	View* view = GetView<View>(self);
	ABORT_IF_NULL(view);
	RETURN_BOOL(view->SetAutoResizeFlags(flags, op));
}

PyDoc_STRVAR(GemRB_View_Focus__doc,
	     "===== View_Focus =====\n\
\n\
**Metaclass Prototype:** Focus ()\n\
\n\
**Description:** Focuses the view in its window to direct keyboard and certain other events to the view.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_View_Focus(PyObject* self, PyObject* args)
{
	PARSE_ARGS(args, "O", &self);

	View* view = GetView<View>(self);
	ABORT_IF_NULL(view);
	Window* win = view->GetWindow();
	ABORT_IF_NULL(win);

	win->SetFocused(view);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Button_SetSprites__doc,
	     "===== Button_SetSprites =====\n\
\n\
**Metaclass Prototype:** SetSprites (ResRef, Cycle, UnpressedFrame, PressedFrame, SelectedFrame, DisabledFrame)\n\
\n\
**Description:** Sets the Button's images. You can disable the images by \n\
setting the IE_GUI_BUTTON_NO_IMAGE flag on the control.\n\
\n\
**Parameters:**\n\
  * ResRef - a .bam animation resource (.bam resref)\n\
  * Cycle - the cycle of the .bam from which all frames of this button will come\n\
  * UnpressedFrame - the frame which will be displayed by default\n\
  * PressedFrame - the frame which will be displayed when the button is pressed \n\
  * SelectedFrame - this is for selected checkboxes\n\
  * DisabledFrame - this is for inactivated buttons\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [View_SetFlags](View_SetFlags.md), [Button_SetPicture](Button_SetPicture.md), [Button_SetPicture](Button_SetPicture.md)");

static PyObject* GemRB_Button_SetSprites(PyObject* self, PyObject* args)
{
	int cycle, unpressed, pressed, selected, disabled;
	PyObject* pyref;
	if (PyArg_ParseTuple(args, "OOiiiii", &self,
			     &pyref, &cycle, &unpressed,
			     &pressed, &selected, &disabled)) {
		Button* btn = GetView<Button>(self);
		ABORT_IF_NULL(btn);

		ResRef ResRef = ResRefFromPy(pyref);
		if (ResRef[0] == 0) {
			btn->SetImage(ButtonImage::None, nullptr);
			Py_RETURN_NONE;
		}

		auto af = gamedata->GetFactoryResourceAs<AnimationFactory>(ResRef, IE_BAM_CLASS_ID);
		if (!af) {
			return RuntimeError(fmt::format("{} BAM not found!", ResRef));
		}
		Holder<Sprite2D> tspr;
		tspr = af->GetFrame((AnimationFactory::index_t) unpressed, (unsigned char) cycle);
		btn->SetImage(ButtonImage::Unpressed, std::move(tspr));
		tspr = af->GetFrame((AnimationFactory::index_t) pressed, (unsigned char) cycle);
		btn->SetImage(ButtonImage::Pressed, std::move(tspr));
		tspr = af->GetFrame((AnimationFactory::index_t) selected, (unsigned char) cycle);
		btn->SetImage(ButtonImage::Selected, std::move(tspr));
		tspr = af->GetFrame((AnimationFactory::index_t) disabled, (unsigned char) cycle);
		btn->SetImage(ButtonImage::Disabled, std::move(tspr));

		Py_RETURN_NONE;
	}
	return AttributeError("Unable to parse arguments.");
}

PyDoc_STRVAR(GemRB_Button_SetOverlay__doc,
	     "===== Button_SetOverlay =====\n\
\n\
**Metaclass Prototype:** SetOverlay (ratio, r1,g1,b1,a1, r2,g2,b2,a2)\n\
\n\
**Description:** Sets ratio (0-1.0) of height to which button picture will \n\
be overlaid in a different colour. The colour will fade from the first rgba \n\
values to the second.\n\
\n\
**Parameters:** \n\
  * ClippingRatio  - a floating point value from the 0-1 interval\n\
  * rgba1          - source colour\n\
  * rgba2          - target colour\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Button_SetPictureClipping](Button_SetPictureClipping.md)");

static PyObject* GemRB_Button_SetOverlay(PyObject* self, PyObject* args)
{
	double Clipping;
	PyObject *pyColorSrc, *pyColorDest;
	PARSE_ARGS(args, "OdOO", &self,
		   &Clipping, &pyColorSrc, &pyColorDest);

	Button* btn = GetView<Button>(self);
	ABORT_IF_NULL(btn);

	const Color src = ColorFromPy(pyColorSrc);
	const Color dest = ColorFromPy(pyColorDest);

	if (Clipping < 0.0)
		Clipping = 0.0;
	else if (Clipping > 1.0)
		Clipping = 1.0;
	//can't call clipping, because the change of ratio triggers color change
	btn->SetHorizontalOverlay(Clipping, src, dest);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Button_SetBorder__doc,
	     "===== Button_SetBorder =====\n\
\n\
**Prototype:** GemRB.SetButtonBorder (GButton, BorderIndex, Color, [enabled=0, filled=0, Rect=None])\n\
\n\
**Metaclass Prototype:** SetBorder (BorderIndex, Color, [enabled=0, filled=0, Rect=None])\n\
\n\
**Description:** Sets border/frame/overlay parameters for a button. This \n\
command can be used for drawing a border around a button, or to overlay \n\
it with a tint (like with unusable or unidentified item's icons).\n\
\n\
**Parameters:** \n\
  * GButton - the control's reference\n\
  * BorderIndex - 0, 1 or 2\n\
  * RGBA - red,green,blue,opacity components of the border colour\n\
  * enabled - 1 means enable it immediately\n\
  * filled - 1 means draw it filled (overlays)\n\
  * Rect - the border rectangle (the button frame if None)\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:**\n\
\n\
    color = {'r' : 200, 'g' : 0, 'b' : 0, 'a' : 64}\n\
    IconButton.SetBorder (0, color, 0, 1)\n\
\n\
Not known spells are drawn darkened (the whole button will be overlaid).\n\
\n\
**See also:** [Button_EnableBorder](Button_EnableBorder.md)");

static PyObject* GemRB_Button_SetBorder(PyObject* self, PyObject* args)
{
	int BorderIndex, enabled = 0, filled = 0;
	PyObject* pyColor;
	PyObject* pyRect = Py_None;
	PARSE_ARGS(args, "OiO|iiO", &self,
		   &BorderIndex, &pyColor, &enabled, &filled, &pyRect);

	Button* btn = GetView<Button>(self);
	ABORT_IF_NULL(btn);

	Color color = ColorFromPy(pyColor);
	Region rgn = (pyRect == Py_None) ? Region(Point(), btn->Dimensions()) : RectFromPy(pyRect);
	btn->SetBorder(BorderIndex, rgn, color, enabled, filled);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Button_EnableBorder__doc,
	     "===== Button_EnableBorder =====\n\
\n\
**Metaclass Prototype:** EnableBorder (BorderIndex, enabled)\n\
\n\
**Description:** Enable or disable specified button border/frame/overlay.\n\
\n\
**Parameters:** \n\
  * BorderIndex - 0, 1 or 2\n\
  * enabled - boolean, true enables the border\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Button_SetPicture](Button_SetPicture.md), [View_SetFlags](View_SetFlags.md), [Button_SetBorder](Button_SetBorder.md)");

static PyObject* GemRB_Button_EnableBorder(PyObject* self, PyObject* args)
{
	int BorderIndex, enabled;
	PARSE_ARGS(args, "Oii", &self, &BorderIndex, &enabled);

	Button* btn = GetView<Button>(self);
	ABORT_IF_NULL(btn);

	btn->EnableBorder(BorderIndex, (bool) enabled);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Control_SetFont__doc,
	     "===== Control_SetFont =====\n\
\n\
**Metaclass Prototype:** SetFont (FontResRef[, which = 0])\n\
\n\
**Description:** Sets font used for drawing button, label or textarea text.\n\
\n\
**Parameters:**\n\
  * FontResref - a .bam resref which must be listed in fonts.2da\n\
  * which - for textareas set to 1 if you want to set the initials font\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Window_CreateLabel](Window_CreateLabel.md)");

static PyObject* GemRB_Control_SetFont(PyObject* self, PyObject* args)
{
	PyObject* FontResRef = nullptr;
	int which = 0;
	PARSE_ARGS(args, "OO|i", &self, &FontResRef, &which);

	const Control* ctrl = GetView<Control>(self);
	ABORT_IF_NULL(ctrl);
	ResRef fontRef = ResRefFromPy(FontResRef);
	if (ctrl->ControlType == IE_GUI_BUTTON) {
		Button* button = GetView<Button>(self);
		button->SetFont(core->GetFont(fontRef));
	} else if (ctrl->ControlType == IE_GUI_LABEL) {
		Label* label = GetView<Label>(self);
		label->SetFont(core->GetFont(fontRef));
	} else if (ctrl->ControlType == IE_GUI_TEXTAREA) {
		TextArea* textArea = GetView<TextArea>(self);
		textArea->SetFont(core->GetFont(fontRef), which);
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Button_SetAnchor__doc,
	     "===== Button_SetAnchor =====\n\
\n\
**Metaclass Prototype:** SetAnchor (x, y)\n\
\n\
**Description:** Sets explicit anchor point used for drawing button label.\n\
\n\
**Parameters:** \n\
  * x, y - anchor position \n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Button_SetPushOffset](Button_SetPushOffset.md)");

static PyObject* GemRB_Button_SetAnchor(PyObject* self, PyObject* args)
{
	int x, y;
	PARSE_ARGS(args, "Oii", &self, &x, &y);

	Button* btn = GetView<Button>(self);
	ABORT_IF_NULL(btn);

	btn->SetAnchor(x, y);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Button_SetPushOffset__doc,
	     "===== Button_SetPushOffset =====\n\
\n\
**Metaclass Prototype:** SetPushOffset (x, y)\n\
\n\
**Description:** Sets the amount pictures and label move on button press.\n\
\n\
**Parameters:** \n\
  * x, y - anchor position \n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Button_SetAnchor](Button_SetAnchor.md)");

static PyObject* GemRB_Button_SetPushOffset(PyObject* self, PyObject* args)
{
	int x, y;
	PARSE_ARGS(args, "Oii", &self, &x, &y);

	Button* btn = GetView<Button>(self);
	ABORT_IF_NULL(btn);

	btn->SetPushOffset(x, y);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_AddNewArea__doc,
	     "===== AddNewArea =====\n\
\n\
**Prototype:** GemRB.AddNewArea (2daresref)\n\
\n\
**Description:**  Adds the extension areas to the game. \n\
Used in bg2 with xnewarea.2da for ToB.\n\
\n\
**Parameters:** \n\
  * 2daresref - 2da table with new area mappings\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_AddNewArea(PyObject* /*self*/, PyObject* args)
{
	PyObject* pystr = nullptr;
	PARSE_ARGS(args, "O", &pystr);

	// the core's, which a session's server runs too as a new game starts (SessionCharGen)
	std::string why;
	if (!SessionCharGen::AddNewArea(ResRefFromPy(pystr), &why)) {
		return RuntimeError(why);
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_CreateMovement__doc,
	     "===== CreateMovement =====\n\
\n\
**Prototype:** GemRB.CreateMovement (Area, Entrance[, Direction, Seconds])\n\
\n\
**Description:** Moves some or all actors of the current area to the destination area.\n\
\n\
**Parameters:**\n\
  * Area - The area resource reference where the player(s) should arrive.\n\
  * Entrance - The area entrance in the destination area.\n\
  * Direction - The direction flag (from WMP) to use if the entrance doesn't exist.\n\
  * Seconds - the journey's game time (AdvanceTime), in seconds\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [WorldMap_GetDestinationArea](WorldMap_GetDestinationArea.md)\n\
");

static PyObject* GemRB_CreateMovement(PyObject* /*self*/, PyObject* args)
{
	PyObject* area = nullptr;
	char* entrance;
	int direction = 0;
	int seconds = 0;
	PARSE_ARGS(args, "Os|ii", &area, &entrance, &direction, &seconds);
	GET_GAME();
	GET_MAP();

	// world-map travel: the area the party travels from is the first selected PC's
	Command cmd(CommandVerb::Travel);
	const Actor* pc = core->GetFirstSelectedPC(false);
	if (pc) cmd.actors.push_back(pc->GetGlobalID());
	cmd.resref = ResRefFromPy(area);
	cmd.text = entrance;
	cmd.ints[0] = direction;
	cmd.ints[1] = seconds;
	SubmitPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_UpdateWorldMap__doc,
	     "===== UpdateWorldMap =====\n\
\n\
**Prototype:** GemRB.UpdateWorldMap (ResRef, [AreaResRef])\n\
\n\
**Description:** Reloads the world map from ResRef. \n\
If AreaResRef is given only updates if that area is missing.\n\
\n\
**Parameters:**\n\
  * ResRef - worldmap resref to reload from\n\
  * AreaResRef - missing area resref (optional)\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetWorldMap](GetWorldMap.md)\n\
");

static PyObject* GemRB_UpdateWorldMap(PyObject* /*self*/, PyObject* args)
{
	PyObject* wmResRef = nullptr;
	PyObject* areaResRef = nullptr;
	bool update = true;
	PARSE_ARGS(args, "O|O", &wmResRef, &areaResRef);

	if (areaResRef != nullptr) {
		update = core->GetWorldMap()->GetArea(ResRefFromPy(areaResRef)) == nullptr;
	}

	if (update)
		core->UpdateWorldMap(ResRefFromPy(wmResRef));

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_WorldMap_GetDestinationArea__doc,
	     "===== WorldMap_GetDestinationArea =====\n\
\n\
**Metaclass Prototype:** GetDestinationArea ([RndEncounter])\n\
\n\
**Description:** Returns a dictionary of the selected area by the worldmap \n\
control. If the route is blocked, then Distance will return a negative \n\
value and Destination/Entrance won't be set. Random encounters could be \n\
optionally evaluated. If the random encounter flag is set, the random \n\
encounters will be evaluated too.\n\
\n\
**Parameters:**\n\
  * RndEncounter - check for random encounters?\n\
\n\
**Return value:** Dictionary\n\
  * Target      - The target area selected by the player\n\
  * Distance    - The traveling distance, if it is negative, the way is blocked\n\
  * Destination - The area resource reference where the player arrives (if there was a random encounter, it differs from Target)\n\
  * Entrance    - The area entrance in the Destination area, it could be empty, in this casethe player should appear in middle of the area\n\
\n\
**See also:** [Window_CreateWorldMapControl](Window_CreateWorldMapControl.md), [CreateMovement](CreateMovement.md)");

static PyObject* GemRB_WorldMap_GetDestinationArea(PyObject* self, PyObject* args)
{
	int eval = 0;
	PARSE_ARGS(args, "O|i", &self, &eval);

	const WorldMapControl* wmc = GetView<WorldMapControl>(self);
	ABORT_IF_NULL(wmc);
	//no area was pointed on
	if (!wmc->Area) {
		Py_RETURN_NONE;
	}
	WorldMap* wm = core->GetWorldMap();
	//the area the user clicked on
	PyObject* dict = Py_BuildValue("{s:s,s:s}", "Target", wmc->Area->AreaName.c_str(), "Destination", wmc->Area->AreaName.c_str());

	if (wmc->Area->AreaName == core->GetGame()->CurrentArea) {
		PyDict_SetItemString(dict, "Distance", DecRef(PyLong_FromLong, -1));
		return dict;
	}

	bool encounter;
	int distance;
	WMPAreaLink* wal = wm->GetEncounterLink(wmc->Area->AreaName, encounter);
	if (!wal) {
		PyDict_SetItemString(dict, "Distance", DecRef(PyLong_FromLong, -1));
		return dict;
	}
	PyDict_SetItemString(dict, "Entrance", DecRef(PyString_FromStringView, wal->DestEntryPoint));
	PyDict_SetItemString(dict, "Direction", DecRef(PyLong_FromLong, wal->DirectionFlags));
	distance = wm->GetDistance(wmc->Area->AreaName);

	if (!eval) {
		PyDict_SetItemString(dict, "Distance", DecRef(PyLong_FromLong, distance));
		return dict;
	}

	wm->ClearEncounterArea();

	// evaluate the area the user will fall on in a random encounter
	if (!encounter) {
		PyDict_SetItemString(dict, "Distance", DecRef(PyLong_FromLong, distance));
		return dict;
	}

	if (wal->EncounterChance >= 100) {
		wal->EncounterChance -= 100;
	}

	// bounty encounter
	const WMPAreaEntry* linkdest = wm->GetEntry(wal->AreaIndex);
	ResRef tmpresref = linkdest->AreaResRef;
	if (core->GetGame()->RandomEncounter(tmpresref)) {
		displaymsg->DisplayConstantString(HCStrings::Ambush, GUIColors::XPCHANGE);
		PyDict_SetItemString(dict, "Destination", DecRef(PyString_FromStringView, tmpresref));
		PyDict_SetItemString(dict, "Entrance", DecRef(PyString_FromString, ""));
		distance = wm->GetDistance(linkdest->AreaResRef) - (wal->DistanceScale * 4 / 2);
		wm->SetEncounterArea(tmpresref, wal);
	} else {
		// regular random encounter, find a valid encounter area
		int i = RAND(0, 4);

		for (int j = 0; j < 5; j++) {
			ResRef& area = wal->EncounterAreaResRef[(i + j) % 5];

			if (!area.IsEmpty() && area != core->GetGame()->CurrentArea) {
				displaymsg->DisplayConstantString(HCStrings::Ambush, GUIColors::XPCHANGE);
				PyDict_SetItemString(dict, "Destination", DecRef(PyString_FromResRef, area));
				//drop player in the middle of the map
				PyDict_SetItemString(dict, "Entrance", DecRef(PyString_FromString, ""));
				PyDict_SetItemString(dict, "Direction", DecRef(PyLong_FromLong, ADIRF_CENTER));
				//only count half the distance of the final link
				distance = wm->GetDistance(linkdest->AreaResRef) - (wal->DistanceScale * 4 / 2);
				wm->SetEncounterArea(area, wal);
				break;
			}
		}
	}

	PyDict_SetItemString(dict, "Distance", DecRef(PyLong_FromLong, distance));
	return dict;
}

PyDoc_STRVAR(GemRB_Button_SetHotKey__doc,
	     "===== Button_SetHotKey =====\n\
\n\
**Metaclass Prototype:** SetHotKey(char or keymaping[, modifiers=0, global=False])\n\
\n\
**Description:** Binds a keyboard key to trigger the control event when its window is focused.\n\
If global is set, the hot key works even if the window does not have focus.\n\
If None is passed as the key, any existing hotkey binding is cleared.\n\
\n\
**Parameters:**\n\
 * char - key to bind\n\
 * modifiers - bitfield denoting if modifier keys need to be pressed\n\
   * GEM_MOD_SHIFT (1) - shift\n\
   * GEM_MOD_CTRL (2) - control\n\
   * GEM_MOD_ALT (4) - alt\n\
 * global - boolean toggling focus requirement\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_Button_SetHotKey(PyObject* self, PyObject* args)
{
	unsigned char hotkey = 0;
	short mods = 0;
	int global = false;
	Button* btn = nullptr;
	PyObject* arg1 = PyTuple_GetItem(args, 1);

	if (arg1 == Py_None) {
		btn = GetView<Button>(PyTuple_GetItem(args, 0));
		// work around a bug in cpython where PyArg_ParseTuple doesn't return as expected when 'c' format doesn't match
	} else if (PyObject_TypeCheck(arg1, &PyUnicode_Type) && PyUnicode_GetLength(arg1) == 1) {
		int ch = 0;
		PARSE_ARGS(args, "OC|hi", &self, &ch, &mods, &global);
		hotkey = static_cast<unsigned char>(ch);
		btn = GetView<Button>(self);
		assert(btn);
	} else {
		PyObject* pyStr = nullptr;
		PARSE_ARGS(args, "OO|i", &self, &pyStr, &global);

		auto keymap = PyString_AsStringView(pyStr);
		auto func = core->GetKeyMap()->LookupFunction(keymap);
		if (!func) {
			Log(DEBUG, "GUIScript", "Couldn't find keymap entry for {}", StringView(keymap));
			Py_RETURN_NONE;
		}

		btn = GetView<Button>(self);
		assert(btn);

		PyObject* moduleName = PyImport_ImportModule(func->moduleName.c_str());
		if (moduleName == nullptr) {
			return RuntimeError("Hot key map referenced a moduleName that doesn't exist.");
		}
		PyObject* dict = PyModule_GetDict(moduleName);

		PyObject* pFunc = PyDict_GetItemString(dict, func->function.c_str());
		/* pFunc: Borrowed reference */
		if (!PyCallable_Check(pFunc)) {
			Py_DECREF(moduleName);
			return RuntimeError("Hot key map referenced a function that doesn't exist.");
		}

		btn->SetAction(PythonControlCallback(pFunc));
		Py_DECREF(moduleName);

		hotkey = static_cast<unsigned char>(func->key);
	}

	btn->SetHotKey(hotkey, mods, global);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GameSetPartySize__doc,
	     "===== GameSetPartySize =====\n\
\n\
**Prototype:** GemRB.GameSetPartySize (Size)\n\
\n\
**Description:** Sets the maximum number of PCs. This command works only \n\
after a LoadGame(). If the party size was set to 0, then it means unlimited size.\n\
\n\
**Parameters:**\n\
 * Size - must be 0-10; 7 or more requires the 10pp mod for existing games\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetPartySize](GetPartySize.md)\n\
");

static PyObject* GemRB_GameSetPartySize(PyObject* /*self*/, PyObject* args)
{
	int Flags;
	PARSE_ARGS(args, "i", &Flags);

	GET_GAME();

	game->SetPartySize(Flags);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GameSetProtagonistMode__doc,
	     "===== GameSetProtagonistMode =====\n\
\n\
**Prototype:** GemRB.GameSetProtagonistMode (Mode)\n\
\n\
**Description:** Sets how the game handles the game over event. This action \n\
works only after a LoadGame().\n\
\n\
**Parameters:**\n\
  *  Mode:\n\
    * 0 no check\n\
    * 1 game over when protagonist dies\n\
    * 2 game over when whole party is dead\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [LoadGame](LoadGame.md), [GameSetPartySize](GameSetPartySize.md)\n\
");

static PyObject* GemRB_GameSetProtagonistMode(PyObject* /*self*/, PyObject* args)
{
	ProtagonistMode mode;
	PARSE_ARGS(args, "B", &mode);

	GET_GAME();

	game->SetProtagonistMode(mode);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GameGetExpansion__doc,
	     "===== GameGetExpansion =====\n\
\n\
**Prototype:** GemRB.GameGetExpansion ()\n\
\n\
**Description:** Gets the expansion mode.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** integer version of the current expansion\n\
\n\
**See also:** [GameSetExpansion](GameSetExpansion.md)");
static PyObject* GemRB_GameGetExpansion(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();

	return PyLong_FromLong(game->Expansion);
}

PyDoc_STRVAR(GemRB_GameSetExpansion__doc,
	     "===== GameSetExpansion =====\n\
\n\
**Prototype:** GemRB.GameSetExpansion (mode)\n\
\n\
**Description:** Sets the expansion mode. Most games were created in a two \n\
in one and could start the game as expansion only (or transfer to the expansion). \n\
This command selects between these two modes.\n\
\n\
**Parameters:**\n\
  * mode - 0 or 1\n\
\n\
**Return value:** false if already set, true otherwise\n\
\n\
**See also:** [LoadGame](LoadGame.md), [GameGetExpansion](GameGetExpansion.md), GameType(variable)\n\
");

static PyObject* GemRB_GameSetExpansion(PyObject* /*self*/, PyObject* args)
{
	int value;
	PARSE_ARGS(args, "i", &value);

	GET_GAME();

	if ((unsigned int) value <= game->Expansion) {
		Py_RETURN_FALSE;
	}
	game->SetExpansion(value);
	Py_RETURN_TRUE;
}

PyDoc_STRVAR(GemRB_GameSetScreenFlags__doc,
	     "===== GameSetScreenFlags =====\n\
\n\
**Prototype:** GemRB.GameSetScreenFlags (Bits, Operation)\n\
\n\
**Description:** Sets the Display Flags of the main game screen (pane \n\
status, dialog textarea size).\n\
\n\
**Parameters:**\n\
  * Bits (partly game dependent due to different GUI layouts)\n\
    * 0 - default, small message window size\n\
    * 1 - enable party AI\n\
    * 2 - medium message window size\n\
    * 4 - large message window size (use with 2, as 6, GS_LARGEDIALOG)\n\
    * 8 - in dialog mode\n\
    * 16 - hide the whole GUI\n\
    * 32 - hide left menu (options) window\n\
    * 64 - hide portrait window\n\
  * Operation - The usual bit operations\n\
\n\
**Return value:** boolean denoting success");

static PyObject* GemRB_GameSetScreenFlags(PyObject* /*self*/, PyObject* args)
{
	int Flags;
	BitOp Operation;
	PARSE_ARGS(args, "ii", &Flags, &Operation);
	GET_GAME();
	RETURN_BOOL(game->SetControlStatus(Flags, Operation));
}

PyDoc_STRVAR(GemRB_GameControlSetScreenFlags__doc,
	     "===== GameControlSetScreenFlags =====\n\
\n\
**Prototype:** GemRB.GameControlSetScreenFlags (Mode, Operation)\n\
\n\
**Description:** Sets screen flags, like cutscene mode, disable mouse, etc. \n\
Don't confuse it with the saved screen flags set by GameSetScreenFlags.\n\
\n\
**Parameters:**\n\
  * Mode:\n\
    * 0 - center on actor (one time)\n\
    * 1 - center on actor (always)\n\
    * 2 - cutscene mode (rather use ai scripts for this)\n\
  * Operation - bit operation to use\n\
\n\
**Return value:** boolean denoting success\n\
\n\
**See also:** [GameSetScreenFlags](GameSetScreenFlags.md)");

static PyObject* GemRB_GameControlSetScreenFlags(PyObject* /*self*/, PyObject* args)
{
	ScreenFlags flag;
	BitOp Operation;
	PARSE_ARGS(args, "Ii", &flag, &Operation);
	GET_GAMECONTROL();
	RETURN_BOOL(gc->SetScreenFlags(flag, Operation));
}


PyDoc_STRVAR(GemRB_GameControlSetTargetMode__doc,
	     "===== GameControlSetTargetMode =====\n\
\n\
**Prototype:** GemRB.GameControlSetTargetMode (Mode[, Types])\n\
\n\
**Description:** Sets the targeting mode of the main game screen control \n\
(attack, cast spell, ...) and type of target (ally, enemy and/or neutral; \n\
all by default). Changes the cursor.\n\
\n\
**Parameters:**\n\
  *  Mode\n\
    * 0 TARGET_MODE_NONE\n\
    * 1 TARGET_MODE_TALK\n\
    * 2 TARGET_MODE_ATTACK (also for bashing)\n\
    * 3 TARGET_MODE_CAST\n\
    * 4 TARGET_MODE_DEFEND\n\
    * 5 TARGET_MODE_PICK\n\
  * (target) Types - bitfield:\n\
    * GA_SELECT (selectable actor)\n\
    * GA_NO_DEAD\n\
    * GA_POINT - any point could be selected (area effect)\n\
    * GA_NO_HIDDEN\n\
    * GA_NO_ALLY\n\
    * GA_NO_ENEMY\n\
    * GA_NO_NEUTRAL\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GameControlSetScreenFlags](GameControlSetScreenFlags.md), [GameControlGetTargetMode](GameControlGetTargetMode.md)\n\
");

static PyObject* GemRB_GameControlSetTargetMode(PyObject* /*self*/, PyObject* args)
{
	int Mode;
	int Types = GA_SELECT | GA_NO_DEAD | GA_NO_HIDDEN | GA_NO_UNSCHEDULED;
	PARSE_ARGS(args, "i|i", &Mode, &Types);

	GET_GAMECONTROL();

	//target mode is only the low bits (which is a number)
	gc->SetTargetMode(TargetMode(Mode & GA_ACTION));
	//target type is all the bits
	gc->targetTypes = (Mode & GA_ACTION) | Types;
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GameControlGetTargetMode__doc,
	     "===== GameControlGetTargetMode =====\n\
\n\
**Prototype:** GemRB.GameControlGetTargetMode ()\n\
\n\
**Description:** Returns the current target mode.\n\
\n\
**Return value:** numeric (see GameControlSetTargetMode)\n\
\n\
**See also:** [GameControlSetTargetMode](GameControlSetTargetMode.md), [GameControlSetScreenFlags](GameControlSetScreenFlags.md)");

static PyObject* GemRB_GameControlGetTargetMode(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAMECONTROL();

	return PyLong_FromLong(int(gc->GetTargetMode()));
}

PyDoc_STRVAR(GemRB_GameControlLocateActor__doc,
	     "===== GameControlLocateActor =====\n\
\n\
**Prototype:** GemRB.GameControlLocateActor ()\n\
\n\
**Description:** Activates location indicators such as arrow markers or pulsating draw circles for the actor.\n\
Only one actor can be located at a time.\n\
\n\
**Return value:** N/A\n\
");

static PyObject* GemRB_GameControlLocateActor(PyObject* /*self*/, PyObject* args)
{
	int globalID = -1;
	PARSE_ARGS(args, "i", &globalID);

	GET_GAMECONTROL();

	if (globalID == -1) {
		gc->SetLastActor(nullptr);
		Py_RETURN_NONE;
	}

	GET_GAME();
	GET_ACTOR_GLOBAL();

	gc->SetLastActor(actor);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GameControlToggleAlwaysRun__doc,
	     "===== GameControlToggleAlwaysRun =====\n\
\n\
**Prototype:** GemRB.GameControlToggleAlwaysRun ()\n\
\n\
**Description:** Toggles using running instead of walking by default.\n\
\n\
**Return value:** N/A\n\
");

static PyObject* GemRB_GameControlToggleAlwaysRun(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAMECONTROL();

	gc->ToggleAlwaysRun();

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Button_SetState__doc,
	     "===== Button_SetState =====\n\
\n\
**Metaclass Prototype:** SetState (State)\n\
\n\
**Description:** Sets the state of a Button Control. Doesn't work if the button \n\
is a checkbox or a radio button though, their states are handled internally.\n\
\n\
**Parameters:**\n\
  * State - the new state of the button:\n\
    * IE_GUI_BUTTON_ENABLED    = 0x00000000, default state\n\
    * IE_GUI_BUTTON_UNPRESSED  = 0x00000000, same as above\n\
    * IE_GUI_BUTTON_PRESSED    = 0x00000001, the button is pressed\n\
    * IE_GUI_BUTTON_SELECTED   = 0x00000002, the button stuck in pressed state\n\
    * IE_GUI_BUTTON_DISABLED   = 0x00000003, the button is disabled \n\
    * IE_GUI_BUTTON_LOCKED     = 0x00000004, the button is inactive (like DISABLED, but processes MouseOver events and draws UNPRESSED bitmap)\n\
    * IE_GUI_BUTTON_FAKEDISABLED      = 0x00000005, draws DISABLED bitmap, but it isn't disabled\n\
    * IE_GUI_BUTTON_FAKEPRESSED     = 0x00000006, draws PRESSED bitmap, but it isn't shifted\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [View_SetFlags](View_SetFlags.md)");

static PyObject* GemRB_Button_SetState(PyObject* self, PyObject* args)
{
	Button::State state;
	PARSE_ARGS(args, "OB", &self, &state);

	Button* btn = GetView<Button>(self);
	ABORT_IF_NULL(btn);

	btn->SetState(state);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Button_SetPictureClipping__doc,
	     "===== Button_SetPictureClipping =====\n\
\n\
**Metaclass Prototype:** SetPictureClipping (ClippingRatio)\n\
\n\
**Description:** Sets percent (0-1.0) of width to which button picture \n\
will be clipped. This clipping cannot be used simultaneously with \n\
SetButtonOverlay().\n\
\n\
**Parameters:** \n\
  * ClippingRatio  - a floating point value from the 0-1 interval\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Button_SetPicture](Button_SetPicture.md), [Button_SetOverlay](Button_SetOverlay.md)");

static PyObject* GemRB_Button_SetPictureClipping(PyObject* self, PyObject* args)
{
	double Clipping;
	PARSE_ARGS(args, "Od", &self, &Clipping);

	Button* btn = GetView<Button>(self);
	ABORT_IF_NULL(btn);

	if (Clipping < 0.0)
		Clipping = 0.0;
	else if (Clipping > 1.0)
		Clipping = 1.0;
	btn->SetPictureClipping(Clipping);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Button_SetPicture__doc,
	     "===== Button_SetPicture =====\n\
\n\
**Metaclass Prototype:** SetPicture (PictureResRef[, DefaultResRef])\n\
\n\
**Description:** Sets the Picture of a Button Control from a BMP file or a Sprite2D.\n\
\n\
**Parameters:**\n\
  * PictureResRef - the name of the picture (a .bmp resref) or a Sprite2D object\n\
  * DefaultResRef - an alternate bmp should the picture be nonexistent\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Button_SetPicture](Button_SetPicture.md), [Button_SetPLT](Button_SetPLT.md), [Button_SetSprites](Button_SetSprites.md), [Button_SetPictureClipping](Button_SetPictureClipping.md), [Window_SetPicture](Window_SetPicture.md)");

static PyObject* GemRB_Button_SetPicture(PyObject* self, PyObject* args)
{
	PyObject *pypic, *pydefaultPic = nullptr;
	PARSE_ARGS(args, "OO|O", &self, &pypic, &pydefaultPic);

	Button* btn = GetView<Button>(self);
	if (!btn) {
		return RuntimeError("Cannot find the button!\n");
	}

	if (pypic == Py_None) {
		// clear the picture by passing None
		btn->SetPicture(nullptr);
	} else {
		Holder<Sprite2D> pic = SpriteFromPy(pypic);

		if (!pic && pydefaultPic) {
			// use default pic
			pic = SpriteFromPy(pydefaultPic);
		}
		if (!pic) {
			btn->SetPicture(nullptr);
			Log(ERROR, "GUIScript", "Neither picture resource found!\n");
			Py_RETURN_NONE;
		}

		btn->SetPicture(std::move(pic));
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Button_SetPLT__doc,
	     "===== Button_SetPLT =====\n\
\n\
**Metaclass Prototype:** SetPLT (PLTResRef, ColorDict[, type])\n\
\n\
**Description:** Sets the Picture of a Button Control from a PLT file. \n\
Sets up the palette based on the colors contained in ColorDict, where \n\
the key is the stat coresponding to the color.\n\
\n\
**Parameters:**\n\
  * PLTResRef - the name of the picture (a .plt resref)\n\
  * ColorDict - dictionary of up to 8 color stats mapped to indices in the global palette\n\
  * type - the byte to use from the gradients:\n\
    * 0 Body (robe or armour)\n\
    * 1 Weapon\
    * 2 Shield\n\
    * 3 Helmet\n\
\n\
**Example:**\n\
\n\
    import PaperDoll\n\
    pc = GemRB.GameGetSelectedPCSingle ()\n\
    stats = PaperDoll.ColorStatsFromPC (pc)\n\
    Button.SetPLT (PaperDoll.GetActorPaperDoll (pc), stats)\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Button_SetPicture](Button_SetPicture.md)");

static PyObject* GemRB_Button_SetPLT(PyObject* self, PyObject* args)
{
	int type = 0;
	PyObject* colors;
	PyObject* pyref;

	PARSE_ARGS(args, "OOO|i", &self, &pyref, &colors, &type);

	Button* btn = GetView<Button>(self);
	ABORT_IF_NULL(btn);

	ResRef ResRef = ResRefFromPy(pyref);

	//empty image
	if (ResRef.IsEmpty() || IsStar(ResRef)) {
		btn->SetPicture(nullptr);
		Py_RETURN_NONE;
	}

	// the 8th doesn't have a stat, so it will always be 0 (not -1 just to maintain parity with previous code)
	ieDword col[8] { ieDword(-1), ieDword(-1), ieDword(-1), ieDword(-1), ieDword(-1), ieDword(-1), ieDword(-1), 0 };
	Actor::stat_t keys[8] { IE_METAL_COLOR, IE_MINOR_COLOR, IE_MAJOR_COLOR, IE_SKIN_COLOR, IE_LEATHER_COLOR, IE_ARMOR_COLOR, IE_HAIR_COLOR };
	for (int i = 0; i < 8; ++i) {
		PyObject* key = PyLong_FromLong(keys[i]);
		PyObject* obj = PyDict_GetItem(colors, key);
		Py_DecRef(key);
		if (obj) {
			col[i] = ieDword(PyLong_AsLong(obj));
		}
	}

	Holder<Sprite2D> Picture;
	Holder<Sprite2D> Picture2;

	// NOTE: it seems nobody actually wants to use external palettes!
	// the only users with external plts are in bg2, but they don't match the bam:
	//   lvl9 shapeshift targets: troll, golem, fire elemental, illithid, wolfwere
	// 1pp deliberately breaks palettes for the bam to be used (so the original did support)
	// ... but also not all are identical and we'd be missing half-orcs
	// so we need to prefer PLTs to BAMs, but avoid bad ones
	ResourceHolder<PalettedImageMgr> im = gamedata->GetResourceHolder<PalettedImageMgr>(ResRef, true, IE_PLT_CLASS_ID);
	if (!im) {
		// the PLT doesn't exist or is bad, so try BAM
		Picture = GetPaperdollImage(ResRef, col[0] == 0xFFFFFFFF ? 0 : col, Picture2, (unsigned int) type);
		if (!Picture) {
			Log(ERROR, "Button_SetPLT", "Paperdoll picture is null ({})", ResRef);
			Py_RETURN_NONE;
		}
	} else {
		// use PLT
		Picture = im->GetSprite2D(type, col);
		if (!Picture) {
			Log(ERROR, "Button_SetPLT", "Picture is null ({})", ResRef);
		}
	}

	if (type == 0)
		btn->ClearPictureList();
	btn->StackPicture(Picture);
	if (Picture2) {
		btn->SetFlags(IE_GUI_BUTTON_BG1_PAPERDOLL, BitOp::OR);
		btn->StackPicture(Picture2);
	} else if (type == 0) {
		btn->SetFlags(IE_GUI_BUTTON_BG1_PAPERDOLL, BitOp::NAND);
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetSprite__doc,
	     "===== GetSprite =====\n\
\n\
**Prototype:** GemRB.GetSprite (resref[, grad, cycle, frame, size])\n\
\n\
**Description:** Return a Sprite2D for a given resref. If \n\
the supplied color gradient value is the default -1, then no palette change, \n\
if it is >=0, then it changes the 4-16 palette entries of the Sprite palette. Since it \n\
uses 12 colors palette, it has issues in PST.\n\
\n\
**Parameters:**\n\
  * resref - the name of the BAM animation (a .bam resref)\n\
  * grad - the gradient number, (-1 is no gradient)\n\
  * cycle, frame - the cycle and frame index of the picture in the bam\n\
  * size - get the sprite dimensions instead\n\
\n\
**Return value:** N/A\n");

static PyObject* GemRB_GetSprite(PyObject* /*self*/, PyObject* args)
{
	int cycle = 0;
	int frame = 0;
	int palidx = -1;
	int size = 0;
	PyObject* pyObj;
	PARSE_ARGS(args, "O|iiii", &pyObj, &palidx, &cycle, &frame, &size);

	Holder<Sprite2D> spr;
	if (PyUnicode_Check(pyObj)) {
		const ResRef& resref = ResRefFromPy(pyObj);
		auto af = gamedata->GetFactoryResourceAs<const AnimationFactory>(resref, IE_BAM_CLASS_ID);
		if (af) {
			spr = af->GetFrame(frame, cycle);
		}
	}

	if (spr == nullptr) {
		Size dims;
		spr = SpriteFromPy(pyObj, &dims);
		if (size) {
			PyObject* dict = PyDict_New();
			PyDict_SetItemString(dict, "w", DecRef(PyLong_FromLong, dims.w));
			PyDict_SetItemString(dict, "h", DecRef(PyLong_FromLong, dims.h));
			return dict;
		}
	}

	if (spr == nullptr) {
		Py_RETURN_NONE;
	}

	if (palidx >= 0) {
		spr = spr->copy();
		auto pal = spr->GetPalette();
		ABORT_IF_NULL(pal);
		Holder<Palette> newpal = MakeHolder<Palette>(*pal);
		const auto& pal16 = core->GetPalette16(static_cast<uint8_t>(palidx));
		newpal->CopyColors(4, &pal16[0], &pal16[12]);
		spr->SetPalette(newpal);
	}

	return PyObject_FromHolder<Sprite2D>(std::move(spr));
}

PyDoc_STRVAR(GemRB_Button_SetAnimation__doc,
	     "===== Button_SetAnimation =====\n\
\n\
**Metaclass Prototype:** SetAnimation (Animation[, Cycle, Flags, Cols])\n\
\n\
**Description:**  Sets the animation of a Button from\n\
a BAM file with optional cycle or a list of Sprite2D objects and a duration.\n\
Optionally Flags can be used to specify the animation flags.\n\
\n\
**Parameters:** \n\
  * GButton - the button\n\
  * Animation - resref of the animation, or a list of Sprite2D\
  * Cycle - (optional) number of the cycle to use if using a BAM, otherwise the duration (in ms) required for the animation.\n\
  * Flags - (optional) set the animation flags \n\
  * Cols - (optional) a list of Colors to apply as the palette\n\
\n\
**Return value:** N/A\n");

static PyObject* GemRB_Button_SetAnimation(PyObject* self, PyObject* args)
{
	PyObject* pyAnim = nullptr;
	int cycle = 0;
	int flags = 0;
	PyObject* cols = nullptr;
	PARSE_ARGS(args, "OO|iiO", &self, &pyAnim, &cycle, &flags, &cols);

	Button* btn = GetView<Button>(self);
	ABORT_IF_NULL(btn);

	if (pyAnim == Py_None) {
		btn->SetAnimation(nullptr);
		Py_RETURN_NONE;
	}

	if (cols && !PyList_Check(cols)) {
		return RuntimeError("Invalid argument for 'cols'");
	}

	float fps = ANI_DEFAULT_FRAMERATE;
	std::shared_ptr<Animation> anim;
	if (PyUnicode_Check(pyAnim)) {
		const ResRef& ref = ResRefFromPy(pyAnim);
		auto af = gamedata->GetFactoryResourceAs<AnimationFactory>(ref, IE_BAM_CLASS_ID);
		ABORT_IF_NULL(af);
		anim = af->GetCycle(cycle);
	} else if (PyList_Check(pyAnim)) {
		std::vector<Holder<Sprite2D>> frames;
		for (Py_ssize_t i = 0; i < PyList_Size(pyAnim); ++i) {
			PyObject* item = PyList_GetItem(pyAnim, i);
			frames.push_back(SpriteFromPy(item));
		}

		fps = frames.size() / (cycle / 1000.0f);
		anim = std::make_shared<Animation>(std::move(frames), fps);
	}

	ABORT_IF_NULL(anim);

	if (cols) {
		ieDword indices[8] {};
		Py_ssize_t min = std::min<Py_ssize_t>(8, PyList_Size(cols));
		for (Py_ssize_t i = 0; i < min; i++) {
			PyObject* item = PyList_GetItem(cols, i);
			indices[i] = static_cast<ieDword>(PyLong_AsLong(item));
		}
		// assumes all sprites share a palette
		auto spr = anim->GetFrame(0);
		auto pal = spr->GetPalette();
		*pal = SetupPaperdollColours(indices, 0);
	}

	constexpr auto GAMEANIM = Animation::Flags::Unused; // repurpose the unused bit
	Animation::Flags animFlags = Animation::Flags(flags);
	anim->fps = fps;
	anim->flags = (animFlags | Animation::Flags::Active) & ~GAMEANIM;
	anim->gameAnimation = bool(animFlags & GAMEANIM);

	btn->SetAnimation(MakeHolder<SpriteAnimation>(std::move(anim)));

	Py_RETURN_NONE;
}


PyDoc_STRVAR(GemRB_ValidTarget__doc,
	     "===== ValidTarget =====\n\
\n\
**Prototype:** GemRB.ValidTarget (PartyID, flags)\n\
\n\
**Description:** Checks if an actor is valid for various purposes, like \n\
being visible, selectable, dead, etc.\n\
\n\
**Parameters:** \n\
  * PartyID - party ID or global ID of the actor to check\n\
  * flags   - bits to check against (see GameControlSetTargetMode)\n\
\n\
**See also:** [GameControlSetTargetMode](GameControlSetTargetMode.md)\n\
\n\
**Return value:** boolean");

static PyObject* GemRB_ValidTarget(PyObject* /*self*/, PyObject* args)
{
	int globalID, flags;
	PARSE_ARGS(args, "ii", &globalID, &flags);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	RETURN_BOOL(actor->ValidTarget(flags, actor));
}


PyDoc_STRVAR(GemRB_VerbalConstant__doc,
	     "===== VerbalConstant =====\n\
\n\
**Prototype:** GemRB.VerbalConstant (globalID, str)\n\
\n\
**Description:**  Plays a Character's SoundSet entry.\n\
\n\
**Parameters:** \n\
  * globalID - party ID or global ID of the actor to use\n\
  * str - verbal constant index (0-100)\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_VerbalConstant(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	Verbal str;

	if (!PyArg_ParseTuple(args, "iI", &globalID, &str)) {
		return AttributeError(GemRB_VerbalConstant__doc);
	}

	GET_GAME();
	GET_ACTOR_GLOBAL();

	if (str >= Verbal::count) {
		return AttributeError("SoundSet Entry is too large");
	}

	//get soundset based string constant
	std::string sound = fmt::format("{}{}{}{:02d}", fmt::WideToChar { actor->PCStats->SoundFolder }, PathDelimiter, actor->PCStats->SoundSet, str);
	auto config =
		core->GetAudioSettings().ConfigPresetDialog(
			actor->InParty ? SFXChannel(ieByte(SFXChannel::Char0) + actor->InParty - 1) : SFXChannel::Dialog);
	core->GetAudioPlayback().PlaySpeech(sound, config);
	Py_RETURN_NONE;
}


PyDoc_STRVAR(GemRB_PlaySound__doc,
	     "===== PlaySound =====\n\
\n\
**Prototype:** GemRB.PlaySound (SoundResource[, channel, xpos, ypos, type])\n\
**Prototype:** GemRB.PlaySound (DefSoundIndex[, channel])\n\
**Prototype:** GemRB.PlaySound (None)\n\
\n\
**Description:** Plays a sound identified by resource reference or \n\
defsound.2da index. If there is a single PC selected, then it will play the \n\
sound as if it was said by that PC (EAX).\n\
\n\
**Parameters:**\n\
  * SoundResource - a sound resref (the format could be raw pcm, wavc or  ogg; 8/16 bit; mono/stereo). Use the None python object to simply stop the previous sound.\n\
  * DefSoundIndex - the sound index into defsound.2da\n\
  * channel - the name of the channel the sound should be played on (optional, defaults to 'GUI'\n\
  * xpos - x coordinate of the position where the sound should be played (optional)\n\
  * ypos - y coordinate of the position where the sound should be played (optional)\n\
  * type - defaults to 1, use 4 for speeches or other sounds that should stop the previous sounds (optional)\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [LoadMusicPL](LoadMusicPL.md)");

static PyObject* GemRB_PlaySound(PyObject* /*self*/, PyObject* args)
{
	char* channelName = nullptr;
	Point pos;
	unsigned int flags = 0;
	SFXChannel channel = SFXChannel::GUI;
	int index;

	if (PyArg_ParseTuple(args, "i|z", &index, &channelName)) {
		if (channelName) {
			channel = AudioSettings::GetChannelByName(StringView { channelName });
		}
		core->GetAudioPlayback().PlayDefaultSound(index, channel);
	} else {
		PyErr_Clear(); //clearing the exception
		PyObject* pyref = nullptr;
		if (!PyArg_ParseTuple(args, "O|ziii", &pyref, &channelName, &pos.x, &pos.y, &flags)) {
			return AttributeError(GemRB_PlaySound__doc);
		}

		if (channelName) {
			channel = AudioSettings::GetChannelByName(StringView { channelName });
		}

		auto config = core->GetAudioSettings().ConfigPresetScreenAction(channel);
		if (!pos.IsZero()) {
			config = core->GetAudioSettings().ConfigPresetByChannel(channel, pos);
		}

		if (pyref == Py_None && (flags & GEM_SND_SPEECH)) {
			core->GetAudioPlayback().StopSpeech();
		} else if (PyUnicode_Check(pyref)) {
			auto mbString = MBStringFromString(PyString_AsStringObj(pyref));
			auto mbResource = StringView { mbString };

			core->GetAudioPlayback().Play(mbResource, config);
		} else {
			core->GetAudioPlayback().Play(PyString_AsStringView(pyref), config);
		}
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Quit__doc,
	     "===== Quit =====\n\
\n\
**Prototype:** GemRB.Quit ()\n\
\n\
**Description:** Quits GemRB immediately.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [QuitGame](QuitGame.md)\n\
");

static PyObject* GemRB_Quit(PyObject* /*self*/, PyObject* /*args*/)
{
	core->QuitFlag |= QF_EXITGAME;
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_LoadMusicPL__doc,
	     "===== LoadMusicPL =====\n\
\n\
**Prototype:** GemRB.LoadMusicPL (MusicPlayListResource[, HardEnd])\n\
\n\
**Description:** Loads and starts a Music PlayList.\n\
\n\
**Parameters:**\n\
  * MusicPlayListResource - a .mus resref\n\
  * HardEnd - off by default, set to 1 to disable the fading at the end\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [SoftEndPL](SoftEndPL.md), [HardEndPL](HardEndPL.md)");

static PyObject* GemRB_LoadMusicPL(PyObject* /*self*/, PyObject* args)
{
	const char* pl = nullptr;
	int HardEnd = 0;
	PARSE_ARGS(args, "s|i", &pl, &HardEnd);

	core->GetMusicMgr()->SwitchPlayList(ieVariable(pl), HardEnd);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SoftEndPL__doc,
	     "===== SoftEndPL =====\n\
\n\
**Prototype:** GemRB.SoftEndPL ()\n\
\n\
**Description:** Ends the currently playing Music Playlist softly.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [HardEndPL](HardEndPL.md)");

static PyObject* GemRB_SoftEndPL(PyObject* /*self*/, PyObject* /*args*/)
{
	core->GetMusicMgr()->End();

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_HardEndPL__doc,
	     "===== HardEndPL =====\n\
\n\
**Prototype:** GemRB.HardEndPL ()\n\
\n\
**Description:** Ends a Music Playlist immediately.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [SoftEndPL](SoftEndPL.md)\n\
");

static PyObject* GemRB_HardEndPL(PyObject* /*self*/, PyObject* /*args*/)
{
	core->GetMusicMgr()->HardEnd();

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetToken__doc,
	     "===== SetToken =====\n\
\n\
**Prototype:** GemRB.SetToken(VariableName, Value)\n\
\n\
**Description:** Set/Create a token to be replaced in StrRefs. QueryText() \n\
will use the actual value of the token when it encounters '<token>' \n\
substrings in a retrieved dialog.tlk entry. Some tokens are hardcoded and \n\
you can't affect QueryText() by setting them. Usage of those tokens should \n\
be avoided. The hardcoded token list:\n\
  * FIGHTERTYPE  - always resolves to strref #10174\n\
  * RACE         - always resolves to the race of the last speaker\n\
  * GABBER       - always resolves to the longname of the last speaker\n\
  * SIRMAAM      - strref #27473/#27475 depending on last speaker's gender\n\
  * GIRLBOY      - strref #27477/#27476 depending on last speaker's gender\n\
  * BROTHERSISTER- strref #27478/#27479 ...\n\
  * LADYLORD     - strref #27481/#27480 ...\n\
  * MALEFEMALE   - strref #27483/#27482 ...\n\
  * HESHE        - strref #27485/#27484 ...\n\
  * HISHER       - strref #27487/#27486 ...\n\
  * HIMHER       - strref #27487/#27488 ...\n\
  * MANWOMAN     - strref #27490/#27489 ...\n\
  * PRO_*        - same as above with protagonist\n\
\n\
**Parameters:**\n\
  *  VariableName - the name of the variable (shorter than 32!)\n\
  *  Value        - string or None, the value of the token\n\
\n\
**Examples:**\n\
\n\
    ClassTitle = CommonTables.ClassText.GetValue (Class, 'MIXED', GTV_REF)\n\
    GemRB.SetToken ('CLASS', ClassTitle)\n\
    # force an update of the string by refetching it\n\
    TextArea.SetText (GemRB.GetString (16480))\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetToken](GetToken.md), [Control_QueryText](Control_QueryText.md), [Control_SetText](Control_SetText.md)\n\
");

static PyObject* GemRB_SetToken(PyObject* /*self*/, PyObject* args)
{
	PyObject* Variable;
	PyObject* value;
	PARSE_ARGS(args, "OO", &Variable, &value);

	if (value == Py_None) {
		core->GetTokenDictionary().erase(ieVariableFromPy(Variable));
	} else {
		core->GetTokenDictionary()[ieVariableFromPy(Variable)] = PyString_AsStringObj(value);
	}

	Py_RETURN_NONE;
}

constexpr int32_t Py_NoneAsInt = -12345; // unlikely magic number

PyDoc_STRVAR(GemRB_SetVar__doc,
	     "===== SetVar =====\n\
\n\
**Prototype:** GemRB.SetVar (VariableName, Value)\n\
\n\
**Description:** Set a Variable of the Global Dictionary. This is an \n\
independent dictionary from the gamescript. It contains configuration \n\
variables, and provides a flexible interface between guiscript and the \n\
engine core. There are some reserved names that are referenced from the \n\
core, these are described in different places:\n\
  * variable  : described in\n\
  * PlayMode  - LoadGame\n\
  * *Window   - HideGUI\n\
  * *Position - HideGUI\n\
  * Progress  - data_exchange\n\
\n\
**Parameters:**\n\
  * VariableName - the name of the variable (shorter than 32!)\n\
  * Value        - numeric, the new value\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:**\n\
\n\
    GemRB.SetVar ('ActWinID', ActionsWindow.ID)\n\
    GemRB.SetVar ('ActionsPosition', 4)\n\
\n\
**See also:** [Control_SetVarAssoc](Control_SetVarAssoc.md), [SetToken](SetToken.md), [LoadGame](LoadGame.md), [HideGUI](HideGUI.md)");

static PyObject* GemRB_SetVar(PyObject* /*self*/, PyObject* args)
{
	PyObject* Variable;
	PyObject* pynum = nullptr;
	PARSE_ARGS(args, "OO", &Variable, &pynum);

	int32_t val = Py_NoneAsInt; // matching type contained by variables_t
	if (PyLong_Check(pynum)) {
		val = static_cast<int32_t>(PyLong_AsUnsignedLongMask(pynum));
		if (PyErr_Occurred()) { // PyLong_AsUnsignedLongMask returns -1 on error
			PyErr_Print();
		}
	} else if (pynum != Py_None) {
		return RuntimeError("Expected a numeric or None type.");
	}

	core->GetDictionary().Set(PyString_AsStringView(Variable), val);

	//this is a hack to update the settings deeper in the core
	UpdateActorConfig();
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetGUIFlags__doc,
	     "===== GetGUIFlags =====\n\
\n\
**Prototype:** GemRB.GetGUIFlags ()\n\
\n\
**Description:** Returns current GUI flags. Works only when a game is loaded.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** integer (GS_ flag bits)");

static PyObject* GemRB_GetGUIFlags(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();

	return PyLong_FromLong(game->ControlStatus);
}

PyDoc_STRVAR(GemRB_GetToken__doc,
	     "===== GetToken =====\n\
\n\
**Prototype:** GemRB.GetToken (VariableName)\n\
\n\
**Description:** Get a Variable value from the Token Dictionary. Tokens are \n\
string values, used both by the game scripts and the GUI scripts.\n\
\n\
**Parameters:**\n\
  * VariableName - name of the variable (shorter than 32!)\n\
\n\
**Return value:** string value of the token or None if it doesn't exist\n\
\n\
**Examples:**\n\
\n\
    TextArea.Append (GemRB.GetToken ('CHARNAME'))\n\
\n\
The above example will add the protagonist's name to the TextArea (if the token was set correctly).\n\
\n\
**See also:** [SetToken](SetToken.md), [Control_QueryText](Control_QueryText.md)\n\
");

static PyObject* GemRB_GetToken(PyObject* /*self*/, PyObject* args)
{
	PyObject* Variable;
	PARSE_ARGS(args, "O", &Variable);

	auto& tokens = core->GetTokenDictionary();
	auto lookup = tokens.find(ieVariableFromPy(Variable));
	if (lookup != tokens.cend()) {
		return PyString_FromStringObj(lookup->second);
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetVar__doc,
	     "===== GetVar =====\n\
\n\
**Prototype:** GemRB.GetVar (VariableName)\n\
\n\
**Description:** Get a Variable value from the Global Dictionary. Controls \n\
could be set up to be associated with such a variable. Even multiple \n\
controls could affect the same variable.\n\
\n\
**Parameters:**\n\
  * VariableName - name of the variable (shorter than 32!)\n\
\n\
**Return value:** numeric, 0 if the variable doesn't exist\n\
\n\
**Examples:**\n\
\n\
    selected = GemRB.GetVar ('SelectedMovie')\n\
\n\
**See also:** [SetVar](SetVar.md), [Control_SetVarAssoc](Control_SetVarAssoc.md)\n\
");

static PyObject* GemRB_GetVar(PyObject* /*self*/, PyObject* args)
{
	PyObject* Variable;
	PARSE_ARGS(args, "O", &Variable);

	auto varName = PyString_AsStringView(Variable);
	// we return None for both missing keys and for None itself
	int32_t value = core->GetDictionary().Get(varName, Py_NoneAsInt);
	if (value == Py_NoneAsInt) {
		Py_RETURN_NONE;
	}
	return PyLong_FromLong(value);
}

PyDoc_STRVAR(GemRB_CheckVar__doc,
	     "===== CheckVar =====\n\
\n\
**Prototype:** GemRB.CheckVar (VariableName, Context)\n\
\n\
**Description:** Return (and output on terminal) the value of a Game \n\
Variable. It executes the CheckVariable gamescript function in the last \n\
actor's context, or, short of that, in the current area's context. If there \n\
is no running game, it terminates the script. \n\
GetGameVar('variable') is effectively the same as CheckVar('variable','GLOBAL').\n\
\n\
**Parameters:**\n\
  * VariableName - must be shorter than 32 bytes\n\
  * Context      - must be exactly 6 bytes long\n\
  * Special cases for Context: LOCALS, GLOBAL, MYAREA\n\
\n\
**Return value:** numeric\n\
\n\
**See also:** [GetGameVar](GetGameVar.md)");

static PyObject* GemRB_CheckVar(PyObject* /*self*/, PyObject* args)
{
	char* Variable;
	PyObject* pyctx = nullptr;
	PARSE_ARGS(args, "sO", &Variable, &pyctx);
	GET_GAMECONTROL();

	const Scriptable* Sender = (Scriptable*) gc->GetLastActor();
	if (!Sender) {
		GET_GAME();

		Sender = (Scriptable*) game->GetCurrentArea();
	}

	if (!Sender) {
		Log(ERROR, "GUIScript", "No Sender!");
		return nullptr;
	}
	ResRef context = ResRefFromPy(pyctx);
	long value = CheckVariable(Sender, StringParam(Variable), context);
	Log(DEBUG, "GUIScript", "{} {}={}", context, Variable, value);
	return PyLong_FromLong(value);
}

PyDoc_STRVAR(GemRB_SetGlobal__doc,
	     "===== SetGlobal =====\n\
\n\
**Prototype:** GemRB.SetGlobal (VariableName, Context, Value)\n\
\n\
**Description:** Sets a gamescript variable to the specified numeric value.\n\
\n\
**Parameters:** \n\
  * VariableName - name of the variable\n\
  * Context - LOCALS, GLOBALS, MYAREA or area specific\n\
  * Value - value to set\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [SetVar](SetVar.md), [Control_SetVarAssoc](Control_SetVarAssoc.md), [SetToken](SetToken.md)");

static PyObject* GemRB_SetGlobal(PyObject* /*self*/, PyObject* args)
{
	char* Variable;
	PyObject* pyctx;
	int Value;
	PARSE_ARGS(args, "sOi", &Variable, &pyctx, &Value);

	GET_GAME();

	ResRef context = ResRefFromPy(pyctx);
	Command cmd(CommandVerb::SetVariable);
	if (context == "MYAREA" || context == "LOCALS") {
		GET_GAMECONTROL();

		const Scriptable* sender = gc->GetLastActor();
		if (!sender) {
			sender = game->GetCurrentArea();
		}
		if (!sender) {
			Log(ERROR, "GUIScript", "No Sender!");
			return nullptr;
		}
		cmd.target = sender->GetGlobalID();
	} // else GLOBAL, area name or KAPUTZ

	cmd.text = fmt::format("{}:{}", context, Variable);
	cmd.ints[0] = Value;
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetGameVar__doc,
	     "===== GetGameVar =====\n\
\n\
**Prototype:** GemRB.GetGameVar (VariableName)\n\
\n\
**Description:** Get a Variable value from the Game Global Dictionary. This \n\
is what gamescripts know as GLOBAL variables. \n\
\n\
**Parameters:**\n\
  * VariableName - name of the variable\n\
\n\
**Return value:** numeric\n\
\n\
**Examples:**\n\
\n\
    Chapter = GemRB.GetGameVar ('chapter')\n\
\n\
**See also:** [GetVar](GetVar.md), [GetToken](GetToken.md), [CheckVar](CheckVar.md)");

static PyObject* GemRB_GetGameVar(PyObject* /*self*/, PyObject* args)
{
	PyObject* variable;
	PARSE_ARGS(args, "O", &variable);

	GET_GAME();

	return PyLong_FromLong((unsigned long) game->GetGlobal(ieVariableFromPy(variable), 0));
}

PyDoc_STRVAR(GemRB_PlayMovie__doc,
	     "===== PlayMovie =====\n\
\n\
**Prototype:** GemRB.PlayMovie (MOVResRef[, flag=0])\n\
\n\
**Description:** Plays the named movie. Sets the configuration variable \n\
MOVResRef to 1. If flag was set to 1 it won't play the movie if the \n\
configuration variable was already set (saved in game ini).\n\
\n\
**Parameters:**\n\
  * MOVResRef - a .mve/.bik (or vlc compatible) resource reference.\n\
  * flag:\n\
      * 0 - only play the movie if it has never been played before\n\
      * 1 - always play\n\
\n\
**Return value:**\n\
  * 0 - movie played\n\
  * -1 - error occurred\n\
  * 1 - movie skipped\n\
\n\
**See also:** [SetVar](SetVar.md), [GetVar](GetVar.md)\n\
");

static PyObject* GemRB_PlayMovie(PyObject* /*self*/, PyObject* args)
{
	PyObject* string;
	int flag = 0;
	PARSE_ARGS(args, "O|i", &string, &flag);

	ResRef resref = ResRefFromPy(string);
	//Lookup will leave the flag untouched if it doesn't exist yet
	ieDword ind = core->GetDictionary().Get(resref, 0);
	if (flag)
		ind = 0;
	if (!ind) {
		ind = core->PlayMovie(resref);
	}
	return PyLong_FromLong(ind);
}

PyDoc_STRVAR(GemRB_DumpActor__doc,
	     "===== DumpActor =====\n\
\n\
**Prototype:** GemRB.DumpActor (globalID)\n\
\n\
**Description:** Prints the character's debug dump\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
\n\
**Return value:** N/A");
static PyObject* GemRB_DumpActor(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	actor->dump();
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SaveCharacter__doc,
	     "===== SaveCharacter =====\n\
\n\
**Prototype:** GemRB.SaveCharacter (PartyID, filename)\n\
\n\
**Description:** Saves (exports) the designated partymember into the Characters \n\
directory of the game. This character is importable later by a special \n\
CreatePlayer call.\n\
\n\
**Parameters:**\n\
  * PartyID  - the saved character's position in the party\n\
  * filename - the filename of the character\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:** \n\
\n\
    pc = GemRB.GameGetSelectedPCSingle ()\n\
    GemRB.SaveCharacter (pc, ExportFileName)\n\
\n\
The above example exports the currently selected character.\n\
\n\
**See also:** [CreatePlayer](CreatePlayer.md)");

static PyObject* GemRB_SaveCharacter(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PyObject* name = nullptr;
	PARSE_ARGS(args, "iO", &globalID, &name);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	return PyLong_FromLong(core->WriteCharacter(PyString_AsStringView(name), actor));
}


PyDoc_STRVAR(GemRB_SaveConfig__doc,
	     "===== SaveConfig =====\n\
\n\
**Prototype:** GemRB.SaveConfig ()\n\
\n\
**Description:** Exports the game configuration to a file.\n\
\n\
**Return value:** bool denoting success");

static PyObject* GemRB_SaveConfig(PyObject* /*self*/, PyObject* /*args*/)
{
	UpdateActorConfig(); // Button doesn't trigger this in its OnMouseUp handler where it calls SetVar
	return PyBool_FromLong(core->SaveConfig());
}

PyDoc_STRVAR(GemRB_CanSave__doc,
	     "===== CanSave =====\n\
\n\
**Prototype:** GemRB.CanSave ()\n\
\n\
**Description:** Tests whether the game can be saved non-forcibly.\n\
\n\
**Return value:** true if possible");

static PyObject* GemRB_CanSave(PyObject* /*self*/, PyObject* /*args*/)
{
	return PyBool_FromLong(SaveGameIterator::CanSave() == 0);
}

PyDoc_STRVAR(GemRB_SaveGame__doc,
	     "===== SaveGame =====\n\
\n\
**Prototype:** GemRB.SaveGame (savegame, description[, version, preview])\n\
**Prototype:** GemRB.SaveGame (position[, version, preview])\n\
\n\
**Description:** Saves the current game. If version is given, it will save \n\
to a specific SAV version.\n\
\n\
**Parameters:**\n\
  * position - the saved game's index; 0 and 1 are reserved\n\
  * savegame - a save game python object (GetSaveGames)\n\
  * description - the string that will also appear in the filename\n\
  * version - an optional SAV version override\n\
  * preview - an optional GSprite2D with an area screenshot\n\
\n\
**Return value:** 0 on success\n\
\n\
**Examples:** \n\
\n\
    GemRB.SaveGame (10, 'After meeting Dhall')\n\
\n\
**See also:** [LoadGame](LoadGame.md), [SaveCharacter](SaveCharacter.md), [GetGamePreview](GetGamePreview.md)");

static PyObject* GemRB_SaveGame(PyObject* /*self*/, PyObject* args)
{
	PyObject* obj;
	int slot = -1;
	int Version = -1;
	PyObject* folder = nullptr;
	PyObject* preview = Py_None;

	if (!PyArg_ParseTuple(args, "OO|iO", &obj, &folder, &Version, &preview)) {
		PyErr_Clear();
		PARSE_ARGS(args, "i|iO", &slot, &Version, &preview);
	}

	GET_GAME();

	if (PresentationClient* client = core->GetPresentationClient()) {
		// a session client has nothing to write to: its server saves, at the tick the command
		// is for, into the session's save layer (fork/VALHALLA.md, "Saves")
		Command cmd(CommandVerb::SaveGame);
		if (slot == -1) {
			Holder<SaveGame> save = CObject<SaveGame>(obj);
			cmd.ints[0] = 0;
			cmd.ints[1] = save ? save->GetSaveID() : 0;
			cmd.text = MBStringFromString(PyString_AsStringObj(folder));
			size_t keep = std::min<size_t>(cmd.text.size(), 64);
			while (keep > 0 && keep < cmd.text.size() && (uint8_t(cmd.text[keep]) & 0xC0) == 0x80) {
				--keep; // not inside a character
			}
			cmd.text.resize(keep);
		} else {
			cmd.ints[0] = 1;
			cmd.ints[1] = slot;
		}
		if (!client->SendSessionCommand(cmd)) return PyLong_FromLong(GEM_ERROR);
		return PyLong_FromLong(GEM_OK);
	}

	const auto& sgip = core->GetSaveGameIterator();
	if (!sgip) {
		return RuntimeError("No savegame iterator");
	}

	Holder<Sprite2D> areaPic;
	if (preview != Py_None) {
		areaPic = SpriteFromPy(preview);
	}

	if (Version > 0) {
		game->version = static_cast<GAMVersion>(Version);
	}
	if (slot == -1) {
		CObject<SaveGame> save(obj);

		return PyLong_FromLong(sgip->CreateSaveGame(save, PyString_AsStringObj(folder), std::move(areaPic)));
	} else {
		return PyLong_FromLong(sgip->CreateSaveGame(slot, core->config.MultipleQuickSaves, std::move(areaPic)));
	}
}

PyDoc_STRVAR(GemRB_GetSaveGames__doc,
	     "===== GetSaveGames =====\n\
\n\
**Prototype:** GemRB.GetSaveGameCount ()\n\
\n\
**Description:** Returns a list of saved games.\n\
\n\
**Return value:** python list");

static PyObject* GemRB_GetSaveGames(PyObject* /*self*/, PyObject* /*args*/)
{
	return MakePyList<SaveGame>(core->GetSaveGameIterator()->GetSaveGames());
}

PyDoc_STRVAR(GemRB_DeleteSaveGame__doc,
	     "===== DeleteSaveGame =====\n\
\n\
**Prototype:** GemRB.DeleteSaveGame (Slot)\n\
\n\
**Description:** Deletes a saved game folder completely.\n\
\n\
**Parameters:**\n\
  * Slot - saved game object\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetSaveGames](GetSaveGames.md)");

static PyObject* GemRB_DeleteSaveGame(PyObject* /*self*/, PyObject* args)
{
	PyObject* Slot;
	PARSE_ARGS(args, "O", &Slot);

	CObject<SaveGame> game(Slot);
	core->GetSaveGameIterator()->DeleteSaveGame(game);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SaveGame_GetName__doc,
	     "===== SaveGame_GetName =====\n\
\n\
**Prototype:** GemRB.SaveGame_GetName ()\n\
\n\
**Metaclass Prototype:** GetName ()\n\
\n\
**Description:**  Returns name of the saved game.\n\
\n\
**Return value:** string/int");

static PyObject* GemRB_SaveGame_GetName(PyObject* /*self*/, PyObject* args)
{
	PyObject* Slot;
	PARSE_ARGS(args, "O", &Slot);

	Holder<SaveGame> save = CObject<SaveGame>(Slot);
	const auto& name = save->GetName();

	return PyString_FromStringObj(name);
}

PyDoc_STRVAR(GemRB_SaveGame_GetDate__doc,
	     "===== SaveGame_GetDate =====\n\
\n\
**Prototype:** GemRB.SaveGame_GetDate ()\n\
\n\
**Metaclass Prototype:** GetDate ()\n\
\n\
**Description:** Returns date of the saved game.\n\
\n\
**Return value:** string/int");

static PyObject* GemRB_SaveGame_GetDate(PyObject* /*self*/, PyObject* args)
{
	PyObject* Slot;
	PARSE_ARGS(args, "O", &Slot);

	Holder<SaveGame> save = CObject<SaveGame>(Slot);
	const std::string& date = save->GetDate();
	return PyUnicode_Decode(date.c_str(), date.length(), core->config.SystemEncoding.c_str(), "strict");
}

PyDoc_STRVAR(GemRB_SaveGame_GetGameDate__doc,
	     "===== SaveGame_GetGameDate =====\n\
\n\
**Prototype:** GemRB.SaveGame_GetGameDate ()\n\
\n\
**Metaclass Prototype:** GetGameDate ()\n\
\n\
**Description:** Returns game date of the saved game.\n\
\n\
**Return value:** string/int");

static PyObject* GemRB_SaveGame_GetGameDate(PyObject* /*self*/, PyObject* args)
{
	PyObject* Slot;
	PARSE_ARGS(args, "O", &Slot);

	Holder<SaveGame> save = CObject<SaveGame>(Slot);
	const std::string& date = save->GetGameDate();
	return PyUnicode_Decode(date.c_str(), date.length(), core->TLKEncoding.encoding.c_str(), "strict");
}

PyDoc_STRVAR(GemRB_SaveGame_GetSaveID__doc,
	     "===== SaveGame_GetSaveID =====\n\
\n\
**Prototype:** GemRB.SaveGame_GetSaveID ()\n\
\n\
**Metaclass Prototype:** GetSaveID ()\n\
\n\
**Description:** Returns ID of the saved game.\n\
\n\
**Return value:** string/int");

static PyObject* GemRB_SaveGame_GetSaveID(PyObject* /*self*/, PyObject* args)
{
	PyObject* Slot;
	PARSE_ARGS(args, "O", &Slot);

	Holder<SaveGame> save = CObject<SaveGame>(Slot);
	return PyLong_FromLong(save->GetSaveID());
}

PyDoc_STRVAR(GemRB_SaveGame_GetPreview__doc,
	     "===== SaveGame_GetPreview =====\n\
\n\
**Prototype:** GemRB.SaveGame_GetPreview ()\n\
\n\
**Metaclass Prototype:** GetPreview ()\n\
\n\
**Description:** Returns preview of the saved game.\n\
\n\
**Return value:** string/int");

static PyObject* GemRB_SaveGame_GetPreview(PyObject* /*self*/, PyObject* args)
{
	PyObject* Slot;
	PARSE_ARGS(args, "O", &Slot);

	Holder<SaveGame> save = CObject<SaveGame>(Slot);
	return PyObject_FromHolder<Sprite2D>(save->GetPreview());
}

PyDoc_STRVAR(GemRB_SaveGame_GetPortrait__doc,
	     "===== SaveGame_GetPortrait =====\n\
\n\
**Prototype:** GemRB.SaveGame_GetPortrait (save, index)\n\
\n\
**Metaclass Prototype:** GetPortrait (index)\n\
\n\
**Description:** Returns portrait of the saved game.\n\
\n\
**Parameters:** \n\
  * save - save game object\n\
  * index - portrait index\n\
\n\
**Return value:** string/int");

static PyObject* GemRB_SaveGame_GetPortrait(PyObject* /*self*/, PyObject* args)
{
	PyObject* Slot;
	int index;
	PARSE_ARGS(args, "Oi", &Slot, &index);

	Holder<SaveGame> save = CObject<SaveGame>(Slot);
	return PyObject_FromHolder<Sprite2D>(save->GetPortrait(index));
}

PyDoc_STRVAR(GemRB_GetGamePreview__doc,
	     "===== GetGamePreview =====\n\
\n\
**Prototype:** GemRB.GetGamePreview ()\n\
\n\
**Description:** Gets current game area preview.\n\
\n\
**Return value:** python image object");

static PyObject* GemRB_GetGamePreview(PyObject* /*self*/, PyObject* /*args*/)
{
	// we need this also for new saves, where the preview has not been generated yet
	// it's done as part of the saving process and results in a file, so creating a temporary
	// save just to grab its screenshot is overkill
	WindowManager* wm = core->GetWindowManager();
	if (!wm) Py_RETURN_NONE;

	// scale down to get more of the screen and reduce the size
	Holder<Sprite2D> preview = wm->GetScreenshotPreview();
	return PyObject_FromHolder<Sprite2D>(std::move(preview));
}

PyDoc_STRVAR(GemRB_Roll__doc,
	     "===== Roll =====\n\
\n\
**Prototype:** GemRB.Roll (Dice, Size, Add)\n\
\n\
**Description:** Calls traditional dice roll calculation.\n\
\n\
**Parameters:**\n\
  * Dice - the number of the dice.\n\
  * Size - the size of the die.\n\
  * Add  - add this value directly to the sum\n\
\n\
**Return value:** numeric\n\
\n\
**Examples:** \n\
\n\
    dice = 3\n\
    size = 5\n\
    v = GemRB.Roll (dice, size, 3)\n\
\n\
The above example generates a 3d5+3 number.");

static PyObject* GemRB_Roll(PyObject* /*self*/, PyObject* args)
{
	int Dice, Size, Add;
	PARSE_ARGS(args, "iii", &Dice, &Size, &Add);
	return PyLong_FromLong(core->Roll(Dice, Size, Add));
}

// appends matching paths in dirIt to the first argument
static void ExtractPaths(std::vector<String>& strings, DirectoryIterator& dirIt, RESOURCE_DIRECTORY type, bool dirs)
{
	if (!dirIt) return;

	do {
		const path_t& name = dirIt.GetName();
		if (name[0] == '.' || dirIt.IsDirectory() != dirs) {
			continue;
		}

		String string = StringFromUtf8(name.c_str());
		if (dirs) {
			strings.emplace_back(std::move(string));
			continue;
		}

		size_t pos = string.find_last_of(u'.');
		if (pos == String::npos) {
			continue;
		}
		if (type == DIRECTORY_CHR_SOUNDS) {
			if (pos == 0) {
				continue;
			} else {
				--pos;
			}
		}
		string.resize(pos);
		strings.emplace_back(std::move(string));
	} while (++dirIt);
}

PyDoc_STRVAR(GemRB_TextArea_ListResources__doc,
	     "===== TextArea_ListResources =====\n\
\n\
**Metaclass Prototype:** ListResources (type [, flags])\n\
\n\
**Description:** Lists the resources of 'type' as selectable options in the TextArea.\n\
\n\
**Parameters:** \n\
  * type - one of CHR_PORTRAITS, CHR_SOUNDS, CHR_EXPORTS or CHR_SCRIPTS\n\
  * flags:\n\
    - for CHR_PORTRAITS chooses suffix: 0 'M', 1 'S', 2 'L'\n\
\n\
**Return value:** list - the list of options added to the TextArea");

static PyObject* GemRB_TextArea_ListResources(PyObject* self, PyObject* args)
{
	RESOURCE_DIRECTORY type;
	int flags = 0;
	PARSE_ARGS(args, "Oi|i", &self, &type, &flags);
	TextArea* ta = GetView<TextArea>(self);
	ABORT_IF_NULL(ta);

	bool dirs = false;
	auto suffix = "S";
	DirectoryIterator::FileFilterPredicate extra;
	switch (type) {
		case DIRECTORY_CHR_PORTRAITS:
			if (flags & 1) suffix = "M";
			if (flags & 2) suffix = "L";
			extra = std::make_shared<EndsWithFilter>(suffix);
			break;
		case DIRECTORY_CHR_SOUNDS:
			if (core->HasFeature(GFFlags::SOUNDFOLDERS)) {
				dirs = true;
			} else {
				extra = std::make_shared<EndsWithFilter>("A");
			}
			break;
		case DIRECTORY_CHR_EXPORTS:
		case DIRECTORY_CHR_SCRIPTS:
		default:
			break;
	}

	int itflags = DirectoryIterator::Files;
	itflags |= dirs ? DirectoryIterator::Directories : 0;

	// the entries of every folder they come from (the game's, the language's for an EE's voice
	// sets, the user's profile), each name once
	std::vector<String> strings;
	std::vector<SelectOption> TAOptions;
	for (DirectoryIterator& dirit : core->GetResourceDirectories(type)) {
		if (extra) dirit.SetFilterPredicate(extra, true);
		dirit.SetFlags(itflags, true);
		ExtractPaths(strings, dirit, type, dirs);
	}
	std::sort(strings.begin(), strings.end(), [](const String& a, const String& b) {
		return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [](char16_t x, char16_t y) { return towlower(x) < towlower(y); });
	});
	strings.erase(std::unique(strings.begin(), strings.end(), [](const String& a, const String& b) {
			      return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char16_t x, char16_t y) { return towlower(x) == towlower(y); });
		      }),
		      strings.end());
	for (size_t i = 0; i < strings.size(); i++) {
		TAOptions.emplace_back(i, strings[i]);
	}
	ta->SetSelectOptions(TAOptions, false);

	return MakePyList<const String&, PyString_FromStringObj>(strings);
}

PyDoc_STRVAR(GemRB_TextArea_SetOptions__doc,
	     "===== TextArea_SetOptions =====\n\
\n\
**Metaclass Prototype:** SetOptions (Options)\n\
\n\
**Description:** Set the selectable options for the TextArea\n\
\n\
**Parameters:** \n\
  * Options - python list of options\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_TextArea_SetOptions(PyObject* self, PyObject* args)
{
	PyObject* list;
	PARSE_ARGS(args, "OO", &self, &list);

	if (!PyList_Check(list)) {
		return nullptr;
	}

	TextArea* ta = GetView<TextArea>(self);
	ABORT_IF_NULL(ta);

	std::vector<SelectOption> TAOptions;
	PyObject* item = nullptr;
	for (int i = 0; i < PyList_Size(list); i++) {
		item = PyList_GetItem(list, i);
		String string;
		if (!PyUnicode_Check(item)) {
			if (PyLong_Check(item)) {
				string = String(core->GetString(StrRefFromPy(item)));
			} else {
				return nullptr;
			}
		} else {
			string = PyString_AsStringObj(item);
		}
		TAOptions.emplace_back(i, std::move(string));
	}
	ta->SetSelectOptions(TAOptions, false);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetPartySize__doc,
	     "===== GetPartySize =====\n\
\n\
**Prototype:** GemRB.GetPartySize ()\n\
\n\
**Description:** Returns the actual number of PCs (dead included). This \n\
command works only after a LoadGame().\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** numeric (0-10)\n\
\n\
**See also:** [LoadGame](LoadGame.md), [QuitGame](QuitGame.md), [GameSetPartySize](GameSetPartySize.md)");

static PyObject* GemRB_GetPartySize(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();

	return PyLong_FromLong(game->GetPartySize(false));
}

PyDoc_STRVAR(GemRB_GetGameTime__doc,
	     "===== GetGameTime =====\n\
\n\
**Prototype:** GemRB.GetGameTime ()\n\
\n\
**Description:** Returns current game time (seconds since start).\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** numeric\n\
\n\
**See also:** [GameGetPartyGold](GameGetPartyGold.md), [GetPartySize](GetPartySize.md)\n\
");

static PyObject* GemRB_GetGameTime(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();

	unsigned long GameTime = game->GameTime / core->Time.defaultTicksPerSec;
	return PyLong_FromLong(GameTime);
}

PyDoc_STRVAR(GemRB_GameGetReputation__doc,
	     "===== GameGetReputation =====\n\
\n\
**Prototype:** GemRB.GameGetReputation ()\n\
\n\
**Description:** Returns current party's reputation.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** numeric\n\
\n\
**See also:** [GetPlayerStat](GetPlayerStat.md), [GameSetReputation](GameSetReputation.md)\n\
");

static PyObject* GemRB_GameGetReputation(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();

	return PyLong_FromLong((int) game->Reputation);
}

PyDoc_STRVAR(GemRB_GameSetReputation__doc,
	     "===== GameSetReputation =====\n\
\n\
**Prototype:** GemRB.GameSetReputation (Reputation)\n\
\n\
**Description:** Sets current party's reputation.\n\
\n\
**Parameters:**\n\
  * Reputation - amount to be set. It is divided by ten when displayed.\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GameGetReputation](GameGetReputation.md), [IncreaseReputation](IncreaseReputation.md)");

static PyObject* GemRB_GameSetReputation(PyObject* /*self*/, PyObject* args)
{
	int Reputation;
	PARSE_ARGS(args, "i", &Reputation);
	GET_GAME();

	game->SetReputation((unsigned int) Reputation);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_IncreaseReputation__doc,
	     "===== IncreaseReputation =====\n\
\n\
**Prototype:** GemRB.IncreaseReputation (Donation)\n\
\n\
**Description:** Increases party's reputation based on Donation. (see reputatio.2da)\n\
\n\
**Parameters:**\n\
  * donation - gold spent to increase reputation. You have to change the\n\
  party's gold separately.\n\
\n\
**Return value:** Nonzero if the reputation has been increased. The amount\n\
of increase is multiplied by ten.\n\
\n\
**See also:** [GameGetReputation](GameGetReputation.md), [GameGetPartyGold](GameGetPartyGold.md), [GameSetPartyGold](GameSetPartyGold.md)");

static PyObject* GemRB_IncreaseReputation(PyObject* /*self*/, PyObject* args)
{
	int Donation;
	int Increase = 0;
	PARSE_ARGS(args, "i", &Donation);

	GET_GAME();

	// a command (a store mode), so a client's donation reaches the server (fork/CLIENT.md §11)
	Command donate(CommandVerb::StoreItem);
	donate.ints = { Donation, 0, 0, 4 };
	Increase = RunPlayerCommand(std::move(donate));
	return PyLong_FromLong(Increase);
}

PyDoc_STRVAR(GemRB_GameGetPartyGold__doc,
	     "===== GameGetPartyGold =====\n\
\n\
**Prototype:** GemRB.GameGetPartyGold ()\n\
\n\
**Description:** Returns current party gold.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** numeric\n\
\n\
**See also:** [GetPlayerStat](GetPlayerStat.md), [GameSetPartyGold](GameSetPartyGold.md)");

static PyObject* GemRB_GameGetPartyGold(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();

	int Gold = game->PartyGold;
	return PyLong_FromLong(Gold);
}

PyDoc_STRVAR(GemRB_GameSetPartyGold__doc,
	     "===== GameSetPartyGold =====\n\
\n\
**Prototype:** GemRB.GameSetPartyGold (Gold)\n\
\n\
**Description:** Sets current party gold.\n\
\n\
**Parameters:**\n\
  * Gold - the target party gold amount\n\
  * feedback - optional, off by default\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GameGetPartyGold](GameGetPartyGold.md)");

static PyObject* GemRB_GameSetPartyGold(PyObject* /*self*/, PyObject* args)
{
	int Gold, flag = 0;
	PARSE_ARGS(args, "i|i", &Gold, &flag);
	GET_GAME();

	// a change, not a new total: it composes with other seats' changes
	Command cmd(CommandVerb::PartyGold);
	cmd.ints[0] = flag ? Gold : Gold - int(game->PartyGold);
	cmd.ints[1] = flag;
	if (cmd.ints[0]) RunPlayerCommand(std::move(cmd));

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GameGetFormation__doc,
	     "===== GameGetFormation =====\n\
\n\
**Prototype:** GemRB.GameGetFormation ([Which])\n\
\n\
**Description:** Returns current party formation. The formations are stored \n\
in the GemRB specific formatio.2da table. If Which was supplied, it returns \n\
one of the preset formations.\n\
\n\
**Parameters:**\n\
  * Which - optionally return a preset formation (index)\n\
\n\
**Return value:** integer\n\
\n\
**See also:** [GameSetFormation](GameSetFormation.md)");

static PyObject* GemRB_GameGetFormation(PyObject* /*self*/, PyObject* args)
{
	int Which = -1;
	int Formation;
	PARSE_ARGS(args, "|i", &Which);
	GET_GAME();

	if (Which < 0) {
		Formation = game->WhichFormation; // an index, not actual formation
	} else {
		if (Which > 4) {
			return nullptr;
		}
		Formation = game->Formations[Which];
	}
	return PyLong_FromLong(Formation);
}

PyDoc_STRVAR(GemRB_GameSetFormation__doc,
	     "===== GameSetFormation =====\n\
\n\
**Prototype:** GemRB.GameSetFormation (Formation[, Which])\n\
\n\
**Description:** Sets party formation. If Which was supplied, it sets one \n\
of the preset formations.\n\
\n\
**Parameters:**\n\
  * Formation - the row index of formatio.2da\n\
  * Which - the preset formation to use (0-4)\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GameGetFormation](GameGetFormation.md)\n\
");

static PyObject* GemRB_GameSetFormation(PyObject* /*self*/, PyObject* args)
{
	ieWord Formation;
	int Which = -1;
	PARSE_ARGS(args, "H|i", &Formation, &Which);
	GET_GAME();

	if (Which > 4) {
		return nullptr;
	}
	// Which < 0: Formation is an index, not an actual formation
	Command cmd(CommandVerb::SetFormation);
	cmd.ints[0] = Which < 0 ? -1 : Which;
	cmd.ints[1] = Formation;
	SubmitPlayerCommand(std::move(cmd));

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetJournalSize__doc,
	     "===== GetJournalSize =====\n\
\n\
**Prototype:** GemRB.GetJournalSize(chapter[, section])\n\
\n\
**Description:** Returns the number of entries in the given section of \n\
journal. Please note that various engines implemented the chapter/sections \n\
at various degree. For example PST has none of these. Section will default \n\
to zero.\n\
\n\
**Parameters:**\n\
  * chapter - the chapter of the journal page\n\
  * section - 0,1,2 or 4 - general, quest, solved quest or user notes.\n\
\n\
**Return value:** numeric\n\
\n\
**See also:** [GetJournalEntry](GetJournalEntry.md), [SetJournalEntry](SetJournalEntry.md)\n\
");

static PyObject* GemRB_GetJournalSize(PyObject* /*self*/, PyObject* args)
{
	int chapter;
	int section = -1;
	PARSE_ARGS(args, "i|i", &chapter, &section);

	GET_GAME();

	int count = 0;
	for (unsigned int i = 0; i < game->GetJournalCount(); i++) {
		const GAMJournalEntry* je = game->GetJournalEntry(i);
		if ((section == -1 || section == je->Section) && (chapter == je->Chapter))
			count++;
	}

	return PyLong_FromLong(count);
}

PyDoc_STRVAR(GemRB_GetJournalEntry__doc,
	     "===== GetJournalEntry =====\n\
\n\
**Prototype:** GemRB.GetJournalEntry (chapter, index[, section])\n\
\n\
**Description:** Returns dictionary representing journal entry with given \n\
chapter, section and index. Section will default to zero.\n\
\n\
**Parameters:**\n\
  * chapter - the chapter of the journal entry\n\
  * index - the index of the entry in the given section/chapter\n\
  * section - the section of the journal to use\n\
\n\
**Return value:** dictionary with the following fields:\n\
  * 'Text'     - strref of the journal entry\n\
  * 'GameTime' - time of entry\n\
  * 'Section'  - same as the input parameter\n\
  * 'Chapter'  - same as the input parameter\n\
\n\
**See also:** [GetJournalSize](GetJournalSize.md), [SetJournalEntry](SetJournalEntry.md)");

static PyObject* GemRB_GetJournalEntry(PyObject* /*self*/, PyObject* args)
{
	int section = -1, index, chapter;
	PARSE_ARGS(args, "ii|i", &chapter, &index, &section);

	GET_GAME();

	int count = 0;
	for (unsigned int i = 0; i < game->GetJournalCount(); i++) {
		const GAMJournalEntry* je = game->GetJournalEntry(i);
		if ((section == -1 || section == je->Section) && (chapter == je->Chapter)) {
			if (index == count) {
				return Py_BuildValue("{s:i,s:i,s:i,s:i}", "Text", (signed) je->Text,
						     "GameTime", je->GameTime,
						     "Section", je->Section, "Chapter", je->Chapter);
			}
			count++;
		}
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetJournalEntry__doc,
	     "===== SetJournalEntry =====\n\
\n\
**Prototype:** GemRB.SetJournalEntry (strref[, section, chapter, feedback])\n\
\n\
**Description:** Sets a journal journal entry with given chapter and section. \n\
If section was not given, then it will delete the entry. Chapter is \n\
optional, if it is omitted, then the current chapter will be used. If \n\
strref is -1, then it will delete the whole journal.\n\
\n\
**Parameters:**\n\
  * strref - strref of the journal entry\n\
  * section - the section of the journal (only if the journal has sections)\n\
  * chapter - the chapter of the journal entry\n\
  * feedback - strref, optional different second half of the feedback message\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetJournalEntry](GetJournalEntry.md)\n\
");

static PyObject* GemRB_SetJournalEntry(PyObject* /*self*/, PyObject* args)
{
	PyObject* pyref = nullptr;
	int chapter = -1;
	int section = -1;
	PyObject* feedback = nullptr;
	PARSE_ARGS(args, "O|iiO", &pyref, &section, &chapter, &feedback);

	GET_GAME();

	// a command (fork/CLIENT.md §10): a note's text travels in it and becomes game state
	Command cmd(CommandVerb::JournalEntry);
	if (PyObject_TypeCheck(pyref, &PyLong_Type)) {
		const ieStrRef strref = StrRefFromPy(pyref);
		if (strref == ieStrRef::INVALID) {
			// delete the whole journal
			section = -1;
		}
		cmd.ints[3] = int32_t(strref);
	} else {
		Py_ssize_t length = 0;
		const char* text = PyUnicode_Check(pyref) ? PyUnicode_AsUTF8AndSize(pyref, &length) : nullptr;
		if (!text) {
			PyErr_Clear();
			return RuntimeError("The journal note must be a string!");
		}
		cmd.text.assign(text, size_t(length));
		if (!Game::ValidPlayerNote(cmd.text)) return RuntimeError("Invalid journal note!");
		if (section == -1) return RuntimeError("A journal note needs a section!");
	}
	cmd.ints[0] = section;
	cmd.ints[1] = chapter;
	cmd.ints[2] = feedback ? int32_t(StrRefFromPy(feedback)) : -1;
	RunPlayerCommand(std::move(cmd));

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GameIsBeastKnown__doc,
	     "===== GameIsBeastKnown =====\n\
\n\
**Prototype:** GemRB.GameIsBeastKnown (index)\n\
\n\
**Description:** Returns whether beast with given index is known to PCs. \n\
Works only in PST.\n\
\n\
**Parameters:**\n\
  * index - the beast's index as of beast.ini\n\
\n\
**Return value:** boolean, 1 means beast is known.\n\
\n\
**See also:** [GetINIBeastsKey](GetINIBeastsKey.md)\n\
");

static PyObject* GemRB_GameIsBeastKnown(PyObject* /*self*/, PyObject* args)
{
	unsigned int index;
	PARSE_ARGS(args, "I", &index);

	GET_GAME();
	return PyLong_FromLong(game->IsBeastKnown(index));
}

PyDoc_STRVAR(GemRB_GetINIPartyCount__doc,
	     "===== GetINIPartyCount =====\n\
\n\
**Prototype:** GemRB.GetINIPartyCount ()\n\
\n\
**Description:** Returns the Number of Parties defined in Party.ini. \n\
Works only in IWD2.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** the number of predefined parties in party.ini\n\
\n\
**See also:** [GetINIPartyKey](GetINIPartyKey.md)\n\
");

static PyObject* GemRB_GetINIPartyCount(PyObject* /*self*/,
					PyObject* /*args*/)
{
	if (!core->GetPartyINI()) {
		return RuntimeError("INI resource not found!\n");
	}
	return PyLong_FromSize_t(core->GetPartyINI()->GetTagsCount());
}

PyDoc_STRVAR(GemRB_GetINIQuestsKey__doc,
	     "===== GetINIQuestsKey =====\n\
\n\
**Prototype:** GemRB.GetINIQuestsKey (Tag, Key, Default)\n\
\n\
**Description:** Returns a Value from the quests.ini file. \n\
Works only in PST.\n\
\n\
**Parameters:**\n\
  * Tag - a section in the quests.ini file\n\
  * Key - a field in the section\n\
  * Default - default value in case the entry doesn't exist\n\
\n\
**Return value:** string, the entry from the ini file\n\
\n\
**See also:** [GetINIBeastsKey](GetINIBeastsKey.md)\n\
");

static PyObject* GemRB_GetINIQuestsKey(PyObject* /*self*/, PyObject* args)
{
	PyObject* Tag = nullptr;
	PyObject* Key = nullptr;
	PyObject* Default = nullptr;
	PARSE_ARGS(args, "OOO", &Tag, &Key, &Default);
	if (!core->GetQuestsINI()) {
		return RuntimeError("INI resource not found!\n");
	}
	return PyString_FromStringView(core->GetQuestsINI()->GetKeyAsString(PyString_AsStringView(Tag),
									    PyString_AsStringView(Key),
									    PyString_AsStringView(Default)));
}

PyDoc_STRVAR(GemRB_GetINIBeastsKey__doc,
	     "===== GetINIBeastsKey =====\n\
\n\
**Prototype:** GemRB.GetINIBeastsKey (Tag, Key, Default)\n\
\n\
**Description:** Returns a Value from the beast.ini file. \n\
Works only in PST.\n\
\n\
**Parameters:**\n\
  * Tag - a section in the beast.ini file\n\
  * Key - a field in the section\n\
  * Default - default value in case the entry doesn't exist\n\
\n\
**Return value:** string, the entry from the ini file\n\
\n\
**See also:** [GetINIQuestsKey](GetINIQuestsKey.md)");
static PyObject* GemRB_GetINIBeastsKey(PyObject* /*self*/, PyObject* args)
{
	PyObject* Tag = nullptr;
	PyObject* Key = nullptr;
	PyObject* Default = nullptr;
	PARSE_ARGS(args, "OOO", &Tag, &Key, &Default);
	if (!core->GetBeastsINI()) {
		return nullptr;
	}
	return PyString_FromStringView(core->GetBeastsINI()->GetKeyAsString(PyString_AsStringView(Tag),
									    PyString_AsStringView(Key),
									    PyString_AsStringView(Default)));
}

PyDoc_STRVAR(GemRB_GetINIPartyKey__doc,
	     "===== GetINIPartyKey =====\n\
\n\
**Prototype:** GemRB.GetINIPartyKey(Tag, Key, Default)\n\
\n\
**Description:** Returns a Value from the party.ini file. \n\
Works only in IWD2.\n\
\n\
**Parameters:**\n\
  * Tag - a section in the party.ini file\n\
  * Key - a field in the section\n\
  * Default - default value in case the entry doesn't exist\n\
\n\
**Return value:** string, the entry from the ini file\n\
\n\
**See also:** [GetINIPartyCount](GetINIPartyCount.md)");

static PyObject* GemRB_GetINIPartyKey(PyObject* /*self*/, PyObject* args)
{
	PyObject* Tag = nullptr;
	PyObject* Key = nullptr;
	PyObject* Default = nullptr;
	PARSE_ARGS(args, "OOO", &Tag, &Key, &Default);
	if (!core->GetPartyINI()) {
		return RuntimeError("INI resource not found!\n");
	}
	const StringView desc = core->GetPartyINI()->GetKeyAsString(PyString_AsStringView(Tag), PyString_AsStringView(Key), PyString_AsStringView(Default));
	return PyString_FromStringView(desc);
}

PyDoc_STRVAR(GemRB_CreatePlayer__doc,
	     "===== CreatePlayer =====\n\
\n\
**Prototype:** GemRB.CreatePlayer (CREResRef, Slot [,Import, VersionOverride])\n\
\n\
**Description:** Adds an actor (PC) to the current game. It works only \n\
after a LoadGame() was executed, and should be used before an EnterGame(). \n\
It is also used to import a .chr file as a PC. A new character will need \n\
additional SetPlayerStat() and FillPlayerInfo() calls to be a working \n\
character. \n\
Note: if the slot is already filled, it will delete that pc instead!\n\
\n\
**Parameters:**\n\
  * CREResRef - name of the creature to use, usually 'charbase'\n\
  * Slot      - The player character's position in the party\n\
  * Import    - Set it to 1 if you want to import a .chr instead of creating a new character\n\
  * VersionOverride - Force CRE version of new actor.\n\
\n\
**Return value:** the new player's index in the game structure\n\
\n\
**Examples:**\n\
\n\
    MyChar = GemRB.GetVar ('Slot')\n\
    GemRB.CreatePlayer ('charbase', MyChar)\n\
\n\
The above example will create a new player character in the slot selected\n\
by the Slot variable.\n\
\n\
    MyChar = GemRB.GetVar ('Slot')\n\
    ImportName = 'avenger'\n\
    GemRB.CreatePlayer (ImportName, MyChar, 1)\n\
\n\
The above example would import avenger.chr into the slot selected by the \n\
Slot Variable. If it exists in the Characters directory of the game.\n\
\n\
**See also:** [LoadGame](LoadGame.md), [EnterGame](EnterGame.md), [QuitGame](QuitGame.md), [FillPlayerInfo](FillPlayerInfo.md), [SetPlayerStat](SetPlayerStat.md)");

static PyObject* GemRB_CreatePlayer(PyObject* /*self*/, PyObject* args)
{
	PyObject* pystr = nullptr;
	int PlayerSlot, Slot;
	int Import = 0;
	int VersionOverride = 0;
	PARSE_ARGS(args, "Oi|ii", &pystr, &PlayerSlot, &Import, &VersionOverride);
	//PlayerSlot is zero based
	Slot = (PlayerSlot & 0x7fff);
	GET_GAME();

	// overwriting original slot?
	if (PlayerSlot & 0x8000) {
		PlayerSlot = game->FindPlayer(Slot);
		if (PlayerSlot >= 0) {
			Map* map = game->GetCurrentArea();
			if (map) {
				Actor* actor = game->GetPC(PlayerSlot, false);
				map->RemoveActor(actor);
			}
			game->DelPC(PlayerSlot, true);
		}
	} else {
		PlayerSlot = game->FindPlayer(PlayerSlot);
		if (PlayerSlot >= 0) {
			return RuntimeError("Slot is already filled!\n");
		}
	}

	ResRef CreResRef = ResRefFromPy(pystr);
	if (!CreResRef.IsEmpty()) {
		PlayerSlot = gamedata->LoadCreature(CreResRef, Slot, (bool) Import, static_cast<CREVersion>(VersionOverride));
	} else {
		//just destroyed the previous actor, not going to create one
		PlayerSlot = 0;
	}
	if (PlayerSlot < 0) {
		return RuntimeError("File not found!\n");
	}
	return PyLong_FromLong(PlayerSlot);
}

PyDoc_STRVAR(GemRB_GetPlayerStates__doc,
	     "===== GetPlayerStates =====\n\
\n\
**Prototype:** GemRB.GetPlayerStates (PartyID)\n\
\n\
**Description:** Returns the active spell states on the player. The state \n\
descriptions are in the statdesc.2da file which comes with the original \n\
games. The values in the character array equal to the corresponding cycle \n\
number in states.bam. To reference statdesc.2da, subtract 65 from the \n\
values.\n\
\n\
**Parameters:**\n\
  * PartyID - the character's position in the party\n\
\n\
**Return value:** a string whose letters are greater or equal ascii 65. \n\
Using the states.bam font, they will be drawn as the status icons.\n\
\n\
**See also:** [GetPlayerName](GetPlayerName.md), [GetPlayerStat](GetPlayerStat.md)\n\
");

static PyObject* GemRB_GetPlayerStates(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	auto stats = actor->PCStats->GetStateString();
	return PyByteArray_FromStringAndSize(stats.c_str(), stats.length());
}

PyDoc_STRVAR(GemRB_GetPlayerActionRow__doc,
	     "===== GetPlayerActionRow =====\n\
\n\
**Prototype:** GemRB.GetPlayerActionRow (globalID)\n\
\n\
**Description:** Returns the actor's action bar\n\
\n\
**Parameters:**\n\
  * globalID - the PC's position in the party (1 based)\n\
\n\
**Return value:** tuple with individual action button data\n");

static PyObject* GemRB_GetPlayerActionRow(PyObject* /*self*/, PyObject* args)
{
	int globalID;

	PARSE_ARGS(args, "i", &globalID);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	ActionButtonRow myRow;
	actor->GetActionButtonRow(myRow);

	PyObject* bar = PyTuple_New(GUIBT_COUNT);
	for (int i = 0; i < GUIBT_COUNT; i++) {
		PyTuple_SetItem(bar, i, PyLong_FromLong(myRow[i]));
	}
	return bar;
}

PyDoc_STRVAR(GemRB_GetPlayerLevel__doc,
	     "===== GetPlayerLevel =====\n\
\n\
**Prototype:** GemRB.GetPlayerLevel (globalID, class)\n\
\n\
**Description:** Returns the actor's level in the specified class. Takes\n\
dual-classing into account (inactive duals).\n\
\n\
**Parameters:**\n\
  * globalID - the PC's position in the party (1 based)\n\
  * class - which level to query, see ie_stats.py\n\
\n\
**Return value:** number\n");

static PyObject* GemRB_GetPlayerLevel(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int classis;

	PARSE_ARGS(args, "ii", &globalID, &classis);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	return PyLong_FromLong(actor->GetClassLevel(classis));
}

PyDoc_STRVAR(GemRB_GetPlayerName__doc,
	     "===== GetPlayerName =====\n\
\n\
**Prototype:** GemRB.GetPlayerName (PartyID[, LongOrShort])\n\
\n\
**Description:** Queries the player character's (script)name.\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party (1 based)\n\
  * LongOrShort - which name to query\n\
    * -1: default name\n\
    * 0: shortname\n\
    * 1: longname\n\
    * 2: scripting name\n\
\n\
**Return value:** string\n\
\n\
**See also:** [SetPlayerName](SetPlayerName.md), [GetPlayerStat](GetPlayerStat.md)");

static PyObject* GemRB_GetPlayerName(PyObject* /*self*/, PyObject* args)
{
	int globalID, Which;

	Which = 0;
	PARSE_ARGS(args, "i|i", &globalID, &Which);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	switch (Which) {
		case 0:
			return PyString_FromStringObj(actor->GetShortName());
		case 1:
			return PyString_FromStringObj(actor->GetLongName());
		case 2:
			return PyString_FromStringView(actor->GetScriptName());
		case -1:
		default:
			return PyString_FromStringObj(actor->GetDefaultName());
	}
}

PyDoc_STRVAR(GemRB_SetPlayerName__doc,
	     "===== SetPlayerName =====\n\
\n\
**Prototype:** GemRB.SetPlayerName(Slot, Name[, LongOrShort])\n\
\n\
**Description:** Sets the player name. Each actor has 2 names, this \n\
command can set either or both.\n\
\n\
**Parameters:**\n\
  * Slot - numeric, the character's slot\n\
  * Name - string, the name\n\
  * LongOrShort - 0 (both), 1 (short), 2 (long)\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:**\n\
\n\
    GemRB.SetPlayerName (MyChar, GemRB.GetToken('CHARNAME'), 0)\n\
\n\
In the above example we set the player's name to a previously set Token (global string).\n\
\n\
**See also:** [Control_QueryText](Control_QueryText.md), [GetToken](GetToken.md)");

static PyObject* GemRB_SetPlayerName(PyObject* /*self*/, PyObject* args)
{
	PyObject* pyName = nullptr;
	int globalID;
	unsigned char whichName = 0;

	PARSE_ARGS(args, "iO|b", &globalID, &pyName, &whichName);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	actor->SetName(PyString_AsStringObj(pyName), whichName);
	actor->SetMCFlag(MC_EXPORTABLE, BitOp::OR);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_CreateString__doc,
	     "===== CreateString =====\n\
\n\
**Prototype:** GemRB.CreateString (Strref, Text)\n\
\n\
**Description:** Creates or updates a custom string.\n\
\n\
**Parameters:**\n\
  * Strref - string index to use\n\
  * Text - string contents\n\
\n\
**Return value:** the actual strref of the new string");

static PyObject* GemRB_CreateString(PyObject* /*self*/, PyObject* args)
{
	PyObject* Text = nullptr;
	PyObject* pyref = nullptr;
	PARSE_ARGS(args, "OO", &pyref, &Text);
	GET_GAME();

	ieStrRef strref = core->UpdateString(StrRefFromPy(pyref), PyString_AsStringObj(Text));
	return PyLong_FromStrRef(strref);
}

PyDoc_STRVAR(GemRB_SetPlayerString__doc,
	     "===== SetPlayerString =====\n\
Missing function already used in bg2 biography (cg uses a token)\n\
\n\
**Prototype:** GemRB.SetPlayerString (PlayerSlot, StringSlot, StrRef)\n\
\n\
**Description:** Sets one of the player character's verbal constants. \n\
Mostly useful for setting the biography.\n\
\n\
**Parameters:**\n\
  * PlayerSlot - party ID\n\
  * StringSlot - verbal constant index (0-99)\n\
  * StrRef - new string resref\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_SetPlayerString(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	Verbal StringSlot;
	PyObject* pyref = nullptr;
	PARSE_ARGS(args, "iIO", &globalID, &StringSlot, &pyref);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	if (StringSlot >= Verbal::count) {
		return AttributeError("StringSlot is out of range!\n");
	}

	actor->StrRefs[StringSlot] = StrRefFromPy(pyref);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetPlayerSound__doc,
	     "===== SetPlayerSound =====\n\
\n\
**Prototype:** GemRB.SetPlayerSound (Slot, SoundFolder)\n\
\n\
**Description:** Sets the player character's soundset.\n\
\n\
**Parameters:**\n\
  * Slot        - numeric, the character's slot\n\
  * SoundFolder - string, a folder in Sounds (iwd2 style), or a filename (bg2 style)\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetPlayerSound](GetPlayerSound.md), [FillPlayerInfo](FillPlayerInfo.md), [SetPlayerString](SetPlayerString.md)");

static PyObject* GemRB_SetPlayerSound(PyObject* /*self*/, PyObject* args)
{
	PyObject* Sound = nullptr;
	int globalID;
	PARSE_ARGS(args, "iO", &globalID, &Sound);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	const String folder = PyString_AsStringObj(Sound);
	// a command (a plain folder name), so a client's customisation reaches the server
	std::string name;
	for (char16_t c : folder) {
		if (c >= 0x80) {
			actor->SetSoundFolder(folder); // not a name a session carries: local only
			Py_RETURN_NONE;
		}
		name += char(c);
	}
	Command cmd = ActorCommand(CommandVerb::PlayerSetting, actor, 1);
	cmd.text = std::move(name);
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetPlayerSound__doc,
	     "===== GetPlayerSound =====\n\
\n\
**Prototype:** GemRB.GetPlayerSound (Slot[, flags])\n\
\n\
**Description:**  Gets the player character's sound set.\n\
\n\
**Parameters:** \n\
  * Slot - party slot\n\
  * flags - if set, the whole subpath will be returned for games with sound subfolders\n\
\n\
**Return value:** string\n\
\n\
**See also:** [SetPlayerSound](SetPlayerSound.md)");

static PyObject* GemRB_GetPlayerSound(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int flag = 0;
	PARSE_ARGS(args, "i|i", &globalID, &flag);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	ResRef ignore;
	auto sound = actor->GetSoundFolder(flag, ignore);

	return PyString_FromStringObj(sound);
}

PyDoc_STRVAR(GemRB_GetSlotType__doc,
	     "===== GetSlotType =====\n\
\n\
**Prototype:** GemRB.GetSlotType (idx[, PartyID])\n\
\n\
**Description:** Returns dictionary of an itemslot type (slottype.2da).\n\
Alternatively if idx is -1, returns the 'Count' of inventory items.\n\
\n\
**Parameters:**\n\
  * idx - a row number of slottype.2da\n\
  * PartyID - optional actor ID for a richer dictionary\n\
\n\
**Return value:** dictionary\n\
  * 'Type'   - bitfield, The inventory slot's type.\n\
  * 'ID'     - the gui button's controlID which belongs to this slot.\n\
  * 'Tip'    - the tooltip resref for this slot.\n\
  * 'ResRef' - the background .bam of the slot.\n\
  * 'Flags'  - the slot flags.\n\
  * 'Effects'- the slot effects.\n\
\n\
**See also:** [Button_SetItemIcon](Button_SetItemIcon.md)\n\
");

static PyObject* GemRB_GetSlotType(PyObject* /*self*/, PyObject* args)
{
	int idx;
	int PartyID = 0;
	const Actor* actor = nullptr;
	PARSE_ARGS(args, "i|i", &idx, &PartyID);

	if (PartyID) {
		GET_GAME();

		actor = game->FindPC(PartyID);
	}

	PyObject* dict = PyDict_New();
	if (idx == -1) {
		PyDict_SetItemString(dict, "Count", DecRef(PyLong_FromLong, core->GetInventorySize()));
		return dict;
	}
	int tmp = core->QuerySlot(idx);
	if (core->QuerySlotEffects(idx) == SLOT_EFFECT_ALIAS) {
		tmp = idx;
	}

	PyDict_SetItemString(dict, "Slot", DecRef(PyLong_FromLong, tmp));
	PyDict_SetItemString(dict, "Type", DecRef(PyLong_FromLong, (int) core->QuerySlotType(tmp)));
	PyDict_SetItemString(dict, "ID", DecRef(PyLong_FromLong, (int) core->QuerySlotID(tmp)));
	PyDict_SetItemString(dict, "Tip", DecRef(PyLong_FromLong, (int) core->QuerySlottip(tmp)));
	PyDict_SetItemString(dict, "Flags", DecRef(PyLong_FromLong, (int) core->QuerySlotFlags(tmp)));
	//see if the actor shouldn't have some slots displayed
	int weaponSlot;
	if (!actor || !actor->PCStats) {
		goto has_slot;
	}

	weaponSlot = Inventory::GetWeaponSlot();
	if (tmp < weaponSlot || tmp > weaponSlot + 3) {
		goto has_slot;
	}
	if (actor->GetQuickSlot(tmp - weaponSlot) == 0xffff) {
		PyDict_SetItemString(dict, "ResRef", DecRef(PyString_FromString, ""));
		goto continue_quest;
	}
has_slot:
	PyDict_SetItemString(dict, "ResRef", DecRef(PyString_FromStringView, core->QuerySlotResRef(tmp)));
continue_quest:
	PyDict_SetItemString(dict, "Effects", DecRef(PyLong_FromLong, core->QuerySlotEffects(tmp)));
	return dict;
}

PyDoc_STRVAR(GemRB_GetPCStats__doc,
	     "===== GetPCStats =====\n\
\n\
**Prototype:** GemRB.GetPCStats (PartyID)\n\
\n\
**Description:** Returns dictionary of PC's performance stats.\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party (1 based)\n\
\n\
**Return value:** A Python dictionary containing the following items\n\
  * 'BestKilledName'   - strref of killed creature with biggest XP\n\
  * 'BestKilledXP'     - XP value of this creature\n\
  * 'JoinDate'         - date joined the team\n\
  * 'KillsChapterXP'   - total XP from kills gathered in this chapter\n\
  * 'KillsChapterCount'- total number of kills in this chapter\n\
  * 'KillsTotalXP'     - total XP from kills\n\
  * 'KillsTotalCount'  - total number of kills\n\
  * 'FavouriteSpell'   - spell used the most of the time\n\
  * 'FavouriteWeapon'  - weapon bringing the most kill XP\n\
\n\
**See also:** [GetPlayerStat](GetPlayerStat.md)");

static PyObject* GemRB_GetPCStats(PyObject* /*self*/, PyObject* args)
{
	int PartyID;
	PARSE_ARGS(args, "i", &PartyID);
	GET_GAME();

	const Actor* MyActor = game->FindPC(PartyID);
	if (!MyActor || !MyActor->PCStats) {
		Py_RETURN_NONE;
	}

	const auto& ps = MyActor->PCStats;

	PyObject* dict = PyDict_New();
	PyDict_SetItemString(dict, "BestKilledName", DecRef(PyLong_FromStrRef, ps->BestKilledName));
	PyDict_SetItemString(dict, "BestKilledXP", DecRef(PyLong_FromLong, ps->BestKilledXP));
	PyDict_SetItemString(dict, "AwayTime", DecRef(PyLong_FromLong, ps->AwayTime));
	PyDict_SetItemString(dict, "JoinDate", DecRef(PyLong_FromLong, ps->JoinDate));
	PyDict_SetItemString(dict, "KillsChapterXP", DecRef(PyLong_FromLong, ps->KillsChapterXP));
	PyDict_SetItemString(dict, "KillsChapterCount", DecRef(PyLong_FromLong, ps->KillsChapterCount));
	PyDict_SetItemString(dict, "KillsTotalXP", DecRef(PyLong_FromLong, ps->KillsTotalXP));
	PyDict_SetItemString(dict, "KillsTotalCount", DecRef(PyLong_FromLong, ps->KillsTotalCount));

	static auto GetFav = [](const auto& favs) {
		auto fav = std::max_element(favs.begin(), favs.end(), [](const auto& lhs, const auto& rhs) {
			return lhs.second < rhs.second;
		});
		return fav->first;
	};

	auto favorite = GetFav(ps->FavouriteSpells);
	const Spell* favspell = gamedata->GetSpell(favorite);
	if (favspell) {
		PyDict_SetItemString(dict, "FavouriteSpell", DecRef(PyLong_FromStrRef, favspell->SpellName));
		gamedata->FreeSpell(favspell, favorite, false);
	} else {
		PyDict_SetItemString(dict, "FavouriteSpell", DecRef(PyLong_FromLong, -1));
	}

	favorite = GetFav(ps->FavouriteWeapons);
	const Item* favweap = gamedata->GetItem(favorite);
	if (favweap) {
		PyDict_SetItemString(dict, "FavouriteWeapon", DecRef(PyLong_FromStrRef, favweap->GetItemName(true)));
		gamedata->FreeItem(favweap, favorite, false);
	} else {
		PyDict_SetItemString(dict, "FavouriteWeapon", DecRef(PyLong_FromLong, -1));
	}

	// fill it also with the quickslot info
	PyObject* qss = PyTuple_New(MAX_QSLOTS);
	PyObject* qsb = PyTuple_New(MAX_QSLOTS);
	PyObject* qis = PyTuple_New(MAX_QUICKITEMSLOT);
	PyObject* qih = PyTuple_New(MAX_QUICKITEMSLOT);
	PyObject* qws = PyTuple_New(MAX_QUICKWEAPONSLOT);
	PyObject* qwh = PyTuple_New(MAX_QUICKWEAPONSLOT);
	for (int i = 0; i < MAX_QSLOTS; i++) {
		PyTuple_SetItem(qss, i, PyString_FromResRef(ps->QuickSpells[i]));
		PyTuple_SetItem(qsb, i, PyLong_FromLong(ps->QuickSpellBookType[i]));
	}
	for (int i = 0; i < MAX_QUICKITEMSLOT; i++) {
		PyTuple_SetItem(qis, i, PyLong_FromLong(ps->QuickItemSlots[i]));
		PyTuple_SetItem(qih, i, PyLong_FromLong(ps->QuickItemHeaders[i]));
	}
	for (int i = 0; i < MAX_QUICKWEAPONSLOT; i++) {
		PyTuple_SetItem(qws, i, PyLong_FromLong(ps->QuickWeaponSlots[i]));
		PyTuple_SetItem(qwh, i, PyLong_FromLong(ps->QuickWeaponHeaders[i]));
	}
	PyDict_SetItemString(dict, "QuickSpells", qss);
	PyDict_SetItemString(dict, "QuickSpellsBookType", qsb);
	PyDict_SetItemString(dict, "QuickItemSlots", qis);
	PyDict_SetItemString(dict, "QuickItemHeaders", qih);
	PyDict_SetItemString(dict, "QuickWeaponSlots", qws);
	PyDict_SetItemString(dict, "QuickWeaponHeaders", qwh);
	Py_DecRef(qss);
	Py_DecRef(qsb);
	Py_DecRef(qis);
	Py_DecRef(qih);
	Py_DecRef(qws);
	Py_DecRef(qwh);

	return dict;
}


PyDoc_STRVAR(GemRB_GameSelectPC__doc,
	     "===== GameSelectPC =====\n\
\n\
**Prototype:** GemRB.GameSelectPC (PartyID, Selected[, Flags = SELECT_NORMAL])\n\
\n\
**Description:** Selects or deselects a PC. Note: some things use a \n\
different PC selection mechanism (dialogs and stores are not unified yet).\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party, 0 means ALL\n\
  * Selected - boolean\n\
  * Flags - bitflags\n\
    * SELECT_REPLACE - if set deselect all other actors\n\
    * SELECT_QUIET - do not run SelectionHandler (no GUI feedback)\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:**\n\
\n\
    def SelectAllOnPress ():\n\
      GemRB.GameSelectPC (0, 1)\n\
      return\n\
\n\
The above function is associated to the 'select all' button of the GUI screen.\n\
\n\
**See also:** [GameIsPCSelected](GameIsPCSelected.md), [GameSelectPCSingle](GameSelectPCSingle.md), [GameGetSelectedPCSingle](GameGetSelectedPCSingle.md), [GameGetFirstSelectedPC](GameGetFirstSelectedPC.md)");

static PyObject* GemRB_GameSelectPC(PyObject* /*self*/, PyObject* args)
{
	int PartyID, Select;
	int Flags = SELECT_NORMAL;
	PARSE_ARGS(args, "ii|i", &PartyID, &Select, &Flags);
	GET_GAME();

	Actor* actor = nullptr;
	if (PartyID > 0) {
		actor = game->FindPC(PartyID);
		if (!actor) {
			Py_RETURN_NONE;
		}
	}

	game->SelectActor(actor, (bool) Select, Flags);

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GameIsPCSelected__doc,
	     "===== GameIsPCSelected =====\n\
\n\
**Prototype:** GemRB.GameIsPCSelected (Slot)\n\
\n\
**Description:** Returns true if the PC is selected.\n\
\n\
**Parameters:**\n\
  * Slot - the PC's position in the party (1 based)\n\
\n\
**Return value:** boolean, 1 if the PC is selected\n\
\n\
**See also:** [GameSelectPC](GameSelectPC.md), [GameGetFirstSelectedPC](GameGetFirstSelectedPC.md)\n\
");

static PyObject* GemRB_GameIsPCSelected(PyObject* /*self*/, PyObject* args)
{
	int PlayerSlot;
	PARSE_ARGS(args, "i", &PlayerSlot);
	GET_GAME();

	const Actor* MyActor = game->FindPC(PlayerSlot);
	if (!MyActor) {
		Py_RETURN_FALSE;
	}
	return PyBool_FromLong(MyActor->IsSelected());
}


PyDoc_STRVAR(GemRB_GameSelectPCSingle__doc,
	     "===== GameSelectPCSingle =====\n\
\n\
**Prototype:** GemRB.GameSelectPCSingle (PartyID)\n\
\n\
**Description:** Selects one PC in non-walk environment (i.e. in shops, \n\
inventory, ...).\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GameSelectPC](GameSelectPC.md), [GameGetSelectedPCSingle](GameGetSelectedPCSingle.md)");

static PyObject* GemRB_GameSelectPCSingle(PyObject* /*self*/, PyObject* args)
{
	int index;
	PARSE_ARGS(args, "i", &index);

	GET_GAME();
	return PyBool_FromLong(game->SelectPCSingle(index));
}

PyDoc_STRVAR(GemRB_GameGetSelectedPCSingle__doc,
	     "===== GameGetSelectedPCSingle =====\n\
\n\
**Prototype:** GemRB.GameGetSelectedPCSingle ()\n\
\n\
**Description:** Returns currently active pc \n\
in non-walk environment (i.e. in shops, inventory, ...).\n\
\n\
**Return value:** PartyID (1-10) or 0 if there is no such PC\n\
\n\
**See also:** [GameSelectPC](GameSelectPC.md), [GameSelectPCSingle](GameSelectPCSingle.md)");

static PyObject* GemRB_GameGetSelectedPCSingle(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();

	return PyLong_FromLong(game->GetSelectedPCSingle());
}

PyDoc_STRVAR(GemRB_GameGetFirstSelectedPC__doc,
	     "===== GameGetFirstSelectedPC =====\n\
\n\
**Prototype:** GemRB.GameGetFirstSelectedPC ()\n\
\n\
**Description:** Returns index of the first selected PC or 0 if none.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** the first selected PC's position in the party (it will \n\
look in the original party order, thus the protagonist will be always \n\
first!)\n\
\n\
**See also:** [GameSelectPC](GameSelectPC.md), [GameIsPCSelected](GameIsPCSelected.md), [GameGetFirstSelectedActor](GameGetFirstSelectedActor.md)\n\
");

static PyObject* GemRB_GameGetFirstSelectedPC(PyObject* /*self*/, PyObject* /*args*/)
{
	const Actor* actor = core->GetFirstSelectedPC(false);
	if (actor) {
		return PyLong_FromLong(actor->InParty);
	}

	return PyLong_FromLong(0);
}

PyDoc_STRVAR(GemRB_GameGetFirstSelectedActor__doc,
	     "===== GameGetFirstSelectedActor =====\n\
\n\
**Prototype:** GemRB.GameGetFirstSelectedActor ()\n\
\n\
**Description:** Returns the global ID of the first selected actor, party ID if a pc or 0 if none.\n\
\n\
**Return value:** int\n\
\n\
**See also:** [GameGetFirstSelectedPC](GameGetFirstSelectedPC.md)");

static PyObject* GemRB_GameGetFirstSelectedActor(PyObject* /*self*/, PyObject* /*args*/)
{
	const Actor* actor = core->GetFirstSelectedActor();
	if (actor) {
		if (actor->InParty) {
			return PyLong_FromLong(actor->InParty);
		} else {
			return PyLong_FromLong(actor->GetGlobalID());
		}
	}

	return PyLong_FromLong(0);
}

PyDoc_STRVAR(GemRB_GameSwapPCs__doc,
	     "===== GameSwapPCs =====\n\
\n\
**Prototype:** GemRB.GameSwapPCs (PC1, PC2)\n\
\n\
**Parameters:**\n\
  * PC1 - party ID of the first PC\n\
  * PC2 - party ID of the second PC\n\
\n\
**Description:**  Swap the party order of PC1 with PC2.\n\
\n\
**Return value:** None");

static PyObject* GemRB_GameSwapPCs(PyObject* /*self*/, PyObject* args)
{
	uint32_t PC1, PC2;
	PARSE_ARGS(args, "II", &PC1, &PC2);
	GET_GAME();

	Command cmd(CommandVerb::SwapPCs);
	cmd.ints[0] = int32_t(PC1);
	cmd.ints[1] = int32_t(PC2);
	SubmitPlayerCommand(std::move(cmd));

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_ActOnPC__doc,
	     "===== ActOnPC =====\n\
\n\
**Prototype:** GemRB.ActOnPC (player)\n\
\n\
**Description:** Targets the selected PC for an action (cast spell, attack,  ...)\n\
\n\
**Parameters:**\n\
  * player - the pc's party position (1-10)\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [ClearActions](ClearActions.md), [SetModalState](SetModalState.md), [SpellCast](SpellCast.md)");

static PyObject* GemRB_ActOnPC(PyObject* /*self*/, PyObject* args)
{
	int PartyID;
	PARSE_ARGS(args, "i", &PartyID);
	GET_GAME();

	Actor* MyActor = game->FindPC(PartyID);
	if (MyActor) {
		GameControl* gc = core->GetGameControl();
		if (gc) {
			gc->PerformActionOn(MyActor);
		}
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetPlayerPortrait__doc,
	     "===== GetPlayerPortrait =====\n\
\n\
**Prototype:** GemRB.GetPlayerPortrait (Slot[, SmallOrLarge])\n\
\n\
**Description:** Queries the player's portrait. To set the portrait of a \n\
new character you must use FillPlayerInfo().\n\
\n\
**Parameters:**\n\
  * Slot         - the PC's position in the party\n\
  * SmallOrLarge - boolean, specify 1 if you want to get the large portrait\n\
\n\
**Return value:** dict or None\n\
  * Sprite - the player's portrait (image)\n\
  * ResRef - the portrait's name (image resref)\n\
\n\
**See also:** [FillPlayerInfo](FillPlayerInfo.md)\n\
");

static PyObject* GemRB_GetPlayerPortrait(PyObject* /*self*/, PyObject* args)
{
	int PartyID;
	int which = 0;
	PARSE_ARGS(args, "i|i", &PartyID, &which);

	GET_GAME();
	const Actor* actor = game->FindPC(PartyID);
	if (actor) {
		Holder<Sprite2D> portrait = actor->CopyPortrait(which);
		PyObject* dict = PyDict_New();
		PyObject* sprite = PyObject_FromHolder(std::move(portrait));
		PyDict_SetItemString(dict, "Sprite", sprite);
		Py_DecRef(sprite);
		PyObject* pystr = PyString_FromResRef(which ? actor->SmallPortrait : actor->LargePortrait);
		PyDict_SetItemString(dict, "ResRef", pystr);
		Py_DecRef(pystr);
		return dict;
	} else {
		Py_RETURN_NONE;
	}
}

PyDoc_STRVAR(GemRB_GetPlayerString__doc,
	     "===== GetPlayerString =====\n\
\n\
**Prototype:** GemRB.GetPlayerString (globalID, StringIndex)\n\
\n\
**Description:** Returns the string reference of a Verbal Constant set in the player. \n\
The biography string is an example of such a string.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * StringIndex - the verbal constant's index\n\
\n\
**Return value:** a string reference.\n\
\n\
**See also:** [GetPlayerName](GetPlayerName.md), [GetPlayerStat](GetPlayerStat.md), [GetPlayerScript](GetPlayerScript.md)\n\
\n\
**See also:** sndslot.ids, soundoff.ids (it is a bit unclear which one is it)\n\
");

static PyObject* GemRB_GetPlayerString(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	Verbal Index;
	PARSE_ARGS(args, "iI", &globalID, &Index);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	if (Index >= Verbal::count) {
		return RuntimeError("String reference is too high!\n");
	}

	return PyLong_FromStrRef(actor->StrRefs[Index]);
}

PyDoc_STRVAR(GemRB_GetPlayerStat__doc,
	     "===== GetPlayerStat =====\n\
\n\
**Prototype:** GemRB.GetPlayerStat(globalID, StatID[, Base])\n\
\n\
**Description:** Queries a stat of the player character. The stats are \n\
listed in ie_stats.py. For IWD2 skills, it takes all bonuses into account.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * StatID - stat index\n\
  * Base - if set to 1, the function will return the base instead of the modified (current) value\n\
\n\
**Return value:** numeric\n\
\n\
**See also:** [SetPlayerStat](SetPlayerStat.md), [GetPlayerName](GetPlayerName.md), [GetPlayerStates](GetPlayerStates.md)");

static PyObject* GemRB_GetPlayerStat(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int StatID;
	int BaseStat = 0;
	PARSE_ARGS(args, "ii|i", &globalID, &StatID, &BaseStat);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	//returning the modified stat if BaseStat was 0 (default)
	int64_t StatValue = GetCreatureStat(actor, StatID, !BaseStat);
	if (StatValue > 0x8000'0000) { // just above INT32_MAX, e.g. wild mages
		// it's a regular negative number
		return PyLong_FromLong(static_cast<int32_t>(StatValue));
	}

	// special handling for the hidden hp
	if (StatID == IE_HITPOINTS && !actor->HasVisibleHP()) {
		return PyString_FromString("?");
	} else {
		return PyLong_FromLong(StatValue);
	}
}

PyDoc_STRVAR(GemRB_GetClassLevels5e__doc,
	     "===== GetClassLevels5e =====\n\
\n\
**Prototype:** GemRB.GetClassLevels5e (globalID)\n\
\n\
**Description:** Returns the 5e per-class levels of a character \n\
(5erules.2da PER_CLASS_LEVELS, fork/5e/README.md) as a dictionary of class ID \n\
(CLASS.IDS) to level. Empty for characters without per-class levels; for them \n\
IE_CLASS and IE_LEVEL are the class and its level.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
\n\
**Return value:** dict\n\
\n\
**See also:** [TakeClassLevel5e](TakeClassLevel5e.md)");

static PyObject* GemRB_GetClassLevels5e(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	PyObject* dict = PyDict_New();
	for (const auto& taken : actor->classLevels5e.Taken()) {
		PyObject* key = PyLong_FromLong(long(taken.first));
		PyObject* value = PyLong_FromLong(taken.second);
		PyDict_SetItem(dict, key, value);
		Py_DECREF(key);
		Py_DECREF(value);
	}
	return dict;
}

PyDoc_STRVAR(GemRB_CheckClassLevel5e__doc,
	     "===== CheckClassLevel5e =====\n\
\n\
**Prototype:** GemRB.CheckClassLevel5e (globalID, classID)\n\
\n\
**Description:** Whether the character can take a level in this class now \n\
(5erules.2da PER_CLASS_LEVELS): 0 yes, 1 switch off, 2 not a class for \n\
per-class levels, 3 multi- or dual-classed, 4 prerequisites (PREREQ of \n\
5eclass.2da) not met, 5 the class is at level 20, 6 the character level cap, \n\
7 not enough XP.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * classID - the class (CLASS.IDS)\n\
\n\
**Return value:** numeric\n\
\n\
**See also:** [TakeClassLevel5e](TakeClassLevel5e.md)");

static PyObject* GemRB_CheckClassLevel5e(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int classID;
	PARSE_ARGS(args, "ii", &globalID, &classID);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	return PyLong_FromLong(long(actor->CheckClassLevelUp5e(ieDword(classID))));
}

PyDoc_STRVAR(GemRB_TakeClassLevel5e__doc,
	     "===== TakeClassLevel5e =====\n\
\n\
**Prototype:** GemRB.TakeClassLevel5e (globalID, classID)\n\
\n\
**Description:** Takes a level in a class (5erules.2da PER_CLASS_LEVELS): \n\
raises the class level (a new class starts at 1), IE_LEVEL to the character \n\
level (the sum of the class levels), adds the class's average hit points and \n\
grants its class abilities. Proficiencies, skills, spells, THAC0 and lore stay \n\
with the level-up window. A player command (in LevelUpDonePress's batch); in a \n\
networked game the result is a prediction (the rules check).\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * classID - the class (CLASS.IDS)\n\
\n\
**Return value:** numeric, as CheckClassLevel5e; 0 when the level was taken\n\
\n\
**See also:** [CheckClassLevel5e](CheckClassLevel5e.md), [GetClassLevels5e](GetClassLevels5e.md)");

static PyObject* GemRB_TakeClassLevel5e(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int classID;
	PARSE_ARGS(args, "ii", &globalID, &classID);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	// a player command (CommandVerb::TakeClassLevel), part of the level-up's batch
	return PyLong_FromLong(long(RunPlayerCommand(ActorCommand(CommandVerb::TakeClassLevel, actor, classID))));
}

PyDoc_STRVAR(GemRB_SetPlayerStat__doc,
	     "===== SetPlayerStat =====\n\
\n\
**Prototype:** GemRB.SetPlayerStat (globalID, ID, Value[, PCF])\n\
\n\
**Description:** Sets a player character's base stat. The stats are listed \n\
in ie_stats.py.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * ID - Stat index\n\
  * Value - New stat value\n\
  * PCF - Set to 0 if you don't want the stat's post-change function to be ran\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:** \n\
\n\
    PickedColor = ColorTable.GetValue (ColorIndex, GemRB.GetVar('Selected'))\n\
    GemRB.SetPlayerStat (pc, IE_MAJOR_COLOR, PickedColor)\n\
\n\
The above example sets the player's color just picked via the color customisation dialog. ColorTable holds the available colors.\n\
\n\
**See also:** [GetPlayerStat](GetPlayerStat.md), [SetPlayerName](SetPlayerName.md), [ApplyEffect](ApplyEffect.md)");

static PyObject* GemRB_SetPlayerStat(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	unsigned int StatID;
	long StatValue;
	int pcf = 1;
	PARSE_ARGS(args, "iIl|i", &globalID, &StatID, &StatValue, &pcf);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	//Setting the creature's base stat (a command; level-up batches them)
	RunPlayerCommand(ActorCommand(CommandVerb::SetStat, actor, int32_t(StatID), int32_t(StatValue), pcf ? 0 : 1));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetPlayerScript__doc,
	     "===== GetPlayerScript =====\n\
\n\
**Prototype:** GemRB.GetPlayerScript (globalID[, Index])\n\
\n\
**Description:** Queries the player's script. If index is omitted, it will \n\
default to the class script slot (customisable by players).\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * Index - script index (see scrlev.ids)\n\
\n\
**Return value:** the player's script (.bcs or .baf resref)\n\
\n\
**See also:** [SetPlayerScript](SetPlayerScript.md)\n\
");

static PyObject* GemRB_GetPlayerScript(PyObject* /*self*/, PyObject* args)
{
	//class script is the custom slot for player scripts
	int globalID, Index = SCR_CLASS;
	PARSE_ARGS(args, "i|i", &globalID, &Index);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	ResRef scr = actor->GetScript(Index);
	if (scr.IsEmpty()) {
		Py_RETURN_NONE;
	}
	return PyString_FromResRef(scr);
}

PyDoc_STRVAR(GemRB_SetPlayerScript__doc,
	     "===== SetPlayerScript =====\n\
\n\
**Prototype:** GemRB.SetPlayerScript (globalID, ScriptName[, Index])\n\
\n\
**Description:** Sets the player character's script. Normally only the class \n\
script is customisable via the GUI (used if Index is omitted).\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * ScriptName - the script resource\n\
  * Index      - the script index (see scrlev.ids)\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetPlayerScript](GetPlayerScript.md)");

static PyObject* GemRB_SetPlayerScript(PyObject* /*self*/, PyObject* args)
{
	PyObject* ScriptName = nullptr;
	int globalID, Index = SCR_CLASS;
	PARSE_ARGS(args, "iO|i", &globalID, &ScriptName, &Index);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	// a command, so a client's customisation reaches the server (fork/CLIENT.md §11)
	Command cmd = ActorCommand(CommandVerb::PlayerSetting, actor, 0, Index);
	cmd.resref = ResRefFromPy(ScriptName);
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetPlayerDialog__doc,
	     "===== SetPlayerDialog =====\n\
\n\
**Prototype:** GemRB.SetPlayerDialog (globalID, Resource)\n\
\n\
**Description:** Sets the dialog resource for a player.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * Resource - the dialog resource\n\
\n\
**Return value:** N/A\n\
");

static PyObject* GemRB_SetPlayerDialog(PyObject* /*self*/, PyObject* args)
{
	PyObject* DialogName = nullptr;
	int globalID;
	PARSE_ARGS(args, "iO", &globalID, &DialogName);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	actor->SetDialog(ResRefFromPy(DialogName));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_FillPlayerInfo__doc,
	     "===== FillPlayerInfo =====\n\
\n\
**Prototype:** GemRB.FillPlayerInfo (globalID[, Portrait1, Portrait2, clear=0])\n\
\n\
**Description:** Fills basic character info that is not stored in stats. \n\
This command will generate an AnimationID for the character based on the \n\
avprefix.2da table, the character must have the stats referenced in the \n\
avprefix structure already set. It will also set the player's portraits if \n\
given. It will set the actor's area/position according to the 'PlayMode' \n\
variable and the Slot value (using the startpos.2da table). This command \n\
must be called once after a character was created and before EnterGame().\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * Portrait1 - medium (or large) portrait\n\
  * Portrait2 - small portrait\n\
  * clear - clear all the quickslot/spell/item fields?\n\
\n\
avprefix.2da is a gemrb specific table. Its first row contains the base animationID used for the actor. Its optional additional rows contain other table resrefs which refine the animationID by different player stats. The first row of these tables contain the stat which affects the animationID. The other rows assign cumulative values to the animationID. \n\
\n\
**For example:**\n\
avprefix.2da\n\
        RESOURCE\n\
0       0x6000\n\
1       avprefr\n\
2       avprefg\n\
3       avprefc\n\
\n\
avprefr.2da\n\
                RACE\n\
TYPE            201\n\
HUMAN           0\n\
ELF             1\n\
HALF_ELF        1\n\
GNOME           4\n\
HALFLING        3\n\
DWARF           2\n\
HALFORC         5\n\
\n\
Based on the avatar's stat (201 == race) the animationID (0x6000) will be increased by the given values. For example an elf's animationID will be 0x6001. The animationID will be further modified by gender and class.\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:**\n\
\n\
    GemRB.FillPlayerInfo (MyChar, PortraitName + 'M', PortraitName + 'S')\n\
\n\
**See also:** [LoadGame](LoadGame.md), [CreatePlayer](CreatePlayer.md), [SetPlayerStat](SetPlayerStat.md), [EnterGame](EnterGame.md)\n\
");

static PyObject* GemRB_FillPlayerInfo(PyObject* /*self*/, PyObject* args)
{
	int globalID, clear = 0;
	PyObject* Portrait1 = nullptr;
	PyObject* Portrait2 = nullptr;
	PARSE_ARGS(args, "i|OOi", &globalID, &Portrait1, &Portrait2, &clear);

	// here comes some code to transfer icon/name to the PC sheet
	GET_GAME();
	GET_ACTOR_GLOBAL();

	if (Portrait1) {
		actor->SetPortrait(ResRefFromPy(Portrait1), 1);
	}
	if (Portrait2) {
		actor->SetPortrait(ResRefFromPy(Portrait2), 2);
	}

	//set up animation ID
	switch (actor->UpdateAnimationID(false)) {
		case -1:
			return RuntimeError("avprefix table contains no entries.");
		case -2:
			return RuntimeError("Couldn't load avprefix table.");
		case -3:
			return RuntimeError("Couldn't load an avprefix subtable.");
		default:
			break;
	}

	// clear several fields (only useful for cg; currently needed only in iwd2, but that will change if its system is ported to the rest)
	// fixes random action bar mess, kill stats, join time ...
	if (clear) {
		PCStatsStruct& oldstats = *actor->PCStats;
		PCStatsStruct newstats;
		newstats.AwayTime = oldstats.AwayTime;
		newstats.unknown10 = oldstats.unknown10;
		newstats.Happiness = oldstats.Happiness;
		newstats.SoundFolder = oldstats.SoundFolder;
		newstats.States = oldstats.States;
		newstats.SoundSet = oldstats.SoundSet;

		oldstats = std::move(newstats);
	}

	actor->SetOver(false);
	actor->InitButtons(actor->GetActiveClass(), true); // force re-init of actor's action bar

	//what about multiplayer?
	if ((globalID == 1) && core->HasFeature(GFFlags::HAS_DPLAYER)) {
		actor->SetScript("DPLAYER3", SCR_DEFAULT, false);
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Button_SetSpellIcon__doc,
	     "===== Button_SetSpellIcon =====\n\
\n\
**Metaclass Prototype:** SetSpellIcon (SPLResRef[, Type, Tooltip, Function])\n\
\n\
**Description:** Sets Spell icon image on a Button control. Type determines \n\
the icon type, if set to 1 it will use the Memorised Icon instead of the \n\
Spellbook Icon\
\n\
**Parameters:**\n\
  * SPLResRef - the name of the spell (.spl resref)\n\
  * Type - 0 (default, use parchment background) or 1 (use stone background)\n\
  * Tooltip - 0 (default); if 1, set the tooltip 'F<n> <spell_name>'\n\
  * Function - F-key number to be used in the tooltip above\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Button_SetItemIcon](Button_SetItemIcon.md)");

static PyObject* SetSpellIcon(Button* btn, const ResRef& SpellResRef, int type, int tooltip, int Function)
{
	ABORT_IF_NULL(btn);

	if (SpellResRef.IsEmpty()) {
		btn->SetPicture(nullptr);
		//no incref here!
		return Py_None;
	}

	const Spell* spell = gamedata->GetSpell(SpellResRef, true);
	if (!spell) {
		btn->SetPicture(nullptr);
		Log(ERROR, "GUIScript", "Spell not found: {}", SpellResRef);
		//no incref here!
		return Py_None;
	}

	ResRef iconResRef;
	if (type) {
		iconResRef = spell->ext_headers[0].memorisedIcon;
	} else {
		iconResRef = spell->SpellbookIcon;
	}
	auto af = gamedata->GetFactoryResourceAs<const AnimationFactory>(iconResRef, IE_BAM_CLASS_ID, true);
	if (!af) {
		return RuntimeError(fmt::format("{} BAM not found", iconResRef));
	}
	// small difference: pst has a other frames in cycle 0, no cycle 1
	// others (mostly?) only have the same frame in cycle 0 and 1
	// so we overlay a picture for others and replace the button bam for pst
	if (af->GetCycleSize(0) == 4) { // pst
		btn->SetImage(ButtonImage::Unpressed, af->GetFrame(0, 0));
		btn->SetImage(ButtonImage::Pressed, af->GetFrame(1, 0));
		btn->SetImage(ButtonImage::Selected, af->GetFrame(2, 0));
		btn->SetImage(ButtonImage::Disabled, af->GetFrame(3, 0));
	} else {
		btn->SetPicture(af->GetFrame(0, 0));
	}
	if (tooltip) {
		SetViewTooltipFromRef(btn, spell->SpellName);
		btn->SetHotKey(GEM_FUNCTIONX(Function), 0, true);
	}
	gamedata->FreeSpell(spell, SpellResRef, false);
	//no incref here!
	return Py_None;
}

static PyObject* GemRB_Button_SetSpellIcon(PyObject* self, PyObject* args)
{
	PyObject* SpellResRef = nullptr;
	int type = 0;
	int tooltip = 0;
	int Function = 0;
	PARSE_ARGS(args, "OO|iii", &self, &SpellResRef, &type, &tooltip, &Function);

	Button* btn = GetView<Button>(self);
	PyObject* ret = SetSpellIcon(btn, ResRefFromPy(SpellResRef), type, tooltip, Function);
	if (ret) {
		Py_INCREF(ret);
	}
	return ret;
}

static Holder<Sprite2D> GetUsedWeaponIcon(const Item* item, int which)
{
	const ITMExtHeader* ieh = item->GetWeaponHeader(false);
	if (!ieh) {
		ieh = item->GetWeaponHeader(true);
	}
	if (ieh) {
		return gamedata->GetAnySprite(ieh->UseIcon, -1, which);
	}
	return gamedata->GetAnySprite(item->ItemIcon, -1, which);
}

static void SetItemText(Button* btn, int charges, bool oneisnone)
{
	if (!btn) return;

	if (charges && (charges > 1 || !oneisnone)) {
		btn->SetText(fmt::format(u"{}", charges));
	} else {
		btn->SetText(u"");
	}
}

PyDoc_STRVAR(GemRB_Button_SetItemIcon__doc,
	     "===== Button_SetItemIcon =====\n\
\n\
**Metaclass Prototype:** SetItemIcon (ITMResRef[, Type, Tooltip, FunctionKey, ITM2ResRef, BAM3ResRef]])\n\
\n\
**Description:** Sets Item icon image on a Button control.\n\
\n\
**Parameters:**\n\
  * ITMResRef                 - the name of the item (.itm resref)\n\
  * Type                      - the icon's type\n\
    * 0 - Inventory Icon1\n\
    * 1 - Inventory Icon2\n\
    * 2 - Description Icon (for BG)\n\
    * 3 - No Icon (empty slot)\n\
    * 4 - Activation Icon1\n\
    * 5 - Activation Icon2\n\
    * 6 - Item ability icon for first extended header\n\
    * 7 - Item ability icon for second extended header\n\
    * 8 - etc.\n\
  * Tooltip  - if set to 1 or 2 (identified), the tooltip for the item will also be set\n\
  * FunctionKey  - F-key to map to [1-12]\n\
  * ITM2ResRef - if set, a second item to display in the icon. ITM2 is drawn first. The tooltip of ITM is used. Only valid for Type 4 and 5\n\
  * BAM3ResRef - if set, a third image will be stacked on top of the others\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Button_SetSpellIcon](Button_SetSpellIcon.md), [Button_SetActionIcon](Button_SetActionIcon.md)");

static PyObject* SetItemIcon(Button* btn, const ResRef& ItemResRef, int Which, int tooltip, int Function, const ResRef& Item2ResRef, const ResRef& bam3ResRef)
{
	ABORT_IF_NULL(btn);

	if (ItemResRef.IsEmpty()) {
		btn->SetPicture(nullptr);
		//no incref here!
		return Py_None;
	}
	const Item* item = gamedata->GetItem(ItemResRef, true);
	if (item == nullptr) {
		btn->SetPicture(nullptr);
		//no incref here!
		return Py_None;
	}

	btn->SetFlags(IE_GUI_BUTTON_PICTURE, BitOp::OR);
	Holder<Sprite2D> Picture = nullptr;
	bool setpicture = true;
	const Item* item2;
	switch (Which) {
		case 0:
		case 1:
			Picture = gamedata->GetAnySprite(item->ItemIcon, -1, Which);
			break;
		case 2:
			btn->SetPicture(nullptr); // also calls ClearPictureList
			for (int i = 0; i < 4; i++) {
				Picture = gamedata->GetAnySprite(item->DescriptionIcon, -1, i);
				if (Picture)
					btn->StackPicture(Picture);
			}
			//fallthrough
		case 3:
			setpicture = false;
			Picture = nullptr;
			break;
		case 4:
		case 5:
			Picture = GetUsedWeaponIcon(item, Which - 4);
			if (!Item2ResRef) {
				break;
			}

			btn->SetPicture(nullptr); // also calls ClearPictureList
			item2 = gamedata->GetItem(Item2ResRef, true);
			if (item2) {
				Holder<Sprite2D> Picture2;
				Picture2 = gamedata->GetAnySprite(item2->ItemIcon, -1, Which - 4);
				if (Picture2) btn->StackPicture(Picture2);
				gamedata->FreeItem(item2, Item2ResRef, false);
			}
			if (Picture) btn->StackPicture(Picture);
			setpicture = false;
			break;
		default:
			const ITMExtHeader* eh = item->GetExtHeader(Which - 6);
			if (eh) {
				Picture = gamedata->GetAnySprite(eh->UseIcon, -1, 0); // TODO: ee, scrolls need frame 1; improve and replicate UpdateInventorySlot logic
			}
	}

	if (setpicture) btn->SetPicture(std::move(Picture));
	if (tooltip) {
		//later getitemname could also return tooltip stuff
		SetViewTooltipFromRef(btn, item->GetItemName(tooltip == 2));
		btn->SetHotKey(GEM_FUNCTIONX(Function), 0, true);
	}

	if (!bam3ResRef.IsEmpty()) {
		Holder<Sprite2D> Picture3 = gamedata->GetAnySprite(bam3ResRef, -1, 0);
		if (Picture3) btn->StackPicture(Picture3);
	}

	gamedata->FreeItem(item, ItemResRef, false);
	//no incref here!
	return Py_None;
}

static PyObject* GemRB_Button_SetItemIcon(PyObject* self, PyObject* args)
{
	PyObject* ItemResRef = nullptr;
	int Which = 0;
	int tooltip = 0;
	int Function = 0;
	PyObject* Item2ResRef = nullptr;
	PyObject* bam3ResRef = nullptr;
	PARSE_ARGS(args, "OO|iiiOO", &self, &ItemResRef, &Which, &tooltip, &Function, &Item2ResRef, &bam3ResRef);

	Button* btn = GetView<Button>(self);
	PyObject* ret = SetItemIcon(btn, ResRefFromPy(ItemResRef), Which, tooltip, Function, ResRefFromPy(Item2ResRef), ResRefFromPy(bam3ResRef));
	if (ret) {
		Py_INCREF(ret);
	}
	return ret;
}

PyDoc_STRVAR(GemRB_EnterStore__doc,
	     "===== EnterStore =====\n\
\n\
**Prototype:** GemRB.EnterStore (StoreResRef)\n\
\n\
**Description:** Loads a store, sets it as current and opens the window.\n\
\n\
**Parameters:**\n\
  * StoreResRef - the store's resource name\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetStore](GetStore.md), [GetStoreCure](GetStoreCure.md), [GetStoreDrink](GetStoreDrink.md), [LeaveStore](LeaveStore.md), [SetPurchasedAmount](SetPurchasedAmount.md)\n\
");

static PyObject* GemRB_EnterStore(PyObject* /*self*/, PyObject* args)
{
	PyObject* StoreResRef = nullptr;
	PARSE_ARGS(args, "O", &StoreResRef);

	GET_GAME();
	// a command (fork/CLIENT.md §10): a bag the selected party member carries, else any store
	// (the host's scripts); stores are cached, so a bag opened in a shop just switches to it
	const ResRef name = ResRefFromPy(StoreResRef);
	const Actor* actor = game->GetSelectedPCSingle(false);
	const int slot = actor ? actor->inventory.FindItem(name, 0) : -1;
	Command cmd(CommandVerb::Bag);
	if (slot >= 0) cmd = ActorCommand(CommandVerb::Bag, actor, slot, 1, 1);
	cmd.ints[1] = 1;
	cmd.ints[2] = 1;
	cmd.resref = name;
	RunPlayerCommand(std::move(cmd));

	// a presentation client opens the window when the server's store arrives (ClientPresenter)
	if (!core->GetPresentationClient()) core->SetEventFlag(EF_OPENSTORE);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_LeaveStore__doc,
	     "===== LeaveStore =====\n\
\n\
**Prototype:** GemRB.LeaveStore ()\n\
\n\
**Description:** Saves the current store to the Cache folder and removes it \n\
from memory. If there was no active store, this function causes a runtime \n\
error.\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [EnterStore](EnterStore.md), [GetStore](GetStore.md)\n\
");

static PyObject* GemRB_LeaveStore(PyObject* /*self*/, PyObject* /*args*/)
{
	// a command, so a server's store closes too (fork/CLIENT.md); at once in a local session
	RunPlayerCommand(Command(CommandVerb::LeaveStore));
	core->ResetEventFlag(EF_OPENSTORE);
	core->SetEventFlag(EF_PORTRAIT);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_LoadRighthandStore__doc,
	     "===== LoadRighthandStore =====\n\
\n\
**Prototype:** GemRB.LoadRighthandStore (StoreResRef)\n\
\n\
**Description:** Loads a secondary (right-hand) store.  Used for trading to/from\n\
containers. The previous right-hand store, if any, is saved to cache.\n\
\n\
**Parameters:**\n\
  * StoreResRef - the store's resource name\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [CloseRighthandStore](CloseRighthandStore.md), [GetStore](GetStore.md), [GetStoreItem](GetStoreItem.md), [SetPurchasedAmount](SetPurchasedAmount.md)\n\
");

static PyObject* GemRB_LoadRighthandStore(PyObject* /*self*/, PyObject* args)
{
	PyObject* StoreResRef = nullptr;
	if (!PyArg_ParseTuple(args, "O", &StoreResRef)) {
		return AttributeError(GemRB_LoadRighthandStore__doc);
	}
	GET_GAME();
	// a command (fork/CLIENT.md §10): the bag the selected party member carries, beside the store
	const ResRef bag = ResRefFromPy(StoreResRef);
	const Actor* actor = game->GetSelectedPCSingle(false);
	const int slot = actor ? actor->inventory.FindItem(bag, 0) : -1;
	if (slot < 0) return RuntimeError("No such bag!");
	Command cmd = ActorCommand(CommandVerb::Bag, actor, slot, 1, 0);
	cmd.resref = bag;
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_CloseRighthandStore__doc,
	     "===== CloseRighthandStore =====\n\
\n\
**Prototype:** GemRB.CloseRighthandStore ()\n\
\n\
**Description:** Unloads the current right-hand store and saves it to cache.\n\
If there was no right-hand store opened, the function does nothing.\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [LoadRighthandStore](LoadRighthandStore.md)\n\
");

static PyObject* GemRB_CloseRighthandStore(PyObject* /*self*/, PyObject* /*args*/)
{
	// always: in a presentation client the server's bag may not have arrived yet
	RunPlayerCommand(Command(CommandVerb::Bag));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_LeaveContainer__doc,
	     "===== LeaveContainer =====\n\
\n\
**Prototype:** GemRB.LeaveContainer ()\n\
\n\
**Description:** Closes the current container by calling 'CloseContainerWindow' \n\
in the next update cycle. You cannot call 'CloseContainerWindow' directly, \n\
because the core system needs to know if the container subwindow is still \n\
open. This function will also remove empty ground piles.\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetContainer](GetContainer.md), [GetContainerItem](GetContainerItem.md), [LeaveStore](LeaveStore.md)");

static PyObject* GemRB_LeaveContainer(PyObject* /*self*/, PyObject* /*args*/)
{
	// a command, so a server's container closes too (fork/CLIENT.md); at once in a local session
	RunPlayerCommand(Command(CommandVerb::LeaveContainer));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetContainer__doc,
	     "===== GetContainer =====\n\
\n\
**Prototype:** GemRB.GetContainer (PartyID[, autoselect])\n\
\n\
**Description:** Gets the current container's type and other basic header \n\
information. The player is always the first selected player. If PartyID is \n\
0 then the default PC is the first multiselected PC. Autoselect will always \n\
select a groundpile. If there is no container at the feet of the PC \n\
autoselect will create the container.\n\
\n\
**Parameters:**\n\
  * PartyID    - the PC's position in the party\n\
  * autoselect - is 1 if you call this function from a player inventory (so you select the pile at their feet)\n\
\n\
**Return value:** dictionary\n\
  * 'Type'      - the container's type, numeric (see IESDP)\n\
  * 'ItemCount' - the number of items in the container\n\
\n\
**See also:** [GetStore](GetStore.md), [GameGetFirstSelectedPC](GameGetFirstSelectedPC.md), [GetContainerItem](GetContainerItem.md)");

static PyObject* GemRB_GetContainer(PyObject* /*self*/, PyObject* args)
{
	int PartyID;
	int autoselect = 0;
	PARSE_ARGS(args, "i|i", &PartyID, &autoselect);

	const Actor* actor;

	GET_GAME();

	if (PartyID) {
		actor = game->FindPC(PartyID);
	} else {
		actor = core->GetFirstSelectedPC(false);
	}
	if (!actor) {
		return RuntimeError("Actor not found!\n");
	}
	const Container* container = nullptr;
	if (autoselect) { //autoselect works only with piles
		Map* map = actor->GetCurrentArea();
		if (!map) {
			return RuntimeError("No current area!");
		}
		//GetContainer should create an empty container
		container = map->GetPile(actor->Pos);
	} else {
		container = core->GetCurrentContainer();
	}
	if (!container) {
		return RuntimeError("No current container!");
	}

	return Py_BuildValue("{s:i,s:i}", "Type", container->containerType, "ItemCount", container->inventory.GetSlotCount());
}

PyDoc_STRVAR(GemRB_GetContainerItem__doc,
	     "===== GetContainerItem =====\n\
\n\
**Prototype:** GemRB.GetContainerItem (PartyID, index)\n\
\n\
**Description:** Returns the container item referenced by the index. If \n\
PartyID is 0 then the container was opened manually and should be the \n\
current container. If PartyID is not 0 then the container is autoselected \n\
and should be at the feet of the player.\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party\n\
  * index   - the item's index in the container\n\
\n\
**Return value:** dictionary\n\
  * 'ItemResRef' - the ResRef of the item\n\
  * 'ItemName'   - the StrRef of the item's name (identified or not)\n\
  * 'ItemDesc'   - the StrRef of the item's description (identified or not)\n\
  * 'Usages0'    - The primary charges of the item (or the item's stack amount if the item is stackable).\n\
  * 'Usages1'    - The secondary charges of the item.\n\
  * 'Usages2'    - The tertiary charges of the item.\n\
  * 'Flags'      - Item flags.\n\
\n\
**See also:** [GetContainer](GetContainer.md), [GameGetFirstSelectedPC](GameGetFirstSelectedPC.md), [GetStoreItem](GetStoreItem.md)\n\
");

static PyObject* GemRB_GetContainerItem(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int index;
	PARSE_ARGS(args, "ii", &globalID, &index);
	const Container* container;

	if (globalID) {
		GET_GAME();
		GET_ACTOR_GLOBAL();

		Map* map = actor->GetCurrentArea();
		if (!map) {
			return RuntimeError("No current area!");
		}
		container = map->GetPile(actor->Pos);
	} else {
		container = core->GetCurrentContainer();
	}
	if (!container) {
		return RuntimeError("No current container!");
	}
	if (index >= container->inventory.GetSlotCount()) {
		Py_RETURN_NONE;
	}

	const CREItem* ci = container->inventory.GetSlotItem(index);

	PyObject* dict = PyDict_New();
	PyDict_SetItemString(dict, "ItemResRef", DecRef(PyString_FromResRef, ci->ItemResRef));
	PyDict_SetItemString(dict, "Usages0", DecRef(PyLong_FromLong, ci->Usages[0]));
	PyDict_SetItemString(dict, "Usages1", DecRef(PyLong_FromLong, ci->Usages[1]));
	PyDict_SetItemString(dict, "Usages2", DecRef(PyLong_FromLong, ci->Usages[2]));
	PyDict_SetItemString(dict, "Flags", DecRef(PyLong_FromLong, ci->Flags));

	const Item* item = gamedata->GetItem(ci->ItemResRef, true);
	if (!item) {
		Log(MESSAGE, "GUIScript", "Cannot find container ({}) item {}!", container->GetScriptName(), ci->ItemResRef);
		Py_DecRef(dict);
		Py_RETURN_NONE;
	}

	bool identified = ci->Flags & IE_INV_ITEM_IDENTIFIED;
	PyDict_SetItemString(dict, "ItemName", DecRef(PyLong_FromStrRef, item->GetItemName(identified)));
	PyDict_SetItemString(dict, "ItemDesc", DecRef(PyLong_FromStrRef, item->GetItemDesc(identified)));
	gamedata->FreeItem(item, ci->ItemResRef, false);
	return dict;
}

PyDoc_STRVAR(GemRB_ChangeContainerItem__doc,
	     "===== ChangeContainerItem =====\n\
\n\
**Prototype:** GemRB.ChangeContainerItem (PartyID, slot, action)\n\
\n\
**Description:** Moves an item from PC's inventory into a container or vice \n\
versa. If PartyID is 0 then PC is the first selected PC and container is \n\
the current container. If PartyID is not 0 then the container is the pile \n\
at the feet of that PC.\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party\n\
  * slot    - the item's inventory or container slot\n\
  * action\n\
    * 0 - put item of PC into container\n\
    * 1 - get item from container and put it in PC's inventory\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetContainer](GetContainer.md), [GetSlotItem](GetSlotItem.md)\n\
");

static PyObject* GemRB_ChangeContainerItem(PyObject* /*self*/, PyObject* args)
{
	int globalID, Slot;
	int action;
	PARSE_ARGS(args, "iii", &globalID, &Slot, &action);
	GET_GAME();

	Command cmd(CommandVerb::ContainerItem);
	const Actor* actor;
	if (globalID) {
		actor = globalID > 1000 ? game->GetActorByGlobalID(globalID) : game->FindPC(globalID);
		// the pile at its feet: target 0
	} else {
		actor = core->GetFirstSelectedPC(false);
		const Container* container = core->GetCurrentContainer();
		if (!container) {
			return RuntimeError("No current container!");
		}
		cmd.target = container->GetGlobalID();
	}
	if (!actor) {
		return RuntimeError("Actor not found!\n");
	}
	cmd.actors.push_back(actor->GetGlobalID());
	cmd.ints = { Slot, action ? 1 : 0, 0, 0 };
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetStore__doc,
	     "===== GetStore =====\n\
\n\
**Prototype:** GemRB.GetStore ([righthand])\n\
\n\
**Description:** Gets the basic header information of the current store and \n\
returns it in a dictionary.\n\
\n\
**Parameters:**\n\
  * righthand - set to non-zero to query the right-hand store (bag) instead\n\
\n\
**Return value:** dictionary\n\
  * 'StoreType'       - numeric (see IESDP)\n\
  * 'StoreName'       - the StrRef of the store name\n\
  * 'StoreDrinkCount' - the count of drinks served (tavern)\n\
  * 'StoreCureCount'  - the count of cures served (temple)\n\
  * 'StoreItemCount'  - the count of items sold, in case of PST the availability trigger is also checked\n\
  * 'StoreCapacity'   - the capacity of the store\n\
  * 'StoreOwner   '   - the ID of the owner of the store\n\
  * 'StoreRoomPrices' - a four elements tuple, negative if the room type is unavailable\n\
  * 'StoreButtons'    - a four elements tuple, possible actions\n\
  * 'StoreFlags'      - the store flags if you ever need them, StoreButtons is a digested information, but you might have something else in mind based on these\n\
  * 'TavernRumour'    - ResRef of tavern rumour dialog\n\
  * 'TempleRumour'    - ResRef of temple rumour dialog\n\
  * 'IDPrice'    - price for identification\n\
  * 'Lore'    - lore requirement\n\
  * 'Depreciation'    - price depreciation\n\
  * 'SellMarkup'    - markup for selling\n\
  * 'BuyMarkup'    - markup for buying\n\
  * 'StealFailure'    - chance to succeed at stealing\n\
\n\
**See also:** [EnterStore](EnterStore.md), [GetStoreCure](GetStoreCure.md), [GetStoreDrink](GetStoreDrink.md), [GetRumour](GetRumour.md)\n\
");

constexpr Py_ssize_t STORE_BUTTON_COUNT = Py_ssize_t(CommandDetail::StoreButtonCount);

static PyObject* GemRB_GetStore(PyObject* /*self*/, PyObject* args)
{
	int rh = 0;
	if (!PyArg_ParseTuple(args, "|i", &rh)) {
		return AttributeError(GemRB_GetStore__doc);
	}

	Store* store;
	if (rh) {
		store = RightHandStore();
	} else {
		store = core->GetCurrentStore();
	}
	if (!store) {
		Py_RETURN_NONE;
	}
	if (store->Type > StoreType::Bag) {
		store->Type = StoreType::Bag;
	}

	PyObject* dict = PyDict_New();
	PyDict_SetItemString(dict, "StoreType", DecRef(PyLong_FromLong, static_cast<int>(store->Type)));
	PyDict_SetItemString(dict, "StoreName", DecRef(PyLong_FromStrRef, store->StoreName));
	PyDict_SetItemString(dict, "StoreDrinkCount", DecRef(PyLong_FromLong, store->DrinksCount));
	PyDict_SetItemString(dict, "StoreCureCount", DecRef(PyLong_FromLong, store->CuresCount));
	PyDict_SetItemString(dict, "StoreItemCount", DecRef(PyLong_FromLong, store->GetRealStockSize()));
	PyDict_SetItemString(dict, "StoreCapacity", DecRef(PyLong_FromLong, store->Capacity));
	PyDict_SetItemString(dict, "StoreOwner", DecRef(PyLong_FromLong, store->GetOwnerID()));
	PyObject* p = PyTuple_New(store->RoomPrices.size());

	for (Py_ssize_t i = 0; i < 4; i++) {
		ieDword bit = 1 << i;
		if (store->AvailableRooms & bit) {
			ieDword k = store->RoomPrices[i];
			PyTuple_SetItem(p, i, PyLong_FromLong(k));
		} else {
			Py_INCREF(Py_None);
			PyTuple_SetItem(p, i, Py_None);
		}
	}
	PyDict_SetItemString(dict, "StoreRoomPrices", p);
	Py_DecRef(p);

	p = PyTuple_New(STORE_BUTTON_COUNT);
	Py_ssize_t i = 0;
	for (auto bit : CommandDetail::StoreButtons(store->Type)) {
		if (bool(bit & StoreActionType::Optional)) {
			bit &= ~StoreActionType::Optional;
			//check if the type was disabled
			if (!(store->Flags & CommandDetail::StoreButtonBit(bit))) {
				continue;
			}
		} else if (bit == StoreActionType::None) {
			continue;
		}
		PyTuple_SetItem(p, i++, PyLong_FromLong(under_t<StoreActionType>(bit)));
	}

	for (; i < STORE_BUTTON_COUNT; ++i) {
		Py_INCREF(Py_None);
		PyTuple_SetItem(p, i, Py_None);
	}

	PyDict_SetItemString(dict, "StoreButtons", p);
	Py_DecRef(p);
	PyDict_SetItemString(dict, "StoreFlags", DecRef(PyLong_FromLong, under_t<StoreActionFlags>(store->Flags)));
	PyDict_SetItemString(dict, "TavernRumour", DecRef(PyString_FromResRef, store->RumoursTavern));
	PyDict_SetItemString(dict, "TempleRumour", DecRef(PyString_FromResRef, store->RumoursTemple));
	PyDict_SetItemString(dict, "IDPrice", DecRef(PyLong_FromLong, store->IDPrice));
	PyDict_SetItemString(dict, "Lore", DecRef(PyLong_FromLong, store->Lore));
	PyDict_SetItemString(dict, "Depreciation", DecRef(PyLong_FromLong, store->DepreciationRate));
	PyDict_SetItemString(dict, "SellMarkup", DecRef(PyLong_FromLong, store->SellMarkup));
	PyDict_SetItemString(dict, "BuyMarkup", DecRef(PyLong_FromLong, store->BuyMarkup));
	PyDict_SetItemString(dict, "StealFailure", DecRef(PyLong_FromLong, store->StealFailureChance));

	return dict;
}


PyDoc_STRVAR(GemRB_IsValidStoreItem__doc,
	     "===== IsValidStoreItem =====\n\
\n\
**Prototype:** GemRB.IsValidStoreItem (PartyID, slot[, type])\n\
\n\
**Description:** Returns if a pc's inventory item or a store item is valid \n\
for buying, selling, identifying or stealing. If Type is 1, then this is a \n\
 store item.\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party\n\
  * slot    - the item's inventory or store slot\n\
  * type - which inventory to look at?\n\
    * 0 - PC\n\
    * 1 - store\n\
    * 2 - right-hand store (bag)\n\
\n\
**Return value:** bitfield\n\
  * 1 - valid for buy\n\
  * 2 - valid for sell\n\
  * 4 - valid for identify\n\
  * 8 - valid for steal\n\
  * 0x40 - selected for buy or sell\n\
\n\
**See also:** [EnterStore](EnterStore.md), [GetSlotItem](GetSlotItem.md), [GetStoreItem](GetStoreItem.md), [ChangeStoreItem](ChangeStoreItem.md)");

static PyObject* GemRB_IsValidStoreItem(PyObject* /*self*/, PyObject* args)
{
	int globalID, Slot;
	int type = 0;
	PARSE_ARGS(args, "ii|i", &globalID, &Slot, &type);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	const Store* store = core->GetCurrentStore();
	if (!store) {
		return RuntimeError("No current store!");
	}
	// the server's rules (CommandDetail::StoreItemActions), so the window shows what it allows
	StoreActionFlags ret = CommandDetail::StoreItemActions(*store, RightHandStore(), *actor, Slot, type);
	return PyLong_FromLong(under_t<StoreActionFlags>(ret));
}

PyDoc_STRVAR(GemRB_FindStoreItem__doc,
	     "===== FindStoreItem =====\n\
\n\
**Prototype:** GemRB.FindStoreItem (resref)\n\
\n\
**Description:** Returns the amount of the specified items in the open \n\
store. 0 is also returned for an infinite amount.\n\
\n\
**Parameters:** \n\
  * resref - item resource\n\
\n\
**Return value:** integer\n\
");

static PyObject* GemRB_FindStoreItem(PyObject* /*self*/, PyObject* args)
{
	PyObject* resref = nullptr;
	PARSE_ARGS(args, "O", &resref);

	const Store* store = core->GetCurrentStore();
	if (!store) {
		return RuntimeError("No current store!");
	}

	int Slot = store->FindItem(ResRefFromPy(resref), false);
	if (Slot == -1) {
		return PyLong_FromLong(0);
	}
	const STOItem* si = store->GetItem(Slot, true);
	if (!si) {
		// shouldn't be possible, item vanished
		return PyLong_FromLong(0);
	}

	if (si->InfiniteSupply == -1) {
		// change this if it is ever needed for something else than depreciation calculation
		return PyLong_FromLong(0);
	} else {
		return PyLong_FromLong(si->AmountInStock);
	}
}

PyDoc_STRVAR(GemRB_SetPurchasedAmount__doc,
	     "===== SetPurchasedAmount =====\n\
\n\
**Prototype:** GemRB.SetPurchasedAmount (Index, Amount[, type])\n\
\n\
**Description:** Sets the amount of purchased items of a type. If it is 0, \n\
then the item will be deselected from the purchase list. This function \n\
works only with an active store.\n\
\n\
**Parameters:**\n\
  * Index  - the store item's index\n\
  * Amount - a numeric value not less than 0\n\
  * type - set to non-zero to affect right-hand store (bag)\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [EnterStore](EnterStore.md), [LeaveStore](LeaveStore.md), [SetPurchasedAmount](SetPurchasedAmount.md)\n\
");

static PyObject* GemRB_SetPurchasedAmount(PyObject* /*self*/, PyObject* args)
{
	int Slot, tmp;
	int type = 0;

	if (!PyArg_ParseTuple(args, "ii|i", &Slot, &tmp, &type)) {
		return AttributeError(GemRB_SetPurchasedAmount__doc);
	}
	const Store* store = core->GetCurrentStore();
	if (!store || (type && !RightHandStore())) {
		return RuntimeError("No current store!");
	}
	if (!(type ? RightHandStore() : store)->GetItem(Slot, true)) {
		return RuntimeError("Store item not found!");
	}
	Command cmd(CommandVerb::StoreItem);
	cmd.resref = store->Name;
	if (RightHandStore()) cmd.text = RightHandStore()->Name.c_str();
	cmd.ints = { Slot, tmp, type ? 1 : 0, 1 };
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

// a bunch of duplicated code moved from GemRB_ChangeStoreItem()
PyDoc_STRVAR(GemRB_ChangeStoreItem__doc,
	     "===== ChangeStoreItem =====\n\
\n\
**Prototype:** GemRB.ChangeStoreItem (PartyID, slot, action)\n\
\n\
**Description:** Performs a buy, sell, identify or steal action. It has the \n\
same bit values as IsValidStoreItem. It can also toggle the selection of an item.\n\
If a right-hand store is currently loaded, it will be acted upon instead of\n\
the PC's inventory.\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party\n\
  * slot    - the item's inventory or store slot\n\
  * action  - bitfield\n\
    * 1 - buy\n\
    * 2 - sell\n\
    * 4 - identify\n\
    * 8 - steal\n\
    * Add 0x20000 for selection (in case of buy/sell only)\n\
\n\
**Return value:**\n\
  * 0 - failure\n\
  * 2 - success\n\
\n\
**See also:** [EnterStore](EnterStore.md), [GetSlotItem](GetSlotItem.md), [GetStoreItem](GetStoreItem.md), [IsValidStoreItem](IsValidStoreItem.md)\n\
");

static PyObject* GemRB_ChangeStoreItem(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int slot;
	int actint;
	PARSE_ARGS(args, "iii", &globalID, &slot, &actint);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	const Store* store = core->GetCurrentStore();
	if (!store) {
		return RuntimeError("No current store!");
	}

	Command cmd = ActorCommand(CommandVerb::StoreItem, actor, slot, actint, 0, 0);
	cmd.resref = store->Name;
	if (RightHandStore()) cmd.text = RightHandStore()->Name.c_str();
	return PyLong_FromLong(RunPlayerCommand(std::move(cmd)));
}

PyDoc_STRVAR(GemRB_StoreTrade__doc,
	     "===== StoreTrade =====\n\
\n\
**Prototype:** GemRB.StoreTrade (PartyID, action[, index])\n\
\n\
**Description:** Buys or sells the selected items (the right-hand bag's, if \n\
one is open), identifies the selected inventory items, or tries to steal the \n\
store item index. The server prices the trade and pays it from the party gold; \n\
the theft's roll is the server's too (a failed one is a StealFailed).\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party\n\
  * action - SHOP_BUY, SHOP_SELL, SHOP_ID or SHOP_STEAL\n\
  * index - the store item to steal\n\
\n\
**Return value:** 0 if nothing was traded (or the thief was caught), 1 if a \n\
theft succeeded but there was no room, 2 on success\n\
\n\
**See also:** [ChangeStoreItem](ChangeStoreItem.md), [IsValidStoreItem](IsValidStoreItem.md)");

static PyObject* GemRB_StoreTrade(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int action;
	int index = 0;
	PARSE_ARGS(args, "ii|i", &globalID, &action, &index);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	const Store* store = core->GetCurrentStore();
	if (!store) {
		return RuntimeError("No current store!");
	}

	Command cmd = ActorCommand(CommandVerb::StoreItem, actor, index, action, 0, 5);
	cmd.resref = store->Name;
	if (RightHandStore()) cmd.text = RightHandStore()->Name.c_str();
	return PyLong_FromLong(RunPlayerCommand(std::move(cmd)));
}

PyDoc_STRVAR(GemRB_StoreService__doc,
	     "===== StoreService =====\n\
\n\
**Prototype:** GemRB.StoreService (PartyID, service, index)\n\
\n\
**Description:** Buys a drink (service 0) for the PC or rents a room \n\
(service 1); the server takes the price from the party gold.\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party\n\
  * service - 0 a drink, 1 a room\n\
  * index - the drink's or the room's index\n\
\n\
**Return value:** 2 on success, else 0\n\
\n\
**See also:** [GetStoreDrink](GetStoreDrink.md), [RestParty](RestParty.md)");

static PyObject* GemRB_StoreService(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int service;
	int index;
	PARSE_ARGS(args, "iii", &globalID, &service, &index);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	const Store* store = core->GetCurrentStore();
	if (!store) {
		return RuntimeError("No current store!");
	}
	if (service != 0 && service != 1) {
		return AttributeError(GemRB_StoreService__doc);
	}

	Command cmd = ActorCommand(CommandVerb::StoreItem, actor, index, 0, 0, service ? 7 : 6);
	cmd.resref = store->Name;
	return PyLong_FromLong(RunPlayerCommand(std::move(cmd)));
}

PyDoc_STRVAR(GemRB_GetStoreItem__doc,
	     "===== GetStoreItem =====\n\
\n\
**Prototype:** GemRB.GetStoreItem (index[, righthand])\n\
\n\
**Description:** Gets the item resref, price and other details of a store \n\
item referenced by the index. In case of PST stores the item's availability \n\
is also checked against the availability triggers.\n\
\n\
**Parameters:**\n\
  * index - the number of the item in the store list\n\
  * righthand - set to non-zero to query the right-hand store (bag) instead\n\
\n\
**Return value:** dictionary\n\
  * 'ItemResRef' - the ResRef of the item\n\
  * 'ItemName'   - the StrRef of the item's name (identified or not)\n\
  * 'ItemDesc'   - the StrRef of the item's description (identified or not)\n\
  * 'Price'      - the price of the item (subtract this from the party gold)\n\
  * 'Amount'     - the amount of item in store (-1 means infinite)\n\
  * 'Usages0'    - The primary charges of the item (or the item's stack amount if the item is stackable).\n\
  * 'Usages1'    - The secondary charges of the item.\n\
  * 'Usages2'    - The tertiary charges of the item.\n\
  * 'Flags'      - Item flags.\n\
  * 'Purchased'  - The count of purchased items of this type.\n\
\n\
**See also:** [EnterStore](EnterStore.md), [GetStoreDrink](GetStoreDrink.md), [GetStoreCure](GetStoreCure.md), [GetStore](GetStore.md), [GetSlotItem](GetSlotItem.md)\n\
");

static PyObject* GemRB_GetStoreItem(PyObject* /*self*/, PyObject* args)
{
	int index;
	int rh = 0;

	if (!PyArg_ParseTuple(args, "i|i", &index, &rh)) {
		return AttributeError(GemRB_GetStoreItem__doc);
	}
	const Store* store;
	if (rh) {
		store = RightHandStore();
	} else {
		store = core->GetCurrentStore();
	}
	if (!store) {
		return RuntimeError("No current store!");
	}
	if (index >= store->GetRealStockSize()) {
		Log(WARNING, "GUIScript", "Item is not available???");
		Py_RETURN_NONE;
	}

	STOItem* si = store->GetItem(index, true);
	if (!si) {
		Log(WARNING, "GUIScript", "Item is not available???");
		Py_RETURN_NONE;
	}

	PyObject* dict = PyDict_New();
	PyDict_SetItemString(dict, "ItemResRef", DecRef(PyString_FromResRef, si->ItemResRef));
	PyDict_SetItemString(dict, "Usages0", DecRef(PyLong_FromLong, si->Usages[0]));
	PyDict_SetItemString(dict, "Usages1", DecRef(PyLong_FromLong, si->Usages[1]));
	PyDict_SetItemString(dict, "Usages2", DecRef(PyLong_FromLong, si->Usages[2]));
	PyDict_SetItemString(dict, "Flags", DecRef(PyLong_FromLong, si->Flags));
	PyDict_SetItemString(dict, "Purchased", DecRef(PyLong_FromLong, si->PurchasedAmount));

	if (si->InfiniteSupply == -1) {
		PyDict_SetItemString(dict, "Amount", DecRef(PyLong_FromLong, -1));
	} else {
		PyDict_SetItemString(dict, "Amount", DecRef(PyLong_FromLong, si->AmountInStock));
	}

	const Item* item = gamedata->GetItem(si->ItemResRef, true);
	if (!item) {
		Log(WARNING, "GUIScript", "Item is not available???");
		Py_RETURN_NONE;
	}

	int identified = !!(si->Flags & IE_INV_ITEM_IDENTIFIED);
	PyDict_SetItemString(dict, "ItemName", DecRef(PyLong_FromStrRef, item->GetItemName(identified)));
	PyDict_SetItemString(dict, "ItemDesc", DecRef(PyLong_FromStrRef, item->GetItemDesc(identified)));

	int price = item->Price * store->SellMarkup / 100;
	// depreciation is handled on the GUISTORE side

	price *= si->Usages[0];

	//is this correct?
	if (price < 1) {
		price = 1;
	}
	PyDict_SetItemString(dict, "Price", DecRef(PyLong_FromLong, price));

	gamedata->FreeItem(item, si->ItemResRef, false);
	return dict;
}

PyDoc_STRVAR(GemRB_GetStoreDrink__doc,
	     "===== GetStoreDrink =====\n\
\n\
**Prototype:** GemRB.GetStoreDrink (index)\n\
\n\
**Description:** Gets the name, strength and price of a store drink \n\
referenced by the index.\n\
\n\
**Parameters:**\n\
  * index - the number of the drink in the store list\n\
\n\
**Return value:** dictionary\n\
  * 'DrinkName' - the StrRef of the drink name\n\
  * 'Strength'  - the strength if the drink (affects rumour and intoxication)\n\
  * 'Price'     - the price of the drink (subtract this from the party gold)\n\
\n\
**See also:** [EnterStore](EnterStore.md), [GetStoreCure](GetStoreCure.md), [GetStore](GetStore.md)\n\
");

static PyObject* GemRB_GetStoreDrink(PyObject* /*self*/, PyObject* args)
{
	int index;
	PARSE_ARGS(args, "i", &index);

	const Store* store = core->GetCurrentStore();
	if (!store) {
		return RuntimeError("No current store!");
	}
	if (index >= (int) store->DrinksCount) {
		Py_RETURN_NONE;
	}

	const STODrink* drink = store->GetDrink(index);
	return Py_BuildValue("{s:i,s:i,s:i}", "DrinkName", (signed) drink->DrinkName, "Price", drink->Price, "Strength", drink->Strength);
}

static void ReadSpecialItems()
{
	AutoTable tab = gamedata->LoadTable("itemspec");
	if (tab) {
		TableMgr::index_t SpecialItemsCount = tab->GetRowCount();
		SpecialItems.resize(SpecialItemsCount);
		for (TableMgr::index_t i = 0; i < SpecialItemsCount; i++) {
			SpecialItems[i].resref = tab->GetRowName(i);
			//if there are more flags, compose this value into a bitfield
			SpecialItems[i].value = tab->QueryFieldAsStrRef(i, 0);
		}
	}
}

static ieStrRef GetSpellDesc(const ResRef& CureResRef)
{
	AutoTable tab = gamedata->LoadTable("speldesc");
	if (!tab) {
		return ieStrRef::INVALID;
	}
	return tab->QueryFieldAsStrRef(CureResRef, "DESCRIPTION");
}

PyDoc_STRVAR(GemRB_GetStoreCure__doc,
	     "===== GetStoreCure =====\n\
\n\
**Prototype:** GemRB.GetStoreCure (index)\n\
\n\
**Description:** Gets the spell resref, price and description of a store \n\
cure referenced by the index.\n\
\n\
**Parameters:**\n\
  * index - the number of the cure in the store list\n\
\n\
**Return value:** dictionary\n\
  * 'CureResRef'  - the ResRef of the cure spell\n\
  * 'Description' - the StrRef of the spell's description\n\
  * 'Price'       - the price of the spell (subtract this from the party gold)\n\
\n\
**See also:** [EnterStore](EnterStore.md), [GetStoreDrink](GetStoreDrink.md), [GetStore](GetStore.md)");

static PyObject* GemRB_GetStoreCure(PyObject* /*self*/, PyObject* args)
{
	int index;
	PARSE_ARGS(args, "i", &index);
	const Store* store = core->GetCurrentStore();
	if (!store) {
		return RuntimeError("No current store!");
	}
	if (index >= (int) store->CuresCount) {
		Py_RETURN_NONE;
	}
	const STOCure* cure = store->GetCure(index);
	return Py_BuildValue("{s:s,s:i,s:i}", "CureResRef", cure->CureResRef.c_str(), "Price",
			     cure->Price, "Description", (signed) GetSpellDesc(cure->CureResRef));
}

PyDoc_STRVAR(GemRB_ExecuteString__doc,
	     "===== ExecuteString =====\n\
\n\
**Prototype:** GemRB.ExecuteString (String[, Slot])\n\
\n\
**Description:** Executes an in-game script action. If a valid Slot (greater than 0) \n\
is specified, the actor in that Slot is used as the script context. Slot numbers \n\
[1-1000] are treated as portrait indices, while Slot numbers greater than 1000 are \n\
treated as global actor IDs. If no Slot is specified, the scriptable object (actor, \n\
container, door, etc.) currently under the cursor (if available) becomes the script \n\
context. If no valid object exists under the cursor, the current area script is used \n\
as the script context instead.\n\
\n\
The script context determines which scriptable executes the action and its \n\
associated behavior. For example, LOCALS used by the action will be those of the \n\
object acting as the script context.\n\
\n\
**Parameters:**\n\
  * String - a gamescript action\n\
  * Slot   - a player slot or global ID\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:**\n\
\n\
    GemRB.ExecuteString('ActionOverride([PC], Attack(NearestEnemyOf(Myself)) )')\n\
\n\
The above example will force a player (most likely Player1) to attack an enemy, issuing the command as it would come from the current area's script. The current gametype must support the scripting action.\n\
\n\
\n\
    GemRB.ExecuteString('Attack(NearestEnemyOf(Myself))', 2)\n\
\n\
The above example will force Player2 to attack an enemy, as the example will run in that actor's script context.\n\
\n\
**See also:** [EvaluateString](EvaluateString.md), gamescripts\n\
");

static PyObject* GemRB_ExecuteString(PyObject* /*self*/, PyObject* args)
{
	char* String;
	int Slot = 0;

	PARSE_ARGS(args, "s|i", &String, &Slot);
	GET_GAME()
	GET_GAMECONTROL()
	GET_MAP()

	const Scriptable* scriptable = nullptr;

	if (Slot != 0) {
		scriptable = Slot > 1000 ? game->GetActorByGlobalID(Slot) : game->FindPC(Slot);
		if (scriptable == nullptr) {
			return RuntimeError("Actor not found!\n");
		}
	} else {
		scriptable = gc->GetHoverObject();
		if (scriptable == nullptr) {
			scriptable = map;
		}
	}

	// a command (host only, except the actions a peer may send, see CheckPeerCommand)
	Command cmd(CommandVerb::Script);
	cmd.ints[0] = int32_t(ScriptOp::ExecuteString);
	cmd.target = scriptable->GetGlobalID();
	if (scriptable->Type == ST_ACTOR) cmd.actors.push_back(scriptable->GetGlobalID());
	cmd.text = String;
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_EvaluateString__doc,
	     "===== EvaluateString =====\n\
\n\
**Prototype:** GemRB.EvaluateString (String[, quiet=False])\n\
\n\
**Description:** Evaluates an ingame script trigger in the current area \n\
script context. It prints the result. The command is more useful from the \n\
ingame debug console than from scripts.\n\
\n\
**Parameters:**\n\
  * String - a gamescript trigger\n\
  * quiet - set to True to skip printing the result\n\
\n\
**Return value:** the trigger's return value\n\
\n\
**Examples:**\n\
\n\
GemRB.EvaluateString('HPPercentLT(Player1, 20)', True)\n\
\n\
**See also:** [ExecuteString](ExecuteString.md)\n\
");

static PyObject* GemRB_EvaluateString(PyObject* /*self*/, PyObject* args)
{
	const char* String;
	int quiet = 0;
	PARSE_ARGS(args, "s|p", &String, &quiet);
	GET_GAME();

	if (GameScript::EvaluateString(game->GetCurrentArea(), String)) {
		if (!quiet) Log(DEBUG, "GUIScript", "{} returned True", String);
		Py_RETURN_TRUE;
	} else {
		if (!quiet) Log(DEBUG, "GUIScript", "{} returned False", String);
		Py_RETURN_FALSE;
	}
}

PyDoc_STRVAR(GemRB_UpdateVolume__doc,
	     "===== UpdateVolume =====\n\
\n\
**Prototype:** GemRB.UpdateVolume ([type])\n\
\n\
**Description:** Updates volume on-the-fly.\n\
\n\
**Parameters**:\n\
  * type:\n\
    * 1 - music\n\
    * 2 - ambients\n\
    * 3 - both, default\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_UpdateVolume(PyObject* /*self*/, PyObject* args)
{
	int type = 3;
	PARSE_ARGS(args, "|i", &type);
	if (type & 1) {
		core->GetMusicLoop().UpdateVolume();
	}
	if (type & 2) {
		core->GetAmbientManager().UpdateVolume();
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_ConsoleWindowLog__doc,
	     "ConsoleWindowLog(log_level)\n\n"
	     "Enable/Disable debug messages of log_level in the Console Window.");

static PyObject* GemRB_ConsoleWindowLog(PyObject* /*self*/, PyObject* args)
{
	LogLevel logLevel;
	PARSE_ARGS(args, "b", &logLevel);
	if (logLevel >= LogLevel::count) logLevel = LogLevel::DEBUG;

	SetConsoleWindowLogLevel(logLevel);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_ConsolidateLoot__doc,
	     "===== ConsolidateLoot =====\n\
\n\
**Prototype:** GemRB.ConsolidateLoot ()\n\
\n\
**Description:** Moves all visible loot piles under the selected actor, merges \n\
and sorts the items, then opens up the container window.\n\
\n\
**Return value:** N/A\n\
");

static PyObject* GemRB_ConsolidateLoot(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();
	GET_MAP();
	const Actor* pc = core->GetFirstSelectedPC(true);
	// a command: the piles are simulation state (fork/CLIENT.md §10)
	if (pc && pc->GetCurrentArea() == map) SubmitPlayerCommand(ActorCommand(CommandVerb::ConsolidateLoot, pc));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetCurrentArea__doc,
	     "===== GetCurrentArea =====\n\
\n\
**Prototype:** GemRB.GetCurrentArea ()\n\
\n\
**Description:** Returns the resref of the current area. It is the same as \n\
GetGameString(1). It works only after a LoadGame() was issued.\n\
\n\
**Return value:** string, (ARE resref)\n\
\n\
**See also:** [GetGameString](GetGameString.md)\n\
");

static PyObject* GemRB_GetCurrentArea(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();

	return PyString_FromResRef(game->CurrentArea);
}

PyDoc_STRVAR(GemRB_MoveToArea__doc,
	     "===== MoveToArea =====\n\
\n\
**Prototype:** GemRB.MoveToArea (resref)\n\
\n\
**Description:** Moves the selected actors to the named area.\n\
\n\
**Parameters:**\n\
  * resref - The name of the area.\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetCurrentArea](GetCurrentArea.md)\n\
");

static PyObject* GemRB_MoveToArea(PyObject* /*self*/, PyObject* args)
{
	PyObject* String = nullptr;
	PARSE_ARGS(args, "O", &String);
	GET_GAME();

	Map* map2 = game->GetMap(ResRefFromPy(String), true);
	if (!map2) {
		return RuntimeError("Map not found!");
	}
	int i = game->GetPartySize(false);
	while (i--) {
		Actor* actor = game->GetPC(i, false);
		if (!actor->Selected) {
			continue;
		}
		Map* map1 = actor->GetCurrentArea();
		if (map1) {
			map1->RemoveActor(actor);
		}
		map2->AddActor(actor, true);
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetMemorizableSpellsCount__doc,
	     "===== GetMemorizableSpellsCount =====\n\
\n\
**Prototype:** GemRB.GetMemorizableSpellsCount (PartyID, SpellType, Level[, Bonus])\n\
\n\
**Description:** Returns number of memorizable spells of given type and \n\
level in a player character's spellbook.\n\
\n\
**Parameters:**\n\
  * PartyID   - the PC's position in the party\n\
  * SpellType - 0 - priest, 1 - wizard, 2 - innate\n\
  * Level     - the memorized spell's level\n\
  * Bonus     - whether querying the (wisdom) modified or the base value\n\
\n\
**Return value:** numeric, -1 if the query is invalid (no spellcaster, bad spelltype, too high level).\n\
\n\
**See also:** [SetMemorizableSpellsCount](SetMemorizableSpellsCount.md)\n\
");

static PyObject* GemRB_GetMemorizableSpellsCount(PyObject* /*self*/, PyObject* args)
{
	int globalID, SpellType, Level, Bonus = 1;
	PARSE_ARGS(args, "iii|i", &globalID, &SpellType, &Level, &Bonus);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	//this isn't in the actor's spellbook, handles Wisdom
	return PyLong_FromLong(actor->spellbook.GetMemorizableSpellsCount((ieSpellType) SpellType, Level, (bool) Bonus));
}

PyDoc_STRVAR(GemRB_SetMemorizableSpellsCount__doc,
	     "===== SetMemorizableSpellsCount =====\n\
\n\
**Prototype:** GemRB.SetMemorizableSpellsCount (PartyID, Value, SpellType, Level)\n\
\n\
**Description:** Sets number of memorizable spells of given type and level \n\
in a player character's spellbook.\n\
\n\
**Parameters:**\n\
  * PartyID   - the PC's position in the party\n\
  * Value     - number of memorizable spells\n\
  * SpellType - 0 - priest, 1 - wizard, 2 - innate\n\
  * Level     - the memorized spell's level\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetMemorizableSpellsCount](GetMemorizableSpellsCount.md)\n\
");

static PyObject* GemRB_SetMemorizableSpellsCount(PyObject* /*self*/, PyObject* args)
{
	int globalID, Value, SpellType, Level;
	PARSE_ARGS(args, "iiii", &globalID, &Value, &SpellType, &Level);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	//the bonus increased value (with wisdom too) is handled by the core
	// (a command, so a client's level-up and spellbook reach the server: fork/CLIENT.md §11)
	if (SpellType < 0 || SpellType > 15 || Level < 0 || Level > 15 || Value < 0) {
		return RuntimeError("Invalid spell type, level or count!");
	}
	RunPlayerCommand(ActorCommand(CommandVerb::SetStat, actor, int32_t(CommandDetail::MemorizableSlotsStat | unsigned(SpellType) << 4 | unsigned(Level)), Value, 1));

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_CountSpells__doc,
	     "===== CountSpells =====\n\
\n\
**Prototype:** GemRB.CountSpells (PartyID, SpellName[, SpellType=-1, Flag=0])\n\
\n\
**Description:** Returns number of memorized spells of given name and type \n\
in PC's spellbook. If flag is set then spent spells are also count.\n\
\n\
**Parameters:**\n\
  * PartyID   - the PC's position in the party\n\
  * SpellName - spell to count\n\
  * SpellType:\n\
    - -1 - any\n\
    - 0 - priest\n\
    - 1 - wizard\n\
    - 2 - innate\n\
  * Flag      - count depleted spells too?\n\
\n\
**Return value:** integer\n\
\n\
**See also:** [GetMemorizableSpellsCount](GetMemorizableSpellsCount.md)");

static PyObject* GemRB_CountSpells(PyObject* /*self*/, PyObject* args)
{
	int globalID, SpellType = -1;
	PyObject* SpellResRef;
	int Flag = 0;
	PARSE_ARGS(args, "iO|ii", &globalID, &SpellResRef, &SpellType, &Flag);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	return PyLong_FromLong(actor->spellbook.CountSpells(ResRefFromPy(SpellResRef), SpellType, Flag));
}

PyDoc_STRVAR(GemRB_GetKnownSpellsCount__doc,
	     "===== GetKnownSpellsCount =====\n\
\n\
**Prototype:** GemRB.GetKnownSpellsCount (PartyID, SpellType[, Level])\n\
\n\
**Description:** Returns number of known spells of given type and level in \n\
a player character's spellbook. If Level isn't given, it will return the \n\
number of all spells of the given type.\n\
\n\
**Parameters:**\n\
  * PartyID   - the PC's position in the party\n\
  * SpellType - 0 - priest, 1 - wizard, 2 - innate\n\
  * Level     - the known spell's level (-1 for any level)\n\
\n\
**Return value:** numeric\n\
\n\
**See also:** [GetMemorizedSpellsCount](GetMemorizedSpellsCount.md), [GetKnownSpell](GetKnownSpell.md)\n\
");

static PyObject* GemRB_GetKnownSpellsCount(PyObject* /*self*/, PyObject* args)
{
	int globalID, SpellType, Level = -1;
	PARSE_ARGS(args, "ii|i", &globalID, &SpellType, &Level);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	if (Level < 0) {
		int tmp = 0;
		for (int i = 0; i < 9; i++) {
			tmp += actor->spellbook.GetKnownSpellsCount(SpellType, i);
		}
		return PyLong_FromLong(tmp);
	}

	return PyLong_FromLong(actor->spellbook.GetKnownSpellsCount(SpellType, Level));
}

PyDoc_STRVAR(GemRB_GetKnownSpell__doc,
	     "===== GetKnownSpell =====\n\
\n\
**Prototype:** GemRB.GetKnownSpell (PartyID, SpellType, Level, Index)\n\
\n\
**Description:** Returns dictionary with specified known spell from PC's spellbook.\n\
\n\
**Parameters:**\n\
  * PartyID   - the PC's position in the party\n\
  * SpellType - 0 - priest, 1 - wizard, 2 - innate\n\
  * Level     - the memorized spell's level\n\
  * Index     - the memorized spell's index\n\
\n\
**Return value:** dictionary\n\
  * 'SpellResRef' - The name of the spell (.spl resref)\n\
\n\
**See also:** [GetMemorizedSpell](GetMemorizedSpell.md)\n\
");

static PyObject* GemRB_GetKnownSpell(PyObject* /*self*/, PyObject* args)
{
	int globalID, SpellType, Level, Index;
	PARSE_ARGS(args, "iiii", &globalID, &SpellType, &Level, &Index);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	auto ks = actor->spellbook.GetKnownSpell(SpellType, Level, Index);
	if (!ks) {
		return RuntimeError("Spell not found!");
	}

	return Py_BuildValue("{s:s}", "SpellResRef", ks->SpellResRef.c_str());
}


PyDoc_STRVAR(GemRB_GetMemorizedSpellsCount__doc,
	     "===== GetMemorizedSpellsCount =====\n\
\n\
**Prototype:** GemRB.GetMemorizedSpellsCount (globalID, SpellType, Level, Castable)\n\
\n\
**Description:** Returns number of spells of given type and level in \n\
selected character's memory. If level is negative then it returns the \n\
number of distinct spells memorised.\n\
\n\
**Parameters:**\n\
  * globalID  - party ID or global ID of the actor to use\n\
  * SpellType - 0 - priest, 1 - wizard, 2 - innate\n\
  * Level     - the memorized spell's level\n\
  * Castable  - ignore depleted spells?\n\
\n\
**Return value:** numeric\n\
\n\
**See also:** [GetMemorizedSpell](GetMemorizedSpell.md), [GetKnownSpellsCount](GetKnownSpellsCount.md)");

static PyObject* GemRB_GetMemorizedSpellsCount(PyObject* /*self*/, PyObject* args)
{
	int globalID, SpellType, Level = -1;
	int castable;
	PARSE_ARGS(args, "iiii", &globalID, &SpellType, &Level, &castable);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	if (Level < 0) {
		if (castable) {
			return PyLong_FromLong(actor->spellbook.GetSpellInfoSize(SpellType));
		} else {
			return PyLong_FromLong(actor->spellbook.GetMemorizedSpellsCount(SpellType, false));
		}
	} else {
		return PyLong_FromLong(actor->spellbook.GetMemorizedSpellsCount(SpellType, Level, castable));
	}
}

PyDoc_STRVAR(GemRB_GetMemorizedSpell__doc,
	     "===== GetMemorizedSpell =====\n\
\n\
**Prototype:** GemRB.GetMemorizedSpell (PartyID, SpellType, Level, Index)\n\
\n\
**Description:** Returns dict with specified memorized spell from PC's spellbook.\n\
\n\
**Parameters:** \n\
  * PartyID   - the PC's position in the party\n\
  * SpellType - 0 - priest, 1 - wizard, 2 - innate\n\
  * Level     - the memorized spell's level\n\
  * Index     - the memorized spell's index\n\
\n\
**Return value:** dictionary\n\
  * 'SpellResRef' - The name of the spell (.spl resref)\n\
  * 'Flags'       - Is the spell castable, or already spent\n\
\n\
**See also:** [GetMemorizedSpellsCount](GetMemorizedSpellsCount.md)\n\
");

static PyObject* GemRB_GetMemorizedSpell(PyObject* /*self*/, PyObject* args)
{
	int globalID, SpellType, Level, Index;
	PARSE_ARGS(args, "iiii", &globalID, &SpellType, &Level, &Index);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	const CREMemorizedSpell* ms = actor->spellbook.GetMemorizedSpell(SpellType, Level, Index);
	if (!ms) {
		return RuntimeError("Spell not found!");
	}

	return Py_BuildValue("{s:s,s:i}", "SpellResRef", ms->SpellResRef.c_str(), "Flags", ms->Flags);
}


PyDoc_STRVAR(GemRB_GetSpell__doc,
	     "===== GetSpell =====\n\
\n\
**Prototype:** GemRB.GetSpell (ResRef[, silent])\n\
\n\
**Description:** Returns dictionary with the specified spell's data. If silent \n\
is set, nothing will be printed to the console.\n\
\n\
**Parameters:**\n\
  * ResRef - the resource reference of the spell.\n\
  * silent - turn off verbose output.\n\
\n\
**Return value:** dictionary\n\
  * 'SpellName'       - strref of unidentified name.\n\
  * 'SpellDesc'       - strref of unidentified description.\n\
  * 'SpellbookIcon'   - the spell's icon (.bam resref)\n\
  * 'SpellExclusion'  - the excluded schools and alignments\n\
  * 'SpellDivine'     - this field tells divine magics apart\n\
  * 'SpellSchool'     - the spell's school (primary type)\n\
  * 'SpellType'       - the type of text that appears on spell dispelling\n\
  * 'SpellLevel'      - the spell's level\n\
  * 'Completion'      - the spell's completion sound\n\
  * 'SpellTargetType' - the spell's target type\n\
  * 'SpellSecondary'  - the spell's secondary type\n\
  * 'HeaderFlags'     - the spell's header flags\n\
  * 'NonHostile'      - is the spell considered hostile?\n\
  * 'SpellResRef'     - the spell's resource reference\n\
  * 'SpellLocation'   - the spell's header ability location\n\
\n\
**See also:** [GetItem](GetItem.md), [Button_SetSpellIcon](Button_SetSpellIcon.md), spell_structure(IESDP)\n\
");

static PyObject* GemRB_GetSpell(PyObject* /*self*/, PyObject* args)
{
	PyObject* cstr = nullptr;
	int silent = 0;
	PARSE_ARGS(args, "O|i", &cstr, &silent);

	ResRef resref = ResRefFromPy(cstr);
	if (silent && !gamedata->Exists(resref, IE_SPL_CLASS_ID, true)) {
		Py_RETURN_NONE;
	}

	const Spell* spell = gamedata->GetSpell(resref, silent);
	if (!spell) {
		Py_RETURN_NONE;
	}

	PyObject* dict = PyDict_New();
	PyDict_SetItemString(dict, "SpellType", DecRef(PyLong_FromLong, spell->SpellType));
	PyDict_SetItemString(dict, "SpellName", DecRef(PyLong_FromLong, (signed) spell->SpellName));
	PyDict_SetItemString(dict, "SpellDesc", DecRef(PyLong_FromLong, (signed) spell->SpellDesc));
	PyDict_SetItemString(dict, "SpellbookIcon", DecRef(PyString_FromResRef, spell->SpellbookIcon));
	PyDict_SetItemString(dict, "SpellExclusion", DecRef(PyLong_FromLong, spell->ExclusionSchool)); //this will list school exclusions and alignment
	PyDict_SetItemString(dict, "SpellDivine", DecRef(PyLong_FromLong, spell->PriestType)); //this will tell apart a priest spell from a druid spell
	PyDict_SetItemString(dict, "SpellSchool", DecRef(PyLong_FromLong, spell->PrimaryType));
	PyDict_SetItemString(dict, "SpellSecondary", DecRef(PyLong_FromLong, spell->SecondaryType));
	PyDict_SetItemString(dict, "SpellLevel", DecRef(PyLong_FromLong, spell->SpellLevel));
	PyDict_SetItemString(dict, "Completion", DecRef(PyString_FromResRef, spell->CompletionSound));
	PyDict_SetItemString(dict, "SpellTargetType", DecRef(PyLong_FromLong, spell->GetExtHeader(0)->Target));
	PyDict_SetItemString(dict, "SpellLocation", DecRef(PyLong_FromLong, spell->GetExtHeader(0)->Location));
	PyDict_SetItemString(dict, "HeaderFlags", DecRef(PyLong_FromLong, spell->Flags));
	PyDict_SetItemString(dict, "NonHostile", DecRef(PyLong_FromLong, !(spell->Flags & SF_HOSTILE) && !spell->ContainsDamageOpcode()));
	PyDict_SetItemString(dict, "SpellResRef", DecRef(PyString_FromResRef, spell->Name));
	gamedata->FreeSpell(spell, resref, false);
	return dict;
}


PyDoc_STRVAR(GemRB_CheckSpecialSpell__doc,
	     "===== CheckSpecialSpell =====\n\
\n\
**Prototype:** GemRB.CheckSpecialSpell (globalID, SpellResRef)\n\
\n\
**Description:** Checks if an actor's spell is considered special (splspec.2da).\n\
\n\
**Parameters:**\n\
  * globalID - global or party ID of the actor to use\n\
  * SpellResRef - spell resource to check\n\
\n\
**Return value:** bitfield\n\
  * 0 for normal ones\n\
  * SP_IDENTIFY - any spell that cannot be cast from the menu\n\
  * SP_SILENCE  - any spell that can be cast in silence\n\
  * SP_SURGE    - any spell that cannot be cast during a wild surge\n\
  * SP_NOCLONE  - any spell that shouldn't be copied to simulacra\n\
  * SP_AREA     - any spell that requires their ability header targets changed to area (knock)\n\
  * SP_DEAD     - any spell that can target dead actors despite its target type being 1 (pst)\n\
  * SP_HEAL_ALL - any healing spell that is cast upon rest at more than one target (healing circle, mass cure)\n\
  * SP_REST     - any spell that is cast upon rest if memorized");

static PyObject* GemRB_CheckSpecialSpell(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PyObject* SpellResRef = nullptr;
	PARSE_ARGS(args, "iO", &globalID, &SpellResRef);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	int ret = gamedata->CheckSpecialSpell(ResRefFromPy(SpellResRef), actor);
	return PyLong_FromLong(ret);
}

PyDoc_STRVAR(GemRB_GetSpelldataIndex__doc,
	     "===== GetSpelldataIndex =====\n\
\n\
**Prototype:** GemRB.GetSpelldataIndex (globalID, SpellResRef, type)\n\
\n\
**Description:** Returns the index of the spell in the spellbook's \n\
spellinfo structure.\n\
\n\
**Parameters:**\n\
  * globalID - global ID of the actor to use\n\
  * SpellResRef - spell resource to check\n\
  * type - spell(book) type (0 means any)\n\
\n\
**Return value:** integer");

static PyObject* GemRB_GetSpelldataIndex(PyObject* /*self*/, PyObject* args)
{
	unsigned int globalID;
	PyObject* spellResRef = nullptr;
	int type;
	PARSE_ARGS(args, "iOi", &globalID, &spellResRef, &type);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	SpellExtHeader spelldata {};
	int ret = actor->spellbook.FindSpellInfo(spelldata, ResRefFromPy(spellResRef), type);
	return PyLong_FromLong(ret - 1);
}

PyDoc_STRVAR(GemRB_GetSpelldata__doc,
	     "===== GetSpelldata =====\n\
\n\
**Prototype:** GemRB.GetSpelldata (globalID[, type])\n\
\n\
**Description:** Returns resrefs of the spells in the spellbook's spellinfo structure.\n\
\n\
**Parameters:**\n\
  * globalID - global ID of the actor to use\n\
  * type - spell(book) type (2047 means any)\n\
\n\
**Return value:** tuple of uppercase spell resresfs\n\
");

static PyObject* GemRB_GetSpelldata(PyObject* /*self*/, PyObject* args)
{
	unsigned int globalID;
	int type = 2047;
	PARSE_ARGS(args, "i|i", &globalID, &type);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	SpellExtHeader spelldata {};
	int count = actor->spellbook.GetSpellInfoSize(type);
	PyObject* spell_list = PyTuple_New(count);
	for (int i = 0; i < count; i++) {
		actor->spellbook.GetSpellInfo(spelldata, type, i);
		StringToUpper(spelldata.spellName);
		PyTuple_SetItem(spell_list, i, PyString_FromResRef(spelldata.spellName));
	}
	return spell_list;
}


PyDoc_STRVAR(GemRB_LearnSpell__doc,
	     "===== LearnSpell =====\n\
\n\
**Prototype:** GemRB.LearnSpell (PartyID, SpellResRef[, Flags, BookType, Level])\n\
\n\
**Description:** Tries to learn the specified spell. Flags control xp \n\
granting, stat checks and feedback.\n\
\n\
**Parameters:**\n\
  * PartyID     - the PC's position in the party\n\
  * SpellResRef - the spell's Resource Reference\n\
  * Flags       - bitmap with the following bits (default is 0):\n\
    * 1 - Give XP for learning (Level * 100)\n\
    * 2 - Display message\n\
    * 4 - Check for insufficient stats\n\
    * 8 - Also memorize it\n\
  * BookType - override which spellbook to use\n\
  * Level - override at which level to learn it\n\
\n\
**Return value:** integer, 0 on success, nonzero on failure (LSR_*).\n\
\n\
**See also:** [MemorizeSpell](MemorizeSpell.md), [RemoveSpell](RemoveSpell.md)\n\
");

static PyObject* GemRB_LearnSpell(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PyObject* Spell = nullptr;
	int Flags = 0;
	int Booktype = -1;
	int Level = -1;

	if (!PyArg_ParseTuple(args, "iO|iii", &globalID, &Spell, &Flags, &Booktype, &Level)) {
		return nullptr;
	}
	GET_GAME();
	GET_ACTOR_GLOBAL();

	Command cmd = ActorCommand(CommandVerb::LearnSpell, actor, Flags, Booktype, Level);
	cmd.resref = ResRefFromPy(Spell);
	return PyLong_FromLong(RunPlayerCommand(std::move(cmd))); // 0 on success
}

PyDoc_STRVAR(GemRB_DispelEffect__doc,
	     "===== DispelEffect =====\n\
\n\
**Prototype:** GemRB.DispelEffect (globalID, EffectName, Parameter2)\n\
\n\
**Description:** Removes all effects from target whose opcode and second \n\
parameter matches the arguments.\n\
\n\
**Parameters:** \n\
  * globalID  - party ID or global ID of the actor to use\n\
  * EffectName - effect reference name (eg. 'State:Helpless')\n\
  * Parameter2 - parameter2 of targeted effect\n\
\n\
**Return value:** N/A");

static EffectRef work_ref;

static PyObject* GemRB_DispelEffect(PyObject* /*self*/, PyObject* args)
{
	int globalID, Parameter2;
	const char* EffectName;
	PARSE_ARGS(args, "isi", &globalID, &EffectName, &Parameter2);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	// a command, so a client's level-up and sequencer window reach the server (fork/CLIENT.md §10)
	Command cmd = ActorCommand(CommandVerb::ApplyEffect, actor, int32_t(EffectOp::Dispel), 0, Parameter2);
	cmd.text = EffectName;
	RunPlayerCommand(std::move(cmd));

	Py_RETURN_NONE;
}


PyDoc_STRVAR(GemRB_RemoveEffects__doc,
	     "===== RemoveEffects =====\n\
\n\
**Prototype:** GemRB.RemoveEffects (globalID, SpellResRef)\n\
\n\
**Description:** Removes all effects created by the spell/item named SpellResRef. \n\
This is useful for removing class abilities (CLAB/HLA AP_* entries).\n\
\n\
**Parameters:**\n\
  * globalID  - party ID or global ID of the actor to use\n\
  * SpellResRef - a spell or item resource reference (source of effects)\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [RemoveSpell](RemoveSpell.md), [RemoveItem](RemoveItem.md)\n\
");

static PyObject* GemRB_RemoveEffects(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PyObject* SpellResRef = nullptr;
	PARSE_ARGS(args, "iO", &globalID, &SpellResRef);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	Command cmd = ActorCommand(CommandVerb::ApplyEffect, actor, int32_t(EffectOp::RemoveBySource));
	cmd.resref = ResRefFromPy(SpellResRef);
	RunPlayerCommand(std::move(cmd));

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_RemoveSpell__doc,
	     "===== RemoveSpell =====\n\
\n\
**Prototype:** GemRB.RemoveSpell (globalID, SpellType, Level, Index)\n\
**Prototype:** GemRB.RemoveSpell (globalID, SpellResRef)\n\
\n\
**Description:** Unlearns a specified known spell.\n\
\n\
**Parameters:**\n\
  * globalID  - party ID or global ID of the actor to use\n\
  * SpellType - 0 - priest, 1 - wizard, 2 - innate\n\
  * Level     - the known spell's level\n\
  * Index     - the known spell's index\n\
  * SpellResRef - spell resource reference to remove by\n\
\n\
**Return value:** boolean, 1 on success\n\
\n\
**See also:** [UnmemorizeSpell](UnmemorizeSpell.md), [GetKnownSpellsCount](GetKnownSpellsCount.md), [GetKnownSpell](GetKnownSpell.md), [LearnSpell](LearnSpell.md), [RemoveEffects](RemoveEffects.md)\n\
");

static PyObject* GemRB_RemoveSpell(PyObject* /*self*/, PyObject* args)
{
	int globalID, SpellType, Level, Index;
	PyObject* cstr = nullptr;

	GET_GAME();

	if (PyArg_ParseTuple(args, "iO", &globalID, &cstr)) {
		GET_ACTOR_GLOBAL();
		Command cmd = ActorCommand(CommandVerb::RemoveSpell, actor);
		cmd.resref = ResRefFromPy(cstr);
		return PyLong_FromLong(RunPlayerCommand(std::move(cmd)));
	}
	PyErr_Clear(); //clear the type exception from above
	PARSE_ARGS(args, "iiii", &globalID, &SpellType, &Level, &Index);

	GET_ACTOR_GLOBAL();
	if (!actor->spellbook.GetKnownSpell(SpellType, Level, Index)) {
		return RuntimeError("Spell not known!");
	}
	return PyLong_FromLong(RunPlayerCommand(ActorCommand(CommandVerb::RemoveSpell, actor, SpellType, Level, Index, 1)));
}

PyDoc_STRVAR(GemRB_RemoveItem__doc,
	     "===== RemoveItem =====\n\
\n\
**Prototype:** GemRB.RemoveItem (PartyID, Slot[, Count])\n\
\n\
**Description:** Removes and destroys an item in an actor's inventory. This \n\
works even if the item is cursed or indestructible. If an item has charges \n\
it decreases the charge count instead.\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party\n\
  * Slot    - The inventory slot index of the item\n\
  * Count   - the number of items\n\
\n\
**Return value:** boolean, 1 on success\n\
\n\
**See also:** [CreateItem](CreateItem.md)");

static PyObject* GemRB_RemoveItem(PyObject* /*self*/, PyObject* args)
{
	int globalID, Slot;
	int Count = 0;
	PARSE_ARGS(args, "ii|i", &globalID, &Slot, &Count);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	// a command, so a client's scribed scroll goes on the server too (fork/CLIENT.md §11)
	Slot = core->QuerySlot(Slot);
	return PyLong_FromLong(RunPlayerCommand(ActorCommand(CommandVerb::InventoryItem, actor, Slot, Count, 0, 1)));
}

PyDoc_STRVAR(GemRB_MemorizeSpell__doc,
	     "===== MemorizeSpell =====\n\
\n\
**Prototype:** GemRB.MemorizeSpell (PartyID, SpellType, Level, Index[, Enabled])\n\
\n\
**Description:** Memorizes specified known spell. If Enabled is set, the \n\
spell will be ready for use.\n\
\n\
**Parameters:**\n\
  * PartyID   - the PC's position in the party\n\
  * SpellType - 0 - priest, 1 - wizard, 2 - innate\n\
  * Level     - the known spell's level\n\
  * Index     - the known spell's index\n\
  * Enabled   - defaults to 0, which means the spell is depleted\n\
\n\
**Return value:** boolean, 1 on success.\n\
\n\
**See also:** [GetKnownSpell](GetKnownSpell.md), [UnmemorizeSpell](UnmemorizeSpell.md)");

static PyObject* GemRB_MemorizeSpell(PyObject* /*self*/, PyObject* args)
{
	int globalID, SpellType, Level, Index, enabled = 0;
	PARSE_ARGS(args, "iiii|i", &globalID, &SpellType, &Level, &Index, &enabled);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	if (!actor->spellbook.GetKnownSpell(SpellType, Level, Index)) {
		return RuntimeError("Spell not found!");
	}
	return PyLong_FromLong(RunPlayerCommand(ActorCommand(CommandVerb::MemorizeSpell, actor, SpellType, Level, Index, enabled)));
}


PyDoc_STRVAR(GemRB_UnmemorizeSpell__doc,
	     "===== UnmemorizeSpell =====\n\
\n\
**Prototype:** GemRB.UnmemorizeSpell (PartyID, SpellType, Level, Index[, flags])\n\
\n\
**Description:** Unmemorizes specified memorized spell. If flags are set, \n\
they will limit removal to a spell with specified depletion (and the same \n\
resref as the provided spell).\n\
\n\
**Parameters:**\n\
  * PartyID      - the PC's position in the party\n\
  * SpellType    - 0 - priest, 1 - wizard, 2 - innate\n\
  * Level        - the memorized spell's level\n\
  * Index        - the memorized spell's index\n\
  * flags        - optional, remove only an already depleted (1) or non-depleted (2) spell\n\
\n\
**Return value:** boolean, 1 on success\n\
\n\
**See also:** [MemorizeSpell](MemorizeSpell.md), [GetMemorizedSpellsCount](GetMemorizedSpellsCount.md), [GetMemorizedSpell](GetMemorizedSpell.md)");

static PyObject* GemRB_UnmemorizeSpell(PyObject* /*self*/, PyObject* args)
{
	int globalID, SpellType, Level, Index;
	uint8_t onlyDepleted = 0;
	PARSE_ARGS(args, "iiii|b", &globalID, &SpellType, &Level, &Index, &onlyDepleted);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	if (!actor->spellbook.GetMemorizedSpell(SpellType, Level, Index)) {
		return RuntimeError("Spell not found!\n");
	}
	return PyLong_FromLong(RunPlayerCommand(ActorCommand(CommandVerb::UnmemorizeSpell, actor, SpellType, Level, Index, onlyDepleted)));
}

PyDoc_STRVAR(GemRB_GetInventoryInfo__doc,
	     "===== GetInventoryInfo =====\n\
\n\
**Prototype:** GemRB.GetInventoryInfo (globalID)\n\
\n\
**Description:** Returns several details about current slots in the specified actor's inventory\n\
\n\
**Parameters:**\n\
  * globalID - the actor's global ID or the PC's position in the party\n\
\n\
**Return value:** dictionary\n\
  * 'FistSlot'\n\
  * 'MagicSlot' - The magic slot if a magic weapon was spawned, None othewise.\n\
  * 'WeaponSlot' - The first melee slot.\n\
  * 'UsedSlot' - The equipped slot, the fist slot if nothing is equipped.\n\
  * 'HasEquippedAbilities' - Whether any inventory item is granting a usable ability\n\
\n\
**See also:** [GetSlotItem](GetSlotItem.md), [GetItem](GetItem.md)");

static PyObject* GemRB_GetInventoryInfo(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	PyObject* dict = PyDict_New();
	int magicSlot = Inventory::GetMagicSlot();
	if (actor->inventory.IsSlotEmpty(magicSlot)) {
		Py_INCREF(Py_None);
		PyDict_SetItemString(dict, "MagicSlot", Py_None);
	} else {
		PyDict_SetItemString(dict, "MagicSlot", DecRef(PyLong_FromLong, magicSlot));
	}
	PyDict_SetItemString(dict, "FistSlot", DecRef(PyLong_FromLong, Inventory::GetFistSlot()));
	PyDict_SetItemString(dict, "WeaponSlot", DecRef(PyLong_FromLong, Inventory::GetWeaponSlot()));
	PyDict_SetItemString(dict, "UsedSlot", DecRef(PyLong_FromLong, actor->inventory.GetEquippedSlot()));
	std::vector<ItemExtHeader> itemData;
	PyDict_SetItemString(dict, "HasEquippedAbilities", DecRef(PyBool_FromLong, actor->inventory.GetEquipmentInfo(itemData, 0, 0)));
	return dict;
}

PyDoc_STRVAR(GemRB_GetSlotItem__doc,
	     "===== GetSlotItem =====\n\
\n\
**Prototype:** GemRB.GetSlotItem (PartyID, slot[, translated])\n\
\n\
**Description:** Returns dictionary with the specified actor's inventory \n\
slot data. Or the dragged item if globalID is 0. If translated is nonzero, \n\
the slot will not be looked up again.\n\
\n\
**Parameters:**\n\
  * PartyID   - the PC's position in the party\n\
  * slot      - the item's inventory slot\n\
  * translated - look up the slot again (useful for quickweapons)\n\
\n\
**Return value:** dictionary\n\
  * 'ItemResRef' - The name of the item (.itm resref)\n\
  * 'Usages0' - The primary charges of the item (or the item's stack amount if the item is stackable).\n\
  * 'Usages1' - The secondary charges of the item.\n\
  * 'Usages2' - The tertiary charges of the item.\n\
  * 'Flags'   - Item flags:\n\
    * IE_INV_ITEM_IDENTIFIED = 1,   The item is identified.\n\
    * IE_INV_ITEM_UNSTEALABLE = 2,  The item is unstealable.\n\
    * IE_INV_ITEM_STOLEN = 4,       The item is stolen.\n\
    * IE_INV_ITEM_UNDROPPABLE =8,   The item is undroppable.\n\
    * IE_INV_ITEM_ACQUIRED = 0x10,  The item was recently moved.\n\
    * IE_INV_ITEM_DESTRUCTIBLE = 0x20,  The item is removable (sellable or destructible).\n\
    * IE_INV_ITEM_EQUIPPED = 0x40,  The item is currently equipped.\n\
    * IE_INV_ITEM_STACKED = 0x80,   The item is a stacked item.\n\
  * 'Header'  - Item's extended header assigned to the inventory slot (the\n\
  ability to use). Only applicable to quickslots.\n\
  * 'Slot'  - The same as the slot parameter.\n\
  * 'LauncherSlot' - The slot of the launcher, if any, 0 otherwise.\n\
\n\
**See also:** [GetItem](GetItem.md), [Button_SetItemIcon](Button_SetItemIcon.md), [ChangeItemFlag](ChangeItemFlag.md)");

static PyObject* GemRB_GetSlotItem(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int idx;
	int translated = 0; // inventory slots are numbered differently in CRE and need to be remapped
	PARSE_ARGS(args, "ii|i", &globalID, &idx, &translated);
	const CREItem* si;
	int header = -1;

	int launcherSlot = 0;
	if (globalID == 0) {
		si = core->GetDraggedItem()->item;
	} else {
		GET_GAME();
		GET_ACTOR_GLOBAL();

		auto slot = translated ? idx : core->QuerySlot(idx);
		header = actor->PCStats->GetHeaderForSlot(slot);
		si = actor->inventory.GetSlotItem(slot);
		launcherSlot = actor->inventory.FindSlotRangedWeapon(slot);
		if (launcherSlot == Inventory::GetFistSlot()) {
			launcherSlot = 0;
		}
	}
	if (!si) {
		Py_RETURN_NONE;
	}
	PyObject* dict = PyDict_New();
	PyDict_SetItemString(dict, "ItemResRef", DecRef(PyString_FromResRef, si->ItemResRef));
	PyDict_SetItemString(dict, "Usages0", DecRef(PyLong_FromLong, si->Usages[0]));
	PyDict_SetItemString(dict, "Usages1", DecRef(PyLong_FromLong, si->Usages[1]));
	PyDict_SetItemString(dict, "Usages2", DecRef(PyLong_FromLong, si->Usages[2]));
	PyDict_SetItemString(dict, "Flags", DecRef(PyLong_FromLong, si->Flags));
	PyDict_SetItemString(dict, "Header", DecRef(PyLong_FromLong, header));
	PyDict_SetItemString(dict, "Slot", DecRef(PyLong_FromLong, idx));
	PyDict_SetItemString(dict, "LauncherSlot", DecRef(PyLong_FromLong, launcherSlot));
	return dict;
}

PyDoc_STRVAR(GemRB_ChangeItemFlag__doc,
	     "===== ChangeItemFlag =====\n\
\n\
**Prototype:** GemRB.ChangeItemFlag (PartyID, slot, flags, mode)\n\
\n\
**Description:** Changes the flags of an inventory slot. For example, \n\
identifies an item.\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party (1 based)\n\
  * slot    - inventory slot\n\
  * flags   - a bitfield, same as the GetSlotItem flags\n\
    * IE_INV_ITEM_IDENTIFIED    = 0x01 - the item is identified\n\
    * IE_INV_ITEM_UNSTEALABLE   = 0x02 - the item is unstealable\n\
    * IE_INV_ITEM_STOLEN        = 0x04 - the item is marked as stolen\n\
    * IE_INV_ITEM_UNDROPPABLE   = 0x08 - the item is undroppable (dragitem fails)\n\
    * IE_INV_ITEM_ACQUIRED      = 0x10 - the item was recently acquired\n\
    * IE_INV_ITEM_DESTRUCTIBLE  = 0x20 - the item is removable\n\
    * IE_INV_ITEM_EQUIPPED      = 0x40 - the item is equipped\n\
    * IE_INV_ITEM_STACKED       = 0x80 - the item is a stacked item\n\
  * mode    - binary operation type\n\
\n\
**Return value:** Returns 0 if the item was not found, 1 otherwise.\n\
\n\
**See also:** [GetSlotItem](GetSlotItem.md)");

static PyObject* GemRB_ChangeItemFlag(PyObject* /*self*/, PyObject* args)
{
	int globalID, Slot, Flags;
	BitOp Mode;
	PARSE_ARGS(args, "iiii", &globalID, &Slot, &Flags, &Mode);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	// a command, so a client's identification reaches the server (fork/CLIENT.md §11)
	return PyLong_FromLong(RunPlayerCommand(ActorCommand(CommandVerb::InventoryItem, actor, int32_t(core->QuerySlot(Slot)), Flags, int32_t(Mode), 0)));
}


PyDoc_STRVAR(GemRB_CanUseItemType__doc,
	     "===== CanUseItemType =====\n\
\n\
**Prototype:** GemRB.CanUseItemType (slottype, itemname[, actor, equipped])\n\
\n\
**Description:** Checks the itemtype vs. slottype, and also checks the \n\
usability flags vs. actor's stats (alignment, class, race, kit etc.)\n\
\n\
**Parameters:**\n\
  * slottype    - the slot to check (See ie_slots.py)\n\
  * itemname    - the resource reference of the item\n\
  * actor       - the actor's PartyID (if 0, skips actor checks)\n\
  * equipped    - whether the item is equipped (if so, don't consider disabled items to be unusable)\n\
\n\
**Return value:** boolean\n\
\n\
**See also:** [DropDraggedItem](DropDraggedItem.md), [UseItem](UseItem.md)");

static PyObject* GemRB_CanUseItemType(PyObject* /*self*/, PyObject* args)
{
	int SlotType, globalID, Equipped;
	PyObject* cstr = nullptr;

	globalID = 0;
	PARSE_ARGS(args, "iO|ii", &SlotType, &cstr, &globalID, &Equipped);

	ResRef ItemName = ResRefFromPy(cstr);
	if (ItemName.IsEmpty()) {
		return PyLong_FromLong(0);
	}
	const Item* item = gamedata->GetItem(ItemName, true);
	if (!item) {
		Log(MESSAGE, "GUIScript", "Cannot find item {} to check!", ItemName);
		return PyLong_FromLong(0);
	}
	const Actor* actor = nullptr;
	if (globalID) {
		GET_GAME();

		if (globalID > 1000) {
			actor = game->GetActorByGlobalID(globalID);
		} else {
			actor = game->FindPC(globalID);
		}
		if (!actor) {
			return RuntimeError("Actor not found!\n");
		}
	}

	int ret = core->CanUseItemType(SlotType, item, actor, false, Equipped != 0);
	gamedata->FreeItem(item, ItemName, false);
	return PyLong_FromLong(ret);
}


PyDoc_STRVAR(GemRB_GetSlots__doc,
	     "===== GetSlots =====\n\
\n\
**Prototype:** GemRB.GetSlots (PartyID, SlotType[, Flag])\n\
\n\
**Description:** Returns the tuple of slots of a PC matching the SlotType \n\
criteria.\n\
\n\
**Parameters:**\n\
  * PartyID - a PC\n\
  * SlotType - bitfield, the inventory slot's type (32768 means inventory)\n\
  * Flag (defaults to 1)\n\
    * <0 - returns empty slots\n\
    * 0  - returns all slots.\n\
    * >0 - returns filled slots\n\
\n\
**Return value:** tuple\n\
\n\
**See also:** [GetSlotType](GetSlotType.md)\n\
");

static PyObject* GemRB_GetSlots(PyObject* /*self*/, PyObject* args)
{
	int SlotType, Count, MaxCount, globalID;
	int flag = 1;
	PARSE_ARGS(args, "ii|i", &globalID, &SlotType, &flag);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	MaxCount = static_cast<int>(core->SlotTypes);
	Count = 0;
	for (int i = 0; i < MaxCount; i++) {
		int id = core->QuerySlot(i);
		if ((core->QuerySlotType(id) & (ieDword) SlotType) != (ieDword) SlotType) {
			continue;
		}
		const CREItem* slot = actor->inventory.GetSlotItem(id);
		if (flag) {
			if (flag < 0 && slot) continue;
			if (flag > 0 && !slot) continue;
		}
		Count++;
	}

	PyObject* tuple = PyTuple_New(Count);
	Count = 0;
	for (int i = 0; i < MaxCount; i++) {
		int id = core->QuerySlot(i);
		if ((core->QuerySlotType(id) & (ieDword) SlotType) != (ieDword) SlotType) {
			continue;
		}
		const CREItem* slot = actor->inventory.GetSlotItem(id);
		if (flag) {
			if (flag < 0 && slot) continue;
			if (flag > 0 && !slot) continue;
		}
		PyTuple_SetItem(tuple, Count++, PyLong_FromLong(i));
	}

	return tuple;
}

PyDoc_STRVAR(GemRB_FindItem__doc,
	     "===== FindItem =====\n\
\n\
**Prototype:** GemRB.FindItem (globalID, itemname)\n\
\n\
**Description:** Returns the slot number of the actor's item (or -1).\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * itemname - item resource reference\n\
\n\
**Return value:** integer, -1 if not found\n\
\n\
**See also:** [GetItem](GetItem.md), [GetSlots](GetSlots.md), [GetSlotType](GetSlotType.md)");

static PyObject* GemRB_FindItem(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PyObject* ItemName = nullptr;

	if (!PyArg_ParseTuple(args, "iO", &globalID, &ItemName)) {
		return nullptr;
	}

	GET_GAME();
	GET_ACTOR_GLOBAL();

	int slot = actor->inventory.FindItem(ResRefFromPy(ItemName), IE_INV_ITEM_UNDROPPABLE);
	return PyLong_FromLong(slot);
}

PyDoc_STRVAR(GemRB_GetItem__doc,
	     "===== GetItem =====\n\
\n\
**Prototype:** GemRB.GetItem (ResRef)\n\
\n\
**Description:** Returns dictionary with the specified item's data.\n\
\n\
**Parameters:**\n\
  * ResRef - the resource reference of the item\n\
\n\
**Return value:** dictionary\n\
  * 'ItemName'           - strref of unidentified name.\n\
  * 'ItemNameIdentified' - strref of identified name.\n\
  * 'ItemDesc'           - strref of unidentified description.\n\
  * 'ItemDescIdentified' - strref of identified description.\n\
  * 'ItemIcon'           - the item's icon (.bam resref)\n\
  * 'DescIcon'           - the description icon\n\
  * 'BrokenItem'         - the replacement item (used for items with broken sounds)\n\
  * 'MaxStackAmount'     - maximum stackable amount\n\
  * 'Dialog'             - item dialog (.dlg resref)\n\
  * 'DialogName'         - the item dialog name\n\
  * 'Price'              - the base item price\n\
  * 'Type'               - the item type (see itemtype.2da)\n\
  * 'AnimationType'      - the item animation ID\n\
  * 'Exclusion'          - the exclusion bit (used by eg. magic armor and rings of protection).\n\
  * 'LoreToID'           - the required lore to identify the item\n\
  * 'MaxCharge'          - the maximum amount of charges\n\
  * 'Tooltips'           - the item tooltips\n\
  * 'Locations'          - the item extended header's ability locations\n\
  * 'Spell'              - the spell's strref if the item is a copyable scroll\n\
  * 'UsabilityBitmask'   - class usability bitmask\n\
  * 'KitUsability'       - kit usability bitmask\n\
  * 'Function'           - returns special function\n\
    * 0 - no special function\n\
    * 1 - item is a copyable scroll (2nd header's 1st feature is 'Learn spell')\n\
    * 2 - item is a drinkable potion \n\
    * 4 - item is a container\n\
    * 8 - item has selectable abilities (headers)\n\
\n\
**See also:** [GetSlotItem](GetSlotItem.md), [GetSpell](GetSpell.md), [Button_SetItemIcon](Button_SetItemIcon.md)");

enum ITMActions {
	CAN_DRINK = 1, // potions
	CAN_READ = 2, // scrolls
	CAN_STUFF = 4, // containers
	CAN_SELECT = 8, // items with more abilities
};

static PyObject* GemRB_GetItem(PyObject* /*self*/, PyObject* args)
{
	PyObject* cstr = nullptr;
	PARSE_ARGS(args, "O", &cstr);

	ResRef resref = ResRefFromPy(cstr);
	const Item* item = gamedata->GetItem(resref, true);
	if (!item) {
		Log(MESSAGE, "GUIScript", "Cannot get item {}!", resref);
		Py_RETURN_NONE;
	}

	PyObject* dict = PyDict_New();
	PyDict_SetItemString(dict, "ItemName", DecRef(PyLong_FromLong, (signed) item->GetItemName(false)));
	PyDict_SetItemString(dict, "ItemNameIdentified", DecRef(PyLong_FromLong, (signed) item->GetItemName(true)));
	PyDict_SetItemString(dict, "ItemDesc", DecRef(PyLong_FromLong, (signed) item->GetItemDesc(false)));
	PyDict_SetItemString(dict, "ItemDescIdentified", DecRef(PyLong_FromLong, (signed) item->GetItemDesc(true)));
	PyDict_SetItemString(dict, "ItemIcon", DecRef(PyString_FromResRef, item->ItemIcon));
	PyDict_SetItemString(dict, "DescIcon", DecRef(PyString_FromResRef, item->DescriptionIcon));
	PyDict_SetItemString(dict, "BrokenItem", DecRef(PyString_FromResRef, item->ReplacementItem));
	PyDict_SetItemString(dict, "MaxStackAmount", DecRef(PyLong_FromLong, item->MaxStackAmount));
	PyDict_SetItemString(dict, "Dialog", DecRef(PyString_FromResRef, item->Dialog));
	PyDict_SetItemString(dict, "DialogName", DecRef(PyLong_FromLong, (signed) item->DialogName));
	PyDict_SetItemString(dict, "Price", DecRef(PyLong_FromLong, item->Price));
	PyDict_SetItemString(dict, "Type", DecRef(PyLong_FromLong, item->ItemType));
	PyDict_SetItemString(dict, "AnimationType", DecRef(PyString_FromASCII<AnimRef>, item->AnimationType));
	PyDict_SetItemString(dict, "Exclusion", DecRef(PyLong_FromLong, item->ItemExcl));
	PyDict_SetItemString(dict, "LoreToID", DecRef(PyLong_FromLong, item->LoreToID));
	PyDict_SetItemString(dict, "Enchantment", DecRef(PyLong_FromLong, item->Enchantment));
	PyDict_SetItemString(dict, "MaxCharge", DecRef(PyLong_FromLong, 0));
	PyDict_SetItemString(dict, "UsabilityBitmask", DecRef(PyLong_FromLong, item->UsabilityBitmask));
	PyDict_SetItemString(dict, "KitUsability", DecRef(PyLong_FromLong, item->KitUsability));

	size_t ehc = item->extHeaders.size();

	PyObject* tooltiptuple = PyTuple_New(ehc);
	PyObject* locationtuple = PyTuple_New(ehc);
	for (size_t i = 0; i < ehc; ++i) {
		const ITMExtHeader* eh = &item->extHeaders[i];
		PyTuple_SetItem(tooltiptuple, i, PyLong_FromStrRef(eh->Tooltip));
		PyTuple_SetItem(locationtuple, i, PyLong_FromLong(eh->Location));
		PyDict_SetItemString(dict, "MaxCharge", DecRef(PyLong_FromLong, eh->Charges));
	}

	PyDict_SetItemString(dict, "Tooltips", tooltiptuple);
	PyDict_SetItemString(dict, "Locations", locationtuple);

	Py_DecRef(tooltiptuple);
	Py_DecRef(locationtuple);

	int function = 0;

	if (core->CheckItemType(item, SLOT_POTION)) {
		function |= ITMActions::CAN_DRINK;
	}
	if (core->CheckItemType(item, SLOT_SCROLL)) {
		//determining if this is a copyable scroll
		if (ehc < 2) {
			goto not_a_scroll;
		}
		const ITMExtHeader* eh = &item->extHeaders[1];
		if (eh->features.size() < 1) {
			goto not_a_scroll;
		}
		const Effect* f = eh->features[0].get();

		//normally the learn spell opcode is 147
		EffectQueue::ResolveEffect(fx_learn_spell_ref);
		if (f->Opcode != (ieDword) fx_learn_spell_ref.opcode) {
			goto not_a_scroll;
		}
		//maybe further checks for school exclusion?
		//no, those were done by CanUseItemType
		function |= ITMActions::CAN_READ;
		PyDict_SetItemString(dict, "Spell", DecRef(PyString_FromResRef, f->Resource));
	} else if (ehc > 1) {
		function |= ITMActions::CAN_SELECT;
	}
not_a_scroll:
	if (core->CheckItemType(item, SLOT_BAG) && gamedata->Exists(resref, IE_STO_CLASS_ID)) {
		//allow the open container flag only if there is
		//a store file (this fixes pst eye items, which
		//got the same item type as bags)
		//while this isn't required anymore, as bag itemtypes are customisable
		//we still better check for the existence of the store, or we
		//get a crash somewhere.
		function |= ITMActions::CAN_STUFF;
	}
	PyDict_SetItemString(dict, "Function", DecRef(PyLong_FromLong, function));
	gamedata->FreeItem(item, resref, false);
	return dict;
}

// TNO has an ear and an eye slot that share the same slot type, so normal checks fail
// return false if we're trying to stick an earing into our eye socket or vice versa
PyDoc_STRVAR(GemRB_DragItem__doc,
	     "===== DragItem =====\n\
\n\
**Prototype:** GemRB.DragItem (PartyID, Slot, ResRef, [Count=0, Type])\n\
\n\
**Description:** Start dragging specified item. If Count is given, it will \n\
try to split the item. If an  item is already dragged, it won't do \n\
anything. If Slot is negative, drag the actor's party portrait instead.\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party\n\
  * Slot    - actor index in game structure\n\
  * ResRef  - item name (.itm resref)\n\
  * Count   - stack size (0 means all)\n\
  * Type    - if nonzero, drag from pile at actor's feet instead\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [DropDraggedItem](DropDraggedItem.md), [IsDraggingItem](IsDraggingItem.md)");

static PyObject* GemRB_DragItem(PyObject* /*self*/, PyObject* args)
{
	int globalID, Slot, Count = 0, Type = 0;
	PyObject* resref = nullptr;
	PARSE_ARGS(args, "iiO|ii", &globalID, &Slot, &resref, &Count, &Type);

	// FIXME
	// we should Drop the Dragged item in place of the current item
	// but only if the current item is draggable, tough!
	if (core->GetDraggedItem()) {
		Py_RETURN_NONE;
	}

	GET_GAME();
	Actor* actor = globalID > 1000 ? game->GetActorByGlobalID(globalID) : game->FindPC(globalID);
	if (!actor) {
		return RuntimeError("Actor not found!\n");
	}
	if (!Type && (unsigned int) Slot > core->GetInventorySize()) {
		return AttributeError("Invalid slot");
	}
	// the item goes into the seat's hand (Game::GetHeldItem); the cursor shows it
	RunPlayerCommand(ActorCommand(CommandVerb::PickUpItem, actor, Slot, Count, Type ? 1 : 0));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_DropDraggedItem__doc,
	     "===== DropDraggedItem =====\n\
\n\
**Prototype:** GemRB.DropDraggedItem (PartyID, Slot)\n\
\n\
**Description:** Put currently dragged item to specified PC and slot. Stop \n\
dragging. Dropping the item in an invalid slot will result in 0. Partial \n\
success may happen if the item was dropped into a stack, but not all items \n\
were moved. The dragging status will be removed only after a complete \n\
success. Not all inventory slots may carry any type of item. The item could \n\
be dropped in an unspecified inventory slot, the ground, or an equippable \n\
slot fitting for the item.\n\
\n\
**Parameters:**\n\
  * PartyID - the actor's inparty index\n\
  * Slot    - the Inventory Slot or special values:\n\
    * -1 any equippable slot fitting for the item\n\
    * -2 ground\n\
    * -3 any empty inventory slot\n\
\n\
**Return value:** integer, 0 (failure), 1 (partial success), 2 (success) or 3 (swapped item)\n\
\n\
**See also:** [DragItem](DragItem.md), [IsDraggingItem](IsDraggingItem.md), [CanUseItemType](CanUseItemType.md)\n\
");

static PyObject* GemRB_DropDraggedItem(PyObject* /*self*/, PyObject* args)
{
	int globalID, Slot;
	PARSE_ARGS(args, "ii", &globalID, &Slot);

	// FIXME
	if (!core->GetDraggedItem()) {
		Py_RETURN_NONE;
	}

	Label* l = core->GetMessageLabel();
	if (l) {
		// clear the temporary contents, not the whole MSGWIN history
		l->SetText(u"");
	}

	GET_GAME();
	GET_ACTOR_GLOBAL();

	Command cmd = ActorCommand(CommandVerb::DropItem, actor, Slot);
	// the selected character hands it over (too far away?)
	const Actor* current = game->FindPC(game->GetSelectedPCSingle());
	cmd.target = current ? current->GetGlobalID() : 0;
	return PyLong_FromLong(RunPlayerCommand(std::move(cmd)));
}

PyDoc_STRVAR(GemRB_IsDraggingItem__doc,
	     "===== IsDraggingItem =====\n\
\n\
**Prototype:** GemRB.IsDraggingItem ()\n\
\n\
**Description:** Returns true if we are dragging some item.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** boolean\n\
\n\
**See also:** [DragItem](DragItem.md), [DropDraggedItem](DropDraggedItem.md)\n\
");

static PyObject* GemRB_IsDraggingItem(PyObject* /*self*/, PyObject* /*args*/)
{
	return PyBool_FromLong(core->GetDraggedItem() != nullptr);
}

PyDoc_STRVAR(GemRB_GetSystemVariable__doc,
	     "===== GetSystemVariable =====\n\
\n\
**Prototype:** GemRB.GetSystemVariable (Index)\n\
\n\
**Description:** Returns the named Interface attribute.\n\
\n\
**Parameters:**\n\
  * Index could have the following values:\n\
    * SV_BPP = 0 - bpp (color resolution)\n\
    * SV_WIDTH = 1 - screen width\n\
    * SV_HEIGHT = 2 - screen height\n\
    * SV_GAMEPATH = 3 - game path\n\
    * SV_TOUCH = 4 - are we using touch input mode?\n\
    * SV_SAVEPATH = 5 - path to the parent of save/mpsave/bpsave dir\n\
    * SV_INICONF = 6 - path to our copy of the game ini file\n\
    * SV_UNHARDCODEDPATH = 7 - path to our unhardcoded/ dir\n\
\n\
**Return value:** -1 if the index is invalid, otherwise the requested value.\n\
\n\
**See also:** [GetGameString](GetGameString.md)\n\
");

static PyObject* GemRB_GetSystemVariable(PyObject* /*self*/, PyObject* args)
{
	int Variable, value = 0;
	path_t path;
	PARSE_ARGS(args, "i", &Variable);
	switch (Variable) {
		case SV_BPP:
			value = core->config.Bpp;
			break;
		case SV_WIDTH:
			value = core->config.Width;
			break;
		case SV_HEIGHT:
			value = core->config.Height;
			break;
		case SV_GAMEPATH:
			path = core->config.GamePath;
			break;
		case SV_TOUCH:
			value = EventMgr::TouchInputEnabled;
			break;
		case SV_SAVEPATH:
			path = core->config.SavePath;
			break;
		case SV_INICONF:
			path = core->INIConfig;
			break;
		case SV_UNHARDCODEDPATH:
			path = core->config.GemRBUnhardcodedPath;
			break;
		default:
			value = -1;
			break;
	}
	if (path.length()) {
		return PyString_FromStringObj(path);
	} else {
		return PyLong_FromLong(value);
	}
}

PyDoc_STRVAR(GemRB_CreateItem__doc,
	     "===== CreateItem =====\n\
\n\
**Prototype:** GemRB.CreateItem (PartyID, ItemResRef, [SlotID, Charge0, Charge1, Charge2])\n\
\n\
**Description:** Creates item in the inventory of the player character.\n\
\n\
**Parameters:** \n\
  * PartyID    - the PC's position in the party\n\
  * ItemResRef - the item's name (.itm resref)\n\
  * SlotID     - Inventory Slot (-1 means any backpack slot)\n\
  * Charge0-2  - the item's stack amount/charges\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_CreateItem(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int SlotID = -1;
	int Charge0 = 1, Charge1 = 0, Charge2 = 0;
	PyObject* ItemResRef = nullptr;
	PARSE_ARGS(args, "iO|iiii", &globalID, &ItemResRef, &SlotID, &Charge0, &Charge1, &Charge2);
	ResRef itemRef = ResRefFromPy(ItemResRef);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	if (SlotID == -1) {
		//This is already a slot ID we need later
		SlotID = actor->inventory.FindCandidateSlot(SLOT_INVENTORY, 0);
	} else {
		//I believe we need this only here
		SlotID = core->QuerySlot(SlotID);
	}

	if (SlotID == -1) {
		// Create item on ground
		Map* map = actor->GetCurrentArea();
		if (map) {
			CREItem* item = new CREItem();
			if (!CreateItemCore(item, itemRef, Charge0, Charge1, Charge2)) {
				delete item;
			} else {
				map->AddItemToLocation(actor->Pos, item);
			}
		}
	} else {
		// Note: this forcefully gets rid of any item currently
		// in the slot without properly unequipping it
		actor->inventory.SetSlotItemRes(itemRef, SlotID, Charge0, Charge1, Charge2);
		actor->inventory.EquipItem(SlotID);
		//EquipItem already called RefreshEffects
		actor->ReinitQuickSlots();
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetAvatarsValue__doc,
	     "===== GetAvatarsValue =====\n\
\n\
**Prototype:** GemRB.GetAvatarsValue (globalID, column)\n\
\n\
**Description:** Returns an entry from the avatars.2da table, accounting \n\
for animation ID ranges.\n\
\n\
**Parameters:** \n\
  * globalID - party ID or global ID of the actor to use\n\
  * column - which armor level to use\n\
\n\
**Return value:** string, bam resref\n\
");
// NOTE: currently it can only lookup the animation prefixes!
static PyObject* GemRB_GetAvatarsValue(PyObject* /*self*/, PyObject* args)
{
	int globalID, col;

	if (!PyArg_ParseTuple(args, "ii", &globalID, &col)) {
		return nullptr;
	}
	GET_GAME();
	GET_ACTOR_GLOBAL();

	return PyString_FromResRef(actor->GetAnims()->GetArmourLevel(col));
}

PyDoc_STRVAR(GemRB_SetMapAnimation__doc,
	     "===== SetMapAnimation =====\n\
\n\
**Prototype:** GemRB.SetMapAnimation (X, Y, BAMresref[, flags, cycle, height])\n\
\n\
**Description:** Creates an area animation. Used for PST Modron mazes.\n\
\n\
**Parameters:** \n\
  * X, Y - map position to create at\n\
  * BAMresref - bam animation to use\n\
  * flags - drawing flags\n\
  * cycle - select a different cycle to play\n\
  * height - vertical offset \n\
\n\
**Return value:** N/A\n\
");

static PyObject* GemRB_SetMapAnimation(PyObject* /*self*/, PyObject* args)
{
	PyObject* pyRef = nullptr;
	int Cycle = 0;
	int Flags = 0x19;
	ieWordSigned Height = 0x1e;
	Point pos;
	PARSE_ARGS(args, "iiO|iih", &pos.x, &pos.y, &pyRef, &Flags, &Cycle, &Height);

	GET_GAME();
	GET_MAP();

	Command cmd(CommandVerb::Script);
	cmd.ints[0] = int32_t(ScriptOp::SetMapAnimation);
	cmd.target = map->GetGlobalID();
	cmd.resref = ResRefFromPy(pyRef);
	cmd.point = pos;
	cmd.ints[1] = Flags;
	cmd.ints[2] = Cycle;
	cmd.ints[3] = Height;
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetMapnote__doc,
	     "===== SetMapnote =====\n\
\n\
**Prototype:** GemRB.SetMapnote(X, Y[, color, text])\n\
\n\
**Description:** Adds or removes a mapnote to the current map (area).\n\
\n\
**Parameters:**\n\
  * X, Y - the position of the mapnote\n\
  * color - the color index (0-7) of the note (in case of PST it is only 0 or 1)\n\
  * text - string, the text of the note. If it's empty, the mapnote is removed.\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Window_CreateMapControl](Window_CreateMapControl.md)\n\
");

static PyObject* GemRB_SetMapnote(PyObject* /*self*/, PyObject* args)
{
	Point point;
	ieWord color = 0;
	PyObject* textObject = nullptr;
	PARSE_ARGS(args, "ii|hO", &point.x, &point.y, &color, &textObject);

	GET_GAME();
	GET_MAP();

	String text { u"" };
	if (textObject) {
		text = PyString_AsStringObj(textObject);
	}

	Command cmd(CommandVerb::MapNote);
	const Actor* pc = core->GetFirstSelectedPC(false);
	if (pc && pc->GetCurrentArea() == map) cmd.actors.push_back(pc->GetGlobalID());
	cmd.point = point;
	cmd.ints[0] = color;
	cmd.text = RecodedStringFromWideStringBytes(text.c_str(), text.length() * sizeof(char16_t), "UTF-8");
	SubmitPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetMapDoor__doc,
	     "===== SetMapDoor =====\n\
\n\
**Prototype:** GemRB.SetMapDoor (DoorName, State)\n\
\n\
**Description:** Modifies a door's open state in the current area.\n\
\n\
**Parameters:** \n\
  * DoorName - scripting name of the targe door\n\
  * State - boolean, opened or closed\n\
\n\
**Return value:** N/A\n\
");

static PyObject* GemRB_SetMapDoor(PyObject* /*self*/, PyObject* args)
{
	const char* DoorName;
	int State;

	if (!PyArg_ParseTuple(args, "si", &DoorName, &State)) {
		return nullptr;
	}

	GET_GAME();
	GET_MAP();

	if (!map->TMap->GetDoor(ieVariable(DoorName))) {
		return RuntimeError("No such door!");
	}
	Command cmd(CommandVerb::Script);
	cmd.ints[0] = int32_t(ScriptOp::SetMapDoor);
	cmd.target = map->GetGlobalID();
	cmd.text = DoorName;
	cmd.ints[1] = State;
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetMapExit__doc,
	     "===== SetMapExit =====\n\
\n\
**Prototype:** GemRB.SetMapExit (ExitName[, NewArea, NewEntrance])\n\
\n\
**Description:** Modifies the target of an exit in the current area. If no \n\
destination is given, then the exit will be disabled.\n\
\n\
**Parameters:** \n\
  * ExitName - scripting name\n\
  * NewArea - new exit target area\n\
  * NewEntrance - target areas entrance to link to\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_SetMapExit(PyObject* /*self*/, PyObject* args)
{
	const char* ExitName;
	PyObject* NewArea = nullptr;
	const char* NewEntrance = nullptr;
	PARSE_ARGS(args, "s|Os", &ExitName, &NewArea, &NewEntrance);

	GET_GAME();
	GET_MAP();

	const InfoPoint* ip = map->TMap->GetInfoPoint(ieVariable(ExitName));
	if (!ip || ip->Type != ST_TRAVEL) {
		return RuntimeError("No such exit!");
	}
	Command cmd(CommandVerb::Script);
	cmd.ints[0] = int32_t(ScriptOp::SetMapExit);
	cmd.target = map->GetGlobalID();
	cmd.text = ExitName;
	if (NewArea) {
		cmd.resref = ResRefFromPy(NewArea);
		if (NewEntrance) cmd.text += std::string("\n") + NewEntrance;
	}
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetMapRegion__doc,
	     "===== SetMapRegion =====\n\
\n\
**Prototype:** GemRB.SetMapRegion (TrapName[, trapscript])\n\
\n\
**Description:** Enables or disables an infopoint in the current area.\n\
\n\
**Parameters:** \n\
  * TrapName - scripting name\n\
  * trapscript - new script to assign\n\
\n\
**Return value:** N/A\n\
");

static PyObject* GemRB_SetMapRegion(PyObject* /*self*/, PyObject* args)
{
	const char* Name;
	PyObject* TrapScript = nullptr;
	PARSE_ARGS(args, "s|O", &Name, &TrapScript);

	GET_GAME();
	GET_MAP();

	Command cmd(CommandVerb::Script);
	cmd.ints[0] = int32_t(ScriptOp::SetMapRegion);
	cmd.target = map->GetGlobalID();
	cmd.text = Name;
	if (TrapScript) cmd.resref = ResRefFromPy(TrapScript);
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}


PyDoc_STRVAR(GemRB_CreateCreature__doc,
	     "===== CreateCreature =====\n\
\n\
**Prototype:** GemRB.CreateCreature (globalID, CreResRef[, posX, posY])\n\
\n\
**Description:** Creates creature in the vicinity of the specified actor or \n\
at the specified point (takes precedence if both are specified).\n\
\n\
**Parameters:** \n\
  * globalID - party ID or global ID of the actor to use\n\
  * CreResRef  - the creature's name (.cre resref)\n\
  * posX, posY - position to create at\n\
\n\
**Return value:** global ID of the created creature\n\
\n\
**See also:** [CreateItem](CreateItem.md)");

static PyObject* GemRB_CreateCreature(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PyObject* cstr = nullptr;
	int PosX = -1, PosY = -1;
	PARSE_ARGS(args, "iO|ii", &globalID, &cstr, &PosX, &PosY);

	GET_GAME();
	GET_MAP();

	Command cmd(CommandVerb::Script);
	cmd.ints[0] = int32_t(ScriptOp::CreateCreature);
	cmd.target = map->GetGlobalID();
	cmd.resref = ResRefFromPy(cstr);
	if (PosX != -1 && PosY != -1) {
		cmd.point = Point(PosX, PosY);
		cmd.ints[1] = 1;
	} else {
		GET_ACTOR_GLOBAL();
		cmd.actors.push_back(actor->GetGlobalID());
		cmd.target = 0;
	}
	// host only; the spawned creature's ID is not known before the command applies
	RunPlayerCommand(std::move(cmd));
	return PyLong_FromLong(0);
}

PyDoc_STRVAR(GemRB_RevealArea__doc,
	     "===== RevealArea =====\n\
\n\
**Prototype:** GemRB.RevealArea (x, y, radius, type)\n\
\n\
**Description:** Reveals part of the area.\n\
\n\
**Parameters:** \n\
  * x - x coordinate of the center point\n\
  * y - y coordinate of the center point\n\
  * radius - radius of the circle to explore\n\
  * type - if positive will make the effect ignore blocked portions of the map\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [ExploreArea](ExploreArea.md)");

static PyObject* GemRB_RevealArea(PyObject* /*self*/, PyObject* args)
{
	int x, y;
	int radius;
	int Value;
	PARSE_ARGS(args, "iiii", &x, &y, &radius, &Value);

	GET_GAME();
	GET_MAP();
	Command cmd(CommandVerb::Script);
	cmd.ints[0] = int32_t(ScriptOp::RevealArea);
	cmd.target = map->GetGlobalID();
	cmd.point = Point(x, y);
	cmd.ints[1] = radius;
	cmd.ints[2] = Value;
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_ExploreArea__doc,
	     "===== ExploreArea =====\n\
\n\
**Prototype:** GemRB.ExploreArea ([explored=True])\n\
\n\
**Description:** Explores or unexplores the whole area.\n\
\n\
**Parameters:**\n\
  * explored:\n\
    * False - undo explore\n\
    * True - explore\n\
    * all other values give meaningless results\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [MoveToArea](MoveToArea.md), [RevealArea](RevealArea.md)");

static PyObject* GemRB_ExploreArea(PyObject* /*self*/, PyObject* args)
{
	PyObject* explored = nullptr;
	PARSE_ARGS(args, "|O", &explored);
	GET_GAME();
	GET_MAP();

	Command cmd(CommandVerb::Script);
	cmd.ints[0] = int32_t(ScriptOp::ExploreArea);
	cmd.target = map->GetGlobalID();
	cmd.ints[1] = explored ? PyObject_IsTrue(explored) : 0;
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}


PyDoc_STRVAR(GemRB_GetRumour__doc,
	     "===== GetRumour =====\n\
\n\
**Prototype:** GemRB.GetRumour (percent, DialogResRef)\n\
\n\
**Description:** Gets a rumour string reference from a rumour dialog.\n\
\n\
**Parameters:**\n\
  * percent - chance of not returning -1\n\
  * DialogResRef - a rumour dialog resource\n\
\n\
**Return value:** a string reference\n\
\n\
**See also:** [EnterStore](EnterStore.md), [GetStoreDrink](GetStoreDrink.md), [GetStore](GetStore.md)\n\
");

static PyObject* GemRB_GetRumour(PyObject* /*self*/, PyObject* args)
{
	int percent;
	PyObject* rumourRef = nullptr;
	PARSE_ARGS(args, "iO", &percent, &rumourRef);
	// text only: the cosmetic RNG, never the simulation's (Interface::GetRumour)
	if (CosmeticRAND(0, 99) >= percent) {
		return PyLong_FromLong(-1);
	}

	ieStrRef strref = core->GetRumour(ResRefFromPy(rumourRef));
	return PyLong_FromStrRef(strref);
}

// fork: radial quick menu (GUIScripts/RadialMenu.py, fork/CONTROLLER.md)
PyDoc_STRVAR(GemRB_SetRadialMenu__doc,
	     "===== SetRadialMenu =====\n\
\n\
**Prototype:** GemRB.SetRadialMenu (count)\n\
\n\
**Description:** Tells controller mode that the radial quick menu shows a ring of \n\
count wedges (0 = the menu closed). While a ring is open the pad's sticks, D-pad, \n\
face buttons and bumpers steer the menu instead of the cursor and camera. \n\
Does nothing when controller mode is off.\n\
\n\
**Parameters:**\n\
  * count - number of wedges, 0 when the menu closes\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [SetRadialMenuSelection](SetRadialMenuSelection.md), [GetRadialPage](GetRadialPage.md)");

static PyObject* GemRB_SetRadialMenu(PyObject* /*self*/, PyObject* args)
{
	int count = 0;
	PARSE_ARGS(args, "i", &count);
	if (ControllerMode* pads = ControllerMode::Get()) {
		pads->SetRadialWedges(count);
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetRadialMenuSelection__doc,
	     "===== SetRadialMenuSelection =====\n\
\n\
**Prototype:** GemRB.SetRadialMenuSelection (index)\n\
\n\
**Description:** Tells controller mode which wedge of the radial menu is highlighted \n\
(e.g. after the mouse hovered it), so D-pad steps continue from there.\n\
\n\
**Parameters:**\n\
  * index - wedge index, -1 for none\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [SetRadialMenu](SetRadialMenu.md)");

static PyObject* GemRB_SetRadialMenuSelection(PyObject* /*self*/, PyObject* args)
{
	int index = -1;
	PARSE_ARGS(args, "i", &index);
	if (ControllerMode* pads = ControllerMode::Get()) {
		pads->SetRadialSelection(index);
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetRadialMenuAnchor__doc,
	     "===== GetRadialMenuAnchor =====\n\
\n\
**Prototype:** GemRB.GetRadialMenuAnchor ()\n\
\n\
**Description:** Where to centre the radial menu: the first selected party member's \n\
screen position if it is in view, otherwise the middle of the game view.\n\
\n\
**Return value:** dict with x and y (screen coordinates)");

static PyObject* GemRB_GetRadialMenuAnchor(PyObject* /*self*/, PyObject* /*args*/)
{
	Point p = ControllerMode::RadialAnchor();
	return Py_BuildValue("{s:i,s:i}", "x", p.x, "y", p.y);
}

PyDoc_STRVAR(GemRB_GetRadialPage__doc,
	     "===== GetRadialPage =====\n\
\n\
**Prototype:** GemRB.GetRadialPage (total, page[, perPage])\n\
\n\
**Description:** Splits a radial menu ring of total entries into pages of at most \n\
perPage wedges (default 8). A ring that does not fit shows perPage - 1 entries per \n\
page and a \"more\" wedge after them that turns the page.\n\
\n\
**Parameters:**\n\
  * total - number of entries\n\
  * page - requested page, wraps around\n\
  * perPage - wedges per ring\n\
\n\
**Return value:** dict with Page, Pages, First, Count, More (bool)");

static PyObject* GemRB_GetRadialPage(PyObject* /*self*/, PyObject* args)
{
	int total = 0;
	int page = 0;
	int perPage = 8;
	PARSE_ARGS(args, "ii|i", &total, &page, &perPage);
	RadialPage p = RadialPaginate(total, page, perPage);
	return Py_BuildValue("{s:i,s:i,s:i,s:i,s:O}", "Page", p.page, "Pages", p.pages, "First", p.first, "Count", p.count,
			     "More", p.more ? Py_True : Py_False);
}

PyDoc_STRVAR(GemRB_GetEquipmentInfo__doc,
	     "===== GetEquipmentInfo =====\n\
\n\
**Prototype:** GemRB.GetEquipmentInfo (globalID)\n\
\n\
**Description:** Lists the usable equipment abilities of an actor, in the order of the \n\
action bar's Use Item list (Window_SetupEquipmentIcons). Read only.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor\n\
\n\
**Return value:** a list of dicts: ItemResRef, Slot, Header (extended header index), \n\
Tooltip (strref), Charges (0xffff for unlimited), Usable (bool, as the action bar would \n\
enable it). The list index is the 'header' argument of UseItem with slot -1.\n\
\n\
**See also:** [UseItem](UseItem.md), [Window_SetupEquipmentIcons](Window_SetupEquipmentIcons.md)");

static PyObject* GemRB_GetEquipmentInfo(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	constexpr int batch = 32;
	std::vector<ItemExtHeader> headers;
	std::vector<ItemExtHeader> page(batch);
	bool more = true;
	for (int start = 0; more; start += batch) {
		more = actor->inventory.GetEquipmentInfo(page, start, batch);
		for (const ItemExtHeader& h : page) {
			if (h.itemName.IsEmpty()) break;
			headers.push_back(h);
		}
		page.assign(batch, ItemExtHeader());
	}

	PyObject* list = PyList_New(0);
	for (const ItemExtHeader& h : headers) {
		bool usable = !h.UseIcon.IsEmpty() && !(h.Charges == 0 && h.ChargeDepletion == CHG_NONE);
		PyObject* dict = Py_BuildValue("{s:N,s:i,s:i,s:N,s:i,s:O}",
					       "ItemResRef", PyString_FromResRef(h.itemName),
					       "Slot", static_cast<int>(h.slot),
					       "Header", static_cast<int>(h.headerindex),
					       "Tooltip", PyLong_FromStrRef(h.Tooltip),
					       "Charges", static_cast<int>(h.Charges),
					       "Usable", usable ? Py_True : Py_False);
		PyList_Append(list, dict);
		Py_DECREF(dict);
	}
	return list;
}

PyDoc_STRVAR(GemRB_GamePause__doc,
	     "===== GamePause =====\n\
\n\
**Prototype:** GemRB.GamePause (pause, quiet)\n\
\n\
**Description:** Pauses or unpauses the current game or toggle whatever was \n\
set. This affects all ingame events, including: scripts, animations, \n\
movement. It doesn't affect the GUI.\n\
\n\
**Parameters:**\n\
  * pause  - int,\n\
    * 0 = continue\n\
    * 1 = pause\n\
    * 2 = toggle pause\n\
    * 3 = query state\n\
  * quiet  - int bitfield,\n\
    * 1 - no feedback\n\
    * 2 - forced pause\n\
\n\
**Return value:** the resulting paused state");

static PyObject* GemRB_GamePause(PyObject* /*self*/, PyObject* args)
{
	int quiet;
	int ret;
	PauseState pause;
	PARSE_ARGS(args, "Ii", &pause, &quiet);

	GET_GAMECONTROL();

	//this will trigger when pause is not 0 or 1
	switch (pause) {
		case PauseState::Toggle:
			ret = int(core->TogglePause());
			break;
		case PauseState::Off:
		case PauseState::On:
			// a command: the pause changes at the next tick (no soft pause in cutscenes)
			if (!(quiet & PF_FORCED) && core->InCutSceneMode()) {
				ret = gc->GetDialogueFlags() & DF_FREEZE_SCRIPTS;
			} else {
				core->RequestPause(pause, quiet);
				ret = pause == PauseState::On;
			}
			break;
		default:
			ret = core->IsPauseRequested();
	}
	RETURN_BOOL(ret);
}

PyDoc_STRVAR(GemRB_CheckFeatCondition__doc,
	     "===== CheckFeatCondition =====\n\
\n\
**Prototype:** GemRB.CheckFeatCondition (partyslot, a_stat, a_value, b_stat, b_value, c_stat, c_value, d_stat, d_value[, a_op, b_op, c_op, d_op])\n\
\n\
**Description:** Checks if a party character is eligible for a feat. The \n\
formula is: (stat[a]~a or stat[b]~b) and (stat[c]~c or stat[d]~d). Where ~ \n\
is a relational operator. If the operators are omitted, the default \n\
operator is >=.\n\
\n\
**Parameters:**\n\
  * partyslot - the characters position in the party\n\
  * a_stat ... d_stat - stat IDs\n\
  * a_value ... d_value - stat value limits\n\
  * a_op ... d_op - operator to use for comparing x_stat to x_value:\n\
    * 0: less or equals\n\
    * 1: equals\n\
    * 2: less than\n\
    * 3: greater than\n\
    * 4: greater or equals\n\
    * 5: not equals\n\
\n\
**Return value:** bool\n\
\n\
**See also:** [GetPlayerStat](GetPlayerStat.md), [SetPlayerStat](SetPlayerStat.md)\n\
");

static PyObject* GemRB_CheckFeatCondition(PyObject* /*self*/, PyObject* args)
{
	std::string callback;
	PyObject* p[13] {};

	if (!PyArg_UnpackTuple(args, "ref", 9, 13, &p[0], &p[1], &p[2], &p[3], &p[4], &p[5], &p[6], &p[7], &p[8], &p[9], &p[10], &p[11], &p[12])) {
		return nullptr;
	}

	if (!PyObject_TypeCheck(p[0], &PyLong_Type)) {
		return nullptr;
	}
	int pc = static_cast<int>(PyLong_AsLong(p[0]));

	if (PyObject_TypeCheck(p[1], &PyUnicode_Type)) {
		callback = ASCIIStringFromPy<std::string>(p[1]); // callback
	}

	GET_GAME();

	const Actor* actor = game->FindPC(pc);
	if (!actor) {
		return RuntimeError("Actor not found!\n");
	}

	/* see if the special function exists */
	if (!callback.empty()) {
		std::string fname = fmt::format("Check_{}", callback);

		ScriptEngine::FunctionParameters params;
		params.push_back(ScriptEngine::Parameter(p[0]));
		for (int i = 3; i < 13; i++) {
			params.push_back(ScriptEngine::Parameter(p[i]));
		}

		PyObject* pValue = gs->RunPyFunction("Feats", fname.c_str(), params);
		if (pValue) {
			return pValue;
		}
		return RuntimeError("Callback failed");
	}

	std::array<int, 9> reqs;
	for (size_t i = 0; i < reqs.size(); i++) {
		reqs[i] = static_cast<int>(PyLong_AsLong(p[i]));
	}

	bool ret = true;
	if (reqs[1] || reqs[2]) {
		DiffMode op = p[9] ? static_cast<DiffMode>(PyLong_AsLong(p[9])) : DiffMode::GREATER_OR_EQUALS;
		ret = DiffCore(actor->GetBase(reqs[1]), reqs[2], op);
	}

	if (reqs[3] || reqs[4]) {
		DiffMode op = p[10] ? static_cast<DiffMode>(PyLong_AsLong(p[10])) : DiffMode::GREATER_OR_EQUALS;
		ret |= DiffCore(actor->GetBase(reqs[3]), reqs[4], op);
	}

	if (!ret)
		goto endofquest;

	if (reqs[5] || reqs[6]) {
		// no | because the formula is (a|b) & (c|d)
		DiffMode op = p[11] ? static_cast<DiffMode>(PyLong_AsLong(p[11])) : DiffMode::GREATER_OR_EQUALS;
		ret = DiffCore(actor->GetBase(reqs[5]), reqs[6], op);
	}

	if (reqs[7] || reqs[8]) {
		DiffMode op = p[12] ? static_cast<DiffMode>(PyLong_AsLong(p[12])) : DiffMode::GREATER_OR_EQUALS;
		ret |= DiffCore(actor->GetBase(reqs[7]), reqs[8], op);
	}

	if (PyErr_Occurred()) {
		return RuntimeError("Invalid parameter; expected a number.");
	}

endofquest:
	RETURN_BOOL(ret);
}

PyDoc_STRVAR(GemRB_HasFeat__doc,
	     "===== HasFeat =====\n\
\n\
**Prototype:** GemRB.HasFeat (globalID, feat)\n\
\n\
**Description:** Returns the number of times this feat was taken if the \n\
actor has the passed feat id (from ie_feats.py).\n\
\n\
**Parameters:** \n\
  * globalID - party ID or global ID of the actor to use\n\
  * feat - feat index from ie_feats.py\n\
\n\
**Return value:** number of feat levels\n\
\n\
**See also:** [CheckFeatCondition](CheckFeatCondition.md)\n\
");

static PyObject* GemRB_HasFeat(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	Feat featindex;
	PARSE_ARGS(args, "ib", &globalID, &featindex);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	return PyLong_FromLong(actor->GetFeat(featindex));
}

PyDoc_STRVAR(GemRB_SetFeat__doc,
	     "===== SetFeat =====\n\
\n\
**Prototype:** GemRB.SetFeat (globalID, feat, value)\n\
\n\
**Description:** Sets a feat. Handles both boolean and numeric fields.\n\
\n\
**Parameters:** \n\
  * globalID - party ID or global ID of the actor to use\n\
  * feat - feat index from ie_feats.py\n\
  * value - target feat value\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [HasFeat](HasFeat.md)");

static PyObject* GemRB_SetFeat(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int value;
	Feat featIndex;
	PARSE_ARGS(args, "ibi", &globalID, &featIndex, &value);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	actor->SetFeatValue(featIndex, value, false);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetMaxEncumbrance__doc,
	     "===== GetMaxEncumbrance =====\n\
\n\
**Prototype:** GemRB.GetMaxEncumbrance (globalID)\n\
\n\
**Description:** Returns the maximum weight the PC may carry before \n\
becoming encumbered.\n\
\n\
**Parameters:** \n\
  * globalID - party ID or global ID of the actor to use\n\
\n\
**Return value:** integer");

static PyObject* GemRB_GetMaxEncumbrance(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	return PyLong_FromLong(actor->GetMaxEncumbrance());
}

PyDoc_STRVAR(GemRB_GetAbilityBonus__doc,
	     "===== GetAbilityBonus =====\n\
\n\
**Prototype:** GemRB.GetAbilityBonus (stat, column, value[, ex])\n\
\n\
**Description:** Returns ability based values from different .2da files.\n\
\n\
**Parameters:**\n\
  * stat   - a stat ID, like IE_STR\n\
  * column - integer, the column index of the value in the .2da file:\n\
    * **IE_STR:** 0 - To hit, 1 - Damage, 2 - Open doors, 3 - Weight allowance\n\
    * **IE_INT:** 0 - learn spell, 1 - max spell level, 2 - max spell number on level\n\
    * **IE_DEX:** 0 - reaction adjustment, 1 - missile,  2 - AC\n\
    * **IE_CON:** 0 - normal hp, 1 - warrior hp, 2 - minimum hp roll, 3 - hp regen rate, 4 - fatigue\n\
    * **IE_CHR:** 0 - reaction\n\
    * **IE_LORE:** 0 - lore bonus (int+wis based)\n\
    * **IE_REPUTATION:** 0 - reaction (chr+reputation based)\n\
    * **IE_WIS:** 0 - percentile xp bonus\n\
  * value - stat value to check with\n\
  * ex - extra stat value to check with (used for extended strength)\n\
\n\
**Return value:** -9999 if the parameters are illegal, otherwise the required bonus\n\
\n\
**See also:** [SetPlayerStat](SetPlayerStat.md), [GetPlayerStat](GetPlayerStat.md), [Table_GetValue](Table_GetValue.md)");

static PyObject* GemRB_GetAbilityBonus(PyObject* /*self*/, PyObject* args)
{
	int stat, column, value, ex = 0;
	int ret;
	PARSE_ARGS(args, "iii|i", &stat, &column, &value, &ex);

	GET_GAME();

	const Actor* actor = game->FindPC(game->GetSelectedPCSingle());
	if (!actor) {
		return RuntimeError("Actor not found!\n");
	}

	switch (stat) {
		case IE_STR:
			ret = core->GetStrengthBonus(column, value, ex);
			break;
		case IE_INT:
			ret = core->GetIntelligenceBonus(column, value);
			break;
		case IE_DEX:
			ret = core->GetDexterityBonus(column, value);
			break;
		case IE_CON:
			ret = core->GetConstitutionBonus(column, value);
			break;
		case IE_CHR:
			ret = core->GetCharismaBonus(column, value);
			break;
		case IE_LORE:
			ret = core->GetLoreBonus(column, value);
			break;
		case IE_REPUTATION: //both chr and reputation affect the reaction, but chr is already taken
			ret = GetReaction(actor, nullptr); // this is used only for display, so the null is fine
			break;
		case IE_WIS:
			ret = core->GetWisdomBonus(column, value);
			break;
		default:
			return RuntimeError("Invalid ability!");
	}
	return PyLong_FromLong(ret);
}

PyDoc_STRVAR(GemRB_LeaveParty__doc,
	     "===== LeaveParty =====\n\
\n\
**Prototype:** GemRB.LeaveParty (globalID [, Dialog])\n\
\n\
**Description:** Removes the character from the party and initiates dialog \n\
if demanded.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * Dialog:\n\
    * if set to 1, initiate the dialog.\n\
    * if set to 2, execute 'SetLeavePartyDialogFile' and initiate dialog.\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetPartySize](GetPartySize.md)\n\
");

static PyObject* GemRB_LeaveParty(PyObject* /*self*/, PyObject* args)
{
	int globalID, initDialog = 0;
	PARSE_ARGS(args, "i|i", &globalID, &initDialog);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	// a command, host only in a session (fork/CLIENT.md §10); at once in a local game
	RunPlayerCommand(ActorCommand(CommandVerb::LeaveParty, actor, initDialog));

	Py_RETURN_NONE;
}

typedef union pack {
	ieDword data;
	ieByte bytes[4];
} packtype;

static void ReadActionButtons()
{
	GUIAction.fill(~0U);
	GUITooltip.fill(ieStrRef::INVALID);
	GUIResRef.fill("");
	GUIEvent.fill("");
	auto tab = gamedata->LoadTable("guibtact");
	assert(tab);
	for (size_t i = 0; i < GUIAction.size(); i++) {
		packtype row;

		row.bytes[0] = tab->QueryFieldUnsigned<ieByte>(i, 0);
		row.bytes[1] = tab->QueryFieldUnsigned<ieByte>(i, 1);
		row.bytes[2] = tab->QueryFieldUnsigned<ieByte>(i, 2);
		row.bytes[3] = tab->QueryFieldUnsigned<ieByte>(i, 3);
		GUIAction[i] = row.data;
		GUITooltip[i] = tab->QueryFieldAsStrRef(i, 4);
		GUIResRef[i] = tab->QueryField(i, 5);
		GUIEvent[i] = tab->GetRowName(i);
	}
}

static void SetButtonCycle(std::shared_ptr<const AnimationFactory> bam, Button* btn, AnimationFactory::index_t cycle, ButtonImage which)
{
	Holder<Sprite2D> tspr = bam->GetFrame(cycle, 0);
	btn->SetImage(which, std::move(tspr));
}

PyDoc_STRVAR(GemRB_Button_SetActionIcon__doc,
	     "===== Button_SetActionIcon =====\n\
\n\
**Metaclass Prototype:** SetActionIcon (Dict, ActionIndex[, Function])\n\
\n\
**Description:** Sets up an action button based on the guibtact table. \n\
The ActionIndex should be less than 34. This action will set the button's \n\
image, the tooltip and the push button event handler.\n\
\n\
**Parameters:**\n\
  * Dict - the environment you want to have access to\n\
  * ActionIndex - the row number in the guibtact.2da file\n\
  * Function - function key to assign\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Button_SetSpellIcon](Button_SetSpellIcon.md), [Button_SetItemIcon](Button_SetItemIcon.md)");

static PyObject* SetActionIcon(Button* btn, PyObject* dict, int Index, int Function)
{
	if (Index >= static_cast<int>(GUIAction.size())) {
		return nullptr;
	}
	ABORT_IF_NULL(btn);

	// for customization we need to preserve the original button's value / place
	// and we need to do this even for imageless buttons, so in iwd2 the empty
	// action bar buttons can be properly configured
	ieDword customizationState = core->GetDictionary().Get("SettingButtons", 0);
	if (customizationState == 0) {
		btn->BindDictVariable("QuickSlotButton", Function - 1);
	} else {
		btn->BindDictVariable("SecondLevelActionButton", btn->GetValue());
	}

	if (Index < 0) {
		btn->SetImage(ButtonImage::None, nullptr);
		btn->SetAction(nullptr, Control::Click, GEM_MB_ACTION, 0, 1);
		btn->SetAction(nullptr, Control::Click, GEM_MB_MENU, 0, 1);
		btn->SetTooltip(u"");
		//no incref
		return Py_None;
	}

	if (GUIAction[0] == ~0U) {
		ReadActionButtons();
	}

	auto bam = gamedata->GetFactoryResourceAs<const AnimationFactory>(GUIResRef[Index], IE_BAM_CLASS_ID);
	if (!bam) {
		return RuntimeError(fmt::format("{} BAM not found", GUIResRef[Index]));
	}
	packtype row;

	row.data = GUIAction[Index];
	SetButtonCycle(bam, btn, (char) row.bytes[0], ButtonImage::Unpressed);
	SetButtonCycle(bam, btn, (char) row.bytes[1], ButtonImage::Pressed);
	SetButtonCycle(bam, btn, (char) row.bytes[2], ButtonImage::Selected);
	SetButtonCycle(std::move(bam), btn, (char) row.bytes[3], ButtonImage::Disabled);
	btn->SetFlags(IE_GUI_BUTTON_NO_IMAGE | IE_GUI_BUTTON_PICTURE, BitOp::NAND);
	PyObject* Event = PyUnicode_FromFormat("Action%sPressed", GUIEvent[Index].c_str());
	PyObject* func = PyDict_GetItem(dict, Event);
	btn->SetAction(PythonControlCallback(func), Control::Click, GEM_MB_ACTION, 0, 1);

	PyObject* Event2 = PyUnicode_FromFormat("Action%sRightPressed", GUIEvent[Index].c_str());
	PyObject* func2 = PyDict_GetItem(dict, Event2);
	btn->SetAction(PythonControlCallback(func2), Control::Click, GEM_MB_MENU, 0, 1);

	//cannot make this const, because it will be freed
	if (GUITooltip[Index] != ieStrRef::INVALID) {
		SetViewTooltipFromRef(btn, GUITooltip[Index]);
	}

	btn->SetHotKey(GEM_FUNCTIONX(Function), 0, true);

	//no incref
	return Py_None;
}

static PyObject* GemRB_Button_SetActionIcon(PyObject* self, PyObject* args)
{
	int Index;
	int Function = 0;
	PyObject* dict;
	PARSE_ARGS(args, "OOi|i", &self, &dict, &Index, &Function);

	Button* btn = GetView<Button>(self);
	PyObject* ret = SetActionIcon(btn, dict, Index, Function);
	if (ret) {
		Py_INCREF(ret);
	}
	return ret;
}

PyDoc_STRVAR(GemRB_HasResource__doc,
	     "===== HasResource =====\n\
\n\
**Prototype:** GemRB.HasResource (ResRef, ResType[, silent])\n\
\n\
**Description:** Returns true if the resource is accessible.\n\
\n\
**Parameters:**\n\
  * ResRef - the resource reference (8 characters filename)\n\
  * ResType - the class ID of the resource\n\
  * silent - if nonzero, don't give any output\n\
\n\
**Return value:** boolean");

static PyObject* GemRB_HasResource(PyObject* /*self*/, PyObject* args)
{
	PyObject* ResRef = nullptr;
	int ResType;
	int silent = 0;
	PARSE_ARGS(args, "Oi|i", &ResRef, &ResType, &silent);

	if (PyUnicode_Check(ResRef)) {
		// This may be checking of IWD2 sound folders
		RETURN_BOOL(gamedata->Exists(PyString_AsStringObj(ResRef), ResType, silent));
	} else {
		RETURN_BOOL(gamedata->Exists(PyString_AsStringView(ResRef), ResType, silent));
	}
}

PyDoc_STRVAR(GemRB_Window_SetupEquipmentIcons__doc,
	     "===== Window_SetupEquipmentIcons =====\n\
\n\
**Metaclass Prototype:** SetupEquipmentIcons (Dict, Slot[, Start, Offset])\n\
\n\
**Description:** Sets up all 12 action buttons for a player character \n\
with the usable equipment functions. \n\
It also sets up the scroll buttons left and right if needed. \n\
If Start is supplied, it will skip the first few items.\n\
\n\
**Parameters:**\n\
  * Dict - the environment you want to have access to\n\
  * Slot        - the player character's index in the party\n\
  * Start       - start the equipment list from this value\n\
  * Offset      - control ID offset to the first usable button\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [UseItem](UseItem.md)");

static PyObject* GemRB_Window_SetupEquipmentIcons(PyObject* self, PyObject* args)
{
	int globalID;
	int Start = 0;
	int Offset = 0; //control offset (iwd2 has the action buttons starting at 6)
	PyObject* dict;
	PARSE_ARGS(args, "OOi|ii", &self, &dict, &globalID, &Start, &Offset);

	const Window* win = GetView<Window>(self);
	ABORT_IF_NULL(win);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	// -1 because of the left/right scroll icons
	static std::vector<ItemExtHeader> ItemArray(GUIBT_COUNT);
	bool more = actor->inventory.GetEquipmentInfo(ItemArray, Start, GUIBT_COUNT - (Start ? 1 : 0));
	int i;
	if (Start || more) {
		Button* btn = GetControl<Button>(Offset, win);
		if (!btn || btn->ControlType != IE_GUI_BUTTON) {
			return RuntimeError("Cannot set action button!\n");
		}
		const PyObject* ret = SetActionIcon(btn, dict, ACT_LEFT, 0);
		if (!ret) {
			return nullptr;
		}
	}
	// pst doesn't have a file, but uses the float window instead any way
	auto bam = gamedata->GetFactoryResourceAs<const AnimationFactory>(GUIResRef[9], IE_BAM_CLASS_ID);
	if (!bam) {
		return RuntimeError("guibtbut BAM not found");
	}

	bool foundAny = false;
	for (i = 0; i < GUIBT_COUNT - (more ? 1 : 0); i++) {
		Button* btn = GetControl<Button>(i + Offset + (Start ? 1 : 0), win);
		if (!btn || btn->ControlType != IE_GUI_BUTTON) {
			Log(ERROR, "GUIScript", "Button {} not found!", i + Offset + (Start ? 1 : 0));
			continue;
		}
		PyObject* Function = PyDict_GetItemString(dict, "EquipmentPressed");
		btn->SetAction(PythonControlCallback(Function), Control::Click, GEM_MB_ACTION, 0, 1);
		btn->BindDictVariable("Equipment", Start + i);

		const ItemExtHeader& item = ItemArray[i];
		Holder<Sprite2D> Picture;

		if (!item.UseIcon.IsEmpty()) {
			Picture = gamedata->GetBAMSprite(item.UseIcon, 1, 0, true);
			// try cycle 0 if cycle 1 doesn't exist
			// (needed for e.g. sppr707b which is used by Daystar's Sunray)
			if (!Picture)
				Picture = gamedata->GetBAMSprite(item.UseIcon, 0, 0, true);
		}

		if (!Picture) {
			btn->SetState(Button::State::DISABLED);
			btn->SetFlags(IE_GUI_BUTTON_NO_IMAGE, BitOp::SET);
			btn->SetTooltip(u"");
		} else {
			foundAny = true;
			SetButtonCycle(bam, btn, 0, ButtonImage::Unpressed);
			SetButtonCycle(bam, btn, 1, ButtonImage::Pressed);
			SetButtonCycle(bam, btn, 2, ButtonImage::Selected);
			SetButtonCycle(bam, btn, 3, ButtonImage::Disabled);
			btn->SetPicture(std::move(Picture));
			btn->SetState(Button::State::UNPRESSED);
			btn->SetFlags(IE_GUI_BUTTON_PICTURE | IE_GUI_BUTTON_ALIGN_BOTTOM | IE_GUI_BUTTON_ALIGN_RIGHT, BitOp::SET);

			SetViewTooltipFromRef(btn, item.Tooltip);

			if (item.Charges && item.Charges != 0xffff) {
				SetItemText(btn, item.Charges, false);
			} else if (!item.Charges && item.ChargeDepletion == CHG_NONE) {
				btn->SetState(Button::State::DISABLED);
			}
		}
	}

	if (more) {
		Button* btn = GetControl<Button>(i + Offset + 1, win);
		if (!btn || btn->ControlType != IE_GUI_BUTTON) {
			return RuntimeError("Cannot set action button!\n");
		}
		const PyObject* ret = SetActionIcon(btn, dict, ACT_RIGHT, i + 1);
		if (!ret) {
			return nullptr;
		}
	}

	if (!foundAny) core->ResetActionBar();

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_ClearActions__doc,
	     "===== ClearActions =====\n\
\n\
**Prototype:** GemRB.ClearActions (globalID)\n\
\n\
**Description:** Stops an actor's movement and any pending action.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_ClearActions(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	// stop a breakable action and modal actions (checked when it applies)
	SubmitPlayerCommand(ActorCommand(CommandVerb::Stop, actor, 1, 1));
	Py_RETURN_NONE;
}


PyDoc_STRVAR(GemRB_SetDefaultActions__doc,
	     "===== SetDefaultActions =====\n\
\n\
**Prototype:** GemRB.SetDefaultActions (qslot, action1, action2, action3)\n\
\n\
**Description:** Sets whether quick slots need an additional translation \n\
like in iwd2. Also sets up the first three default action types.\n\
\n\
**Parameters:**\n\
  * qslot     - bool\n\
  * action1-3 - button codes (slots)\n\
\n\
**Return value:** N/A\n\
");

static PyObject* GemRB_SetDefaultActions(PyObject* /*self*/, PyObject* args)
{
	int qslot;
	int slot1, slot2, slot3;
	PARSE_ARGS(args, "iiii", &qslot, &slot1, &slot2, &slot3);
	Actor::SetDefaultActions((bool) qslot, (ieByte) slot1, (ieByte) slot2, (ieByte) slot3);
	Py_RETURN_NONE;
}


PyDoc_STRVAR(GemRB_SetupQuickSpell__doc,
	     "===== SetupQuickSpell =====\n\
\n\
**Prototype:** GemRB.SetupQuickSpell (globalID, spellslot, spellindex, type)\n\
\n\
**Description:** Set up a quick spell slot of a PC. It also returns the \n\
target type of the selected spell.\n\
\n\
**Parameters:**\n\
  * globalID - global ID of the actor to use\n\
  * spellslot - quickspell slot to use\n\
  * spellindex - spell to assign\n\
  * type - spell(book) type (255 means any)\n\
\n\
**Return value:** integer, target type constant — or None for actors with no quick slots\n\
");

static PyObject* GemRB_SetupQuickSpell(PyObject* /*self*/, PyObject* args)
{
	SpellExtHeader spelldata {};
	int globalID, which, slot, type;
	PARSE_ARGS(args, "iiii", &globalID, &slot, &which, &type);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	if (!actor->PCStats) {
		//no quick slots for this actor, which is not a fatal error
		Py_RETURN_NONE;
	}

	actor->spellbook.GetSpellInfo(spelldata, type, which);
	if (spelldata.spellName.IsEmpty()) {
		return RuntimeError("Invalid parameter! Spell not found!\n");
	}

	if (slot < 0 || size_t(slot) >= actor->PCStats->QuickSpells.size()) {
		return RuntimeError("Invalid quick spell slot!");
	}
	SubmitPlayerCommand(ActorCommand(CommandVerb::SetupQuickSpell, actor, slot, which, type));

	return PyLong_FromLong(spelldata.Target);
}

PyDoc_STRVAR(GemRB_SetupQuickSlot__doc,
	     "===== SetupQuickSlot =====\n\
\n\
**Prototype:** GemRB.SetupQuickSlot (globalID, quickSlotID, actionID)\n\
\n\
**Description:** Changes the action assigned to the specified action bar button.\n\
It only changes it for the specified creature, so it does not use the class \n\
default any more. This is only used in iwd2.\n\
\n\
**Parameters:**\n\
  * globalID - the PC's position in the party (1 based) or global ID\n\
  * quickSlotID - the quickslot (button) to set up (0-11) or -1 to revert all to class defaults\n\
  * actionID - the actionbar action id to assign to this quickslot\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [SetupQuickItemSlot](SetupQuickItemSlot.md), [SetEquippedQuickSlot](SetEquippedQuickSlot.md)\n\
");

static PyObject* GemRB_SetupQuickSlot(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int qslotID;
	int actionIdx;
	PARSE_ARGS(args, "iii", &globalID, &qslotID, &actionIdx);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	if (!actor->PCStats) {
		RuntimeError(fmt::format("{} is not a creature with a custom action bar!", fmt::WideToChar { actor->GetName() }));
	} else if (qslotID != -1 && (qslotID < 0 || qslotID > 11)) {
		RuntimeError("Quick slot ID should be between 0-11!");
	} else {
		SubmitPlayerCommand(ActorCommand(CommandVerb::SetupQuickSlot, actor, qslotID, actionIdx));
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetupQuickItemSlot__doc,
	     "===== SetupQuickItemSlot =====\n\
\n\
**Prototype:** GemRB.SetupQuickItemSlot (PartyID, QuickSlotID, InventorySlot[, AbilityIndex=0, Translation=1])\n\
\n\
**Description:** Sets up a quick item or weapon slot to point to a particular \n\
inventory slot. Also sets the used ability for that given quickslot. \n\
If the abilityindex is omitted, it will be assumed as 0. \n\
If the InventorySlot is -1, then it won't be assigned to the quickslot \n\
(this way you can alter the used Ability index only). \n\
If the QuickSlotID is 0, then it will try to find the quickslot/weaponslot \n\
by the InventorySlot, and assign the AbilityIndex to it. \n\
(Use this if you don't know the exact quick slot, or don't care to find it).\n\
\n\
**Parameters:**\n\
  * PartyID       - the PC's position in the party (1 based)\n\
  * QuickSlotID   - the quickslot to set up\n\
  * InventorySlot - the inventory slot assigned to this quickslot, this is\n\
usually constant and taken care by the core\n\
  * AbilityIndex  - the number of the item extended header to use with this quickslot\n\
  * Translation   - whether the slot needs an extra lookup in slottypes.2da\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetEquippedQuickSlot](GetEquippedQuickSlot.md), [SetEquippedQuickSlot](SetEquippedQuickSlot.md)\n\
");

static PyObject* GemRB_SetupQuickItemSlot(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int qslotID;
	ieWord slot;
	ieWord headerIndex = 0;
	int translation = 1;
	PARSE_ARGS(args, "iiH|Hi", &globalID, &qslotID, &slot, &headerIndex, &translation);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	if (translation) {
		slot = static_cast<ieWord>(core->QuerySlot(slot));
	}
	SubmitPlayerCommand(ActorCommand(CommandVerb::SetupQuickItemSlot, actor, qslotID, slot, headerIndex));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetEquippedQuickSlot__doc,
	     "===== SetEquippedQuickSlot =====\n\
\n\
**Prototype:** GemRB.SetEquippedQuickSlot (PartyID, QWeaponSlot[, ability])\n\
\n\
**Description:** Sets the specified weapon slot as equipped weapon slot. \n\
Optionally sets the used ability.\n\
\n\
**Parameters:**\n\
  * PartyID     - the PC's position in the party (1 based)\n\
  * QWeaponSlot - the quickslot to equip\n\
  * ability     - optional integer, sets the used extended header\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetEquippedQuickSlot](GetEquippedQuickSlot.md), [SetupQuickItemSlot](SetupQuickItemSlot.md)\n\
");

static PyObject* GemRB_SetEquippedQuickSlot(PyObject* /*self*/, PyObject* args)
{
	int slot;
	int globalID;
	int ability = -1;
	PARSE_ARGS(args, "ii|i", &globalID, &slot, &ability);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	SubmitPlayerCommand(ActorCommand(CommandVerb::SetEquippedQuickSlot, actor, slot, ability));

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetEquippedQuickSlot__doc,
	     "===== GetEquippedQuickSlot =====\n\
\n\
**Prototype:** GemRB.GetEquippedQuickSlot (PartyID[, NoTrans])\n\
\n\
**Description:** Returns the quickweapon slot index or the inventory slot.\n\
\n\
**Parameters:**\n\
  * PartyID - the PC's position in the party (1 based)\n\
  * NoTrans - which equipped slot to return?\n\
    * 0 - return the inventory slot\n\
    * 1 - return the quickweapon slot index\n\
\n\
**Return value:** numeric\n\
\n\
**See also:** [SetEquippedQuickSlot](SetEquippedQuickSlot.md), [GetEquippedAmmunition](GetEquippedAmmunition.md)\n\
");

static PyObject* GemRB_GetEquippedQuickSlot(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int NoTrans = 0;
	PARSE_ARGS(args, "i|i", &globalID, &NoTrans);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	int ret = actor->inventory.GetEquippedSlot();
	if (!actor->PCStats) {
		return PyLong_FromLong(core->FindSlot(ret));
	}

	for (int i = 0; i < 4; i++) {
		if (ret == actor->PCStats->QuickWeaponSlots[i]) {
			if (NoTrans) {
				return PyLong_FromLong(i);
			}
			ret = i + Inventory::GetWeaponSlot();
			break;
		}
	}
	return PyLong_FromLong(core->FindSlot(ret));
}

PyDoc_STRVAR(GemRB_GetEquippedAmmunition__doc,
	     "===== GetEquippedAmmunition =====\n\
\n\
**Prototype:** GemRB.GetEquippedAmmunition (globalID)\n\
\n\
**Description:** Returns the equipped ammunition slot, if any\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
\n\
**Return value:** If ammunition is equipped, the inventory slot, otherwise -1.\n\
\n\
**See also:** [GetEquippedQuickSlot](GetEquippedQuickSlot.md)\n\
");

static PyObject* GemRB_GetEquippedAmmunition(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	int ret = actor->inventory.GetEquippedSlot();
	int effect = core->QuerySlotEffects(ret);
	if (effect == SLOT_EFFECT_MISSILE) {
		return PyLong_FromLong(core->FindSlot(ret));
	} else {
		return PyLong_FromLong(-1);
	}
}

PyDoc_STRVAR(GemRB_GetModalState__doc,
	     "===== GetModalState =====\n\
\n\
**Prototype:** GemRB.GetModalState (globalID)\n\
\n\
**Description:** Gets an actor's modal state. The modal states are listed \n\
in ie_modal.py.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
\n\
**Return value:** state number\n\
\n\
**See also:** [SetModalState](SetModalState.md)\n\
");

static PyObject* GemRB_GetModalState(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	return PyLong_FromLong(UnderType(actor->Modal.State));
}

PyDoc_STRVAR(GemRB_SetModalState__doc,
	     "===== SetModalState =====\n\
\n\
**Prototype:** GemRB.SetModalState (globalID, Value[, spell])\n\
\n\
**Description:** Sets an actor's modal state. The modal states are listed \n\
in ie_modal.py. If 'spell' is not given, it will set a default spell \n\
resource associated with the state.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * Value - new modal state\n\
  * Spell - the spell resource associated with the state\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:** \n\
\n\
    GemRB.SetModalState (pc, MS_TURNUNDEAD)\n\
\n\
The above example makes the player start the turn undead action.\n\
\n\
**See also:** [SetPlayerStat](SetPlayerStat.md), [SetPlayerName](SetPlayerName.md)\n\
");

static PyObject* GemRB_SetModalState(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int state;
	PyObject* spell = nullptr;
	PARSE_ARGS(args, "ii|O", &globalID, &state, &spell);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	if (state < 0 || state >= int(Modal::count)) {
		return RuntimeError("Invalid modal state!");
	}
	Command cmd = ActorCommand(CommandVerb::SetModal, actor, state, 0);
	cmd.resref = ResRefFromPy(spell);
	SubmitPlayerCommand(std::move(cmd));

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_PrepareSpontaneousCast__doc,
	     "===== PrepareSpontaneousCast =====\n\
\n\
**Prototype:** GemRB.PrepareSpontaneousCast (globalID, spellIndex, type, level, spellResRef)\n\
\n\
**Description:** Depletes the memorised spell and replaces it with another \n\
(in memory). WARNING: useful only immediately before casting.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * spellIndex - current spell's index\n\
  * type - spell's booktype\n\
  * level - spell's level\n\
  * spellResRef - replacement spell's resource reference\n\
\n\
**Return value:** new spell's spellinfo index");

static PyObject* GemRB_PrepareSpontaneousCast(PyObject* /*self*/, PyObject* args)
{
	int globalID, type, level;
	PyObject* spell = nullptr;
	PyObject* spell2 = nullptr;

	PARSE_ARGS(args, "iOiiO", &globalID, &spell, &type, &level, &spell2);
	ResRef replacementSpell = ResRefFromPy(spell2);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	// deplete the original memorisation: a command (fork/CLIENT.md §10), applied at once locally
	Command cmd = ActorCommand(CommandVerb::PrepareSpontaneousCast, actor, type, level);
	cmd.resref = ResRefFromPy(spell);
	cmd.text = replacementSpell.c_str();
	RunPlayerCommand(std::move(cmd));
	// set spellinfo to all known spells of desired type (the GUI's own list)
	std::vector<ResRef> data;
	actor->spellbook.SetCustomSpellInfo(data, ResRef(), 1 << type);
	SpellExtHeader spelldata {};
	int idx = actor->spellbook.FindSpellInfo(spelldata, replacementSpell, 1 << type);

	return PyLong_FromLong(idx - 1);
}

// --- 5e combat (core/Combat5e.h, fork/5e/README.md) ---------------------------------------

PyDoc_STRVAR(GemRB_GetCombat5e__doc,
	     "===== GetCombat5e =====\n\
\n\
**Prototype:** GemRB.GetCombat5e (globalID)\n\
\n\
**Description:** A creature's 5e combat state: a dict with 'BonusAction' and \n\
'Reaction' (True while unused this round), 'Concentration' (the spell, or ''), \n\
'Disengaged', 'Upcast' (the spell, or '') and 'UpcastLevels'. None when the game \n\
has no 5e action economy (5erules.2da ACTION_ECONOMY).\n\
\n\
**Return value:** dict or None");

static PyObject* GemRB_GetCombat5e(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	if (!Combat5e::Enabled()) Py_RETURN_NONE;
	PyObject* dict = PyDict_New();
	PyDict_SetItemString(dict, "BonusAction", Combat5e::HasBonusAction(*actor) ? Py_True : Py_False);
	PyDict_SetItemString(dict, "Reaction", Combat5e::HasReaction(*actor) ? Py_True : Py_False);
	PyDict_SetItemString(dict, "Disengaged", Combat5e::Disengaged(*actor) ? Py_True : Py_False);
	PyObject* text = PyString_FromResRef(actor->combat5e.concentration);
	PyDict_SetItemString(dict, "Concentration", text);
	Py_DECREF(text);
	text = PyString_FromResRef(actor->combat5e.upcastSpell);
	PyDict_SetItemString(dict, "Upcast", text);
	Py_DECREF(text);
	SetDictLong(dict, "UpcastLevels", actor->combat5e.upcastLevels);
	return dict;
}

PyDoc_STRVAR(GemRB_GetReactions5e__doc,
	     "===== GetReactions5e =====\n\
\n\
**Prototype:** GemRB.GetReactions5e (globalID)\n\
\n\
**Description:** The reactions a creature can take and its setting for each: \n\
a list of (key, setting) pairs, key '*OPPORT' (opportunity attacks) or a \n\
reaction spell it has; setting 0 always, 1 never, 2 ask.\n\
\n\
**Return value:** list");

static PyObject* GemRB_GetReactions5e(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	PyObject* list = PyList_New(0);
	if (!Combat5e::Enabled()) return list;
	std::vector<ResRef> keys;
	if (FifthEditionRules::Active().opportunityAttacks) keys.push_back(Combat5e::OpportunityAttack);
	for (const auto& entry : FifthEditionRules::Active().spells) {
		if (entry.second.action != FifthEditionRules::SpellRules::Action::Reaction) continue;
		if (actor->spellbook.KnowSpell(entry.first) || actor->spellbook.HaveSpell(entry.first, 0)) keys.push_back(entry.first);
	}
	// Deflect Attacks (5eclass.2da DEFLECT)
	for (const auto& entry : FifthEditionRules::Active().classes) {
		if (entry.second.deflectLevel > 0 && Features5e::ClassLevel(*actor, entry.first) >= entry.second.deflectLevel) {
			keys.push_back(Features5e::DeflectAttacks);
			break;
		}
	}
	for (const ResRef& key : keys) {
		PyObject* pair = Py_BuildValue("(Ni)", PyString_FromResRef(key), int(Combat5e::GetSetting(*actor, key)));
		PyList_Append(list, pair);
		Py_DECREF(pair);
	}
	return list;
}

PyDoc_STRVAR(GemRB_GetPool5e__doc,
	     "===== GetPool5e =====\n\
\n\
**Prototype:** GemRB.GetPool5e (globalID, pool)\n\
\n\
**Description:** A 5e class resource pool of the creature (5epools.2da: \n\
FOCUS, SORCERY): what is left and its size.\n\
\n\
**Return value:** (left, size); (0, 0) without it");

static PyObject* GemRB_GetPool5e(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PyObject* pool = nullptr;
	PARSE_ARGS(args, "iO", &globalID, &pool);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	const ResRef name = ResRefFromPy(pool);
	return Py_BuildValue("(ii)", Features5e::PoolLeft(*actor, name), Features5e::PoolMax(*actor, name));
}

PyDoc_STRVAR(GemRB_SetReaction5e__doc,
	     "===== SetReaction5e =====\n\
\n\
**Prototype:** GemRB.SetReaction5e (globalID, key, setting)\n\
\n\
**Description:** Sets a creature's setting for a reaction (see GetReactions5e): \n\
0 always, 1 never, 2 ask. A command.\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_SetReaction5e(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int setting;
	PyObject* key = nullptr;
	PARSE_ARGS(args, "iOi", &globalID, &key, &setting);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	Command cmd = ActorCommand(CommandVerb::ReactionSetting5e, actor, setting);
	cmd.text = ResRefFromPy(key).c_str();
	SubmitPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetReactionPrompts5e__doc,
	     "===== GetReactionPrompts5e =====\n\
\n\
**Prototype:** GemRB.GetReactionPrompts5e ()\n\
\n\
**Description:** The 5e reactions waiting for their player's answer (the game \n\
is paused): a list of dicts with 'ID', 'Actor' and 'Source' (global IDs), \n\
'ActorName', 'SourceName', 'Reaction' ('*OPPORT' or the spell) and \n\
'ReactionName'.\n\
\n\
**Return value:** list");

static PyObject* GemRB_GetReactionPrompts5e(PyObject* /*self*/, PyObject* /*args*/)
{
	PyObject* list = PyList_New(0);
	const Game* game = core->GetGame();
	if (!game) return list;
	for (const ReactionPrompt5e& prompt : game->reactionPrompts5e) {
		PyObject* dict = PyDict_New();
		SetDictLong(dict, "ID", long(prompt.id));
		SetDictLong(dict, "Actor", long(prompt.actor));
		SetDictLong(dict, "Source", long(prompt.source));
		PyObject* text = PyString_FromResRef(prompt.reaction);
		PyDict_SetItemString(dict, "Reaction", text);
		Py_DECREF(text);
		const Actor* actor = game->GetActorByGlobalID(prompt.actor);
		const Actor* source = game->GetActorByGlobalID(prompt.source);
		text = PyString_FromStringObj(actor ? actor->GetName() : String());
		PyDict_SetItemString(dict, "ActorName", text);
		Py_DECREF(text);
		text = PyString_FromStringObj(source ? source->GetName() : String());
		PyDict_SetItemString(dict, "SourceName", text);
		Py_DECREF(text);
		String name = u"Opportunity attack";
		if (prompt.reaction != Combat5e::OpportunityAttack) {
			const Spell* spl = gamedata->GetSpell(prompt.reaction, true);
			name = spl ? core->GetString(spl->SpellName) : StringFromUtf8(prompt.reaction.c_str());
			if (spl) gamedata->FreeSpell(spl, prompt.reaction, false);
		}
		text = PyString_FromStringObj(name);
		PyDict_SetItemString(dict, "ReactionName", text);
		Py_DECREF(text);
		PyList_Append(list, dict);
		Py_DECREF(dict);
	}
	return list;
}

PyDoc_STRVAR(GemRB_GetTurnBased5e__doc,
	     "===== GetTurnBased5e =====\n\
\n\
**Prototype:** GemRB.GetTurnBased5e ()\n\
\n\
**Description:** The 5e turn-based fight (core/TurnBased5e.h), for the initiative strip \n\
(TurnBased5e.py): None outside one; else a dictionary with Round, Suspended (a cutscene or \n\
dialogue holds it), Current (the global ID whose turn it is), Turn (the turn's serial, for \n\
EndTurn5e), PlayerTurn (a seat plays it), Seat (the seat commanding the current creature), \n\
Movement and Speed (feet left and the turn's total), ActionUsed, BonusUsed, ReactionUsed, \n\
TimeLeft (seconds of the host's turn timeout, -1 none) and Order: a list of dictionaries \n\
(ID, Name, Initiative, Party, Hostile, Current). Reads the game: a session client's copy.\n\
\n\
**Return value:** dictionary or None");

static PyObject* GemRB_GetTurnBased5e(PyObject* /*self*/, PyObject* /*args*/)
{
	const Game* game = core->GetGame();
	if (!game || !game->turnBased5e.active) Py_RETURN_NONE;
	const TurnBasedState5e& tb = game->turnBased5e;
	PyObject* dict = PyDict_New();
	SetDictLong(dict, "Round", long(tb.round));
	PyDict_SetItemString(dict, "Suspended", tb.suspended ? Py_True : Py_False);
	SetDictLong(dict, "Current", long(tb.Current()));
	SetDictLong(dict, "Turn", long(tb.turnSerial));
	PyDict_SetItemString(dict, "PlayerTurn", (tb.flags & TurnBasedState5e::PlayerTurn) ? Py_True : Py_False);
	const Actor* current = game->GetActorByGlobalID(tb.Current());
	SetDictLong(dict, "Seat", long(game->SeatOf(current)));
	SetDictLong(dict, "Movement", long(TurnBased5e::MovementLeftFeet(*game)));
	SetDictLong(dict, "Speed", long(tb.moveBudget / TurnBased5e::MoveUnits));
	PyDict_SetItemString(dict, "ActionUsed", (tb.flags & TurnBasedState5e::ActionUsed) ? Py_True : Py_False);
	const bool bonusUsed = current && current->combat5e.bonusRound == TurnBased5e::Round(*game);
	const bool reactionUsed = current && current->combat5e.reactionRound == TurnBased5e::Round(*game);
	PyDict_SetItemString(dict, "BonusUsed", bonusUsed ? Py_True : Py_False);
	PyDict_SetItemString(dict, "ReactionUsed", reactionUsed ? Py_True : Py_False);
	long timeLeft = -1;
	const uint32_t timeout = TurnBased5e::TimeoutTicks(*game);
	if (timeout && (tb.flags & TurnBasedState5e::PlayerTurn)) {
		// the turn's own ticks (a session client sees its start: paused time counts there)
		const uint32_t spent = core->GetPresentationClient() ? game->RealTime - std::min<uint32_t>(game->RealTime, tb.turnStart) : tb.turnTicks;
		timeLeft = long((timeout - std::min(timeout, spent)) / std::max(1u, core->Time.defaultTicksPerSec));
	}
	SetDictLong(dict, "TimeLeft", timeLeft);
	PyObject* order = PyList_New(0);
	for (const TurnCombatant5e& c : tb.order) {
		PyObject* entry = PyDict_New();
		SetDictLong(entry, "ID", long(c.id));
		SetDictLong(entry, "Initiative", long(c.initiative));
		const Actor* actor = game->GetActorByGlobalID(c.id);
		PyObject* name = PyString_FromStringObj(actor ? actor->GetName() : String());
		PyDict_SetItemString(entry, "Name", name);
		Py_DECREF(name);
		PyDict_SetItemString(entry, "Party", actor && actor->InParty ? Py_True : Py_False);
		PyDict_SetItemString(entry, "Hostile", actor && actor->GetStat(IE_EA) > EA_EVILCUTOFF ? Py_True : Py_False);
		PyDict_SetItemString(entry, "Current", c.id == tb.Current() ? Py_True : Py_False);
		PyList_Append(order, entry);
		Py_DECREF(entry);
	}
	PyDict_SetItemString(dict, "Order", order);
	Py_DECREF(order);
	return dict;
}

PyDoc_STRVAR(GemRB_EndTurn5e__doc,
	     "===== EndTurn5e =====\n\
\n\
**Prototype:** GemRB.EndTurn5e ()\n\
\n\
**Description:** Ends the current turn of a 5e turn-based fight, if it is a party member's \n\
that this machine's seat commands (the EndTurn5e command, checked again where it applies).\n\
\n\
**Return value:** True if the command was sent");

static PyObject* GemRB_EndTurn5e(PyObject* /*self*/, PyObject* /*args*/)
{
	Game* game = core->GetGame();
	if (!game || !game->turnBased5e.active) Py_RETURN_FALSE;
	const TurnBasedState5e& tb = game->turnBased5e;
	const Actor* actor = game->GetActorByGlobalID(tb.Current());
	if (!actor || !actor->InParty || !(tb.flags & TurnBasedState5e::PlayerTurn)) Py_RETURN_FALSE;
	// this machine's seat: a session client's is its views' (sessionSeat; its command queue's localSeat stays 0,
	// the client's commands get their seat from the link), else the local queue's
	const CommandQueue& queue = game->GetCommandQueue();
	const uint8_t mySeat = queue.sessionSeats ? queue.sessionSeat : queue.localSeat;
	if (game->SeatOf(actor) != mySeat) Py_RETURN_FALSE;
	SubmitPlayerCommand(ActorCommand(CommandVerb::EndTurn5e, actor, int32_t(tb.turnSerial)));
	Py_RETURN_TRUE;
}

PyDoc_STRVAR(GemRB_AnswerReaction5e__doc,
	     "===== AnswerReaction5e =====\n\
\n\
**Prototype:** GemRB.AnswerReaction5e (promptID, actorGlobalID, take)\n\
\n\
**Description:** Answers a 5e reaction prompt (GetReactionPrompts5e): take the \n\
reaction or not. The game goes on once every prompt is answered. A command.\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_AnswerReaction5e(PyObject* /*self*/, PyObject* args)
{
	int promptID;
	int globalID;
	int take;
	PARSE_ARGS(args, "iii", &promptID, &globalID, &take);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	SubmitPlayerCommand(ActorCommand(CommandVerb::Reaction5e, actor, promptID, take ? 1 : 0));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_Disengage5e__doc,
	     "===== Disengage5e =====\n\
\n\
**Prototype:** GemRB.Disengage5e (globalID)\n\
\n\
**Description:** The creature takes the 5e Disengage action: leaving reach \n\
provokes no opportunity attacks this round, and its attacks are spent. A command.\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_Disengage5e(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	SubmitPlayerCommand(ActorCommand(CommandVerb::Disengage5e, actor));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetFeatureChoices5e__doc,
	     "===== GetFeatureChoices5e =====\n\
\n\
**Prototype:** GemRB.GetFeatureChoices5e (globalID)\n\
\n\
**Description:** The class feature choices the creature has left to make on \n\
the level-up screen (5epicks.2da, 5echoice.2da: Eldritch Invocations, \n\
Metamagic, a patron): a list of dicts with 'Group', 'Pending' (how many) and \n\
'Options', a list of (resref, name, description) it may take now.\n\
\n\
**Return value:** list");

static PyObject* GemRB_GetFeatureChoices5e(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	PyObject* list = PyList_New(0);
	for (const auto& choice : Features5e::FeatureChoices(*actor)) {
		PyObject* dict = PyDict_New();
		PyObject* text = PyString_FromStringObj(StringFromUtf8(choice.group.c_str()));
		PyDict_SetItemString(dict, "Group", text);
		Py_DECREF(text);
		SetDictLong(dict, "Pending", choice.pending);
		PyObject* options = PyList_New(0);
		for (const ResRef& option : choice.options) {
			String name = StringFromUtf8(option.c_str());
			String description;
			const Spell* spl = gamedata->GetSpell(option, true);
			if (spl) {
				if (spl->SpellName != ieStrRef::INVALID) name = core->GetString(spl->SpellName);
				if (spl->SpellDesc != ieStrRef::INVALID) description = core->GetString(spl->SpellDesc);
				gamedata->FreeSpell(spl, option, false);
			}
			PyObject* entry = Py_BuildValue("(NNN)", PyString_FromResRef(option), PyString_FromStringObj(name), PyString_FromStringObj(description));
			PyList_Append(options, entry);
			Py_DECREF(entry);
		}
		PyDict_SetItemString(dict, "Options", options);
		Py_DECREF(options);
		PyList_Append(list, dict);
		Py_DECREF(dict);
	}
	return list;
}

PyDoc_STRVAR(GemRB_ChooseFeature5e__doc,
	     "===== ChooseFeature5e =====\n\
\n\
**Prototype:** GemRB.ChooseFeature5e (globalID, option)\n\
\n\
**Description:** The creature takes a class feature option (one of \n\
GetFeatureChoices5e's). A command: the server checks the choice again.\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_ChooseFeature5e(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PyObject* option = nullptr;
	PARSE_ARGS(args, "iO", &globalID, &option);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	Command cmd = ActorCommand(CommandVerb::ChooseFeature5e, actor);
	cmd.text = ResRefFromPy(option).c_str();
	SubmitPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_RollAbilities5e__doc,
	     "===== RollAbilities5e =====\n\
\n\
**Prototype:** GemRB.RollAbilities5e (race, class, kit)\n\
\n\
**Description:** GUICG4's roll made by the game (single player and \n\
pre-generated characters, fork/5e/README.md): with the simulation's dice, \n\
logged so that a pre-generated character can record it.\n\
\n\
**Return value:** a tuple (scores, strExtra, total)");

static PyObject* GemRB_RollAbilities5e(PyObject* /*self*/, PyObject* args)
{
	PyObject* race = nullptr;
	PyObject* cls = nullptr;
	int kit = 0;
	PARSE_ARGS(args, "UUi", &race, &cls, &kit);
	Chargen5e::LoggedRoll roll;
	std::string why;
	if (!Chargen5e::RollAbilities(MBStringFromString(PyString_AsStringObj(race)), MBStringFromString(PyString_AsStringObj(cls)), kit, roll, &why)) {
		return RuntimeError(why);
	}
	const auto& a = roll.scores;
	return Py_BuildValue("((iiiiii)ii)", a[0], a[1], a[2], a[3], a[4], a[5], roll.strExtra, roll.total);
}

PyDoc_STRVAR(GemRB_GetBackgrounds5e__doc,
	     "===== GetBackgrounds5e =====\n\
\n\
**Prototype:** GemRB.GetBackgrounds5e ()\n\
\n\
**Description:** The 5e backgrounds of character generation (5eback.2da): \n\
a list of dicts with 'Name' (the row), 'Title', 'Description', 'Abilities' \n\
(three ability indices, 0 STR .. 5 CHA), 'Feat' (the origin feat's spell), \n\
'FeatName' and 'Skills'. Empty without the tables.\n\
\n\
**Return value:** list");

static PyObject* GemRB_GetBackgrounds5e(PyObject* /*self*/, PyObject* /*args*/)
{
	PyObject* list = PyList_New(0);
	for (const auto& background : FifthEditionRules::Active().backgrounds) {
		PyObject* dict = PyDict_New();
		auto setText = [&](const char* key, const String& text) {
			PyObject* value = PyString_FromStringObj(text);
			PyDict_SetItemString(dict, key, value);
			Py_DECREF(value);
		};
		setText("Name", StringFromUtf8(background.name.c_str()));
		setText("Title", background.nameRef != ieStrRef(-1) ? core->GetString(background.nameRef) : StringFromUtf8(background.name.c_str()));
		setText("Description", background.descRef != ieStrRef(-1) ? core->GetString(background.descRef) : String());
		PyObject* abilities = Py_BuildValue("(iii)", background.abilities[0], background.abilities[1], background.abilities[2]);
		PyDict_SetItemString(dict, "Abilities", abilities);
		Py_DECREF(abilities);
		PyObject* feat = PyString_FromResRef(background.feat);
		PyDict_SetItemString(dict, "Feat", feat);
		Py_DECREF(feat);
		String featName = StringFromUtf8(background.feat.c_str());
		if (!background.feat.IsEmpty()) {
			if (const Spell* spl = gamedata->GetSpell(background.feat, true)) {
				if (spl->SpellName != ieStrRef::INVALID) featName = core->GetString(spl->SpellName);
				gamedata->FreeSpell(spl, background.feat, false);
			}
		}
		setText("FeatName", featName);
		std::string skills;
		for (const std::string& skill : background.skills) {
			skills += (skills.empty() ? "" : ", ") + skill;
		}
		setText("Skills", StringFromUtf8(skills.c_str()));
		PyList_Append(list, dict);
		Py_DECREF(dict);
	}
	return list;
}

PyDoc_STRVAR(GemRB_CheckBackground5e__doc,
	     "===== CheckBackground5e =====\n\
\n\
**Prototype:** GemRB.CheckBackground5e (choice, base)\n\
\n\
**Description:** Whether a background choice ('NAME:s,d,c,i,w,ch', the \n\
'Background5e' token) is allowed for these base scores (a 6-tuple, before \n\
the increases): its three abilities only, +2/+1 or +1/+1/+1, none over the cap.\n\
\n\
**Return value:** '' when it is, else why not");

static PyObject* GemRB_CheckBackground5e(PyObject* /*self*/, PyObject* args)
{
	PyObject* text = nullptr;
	std::array<int, 6> base {};
	PARSE_ARGS(args, "U(iiiiii)", &text, &base[0], &base[1], &base[2], &base[3], &base[4], &base[5]);
	Chargen5e::Choice choice;
	std::string why;
	const FifthEditionRules& rules = FifthEditionRules::Active();
	if (Chargen5e::ParseChoice(MBStringFromString(PyString_AsStringObj(text)), choice, &why)) {
		const FifthEditionRules::Background* background = rules.GetBackground(choice.background);
		if (!background) {
			why = "no such background";
		} else {
			Chargen5e::CheckBackgroundIncreases(*background, base, choice.increases, rules.abilityCap, &why);
		}
	}
	return PyString_FromStringObj(StringFromUtf8(why.c_str()));
}

PyDoc_STRVAR(GemRB_ApplyBackground5e__doc,
	     "===== ApplyBackground5e =====\n\
\n\
**Prototype:** GemRB.ApplyBackground5e (slot, choice)\n\
\n\
**Description:** Single player character generation: gives the party slot's \n\
new character its background (its marker and origin feat; the increases are \n\
already in its scores). A session's server does this itself.\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_ApplyBackground5e(PyObject* /*self*/, PyObject* args)
{
	int slot = 0;
	PyObject* text = nullptr;
	PARSE_ARGS(args, "iU", &slot, &text);
	GET_GAME();
	Actor* actor = game->FindPC(unsigned(slot));
	if (!actor) return RuntimeError("Actor not found!\n");
	Chargen5e::Choice choice;
	std::string why;
	if (!Chargen5e::ParseChoice(MBStringFromString(PyString_AsStringObj(text)), choice, &why)) return RuntimeError(why);
	if (choice.background.empty()) Py_RETURN_NONE;
	const FifthEditionRules::Background* background = FifthEditionRules::Active().GetBackground(choice.background);
	if (!background) return RuntimeError("no such background");
	Chargen5e::ApplyBackground(*actor, *background);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SavePregenerated5e__doc,
	     "===== SavePregenerated5e =====\n\
\n\
**Prototype:** GemRB.SavePregenerated5e (slot, name, class, choice)\n\
\n\
**Description:** Pre-generate character: writes the party slot's new level 1 \n\
character to characters/<name>.chr with the record of how it was made (the \n\
ability score method, the game's roll, the background, the rules), which a \n\
game checks when the character is imported (fork/5e/README.md).\n\
\n\
**Return value:** '' when saved, else why not");

static PyObject* GemRB_SavePregenerated5e(PyObject* /*self*/, PyObject* args)
{
	int slot = 0;
	PyObject* name = nullptr;
	PyObject* cls = nullptr;
	PyObject* text = nullptr;
	PARSE_ARGS(args, "iUUU", &slot, &name, &cls, &text);
	GET_GAME();
	const Actor* actor = game->FindPC(unsigned(slot));
	if (!actor) return RuntimeError("Actor not found!\n");
	std::string why;
	Chargen5e::Choice choice;
	Chargen5e::Record record;
	if (Chargen5e::ParseChoice(MBStringFromString(PyString_AsStringObj(text)), choice, &why) &&
	    Chargen5e::MakeRecord(*actor, MBStringFromString(PyString_AsStringObj(cls)), choice, record, &why)) {
		std::vector<uint8_t> bytes;
		if (Chargen5e::SavePregenerated(*actor, MBStringFromString(PyString_AsStringObj(name)), record, &why, &bytes) && core->GetPresentationClient() &&
		    SessionAssets::CheckCharacterFile(bytes.data(), bytes.size(), nullptr)) {
			// a session's client (the Valhalla lobby): one of the player's own files from now on, which an
			// import sends to the server (SessionCharacterFiles, CharacterAsset), as a picked file
			Picked().characters[SessionAssets::CharacterFileName(bytes)] = std::move(bytes);
		}
	}
	return PyString_FromStringObj(StringFromUtf8(why.c_str()));
}

PyDoc_STRVAR(GemRB_CheckImport5e__doc,
	     "===== CheckImport5e =====\n\
\n\
**Prototype:** GemRB.CheckImport5e (name)\n\
\n\
**Description:** Whether this game takes the character file \n\
characters/<name>.chr (single player import; a session's server checks its \n\
own): with the 5e tables, a pre-generated character whose record matches the \n\
game's ability score method and rules.\n\
\n\
**Return value:** '' when it does, else why not");

static PyObject* GemRB_CheckImport5e(PyObject* /*self*/, PyObject* args)
{
	PyObject* name = nullptr;
	PARSE_ARGS(args, "U", &name);
	std::string why;
	if (FifthEditionRules::Active().loaded) {
		SessionCharGen::Description file;
		if (SessionCharGen::ReadCharacterFile(MBStringFromString(PyString_AsStringObj(name)), file, &why, nullptr, true)) {
			SessionCharGen::ValidateImport5e(file, &why);
		}
	}
	return PyString_FromStringObj(StringFromUtf8(why.c_str()));
}

PyDoc_STRVAR(GemRB_Upcast5e__doc,
	     "===== Upcast5e =====\n\
\n\
**Prototype:** GemRB.Upcast5e (globalID, slotSpell, type, slotLevel, spell, spellLevel)\n\
\n\
**Description:** 5e upcasting: spends the ready memorisation slotSpell of book \n\
type at level slotLevel (0-based) so that the next cast of the known spell (of \n\
the lower spellLevel) is upcast; then cast spell without depleting it, as after \n\
PrepareSpontaneousCast.\n\
\n\
**Return value:** the spell's index in the spell info list (as PrepareSpontaneousCast), -1 if refused");

static PyObject* GemRB_Upcast5e(PyObject* /*self*/, PyObject* args)
{
	int globalID, type, slotLevel, spellLevel;
	PyObject* slotSpell = nullptr;
	PyObject* spell = nullptr;
	PARSE_ARGS(args, "iOiiOi", &globalID, &slotSpell, &type, &slotLevel, &spell, &spellLevel);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	const ResRef spellRef = ResRefFromPy(spell);
	Command cmd = ActorCommand(CommandVerb::Upcast5e, actor, type, slotLevel, spellLevel);
	cmd.resref = ResRefFromPy(slotSpell);
	cmd.text = spellRef.c_str();
	if (!RunPlayerCommand(std::move(cmd))) return PyLong_FromLong(-1);
	std::vector<ResRef> data;
	actor->spellbook.SetCustomSpellInfo(data, ResRef(), 1 << type);
	SpellExtHeader spelldata {};
	int idx = actor->spellbook.FindSpellInfo(spelldata, spellRef, 1 << type);
	return PyLong_FromLong(idx - 1);
}

PyDoc_STRVAR(GemRB_Prepare5e__doc,
	     "===== Prepare5e =====\n\
\n\
**Prototype:** GemRB.Prepare5e (globalID, type, level, spell, prepare)\n\
\n\
**Description:** 5e free preparation (FREE_PREPARATION): prepares (prepare 1) \n\
or unprepares (0) spell at level (0-based) of the character's book type. \n\
Costs no slot and needs no rest. A command (Prepare5e), checked on the server.\n\
\n\
**Return value:** 1 if done (in a session: if it would be), 0 if refused");

static PyObject* GemRB_Prepare5e(PyObject* /*self*/, PyObject* args)
{
	int globalID, type, level, prepare;
	PyObject* spell = nullptr;
	PARSE_ARGS(args, "iiiOi", &globalID, &type, &level, &spell, &prepare);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	Command cmd = ActorCommand(CommandVerb::Prepare5e, actor, type, level, prepare ? 1 : 0);
	cmd.resref = ResRefFromPy(spell);
	return PyLong_FromLong(RunPlayerCommand(std::move(cmd)) > 0 ? 1 : 0);
}

PyDoc_STRVAR(GemRB_GetSlotPool5e__doc,
	     "===== GetSlotPool5e =====\n\
\n\
**Prototype:** GemRB.GetSlotPool5e (globalID, type, level)\n\
\n\
**Description:** 5e free preparation: the slots of a level (0-based) of the \n\
character's book type. None unless the book prepares freely (FREE_PREPARATION: \n\
a party member's wizard or priest book that isn't spontaneous).\n\
\n\
**Return value:** (ready, total, prepared): ready slots, all slots (the most \n\
spells it can prepare), spells prepared at that level");

static PyObject* GemRB_GetSlotPool5e(PyObject* /*self*/, PyObject* args)
{
	int globalID, type, level;
	PARSE_ARGS(args, "iii", &globalID, &type, &level);
	GET_GAME();
	GET_ACTOR_GLOBAL();
	const Spellbook& book = actor->spellbook;
	if (type < 0 || type >= book.GetTypes() || level < 0 || !book.FreePrepared(type)) Py_RETURN_NONE;
	if (unsigned(level) >= book.GetSpellLevelCount(type)) return Py_BuildValue("(iii)", 0, 0, 0);
	return Py_BuildValue("(iii)", book.ReadyCharges(type, unsigned(level)), book.SlotTotal(type, unsigned(level)),
			     int(book.GetMemorizedSpellsCount(type, unsigned(level), false)));
}

PyDoc_STRVAR(GemRB_GetGameOptions5e__doc,
	     "===== GetGameOptions5e =====\n\
\n\
**Prototype:** GemRB.GetGameOptions5e ([defaults])\n\
\n\
**Description:** The 5e host options (rules-spec 7b): a dict of option name \n\
(5erules.2da row) to value: the game's, or with defaults (or without a game) \n\
the tables'. None without 5erules.2da.\n\
\n\
**Return value:** dict or None");

static PyObject* GemRB_GetGameOptions5e(PyObject* /*self*/, PyObject* args)
{
	int defaults = 0;
	PARSE_ARGS(args, "|i", &defaults);
	const Game* game = core->GetGame();
	FifthEditionRules loaded;
	const FifthEditionRules* rules = game ? &game->rules5e : nullptr;
	if (!rules || defaults) {
		loaded = FifthEditionRules::Load();
		rules = &loaded;
	}
	if (!rules->loaded) Py_RETURN_NONE;
	const FifthEditionRules::HostOptions options = (game && !defaults) ? game->options5e : rules->GetHostOptions();
	PyObject* dict = PyDict_New();
	for (const std::string& name : FifthEditionRules::HostOptions::Names()) {
		int value = 0;
		options.Get(name, value);
		SetDictLong(dict, name.c_str(), value);
	}
	return dict;
}

PyDoc_STRVAR(GemRB_SetGameOption5e__doc,
	     "===== SetGameOption5e =====\n\
\n\
**Prototype:** GemRB.SetGameOption5e (name, value[, local])\n\
\n\
**Description:** The host sets a 5e game option of the running game (see \n\
GetGameOptions5e). A command; other seats' are refused. With local 1 (a \n\
pre-generated character's scratch game, also in a session's client) the option \n\
is set on this machine's game only, never sent.\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_SetGameOption5e(PyObject* /*self*/, PyObject* args)
{
	const char* name = nullptr;
	int value = 0;
	int local = 0;
	PARSE_ARGS(args, "si|i", &name, &value, &local);
	GET_GAME();
	FifthEditionRules::HostOptions check;
	if (!check.Set(name, value)) return RuntimeError("unknown 5e game option or value");
	Command cmd(CommandVerb::GameOption5e);
	cmd.text = name;
	cmd.ints[0] = value;
	if (local) {
		cmd.seat = game->GetCommandQueue().hostSeat;
		ApplyCommand(*game, cmd);
		Py_RETURN_NONE;
	}
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SpellCast__doc,
	     "===== SpellCast =====\n\
\n\
**Prototype:** GemRB.SpellCast (PartyID, Type, Spell[, ResRef])\n\
\n\
**Description:** Makes PartyID cast a spell of Type. This handles targeting \n\
and executes the appropriate scripting command.\n\
\n\
**Parameters:**\n\
  * PartyID - player character's index in the party\n\
  * Type    - switch between casting modes:\n\
    * spell(book) type bitfield (1-mage, 2-priest, 4-innate and iwd2 versions)\n\
    * -1: don't cast, but reinit the GUI spell list\n\
    * -2: cast from a quickspell slot\n\
    * -3: cast directly, does not require the spell to be memorized\n\
  * Spell   - spell's index in the memorised list\n\
  * ResRef  - (optional) spell resref for type -3 casts\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [UseItem](UseItem.md)\n\
");

static PyObject* GemRB_SpellCast(PyObject* /*self*/, PyObject* args)
{
	unsigned int globalID;
	int type;
	unsigned int spell;
	const char* resRef = nullptr;
	PARSE_ARGS(args, "iii|s", &globalID, &type, &spell, &resRef);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	//don't cast anything, just reinit the spell list
	if (type == -1) {
		actor->spellbook.ClearSpellInfo();
		Py_RETURN_NONE;
	}

	SpellExtHeader spelldata {};
	std::vector<ResRef> data;
	if (type == -3) {
		data.push_back(ResRef(resRef));
		actor->spellbook.SetCustomSpellInfo(data, ResRef(), 0);
		actor->spellbook.GetSpellInfo(spelldata, 255, 0);
	} else if (type == -2) {
		//resolve quick spell slot
		if (!actor->PCStats) {
			//no quick slots for this actor, is this an error?
			//return RuntimeError( "Actor has no quickslots!\n" );
			Py_RETURN_NONE;
		}
		actor->spellbook.FindSpellInfo(spelldata, actor->PCStats->QuickSpells[spell], actor->PCStats->QuickSpellBookType[spell]);
		if (spelldata.Target == TARGET_INVALID) {
			// empty quickspell slot, don't complain
			Py_RETURN_NONE;
		}
	} else {
		ieDword ActionLevel = core->GetDictionary().Get("ActionLevel", 0);
		if (ActionLevel == 5) { // UAW_ALLMAGE
			// get the right spell, since the lookup below only checks the memorized list
			actor->spellbook.SetCustomSpellInfo(data, ResRef(), type);
		}
		actor->spellbook.GetSpellInfo(spelldata, type, spell);
	}

	Log(MESSAGE, "GUIScript", "Cast spell: {}", spelldata.spellName);
	Log(MESSAGE, "GUIScript", "Slot: {}", spelldata.slot);
	Log(MESSAGE, "GUIScript", "Type: {} ({} vs {})", spelldata.type, 1 << spelldata.type, type);
	//cannot make this const, because it will be freed
	String tmp = core->GetString(spelldata.strref);
	Log(MESSAGE, "GUIScript", "Spellname: {}", fmt::WideToChar { tmp });
	Log(MESSAGE, "GUIScript", "Target: {}", spelldata.Target);
	Log(MESSAGE, "GUIScript", "Range: {}", spelldata.Range);
	if (type > 0 && !((1 << spelldata.type) & type)) {
		return RuntimeError("Wrong type of spell!");
	}

	GET_GAMECONTROL();

	switch (spelldata.Target) {
		case TARGET_SELF:
			gc->SetupCasting(spelldata.spellName, spelldata.type, spelldata.level, spelldata.slot, GA_NO_DEAD, spelldata.TargetNumber);
			gc->TryToCast(actor, actor);
			break;
		case TARGET_NONE:
			//reset the cursor
			gc->ResetTargetMode();
			//this is always instant casting without spending the spell
			{
				Command cmd = ActorCommand(CommandVerb::ApplySpell, actor);
				cmd.resref = spelldata.spellName;
				SubmitPlayerCommand(std::move(cmd));
			}
			break;
		case TARGET_AREA:
			gc->SetupCasting(spelldata.spellName, spelldata.type, spelldata.level, spelldata.slot, GA_POINT | GA_NO_DEAD, spelldata.TargetNumber);
			break;
		case TARGET_CREA:
			gc->SetupCasting(spelldata.spellName, spelldata.type, spelldata.level, spelldata.slot, GA_NO_DEAD, spelldata.TargetNumber);
			break;
		case TARGET_DEAD:
			gc->SetupCasting(spelldata.spellName, spelldata.type, spelldata.level, spelldata.slot, 0, spelldata.TargetNumber);
			break;
		case TARGET_INV:
			//bring up inventory in the end???
			//break;
		default:
			Log(ERROR, "GUIScript", "Unhandled target type: {}", spelldata.Target);
			break;
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_ApplySpell__doc,
	     "===== ApplySpell =====\n\
\n\
**Prototype:** GemRB.ApplySpell (globalID, resref[, casterID])\n\
\n\
**Description:** Applies a spell on the actor. \n\
This function can be used to add abilities that are stored as spells \n\
(eg. innates).\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * resref   - spell resource reference\n\
  * casterID - global id of the desired caster or the index in the party\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [SpellCast](SpellCast.md), [ApplyEffect](ApplyEffect.md), [CountEffects](CountEffects.md)\n\
");

static PyObject* GemRB_ApplySpell(PyObject* /*self*/, PyObject* args)
{
	int globalID, casterID = 0;
	PyObject* spell = nullptr;
	PARSE_ARGS(args, "iO|i", &globalID, &spell, &casterID);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	Actor* caster = nullptr;
	const Map* map = game->GetCurrentArea();
	if (casterID < 1000) {
		caster = game->FindPC(casterID);
	} else if (map) {
		caster = map->GetActorByGlobalID(casterID);
	}
	if (!caster) caster = game->GetActorByGlobalID(casterID);
	if (!caster) caster = actor;

	const ResRef spellRef = ResRefFromPy(spell);
	// a temple's cure is a store command, so a client's purchase reaches the server (fork/CLIENT.md §11)
	if (const Store* store = core->GetCurrentStore()) {
		for (size_t i = 0; i < store->cures.size(); ++i) {
			if (!store->cures[i] || store->cures[i]->CureResRef != spellRef) continue;
			Command cure = ActorCommand(CommandVerb::StoreItem, actor, int32_t(i), caster->GetGlobalID() == store->GetOwnerID() ? 1 : 0, 0, 3);
			cure.resref = store->Name;
			RunPlayerCommand(std::move(cure));
			Py_RETURN_NONE;
		}
	}
	// a command: class abilities and HLAs of a client's level-up reach the server
	Command cmd = ActorCommand(CommandVerb::ApplySpell, actor);
	cmd.resref = spellRef;
	if (caster != actor) cmd.target = caster->GetGlobalID();
	RunPlayerCommand(std::move(cmd));

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_UseItem__doc,
	     "===== UseItem =====\n\
\n\
**Prototype:** GemRB.UseItem (globalID, Slot, header[,forcetarget])\n\
\n\
**Description:** Makes the actor try to use an item. \n\
If slot is non-negative, then header is the header of the item in the 'slot'. \n\
If slot is -1, then header is the index of the item functionality in the use item list. \n\
If slot is -2, then header is the quickslot index. \n\
This handles targeting and executes the appropriate scripting command.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * Slot     - item's inventory slot\n\
  * header   - item index from the SetupEquipmentIcons list, an item may have multiple entries, because of multiple features\n\
  * forcetarget - overrides Target number if set\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [CanUseItemType](CanUseItemType.md), [SpellCast](SpellCast.md), [Window_SetupEquipmentIcons](Window_SetupEquipmentIcons.md)\n\
");

static PyObject* GemRB_UseItem(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int slot;
	int header;
	int forcetarget = -1; //some crappy scrolls don't target self correctly!
	PARSE_ARGS(args, "iii|i", &globalID, &slot, &header, &forcetarget);

	GET_GAME();
	GET_GAMECONTROL();
	GET_ACTOR_GLOBAL();

	std::vector<ItemExtHeader> itemData(1);
	ItemExtHeader itemdata;
	int flags = 0;

	switch (slot) {
		case -1:
			//some equipment
			actor->inventory.GetEquipmentInfo(itemData, header, 1);
			itemdata = itemData[0];
			break;
		case -2:
			//quickslot
			actor->GetItemSlotInfo(&itemdata, header, -1);
			if (!itemdata.Charges) {
				Log(MESSAGE, "GUIScript", "QuickItem has no charges.");
				Py_RETURN_NONE;
			}
			break;
		default:
			//any normal slot
			actor->GetItemSlotInfo(&itemdata, core->QuerySlot(slot), header);
			flags = UI_SILENT;
			break;
	}

	if (forcetarget == -1) {
		forcetarget = itemdata.Target;
	}

	//is there any better check for a non existent item?
	if (itemdata.itemName.IsEmpty()) {
		Log(WARNING, "GUIScript", "Empty slot used?");
		Py_RETURN_NONE;
	}

	/// remove this after projectile is done
	Log(MESSAGE, "GUIScript", "Use item: {}", itemdata.itemName);
	Log(MESSAGE, "GUIScript", "Extended header: {}", itemdata.headerindex);
	Log(MESSAGE, "GUIScript", "Attacktype: {}", itemdata.AttackType);
	Log(MESSAGE, "GUIScript", "Range: {}", itemdata.Range);
	Log(MESSAGE, "GUIScript", "Target: {}", forcetarget);
	Log(MESSAGE, "GUIScript", "Projectile: {}", itemdata.ProjectileAnimation);
	int count = 1;
	switch (forcetarget) {
		case TARGET_SELF:
			if (core->HasFeature(GFFlags::TEAM_MOVEMENT)) count += 1000; // pst inventory workaround to avoid another parameter
			gc->SetupItemUse(itemdata.slot, itemdata.headerindex, GA_NO_DEAD, count);
			gc->TryToCast(actor, actor);
			break;
		case TARGET_NONE:
			gc->ResetTargetMode();
			SubmitPlayerCommand(ActorCommand(CommandVerb::UseItem, actor, int32_t(itemdata.slot), int32_t(itemdata.headerindex), flags));
			break;
		case TARGET_AREA:
			gc->SetupItemUse(itemdata.slot, itemdata.headerindex, GA_POINT | GA_NO_DEAD, itemdata.TargetNumber);
			break;
		case TARGET_CREA:
			gc->SetupItemUse(itemdata.slot, itemdata.headerindex, GA_NO_DEAD, itemdata.TargetNumber);
			break;
		case TARGET_DEAD:
			gc->SetupItemUse(itemdata.slot, itemdata.headerindex, 0, itemdata.TargetNumber);
			break;
		default:
			Log(ERROR, "GUIScript", "Unhandled target type!");
			break;
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetGamma__doc,
	     "===== SetGamma =====\n\
\n\
**Prototype:** GemRB.SetGamma (brightness, contrast)\n\
\n\
**Description:** Adjusts brightness and contrast.\n\
\n\
**Parameters:**\n\
  * brightness - value must be 0 ... 40\n\
  * contrast   - value must be 0 ... 5\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [SetFullScreen](SetFullScreen.md)\n\
");

static PyObject* GemRB_SetGamma(PyObject* /*self*/, PyObject* args)
{
	int brightness, contrast;

	if (!PyArg_ParseTuple(args, "ii", &brightness, &contrast)) {
		return nullptr;
	}
	if (brightness < 0 || brightness > 40) {
		return RuntimeError("Brightness must be 0-40");
	}
	if (contrast < 0 || contrast > 5) {
		return RuntimeError("Contrast must be 0-5");
	}
	VideoDriver->SetGamma(brightness, contrast);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetMouseScrollSpeed__doc,
	     "===== SetMouseScrollSpeed =====\n\
\n\
**Prototype:** GemRB.SetMouseScrollSpeed (speed)\n\
\n\
**Description:** Adjusts the mouse scroll speed.\n\
\n\
**Parameters:**\n\
  * speed - defaults between 30 and 50\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [UpdateTooltipDelay](UpdateTooltipDelay.md)");

static PyObject* GemRB_SetMouseScrollSpeed(PyObject* /*self*/, PyObject* args)
{
	int mouseSpeed;
	PARSE_ARGS(args, "i", &mouseSpeed);
	core->SetMouseScrollSpeed(mouseSpeed);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_UpdateTooltipDelay__doc,
	     "===== UpdateTooltipDelay =====\n\
\n\
**Prototype:** GemRB.UpdateTooltipDelay (time)\n\
\n\
**Description:** Updates the tooltip delay as set by \"Tooltips\" in slider steps.\n\
\n\
\n\
**See also:** [View_SetTooltip](View_SetTooltip.md), [SetMouseScrollSpeed](SetMouseScrollSpeed.md)\n\
");

static PyObject* GemRB_UpdateTooltipDelay(PyObject* /*self*/, PyObject* /*args*/)
{
	core->ApplyTooltipDelay();
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetFullScreen__doc,
	     "===== SetFullScreen =====\n\
\n\
**Prototype:** GemRB.SetFullScreen (flag)\n\
\n\
**Description:** Adjusts fullscreen mode.\n\
\n\
**Parameters:**\n\
  * flag:\n\
    * -1 -  toggle fullscreen mode\n\
    * 0 - set windowed mode\n\
    * 1 - set fullscreen mode\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [SetGamma](SetGamma.md)\n\
");

static PyObject* GemRB_SetFullScreen(PyObject* /*self*/, PyObject* args)
{
	int fullscreen;
	PARSE_ARGS(args, "i", &fullscreen);
	VideoDriver->SetFullscreenMode(fullscreen);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_RunRestScripts__doc,
	     "===== RunRestScripts =====\n\
\n\
**Prototype:** GemRB.RunRestScripts ()\n\
\n\
**Description:** Executes the party pre-rest scripts if any.\n\
\n\
**Return value:** bool, true if a dream script ran Rest or RestParty.\n\
");

static PyObject* GemRB_RunRestScripts(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();
	Command cmd(CommandVerb::Rest);
	cmd.ints[3] = 1; // the dream scripts
	return PyLong_FromLong(RunPlayerCommand(std::move(cmd)));
}

PyDoc_STRVAR(GemRB_RestParty__doc,
	     "===== RestParty =====\n\
\n\
**Prototype:** GemRB.RestParty (flags, movie, hp)\n\
\n\
**Description:** Makes the party rest. It is possible to check various \n\
things that may forbid resting (hostile creatures, area flags, party \n\
scattered). It is possible to play a movie or dream too.\n\
\n\
**Parameters:**\n\
  * flags - which checks to run?\n\
  * movie - a number, see restmov.2da\n\
  * hp    - hit points healed, 0 means full healing\n\
\n\
**Return value:** dict\n\
  * Error: True if resting was prevented by one of the checks\n\
  * ErrorMsg: a strref with a reason for the error\n\
  * Cutscene: True if a cutscene needs to run\n\
");

static PyObject* GemRB_RestParty(PyObject* /*self*/, PyObject* args)
{
	int flags;
	int dream, hp;
	PARSE_ARGS(args, "iii", &flags, &dream, &hp);
	GET_GAME();

	// check if resting is possible and if not, return the reason, otherwise rest
	// Error feedback is eventually handled this way:
	// - resting outside: popup an error window with the reason in pst, print it to message window elsewhere
	// - resting in inns: popup a GUISTORE error window with the reason
	PyObject* dict = PyDict_New();
	ieStrRef err = ieStrRef::INVALID;
	// the same check the command runs: the reason is only shown here
	bool cannotRest = !game->CanPartyRest((RestChecks) flags, &err);
	// fall back to the generic: you may not rest at this time
	if (err == ieStrRef::INVALID) {
		if (core->HasFeature(GFFlags::AREA_OVERRIDE)) {
			err = DisplayMessage::GetStringReference(HCStrings::MayNotRest);
		} else {
			err = ieStrRef::NO_REST;
		}
	}
	PyDict_SetItemString(dict, "Error", DecRef(PyBool_FromLong, cannotRest));
	if (cannotRest) {
		PyDict_SetItemString(dict, "ErrorMsg", DecRef(PyLong_FromStrRef, err));
		PyDict_SetItemString(dict, "Cutscene", DecRef(PyBool_FromLong, 0));
	} else {
		PyDict_SetItemString(dict, "ErrorMsg", DecRef(PyLong_FromLong, -1));
		// all is well, so do the actual resting (a command; queued in a networked game,
		// where the cutscene starts when it applies)
		Command cmd(CommandVerb::Rest);
		cmd.ints = { flags, dream, hp, 0 };
		int cutscene = RunPlayerCommand(std::move(cmd));
		PyDict_SetItemString(dict, "Cutscene", DecRef(PyBool_FromLong, cutscene > 0));
	}

	return dict;
}

PyDoc_STRVAR(GemRB_ChargeSpells__doc,
	     "===== ChargeSpells =====\n\
\n\
**Prototype:** GemRB.ChargeSpells (globalID)\n\
\n\
**Description:** Recharges the actor's spells.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
\n\
**Return value:** N/A\n\
");
static PyObject* GemRB_ChargeSpells(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	actor->spellbook.ChargeAllSpells();

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_HasSpecialItem__doc,
	     "===== HasSpecialItem =====\n\
\n\
**Prototype:** GemRB.HasSpecialItem (globalID, itemtype, useup)\n\
\n\
**Description:** Checks if the actor has an item, optionally depletes it.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * itemtype - see itemspec.2da (usually 1)\n\
  * useup - destroy/remove a charge after use\n\
\n\
**Return value:** bool");

//itemtype 1 - identify
static PyObject* GemRB_HasSpecialItem(PyObject* /*self*/, PyObject* args)
{
	int globalID, itemtype, useup;
	PARSE_ARGS(args, "iii", &globalID, &itemtype, &useup);
	if (SpecialItems.empty()) {
		ReadSpecialItems();
	}

	GET_GAME();
	GET_ACTOR_GLOBAL();

	size_t i = SpecialItems.size();
	int slot = -1;
	while (i--) {
		if (itemtype & ieDword(SpecialItems[i].value)) {
			slot = actor->inventory.FindItem(SpecialItems[i].resref, 0);
			if (slot == -1) continue;
			// check if candidate is good enough — not depleted
			const CREItem* si = actor->inventory.GetSlotItem(slot);
			if (!si->Usages[0]) continue;
			if (useup) {
				break;
			} else {
				return PyLong_FromLong(1);
			}
		}
	}

	if (slot < 0) {
		return PyLong_FromLong(0);
	}

	if (useup) {
		//use the found item's first usage (a command: a client's identification reaches the server)
		useup = RunPlayerCommand(ActorCommand(CommandVerb::UseItem, actor, slot, 0, int32_t(UI_SILENT | UI_FAKE | UI_NOAURA)));
	}
	return PyLong_FromLong(useup);
}

PyDoc_STRVAR(GemRB_HasSpecialSpell__doc,
	     "===== HasSpecialSpell =====\n\
\n\
**Prototype:** GemRB.HasSpecialSpell (globalID, itemtype, useup)\n\
\n\
**Description:** Checks if the actor has a spell, optionally depletes it.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * specialtype - see splspec.2da\n\
  * useup - destroy/remove a charge after use\n\
\n\
**Return value:** bool");

//specialtype 1 - identify
//            2 - can use in silence
//            4 - cannot use in wildsurge
static PyObject* GemRB_HasSpecialSpell(PyObject* /*self*/, PyObject* args)
{
	int globalID, specialtype, useup;
	PARSE_ARGS(args, "iii", &globalID, &specialtype, &useup);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	gamedata->GetSpecialSpell("noop");
	const auto& special_spells = gamedata->GetSpecialSpells();
	size_t i = special_spells.size();
	if (i == 0) {
		return RuntimeError("Game has no splspec.2da table!");
	}
	bool found = false;
	while (i--) {
		if (specialtype & special_spells[i].flags) {
			if (actor->spellbook.HaveSpell(special_spells[i].resref, useup)) {
				found = true;
				break;
			}
		}
	}

	return PyLong_FromLong(found);
}

PyDoc_STRVAR(GemRB_ApplyEffect__doc,
	     "===== ApplyEffect =====\n\
\n\
**Prototype:** GemRB.ApplyEffect (globalID, opcode, param1, param2[, resref, resref2, resref3, source, timing])\n\
\n\
**Description:** Creates a basic effect and applies it on the actor marked \n\
by globalID. \n\
This function cam be used to add stats that are stored in effect blocks.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * opcode   - the effect opcode name (for values see effects.ids)\n\
  * param1   - parameter 1 for the opcode\n\
  * param2   - parameter 2 for the opcode\n\
  * resref   - (optional) resource reference to set in effect\n\
  * resref2  - (optional) resource reference to set in the effect\n\
  * resref3  - (optional) resource reference to set in the effect\n\
  * source   - (optional) source to set in the effect\n\
  * timing   - (optional) timing mode to set in the effect\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:**\n\
\n\
    for i in range(ProfCount-8):\n\
      StatID = GemRB.GetTableValue (TmpTable, i+8, 0)\n\
      Value = GemRB.GetVar ('Prof ' + str(i))\n\
      if Value:\n\
        GemRB.ApplyEffect (MyChar, 'Proficiency', Value, StatID)\n\
\n\
The above example sets the weapon proficiencies in a bg2's CharGen9.py script.\n\
\n\
**See also:** [SpellCast](SpellCast.md), [SetPlayerStat](SetPlayerStat.md), [GetPlayerStat](GetPlayerStat.md), [CountEffects](CountEffects.md)");

static PyObject* GemRB_ApplyEffect(PyObject* /*self*/, PyObject* args)
{
	ieWord timing = FX_DURATION_INSTANT_PERMANENT_AFTER_BONUSES;
	int globalID;
	const char* opcodename;
	int param1, param2;
	PyObject* resref1 = nullptr;
	PyObject* resref2 = nullptr;
	PyObject* resref3 = nullptr;
	PyObject* source = nullptr;
	if (!PyArg_ParseTuple(args, "isii|OOOOH",
			      &globalID, &opcodename, &param1, &param2,
			      &resref1, &resref2, &resref3, &source, &timing)) {
		return nullptr;
	}

	GET_GAME();
	GET_ACTOR_GLOBAL();

	work_ref.Name = opcodename;
	work_ref.opcode = -1;
	if (EffectQueue::ResolveEffect(work_ref) < 0) {
		//invalid effect name didn't resolve to opcode
		return RuntimeError("Invalid effect name!\n");
	}
	// a command (fork/CLIENT.md §10): the effect is built where it applies, with the
	// GUI's mark (Parameter3 = 1); fx->SourceType is probably useless here, so it stays unset
	Command cmd = ActorCommand(CommandVerb::ApplyEffect, actor, int32_t(EffectOp::Apply), param1, param2, timing);
	cmd.resref = ResRefFromPy(resref1);
	cmd.text = CommandDetail::MakeEffectText(opcodename, ResRefFromPy(resref2), ResRefFromPy(resref3), ResRefFromPy(source));
	RunPlayerCommand(std::move(cmd));

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_CountEffects__doc,
	     "===== CountEffects =====\n\
\n\
**Prototype:** GemRB.CountEffects (globalID, opcode, param1, param2[, resref='', source=''])\n\
\n\
**Description:** Counts how many matching effects are applied on the actor. \n\
If a parameter is set to -1, it will be ignored.\n\
If a opcode is set to '', any opcode will be matched.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * opcode   - the effect opcode name (for values see effects.ids)\n\
  * param1   - parameter 1 for the opcode\n\
  * param2   - parameter 2 for the opcode\n\
  * resref   - optional resource reference to match the effect\n\
  * source   - optional resource reference to match the effect source\n\
\n\
**Return value:** the count\n\
\n\
**Examples:**\n\
\n\
    res = GemRB.CountEffects (MyChar, 'HLA', -1, -1, AbilityName)\n\
\n\
The above example returns how many HLA effects were applied on the character.\n\
\n\
**See also:** [ApplyEffect](ApplyEffect.md)");

static PyObject* GemRB_CountEffects(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	const char* opcodename;
	int param1, param2;
	PyObject* resref = nullptr;
	PyObject* sourceRef = nullptr;
	PARSE_ARGS(args, "isii|OO", &globalID, &opcodename, &param1, &param2, &resref, &sourceRef);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	work_ref.Name = opcodename;
	work_ref.opcode = -1;
	ieDword ret = actor->fxqueue.CountEffects(work_ref, param1, param2, ResRefFromPy(resref), ResRefFromPy(sourceRef));
	return PyLong_FromLong(ret);
}

PyDoc_STRVAR(GemRB_ModifyEffect__doc,
	     "===== ModifyEffect =====\n\
\n\
**Prototype:** GemRB.ModifyEffects (PartyID, opcode, x, y)\n\
\n\
**Description:** Changes/sets the target coordinates of the specified effect. \n\
This command is used for the farsight spell.\n\
\n\
**Parameters:**\n\
  * PartyID - the player character's index in the party\n\
  * opcode  - the effect opcode (for values see effects.ids)\n\
  * x       - target x coordinate\n\
  * y       - target y coordinate\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [ApplyEffect](ApplyEffect.md), [CountEffects](CountEffects.md)\n\
");

static PyObject* GemRB_ModifyEffect(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	const char* opcodename;
	int px, py;
	PARSE_ARGS(args, "isii", &globalID, &opcodename, &px, &py);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	work_ref.Name = opcodename;
	work_ref.opcode = -1;
	actor->fxqueue.ModifyEffectPoint(work_ref, px, py);
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetEffects__doc,
	     "===== GetEffects =====\n\
\n\
**Prototype:** GemRB.GetEffects (globalID, opcode)\n\
\n\
**Description:** Returns a list of effects on the target matching opcode. Used for the contingency window.\n\
\n\
**Parameters:**\n\
  * globalID - the player character's index in the party\n\
  * opcode  - the effect opcode (for values see effects.ids)\n\
\n\
**Return value:** tuple of dicts with these keys derived from the effect:\n\
  * Param1: first parameter\n\
  * Param2: second parameter\n\
  * Resource1\n\
  * Resource2\n\
  * Resource3\n\
  * Spell1Icon: icon of the first resource if it is a spell\n\
  * Spell2Icon: icon of the second resource if it is a spell\n\
  * Spell3Icon: icon of the third resource if it is a spell\n\
\n\
**See also:** [ApplyEffect](ApplyEffect.md), [CountEffects](CountEffects.md), [ModifyEffect](ModifyEffect.md)\n\
");

static PyObject* GemRB_GetEffects(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	const char* opcodeName;
	PARSE_ARGS(args, "is", &globalID, &opcodeName);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	work_ref.Name = opcodeName;
	work_ref.opcode = -1;
	if (EffectQueue::ResolveEffect(work_ref) < 0) {
		return RuntimeError("Invalid effect name provided!");
	}

	size_t count = actor->fxqueue.CountEffects(work_ref, -1, -1);
	if (!count) return PyTuple_New(0);

	auto GetSpellIcon = [](const ResRef& spellRef) {
		const Spell* spl = gamedata->GetSpell(spellRef, true);
		if (!spl) return ResRef {};
		ResRef icon = spl->SpellbookIcon;
		gamedata->FreeSpell(spl, spellRef, false);
		return icon;
	};

	PyObject* effects = PyTuple_New(count);
	auto f = actor->fxqueue.GetFirstEffect();
	int i = 0;
	Effect* fx = actor->fxqueue.GetNextEffect(f);
	while (fx) {
		if (fx->Opcode != static_cast<ieDword>(work_ref.opcode)) {
			fx = actor->fxqueue.GetNextEffect(f);
			continue;
		}
		PyObject* dict = PyDict_New();
		PyDict_SetItemString(dict, "Param1", DecRef(PyLong_FromLong, fx->Parameter1));
		PyDict_SetItemString(dict, "Param2", DecRef(PyLong_FromLong, fx->Parameter2));
		PyDict_SetItemString(dict, "Resource1", DecRef(PyString_FromResRef, fx->Resource));
		PyDict_SetItemString(dict, "Resource2", DecRef(PyString_FromResRef, fx->Resource2));
		PyDict_SetItemString(dict, "Resource3", DecRef(PyString_FromResRef, fx->Resource3));
		PyDict_SetItemString(dict, "Spell1Icon", DecRef(PyString_FromResRef, GetSpellIcon(fx->Resource)));
		PyDict_SetItemString(dict, "Spell2Icon", DecRef(PyString_FromResRef, GetSpellIcon(fx->Resource2)));
		PyDict_SetItemString(dict, "Spell3Icon", DecRef(PyString_FromResRef, GetSpellIcon(fx->Resource3)));

		PyTuple_SetItem(effects, i, dict);
		fx = actor->fxqueue.GetNextEffect(f);
		i++;
	}
	return effects;
}

PyDoc_STRVAR(GemRB_StealFailed__doc,
	     "===== StealFailed =====\n\
\n\
**Prototype:** GemRB.StealFailed ()\n\
\n\
**Description:** Sends the steal failed trigger (attacked) to the owner \n\
of the current store — the Sender of the StartStore action.\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [GetStore](GetStore.md), [EnterStore](EnterStore.md), [LeaveStore](LeaveStore.md), [GameGetSelectedPCSingle](GameGetSelectedPCSingle.md)\n\
");

static PyObject* GemRB_StealFailed(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();

	const Store* store = core->GetCurrentStore();
	if (!store) {
		return RuntimeError("No store loaded!");
	}
	const Actor* attacker = game->FindPC(game->GetSelectedPCSingle());
	if (!attacker) {
		Log(WARNING, "GUIScript", "No thief found!");
		Py_RETURN_NONE;
	}
	Command cmd = ActorCommand(CommandVerb::StoreItem, attacker, 0, 0, 0, 2);
	cmd.resref = store->Name;
	RunPlayerCommand(std::move(cmd));
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_DisplayString__doc,
	     "===== DisplayString =====\n\
\n\
**Prototype:** GemRB.DisplayString (strref, color[, PartyID])\n\
\n\
**Description:** Displays a string in the messagewindow using methods \n\
supplied by the core engine. The optional actor is the party ID of the \n\
character whose name will be displayed (as saying the string).\n\
\n\
**Parameters:**\n\
  * strref  - the tlk reference\n\
  * color   - a hex packed RGB value\n\
  * PartyID - if supplied, then the PC's name will be displayed too\n\
\n\
**Return value:** N/A\n\
\n\
**See also:** [Control_SetText](Control_SetText.md)\n\
");

static PyObject* GemRB_DisplayString(PyObject* /*self*/, PyObject* args)
{
	ieStrRef strref = ieStrRef::INVALID;
	PyObject* pycol;
	int globalID = 0;
	PARSE_ARGS(args, "iO|i", &strref, &pycol, &globalID);
	if (globalID) {
		GET_GAME();
		GET_ACTOR_GLOBAL();

		displaymsg->DisplayStringName(strref, ColorFromPy(pycol), actor, STRING_FLAGS::SOUND);
	} else {
		displaymsg->DisplayString(strref, ColorFromPy(pycol), STRING_FLAGS::SOUND);
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetCombatDetails__doc,
	     "===== GetCombatDetails =====\n\
\n\
**Prototype:** GemRB.GetCombatDetails (pc, leftorright)\n\
\n\
**Description:** Returns the current THAC0 and other data relating to the \n\
equipped weapon.\n\
\n\
**Parameters:** \n\
  * pc - position in the party\n\
  * leftorright - left or right hand weapon (main or offhand)\n\
\n\
**Return value:** dict: 'ToHit', 'Flags', 'DamageBonus', 'Speed', \n\
'CriticalBonus', 'Style', 'Proficiency', 'Range', 'Enchantment', 'Slot', \n\
'APR', 'CriticalMultiplier', 'CriticalRange', 'ProfDmgBon', 'HitHeaderNumDice', \n\
'HitHeaderDiceSides', 'HitHeaderDiceBonus', 'LauncherDmgBon', 'WeaponStrBonus', \n\
'AC' (dict), 'ToHitStats' (dict), 'DamageOpcodes' (dict)\n\
\n\
**See also:** [IsDualWielding](IsDualWielding.md)");

static PyObject* GemRB_GetCombatDetails(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int leftorright;
	PARSE_ARGS(args, "ii", &globalID, &leftorright);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	leftorright = leftorright & 1;
	const WeaponInfo& wi = actor->weaponInfo[leftorright && actor->IsDualWielding()];
	const ITMExtHeader* hittingheader = wi.extHeader; // same header, except for ranged weapons it is the ammo header
	int tohit = 20;
	int DamageBonus = 0;
	int CriticalBonus = 0;
	int speed = 0;
	int style = 0;

	PyObject* dict = PyDict_New();
	if (actor->GetStat(IE_STATE_ID) & STATE_DEAD) {
		// equipment was dropped, just simplify and not report fists
		return dict;
	}
	if (!actor->GetCombatDetails(tohit, leftorright, DamageBonus, speed, CriticalBonus, style, nullptr)) {
		Log(ERROR, "GUIScript", "Serious problem in GetCombatDetails: could not find the hitting header!");
		return dict;
	}
	PyDict_SetItemString(dict, "Slot", DecRef(PyLong_FromLong, wi.slot));
	PyDict_SetItemString(dict, "Flags", DecRef(PyLong_FromLong, wi.wflags));
	PyDict_SetItemString(dict, "Enchantment", DecRef(PyLong_FromLong, wi.enchantment));
	PyDict_SetItemString(dict, "Range", DecRef(PyLong_FromLong, wi.range));
	PyDict_SetItemString(dict, "Proficiency", DecRef(PyLong_FromLong, wi.prof));
	PyDict_SetItemString(dict, "DamageBonus", DecRef(PyLong_FromLong, DamageBonus));
	PyDict_SetItemString(dict, "Speed", DecRef(PyLong_FromLong, speed));
	PyDict_SetItemString(dict, "CriticalBonus", DecRef(PyLong_FromLong, CriticalBonus));
	PyDict_SetItemString(dict, "Style", DecRef(PyLong_FromLong, style));
	PyDict_SetItemString(dict, "APR", DecRef(PyLong_FromLong, actor->GetNumberOfAttacks()));
	PyDict_SetItemString(dict, "CriticalMultiplier", DecRef(PyLong_FromLong, wi.critmulti));
	PyDict_SetItemString(dict, "CriticalRange", DecRef(PyLong_FromLong, wi.critrange));
	PyDict_SetItemString(dict, "ProfDmgBon", DecRef(PyLong_FromLong, wi.profdmgbon));
	PyDict_SetItemString(dict, "LauncherDmgBon", DecRef(PyLong_FromLong, wi.launcherDmgBonus));
	PyDict_SetItemString(dict, "WeaponStrBonus", DecRef(PyLong_FromLong, actor->WeaponDamageBonus(wi)));
	PyDict_SetItemString(dict, "HitHeaderNumDice", DecRef(PyLong_FromLong, hittingheader->DiceThrown));
	PyDict_SetItemString(dict, "HitHeaderDiceSides", DecRef(PyLong_FromLong, hittingheader->DiceSides));
	PyDict_SetItemString(dict, "HitHeaderDiceBonus", DecRef(PyLong_FromLong, hittingheader->DamageBonus));

	PyObject* ac = PyDict_New();
	PyDict_SetItemString(ac, "Total", DecRef(PyLong_FromLong, actor->AC.GetTotal()));
	PyDict_SetItemString(ac, "Natural", DecRef(PyLong_FromLong, actor->AC.GetNatural()));
	PyDict_SetItemString(ac, "Armor", DecRef(PyLong_FromLong, actor->AC.GetArmorBonus()));
	PyDict_SetItemString(ac, "Shield", DecRef(PyLong_FromLong, actor->AC.GetShieldBonus()));
	PyDict_SetItemString(ac, "Deflection", DecRef(PyLong_FromLong, actor->AC.GetDeflectionBonus()));
	PyDict_SetItemString(ac, "Generic", DecRef(PyLong_FromLong, actor->AC.GetGenericBonus()));
	PyDict_SetItemString(ac, "Dexterity", DecRef(PyLong_FromLong, actor->AC.GetDexterityBonus()));
	PyDict_SetItemString(ac, "Wisdom", DecRef(PyLong_FromLong, actor->AC.GetWisdomBonus()));
	PyDict_SetItemString(dict, "AC", ac);
	Py_DecRef(ac);

	PyObject* tohits = PyDict_New();
	PyDict_SetItemString(tohits, "Total", DecRef(PyLong_FromLong, actor->ToHit.GetTotal()));
	PyDict_SetItemString(tohits, "Base", DecRef(PyLong_FromLong, actor->ToHit.GetBase()));
	PyDict_SetItemString(tohits, "Armor", DecRef(PyLong_FromLong, actor->ToHit.GetArmorBonus()));
	PyDict_SetItemString(tohits, "Shield", DecRef(PyLong_FromLong, actor->ToHit.GetShieldBonus()));
	PyDict_SetItemString(tohits, "Proficiency", DecRef(PyLong_FromLong, actor->ToHit.GetProficiencyBonus()));
	PyDict_SetItemString(tohits, "Generic", DecRef(PyLong_FromLong, actor->ToHit.GetGenericBonus() + actor->ToHit.GetFxBonus()));
	PyDict_SetItemString(tohits, "Ability", DecRef(PyLong_FromLong, actor->ToHit.GetAbilityBonus()));
	PyDict_SetItemString(tohits, "Weapon", DecRef(PyLong_FromLong, actor->ToHit.GetWeaponBonus()));
	PyDict_SetItemString(dict, "ToHitStats", tohits);
	Py_DecRef(tohits);

	const Item* item = wi.item;
	if (!item) {
		Log(WARNING, "Actor", "{} has a missing or invalid weapon item equipped!", fmt::WideToChar { actor->GetName() });
		return dict;
	}

	// create a tuple with all the 100% probable damage opcodes' stats
	std::vector<DMGOpcodeInfo> damage_opcodes = item->GetDamageOpcodesDetails(hittingheader);
	PyObject* alldos = PyTuple_New(damage_opcodes.size());
	for (unsigned int i = 0; i < damage_opcodes.size(); i++) {
		PyObject* dos = PyDict_New();
		PyDict_SetItemString(dos, "TypeName", PyString_FromStringObj(damage_opcodes[i].TypeName)); // FIXME: should get DecRef-ed too
		PyDict_SetItemString(dos, "NumDice", DecRef(PyLong_FromLong, damage_opcodes[i].DiceThrown));
		PyDict_SetItemString(dos, "DiceSides", DecRef(PyLong_FromLong, damage_opcodes[i].DiceSides));
		PyDict_SetItemString(dos, "DiceBonus", DecRef(PyLong_FromLong, damage_opcodes[i].DiceBonus));
		PyDict_SetItemString(dos, "Chance", DecRef(PyLong_FromLong, damage_opcodes[i].Chance));
		PyTuple_SetItem(alldos, i, dos);
	}
	PyDict_SetItemString(dict, "DamageOpcodes", alldos);
	Py_DecRef(alldos);

	return dict;
}

PyDoc_STRVAR(GemRB_GetDamageReduction__doc,
	     "===== GetDamageReduction =====\n\
\n\
**Prototype:** GemRB.GetDamageReduction (globalID, enchantment[, missile])\n\
\n\
**Description:** returns the actor's damage reduction for the specified \n\
enchantment level and type. Used in iwd2. Can be cancelled by high \n\
weapon enchantment.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * enchantment - enchantment level (usually 0-5)\n\
  * missile - look at missile reduction, not melee\n\
\n\
**Return value:** integer, the amount of resisted damage\n\
\n\
**See also:** [GetCombatDetails](GetCombatDetails.md)\n\
");
static PyObject* GemRB_GetDamageReduction(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	unsigned int enchantment = 0;
	int missile = 0;
	PARSE_ARGS(args, "ii|i", &globalID, &enchantment, &missile);
	GET_GAME();
	GET_ACTOR_GLOBAL();

	int total = 0;
	if (missile) {
		total = actor->GetDamageReduction(IE_RESISTMISSILE, enchantment);
	} else {
		total = actor->GetDamageReduction(IE_RESISTCRUSHING, enchantment);
	}

	return PyLong_FromLong(total);
}

PyDoc_STRVAR(GemRB_GetSpellFailure__doc,
	     "===== GetSpellFailure =====\n\
\n\
**Prototype:** GemRB.GetSpellFailure (globalID[, divine])\n\
\n\
**Description:** returns the arcane/divine spell failure in percent.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
  * divine - return divine spell failure instead\n\
\n\
**Return value:** dict, spell failure (Total, Armor, Shield)\n\
");
static PyObject* GemRB_GetSpellFailure(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	int cleric = 0;
	PARSE_ARGS(args, "i|i", &globalID, &cleric);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	PyObject* failure = PyDict_New();
	// true means arcane, so reverse the passed argument
	PyDict_SetItemString(failure, "Total", DecRef(PyLong_FromLong, actor->GetSpellFailure(!cleric)));
	// set also the shield and armor penalty - we can't reuse the ones for to-hit boni, since they also considered armor proficiency
	int am = 0, sm = 0;
	actor->GetArmorFailure(am, sm);
	PyDict_SetItemString(failure, "Armor", DecRef(PyLong_FromLong, am));
	PyDict_SetItemString(failure, "Shield", DecRef(PyLong_FromLong, sm));

	return failure;
}

PyDoc_STRVAR(GemRB_IsDualWielding__doc,
	     "===== IsDualWielding =====\n\
\n\
**Prototype:** GemRB.IsDualWielding (globalID)\n\
\n\
**Description:** 1 if the actor is dual wielding; 0 otherwise.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
\n\
**Return value:** bool\n\
\n\
**See also:** [GetCombatDetails](GetCombatDetails.md)\n\
");

static PyObject* GemRB_IsDualWielding(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	PARSE_ARGS(args, "i", &globalID);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	int dualwield = actor->IsDualWielding();
	return PyLong_FromLong(dualwield);
}

PyDoc_STRVAR(GemRB_GetSelectedSize__doc,
	     "===== GetSelectedSize =====\n\
\n\
**Prototype:** GemRB.GetSelectedSize ()\n\
\n\
**Description:** Returns the number of actors selected in the party.\n\
\n\
**Return value:** int\n\
\n\
**See also:** [GetSelectedActors](GetSelectedActors.md), [GetSelectedPCSingle](GetSelectedPCSingle.md)");

static PyObject* GemRB_GetSelectedSize(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();

	return PyLong_FromLong(game->selected.size());
}

PyDoc_STRVAR(GemRB_GetSelectedActors__doc,
	     "===== GetSelectedActors =====\n\
\n\
**Prototype:** GemRB.GetSelectedActors ()\n\
\n\
**Description:** Returns the global ids of selected actors in a tuple.\n\
\n\
**Return value:** tuple of ints\n\
\n\
**See also:** [GetSelectedSize](GetSelectedSize.md), [GetSelectedPCSingle](GetSelectedPCSingle.md)");

static PyObject* GemRB_GetSelectedActors(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();

	size_t count = game->selected.size();
	PyObject* actor_list = PyTuple_New(count);
	for (size_t i = 0; i < count; i++) {
		PyTuple_SetItem(actor_list, i, PyLong_FromLong(game->selected[i]->GetGlobalID()));
	}
	return actor_list;
}

PyDoc_STRVAR(GemRB_GetSpellCastOn__doc,
	     "===== GetSpellCastOn =====\n\
\n\
**Prototype:** GemRB.GetSpellCastOn (pc)\n\
\n\
**Description:** Returns the last spell cast on a party member.\n\
\n\
**Parameters:**\n\
  * pc - PartyID\n\
\n\
**Return value:** resref");

static PyObject* GemRB_GetSpellCastOn(PyObject* /*self*/, PyObject* args)
{
	int globalID;
	ResRef splName;
	PARSE_ARGS(args, "i", &globalID);

	GET_GAME();
	GET_ACTOR_GLOBAL();

	ResolveSpellName(splName, actor->objects.LastSpellOnMe);
	return PyString_FromResRef(splName);
}

PyDoc_STRVAR(GemRB_SetTimer__doc,
	     "===== SetTimer =====\n\
\n\
**Prototype:** GemRB.SetTimer (callback, interval[, repeats])\n\
\n\
**Description:** Set callback to be called repeatedly at given interval. \n\
This is useful for things like running a twisted reactor.\n\
\n\
**Parameters:**\n\
  * callback - python function to run\n\
  * interval - time interval in ticks\n\
  * repeats - the number of times to repeat the action before expiring the timer\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_SetTimer(PyObject* /*self*/, PyObject* args)
{
	Timer::TimeInterval interval = 0;
	int repeats = -1;
	PyObject* function = nullptr;

	PARSE_ARGS(args, "Oi|i", &function, &interval, &repeats);

	if (PyCallable_Check(function)) {
		EventHandler handler = PythonCallback(function);
		core->SetTimer(handler, interval, repeats);
		Py_RETURN_NONE;
	} else {
		return RuntimeError(fmt::format("Can't set timed event handler {}!", PyEval_GetFuncName(function)));
	}
}

PyDoc_STRVAR(GemRB_SetupMaze__doc,
	     "===== SetupMaze =====\n\
\n\
**Prototype:** GemRB.SetupMaze (x, y)\n\
\n\
**Description:** Initializes a maze of size XxY. The dimensions shouldn't \n\
exceed the maximum possible maze size (8x8).\n\
\n\
**Parameters:** \n\
  * x, y - dimensions\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_SetupMaze(PyObject* /*self*/, PyObject* args)
{
	int xsize, ysize;
	PARSE_ARGS(args, "ii", &xsize, &ysize);

	if ((unsigned) xsize > MAZE_MAX_DIM || (unsigned) ysize > MAZE_MAX_DIM) {
		return nullptr;
	}

	GET_GAME();

	maze_header* h = reinterpret_cast<maze_header*>(game->AllocateMazeData() + MAZE_ENTRY_COUNT * MAZE_ENTRY_SIZE);
	memset(h, 0, MAZE_HEADER_SIZE);
	h->maze_sizex = xsize;
	h->maze_sizey = ysize;
	for (int i = 0; i < MAZE_ENTRY_COUNT; i++) {
		maze_entry* m = reinterpret_cast<maze_entry*>(game->mazedata + i * MAZE_ENTRY_SIZE);
		memset(m, 0, MAZE_ENTRY_SIZE);
		bool used = (i / MAZE_MAX_DIM < ysize) && (i % MAZE_MAX_DIM < xsize);
		m->valid = used;
		m->accessible = used;
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetMazeEntry__doc,
	     "===== SetMazeEntry =====\n\
\n\
**Prototype:** GemRB.SetMazeEntry (entry, type, value)\n\
\n\
**Description:** Sets a field in a maze entry. The entry index shouldn't \n\
exceed the maximum possible maze size (64).\n\
\n\
**Parameters:** \n\
  * entry - index of entry to change\n\
  * type - what sort of entry should it be?\n\
    * ME_ACCESSED, ME_WALLS, ME_TRAP, ME_SPECIAL\n\
  * value - what to set (meaning depends on type)\n\
\n\
**Return value:** N/A\n\
");

static PyObject* GemRB_SetMazeEntry(PyObject* /*self*/, PyObject* args)
{
	int entry, index, value;
	PARSE_ARGS(args, "iii", &entry, &index, &value);

	if (entry < 0 || entry > 63) {
		return nullptr;
	}

	GET_GAME();

	if (!game->mazedata) {
		return RuntimeError("No maze set up!");
	}

	maze_entry* m = reinterpret_cast<maze_entry*>(game->mazedata + entry * MAZE_ENTRY_SIZE);
	maze_entry* m2;
	switch (index) {
		default:
		case ME_VALID:
		case ME_ACCESSIBLE:
			return nullptr;
		case ME_OVERRIDE:
			m->me_override = value;
			break;
		case ME_TRAP: //trapped/traptype
			if (value == -1) {
				m->trapped = 0;
				m->traptype = 0;
			} else {
				m->trapped = 1;
				m->traptype = value;
			}
			break;
		case ME_WALLS:
			m->walls |= value;
			if (value & WALL_SOUTH) {
				if (entry % MAZE_MAX_DIM != MAZE_MAX_DIM - 1) {
					m2 = reinterpret_cast<maze_entry*>(game->mazedata + (entry + 1) * MAZE_ENTRY_SIZE);
					m2->walls |= WALL_NORTH;
				}
			}

			if (value & WALL_NORTH) {
				if (entry % MAZE_MAX_DIM) {
					m2 = reinterpret_cast<maze_entry*>(game->mazedata + (entry - 1) * MAZE_ENTRY_SIZE);
					m2->walls |= WALL_SOUTH;
				}
			}

			if (value & WALL_EAST) {
				if (entry + MAZE_MAX_DIM < MAZE_ENTRY_COUNT) {
					m2 = reinterpret_cast<maze_entry*>(game->mazedata + (entry + MAZE_MAX_DIM) * MAZE_ENTRY_SIZE);
					m2->walls |= WALL_WEST;
				}
			}

			if (value & WALL_WEST) {
				if (entry >= MAZE_MAX_DIM) {
					m2 = reinterpret_cast<maze_entry*>(game->mazedata + (entry - MAZE_MAX_DIM) * MAZE_ENTRY_SIZE);
					m2->walls |= WALL_EAST;
				}
			}

			break;
		case ME_VISITED:
			m->visited = value;
			break;
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_SetMazeData__doc,
	     "===== SetMazeData =====\n\
\n\
**Prototype:** GemRB.SetMazeData (field, value)\n\
\n\
**Description:** Sets a field in the maze header.\n\
\n\
**Parameters:** \n\
  * field - look at MH_* constants in maze_defs.py\n\
  * value - target value\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_SetMazeData(PyObject* /*self*/, PyObject* args)
{
	int entry;
	int value;
	PARSE_ARGS(args, "ii", &entry, &value);

	GET_GAME();

	if (!game->mazedata) {
		return RuntimeError("No maze set up!");
	}

	maze_header* h = reinterpret_cast<maze_header*>(game->mazedata + MAZE_ENTRY_COUNT * MAZE_ENTRY_SIZE);
	switch (entry) {
		case MH_POS1X:
			h->pos1x = value;
			break;
		case MH_POS1Y:
			h->pos1y = value;
			break;
		case MH_POS2X:
			h->pos2x = value;
			break;
		case MH_POS2Y:
			h->pos2y = value;
			break;
		case MH_POS3X:
			h->pos3x = value;
			break;
		case MH_POS3Y:
			h->pos3y = value;
			break;
		case MH_POS4X:
			h->pos4x = value;
			break;
		case MH_POS4Y:
			h->pos4y = value;
			break;
		case MH_TRAPCOUNT:
			h->trapcount = value;
			break;
		case MH_INITED:
			h->initialized = value;
			break;
		case MH_UNKNOWN2C:
			h->unknown2c = value;
			break;
		case MH_UNKNOWN30:
			h->unknown30 = value;
			break;
		default:
			return nullptr;
	}

	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetMazeHeader__doc,
	     "===== GetMazeHeader =====\n\
\n\
**Prototype:** GemRB.GetMazeHeader ()\n\
\n\
**Description:** Returns the Maze header of Planescape Torment savegames.\n\
\n\
**Return value:** dict");

static PyObject* GemRB_GetMazeHeader(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();

	if (!game->mazedata) {
		Py_RETURN_NONE;
	}

	PyObject* dict = PyDict_New();
	const maze_header* h = reinterpret_cast<maze_header*>(game->mazedata + MAZE_ENTRY_COUNT * MAZE_ENTRY_SIZE);
	PyDict_SetItemString(dict, "MazeX", DecRef(PyLong_FromLong, h->maze_sizex));
	PyDict_SetItemString(dict, "MazeY", DecRef(PyLong_FromLong, h->maze_sizey));
	PyDict_SetItemString(dict, "Pos1X", DecRef(PyLong_FromLong, h->pos1x));
	PyDict_SetItemString(dict, "Pos1Y", DecRef(PyLong_FromLong, h->pos1y));
	PyDict_SetItemString(dict, "Pos2X", DecRef(PyLong_FromLong, h->pos2x));
	PyDict_SetItemString(dict, "Pos2Y", DecRef(PyLong_FromLong, h->pos2y));
	PyDict_SetItemString(dict, "Pos3X", DecRef(PyLong_FromLong, h->pos3x));
	PyDict_SetItemString(dict, "Pos3Y", DecRef(PyLong_FromLong, h->pos3y));
	PyDict_SetItemString(dict, "Pos4X", DecRef(PyLong_FromLong, h->pos4x));
	PyDict_SetItemString(dict, "Pos4Y", DecRef(PyLong_FromLong, h->pos4y));
	PyDict_SetItemString(dict, "TrapCount", DecRef(PyLong_FromLong, h->trapcount));
	PyDict_SetItemString(dict, "Inited", DecRef(PyLong_FromLong, h->initialized));
	return dict;
}

PyDoc_STRVAR(GemRB_GetMazeEntry__doc,
	     "===== GetMazeEntry =====\n\
\n\
**Prototype:** GemRB.GetMazeEntry (entry)\n\
\n\
**Description:** Returns a Maze entry from Planescape Torment savegames.\n\
\n\
**Parameters:** \n\
  * entry - target entry (0-63; lesser than max maze size)\n\
\n\
**Return value:** dict\n\
");

static PyObject* GemRB_GetMazeEntry(PyObject* /*self*/, PyObject* args)
{
	int entry;
	PARSE_ARGS(args, "i", &entry);

	if (entry < 0 || entry >= MAZE_ENTRY_COUNT) {
		return nullptr;
	}

	GET_GAME();

	if (!game->mazedata) {
		return RuntimeError("No maze set up!");
	}

	PyObject* dict = PyDict_New();
	const maze_entry* m = reinterpret_cast<maze_entry*>(game->mazedata + entry * MAZE_ENTRY_SIZE);
	PyDict_SetItemString(dict, "Override", DecRef(PyLong_FromLong, m->me_override));
	PyDict_SetItemString(dict, "Accessible", DecRef(PyLong_FromLong, m->accessible));
	PyDict_SetItemString(dict, "Valid", DecRef(PyLong_FromLong, m->valid));
	if (m->trapped) {
		PyDict_SetItemString(dict, "Trapped", DecRef(PyLong_FromLong, m->traptype));
	} else {
		PyDict_SetItemString(dict, "Trapped", DecRef(PyLong_FromLong, -1));
	}
	PyDict_SetItemString(dict, "Walls", DecRef(PyLong_FromLong, m->walls));
	PyDict_SetItemString(dict, "Visited", DecRef(PyLong_FromLong, m->visited));
	return dict;
}

std::string gameTypeHint;
int gameTypeHintWeight = 0;

PyDoc_STRVAR(GemRB_AddGameTypeHint__doc,
	     "===== AddGameTypeHint =====\n\
\n\
**Prototype:** GemRB.AddGameTypeHint (type, weight[, flags=0])\n\
\n\
**Description:** Asserts that GameType should be TYPE, with confidence WEIGHT. \n\
This is used by Autodetect.py scripts when GameType was set to 'auto'.\n\
\n\
**Parameters:**\n\
  * type - GameType (e.g. bg1, bg2, iwd, how, iwd2, pst and others)\n\
  * weight - numeric, confidence that TYPE is correct. Standard games should use values <= 100, (eventual) new games based on the standard ones should use values above 100.\n\
  * flags - numeric, not used now\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_AddGameTypeHint(PyObject* /*self*/, PyObject* args)
{
	char* type;
	int weight;
	int flags = 0;
	PARSE_ARGS(args, "si|i", &type, &weight, &flags);

	if (weight > gameTypeHintWeight) {
		gameTypeHintWeight = weight;
		gameTypeHint = type;
	}

	Py_RETURN_NONE;
}


PyDoc_STRVAR(GemRB_GetAreaInfo__doc,
	     "===== GetAreaInfo =====\n\
\n\
**Prototype:** GemRB.GetAreaInfo ()\n\
\n\
**Description:** Returns important values about the current area.\n\
\n\
**Parameters:** N/A\n\
\n\
**Return value:** dict with 'CurrentArea', 'PositionX', 'PositionY'");

static PyObject* GemRB_GetAreaInfo(PyObject* /*self*/, PyObject* /*args*/)
{
	GET_GAME();
	GET_GAMECONTROL();

	PyObject* info = PyDict_New();
	PyDict_SetItemString(info, "CurrentArea", DecRef(PyString_FromResRef, game->CurrentArea));
	Point mouse = gc->GameMousePos();
	PyDict_SetItemString(info, "PositionX", DecRef(PyLong_FromLong, mouse.x));
	PyDict_SetItemString(info, "PositionY", DecRef(PyLong_FromLong, mouse.y));

	return info;
}

PyDoc_STRVAR(GemRB_Log__doc,
	     "===== Log =====\n\
\n\
**Prototype:** GemRB.Log (log_level, owner, message)\n\
\n\
**Description:** Log a message to GemRB's logging system.\n\
\n\
**Parameters:**\n\
  * log_level - integer log level (from GUIDefines.py)\n\
    * LOG_NONE = -1\n\
    * LOG_FATAL = 0\n\
    * LOG_ERROR = 1\n\
    * LOG_WARNING = 2\n\
    * LOG_MESSAGE = 3\n\
    * LOG_COMBAT = 4\n\
    * LOG_DEBUG = 5\n\
  * owner - name of the context or owner of the message\n\
  * message - string to log\n\
\n\
**Return value:** N/A");

static PyObject* GemRB_Log(PyObject* /*self*/, PyObject* args)
{
	LogLevel level;
	char* owner;
	char* message;

	if (!PyArg_ParseTuple(args, "bss", &level, &owner, &message)) {
		return nullptr;
	}

	Log(level, owner, "{}", message);
	Py_RETURN_NONE;
}


PyDoc_STRVAR(GemRB_SetFeature__doc,
	     "===== SetFeature =====\n\
\n\
**Prototype:** GemRB.SetFeature (feature, value)\n\
\n\
**Description:** Set GameType flag FEATURE to VALUE, either True or False.\n\
\n\
**Parameters:**\n\
  * FEATURE - GFFlags::xxx constant defined in GUIDefines.py and globals.h\n\
  * VALUE - value to set the feature to. Either True or False\n\
\n\
**Return value:** N/A\n\
\n\
**Examples:**\n\
\n\
    GemRB.SetFeature(GFFlags::ALL_STRINGS_TAGGED, True)\n\
\n\
**See also:** [SetVar](SetVar.md)");

static PyObject* GemRB_SetFeature(PyObject* /*self*/, PyObject* args)
{
	unsigned int feature;
	bool set;

	if (!PyArg_ParseTuple(args, "ib", &feature, &set)) {
		return nullptr;
	}

	if (set) {
		core->SetFeature(EnumIndex<GFFlags>(feature));
	} else {
		core->ClearFeature(EnumIndex<GFFlags>(feature));
	}
	Py_RETURN_NONE;
}

PyDoc_STRVAR(GemRB_GetMultiClassPenalty__doc,
	     "===== GetMultiClassPenalty =====\n\
\n\
**Prototype:** GemRB.GetMultiClassPenalty (globalID)\n\
\n\
**Description:** Returns the experience penalty from unsynced classes.\n\
\n\
**Parameters:**\n\
  * globalID - party ID or global ID of the actor to use\n\
\n\
**Return value:** integer");

static PyObject* GemRB_GetMultiClassPenalty(PyObject* /*self*/, PyObject* args)
{
	int globalID;

	if (!PyArg_ParseTuple(args, "i", &globalID)) {
		return AttributeError(GemRB_GetMultiClassPenalty__doc);
	}
	GET_GAME();
	GET_ACTOR_GLOBAL();

	return PyLong_FromLong(actor->GetFavoredPenalties());
}

static PyMethodDef GemRBMethods[] = {
	METHOD(ActOnPC, METH_VARARGS),
	METHOD(AddGameTypeHint, METH_VARARGS),
	METHOD(AddNewArea, METH_VARARGS),
	METHOD(ApplyEffect, METH_VARARGS),
	METHOD(ApplySpell, METH_VARARGS),
	METHOD(CanUseItemType, METH_VARARGS),
	METHOD(ChangeContainerItem, METH_VARARGS),
	METHOD(ChangeItemFlag, METH_VARARGS),
	METHOD(ChangeStoreItem, METH_VARARGS),
	METHOD(ChargeSpells, METH_VARARGS),
	METHOD(CheckClassLevel5e, METH_VARARGS),
	METHOD(CheckFeatCondition, METH_VARARGS),
	METHOD(CheckSpecialSpell, METH_VARARGS),
	METHOD(CheckVar, METH_VARARGS),
	METHOD(ClearActions, METH_VARARGS),
	METHOD(CloseRighthandStore, METH_NOARGS),
	METHOD(ConsoleWindowLog, METH_VARARGS),
	METHOD(ConsolidateLoot, METH_VARARGS),
	METHOD(CountEffects, METH_VARARGS),
	METHOD(CountSpells, METH_VARARGS),
	METHOD(CreateCreature, METH_VARARGS),
	METHOD(CreateItem, METH_VARARGS),
	METHOD(CreateMovement, METH_VARARGS),
	METHOD(CreatePlayer, METH_VARARGS),
	METHOD(CreateString, METH_VARARGS),
	METHOD(CreateView, METH_VARARGS),
	METHOD(DeleteSaveGame, METH_VARARGS),
	METHOD(DispelEffect, METH_VARARGS),
	METHOD(DisplayString, METH_VARARGS),
	METHOD(DragItem, METH_VARARGS),
	METHOD(BeginCommandBatch, METH_NOARGS),
	METHOD(DropDraggedItem, METH_VARARGS),
	METHOD(EndCommandBatch, METH_NOARGS),
	METHOD(DumpActor, METH_VARARGS),
	METHOD(EnableCheatKeys, METH_VARARGS),
	METHOD(DismissTextScreen, METH_VARARGS),
	METHOD(GetSessionSeats, METH_NOARGS),
	METHOD(GetPlayerSeat, METH_VARARGS),
	METHOD(AssignPlayerSeat, METH_VARARGS),
	METHOD(GetSeatPermissions, METH_VARARGS),
	METHOD(SetSeatPermissions, METH_VARARGS),
	METHOD(EndCutSceneMode, METH_NOARGS),
	METHOD(EnterGame, METH_NOARGS),
	METHOD(EnterStore, METH_VARARGS),
	METHOD(EvaluateString, METH_VARARGS),
	METHOD(ExecuteString, METH_VARARGS),
	METHOD(ExploreArea, METH_VARARGS),
	METHOD(FillPlayerInfo, METH_VARARGS),
	METHOD(FindItem, METH_VARARGS),
	METHOD(FindStoreItem, METH_VARARGS),
	METHOD(GameControlGetTargetMode, METH_NOARGS),
	METHOD(GameControlLocateActor, METH_VARARGS),
	METHOD(GameControlSetScreenFlags, METH_VARARGS),
	METHOD(GameControlSetTargetMode, METH_VARARGS),
	METHOD(GameControlToggleAlwaysRun, METH_NOARGS),
	METHOD(GameGetExpansion, METH_NOARGS),
	METHOD(GameGetFirstSelectedActor, METH_NOARGS),
	METHOD(GameGetFirstSelectedPC, METH_NOARGS),
	METHOD(GameGetFormation, METH_VARARGS),
	METHOD(GameGetPartyGold, METH_NOARGS),
	METHOD(GameGetReputation, METH_NOARGS),
	METHOD(GameGetSelectedPCSingle, METH_VARARGS),
	METHOD(GameIsBeastKnown, METH_VARARGS),
	METHOD(GameIsPCSelected, METH_VARARGS),
	METHOD(GamePause, METH_VARARGS),
	METHOD(GetTextScreen, METH_NOARGS),

	METHOD(GameSelectPC, METH_VARARGS),
	METHOD(GameSelectPCSingle, METH_VARARGS),
	METHOD(GameSetExpansion, METH_VARARGS),
	METHOD(GameSetFormation, METH_VARARGS),
	METHOD(GameSetPartyGold, METH_VARARGS),
	METHOD(GameSetPartySize, METH_VARARGS),
	METHOD(GameSetProtagonistMode, METH_VARARGS),
	METHOD(GameSetReputation, METH_VARARGS),
	METHOD(GameSetScreenFlags, METH_VARARGS),
	METHOD(GameSwapPCs, METH_VARARGS),
	METHOD(GetAbilityBonus, METH_VARARGS),
	METHOD(GetAreaInfo, METH_NOARGS),
	METHOD(GetAvatarsValue, METH_VARARGS),
	METHOD(GetClassLevels5e, METH_VARARGS),
	METHOD(GetCombatDetails, METH_VARARGS),
	METHOD(GetContainer, METH_VARARGS),
	METHOD(GetContainerItem, METH_VARARGS),
	METHOD(GetCurrentArea, METH_NOARGS),
	METHOD(GetDamageReduction, METH_VARARGS),
	METHOD(GetEffects, METH_VARARGS),
	METHOD(GetEquipmentInfo, METH_VARARGS),
	METHOD(GetEquippedAmmunition, METH_VARARGS),
	METHOD(GetEquippedQuickSlot, METH_VARARGS),
	METHOD(GetGUIFlags, METH_VARARGS),
	METHOD(GetGamePreview, METH_VARARGS),
	METHOD(GetGameString, METH_VARARGS),
	METHOD(GetGameTime, METH_NOARGS),
	METHOD(GetGameVar, METH_VARARGS),
	METHOD(GetINIBeastsKey, METH_VARARGS),
	METHOD(GetINIPartyCount, METH_NOARGS),
	METHOD(GetINIPartyKey, METH_VARARGS),
	METHOD(GetINIQuestsKey, METH_VARARGS),
	METHOD(GetInventoryInfo, METH_VARARGS),
	METHOD(GetItem, METH_VARARGS),
	METHOD(GetJournalEntry, METH_VARARGS),
	METHOD(GetJournalSize, METH_VARARGS),
	METHOD(GetKnownSpell, METH_VARARGS),
	METHOD(GetKnownSpellsCount, METH_VARARGS),
	METHOD(GetMaxEncumbrance, METH_VARARGS),
	METHOD(GetMazeEntry, METH_VARARGS),
	METHOD(GetMazeHeader, METH_NOARGS),
	METHOD(GetMemorizableSpellsCount, METH_VARARGS),
	METHOD(GetMemorizedSpell, METH_VARARGS),
	METHOD(GetMemorizedSpellsCount, METH_VARARGS),
	METHOD(GetModalState, METH_VARARGS),
	METHOD(GetMultiClassPenalty, METH_VARARGS),
	METHOD(GetPCStats, METH_VARARGS),
	METHOD(GetPartySize, METH_NOARGS),
	METHOD(GetPlayerActionRow, METH_VARARGS),
	METHOD(GetPlayerLevel, METH_VARARGS),
	METHOD(GetPlayerName, METH_VARARGS),
	METHOD(GetPlayerPortrait, METH_VARARGS),
	METHOD(GetPlayerScript, METH_VARARGS),
	METHOD(GetPlayerSound, METH_VARARGS),
	METHOD(GetPlayerStat, METH_VARARGS),
	METHOD(GetPlayerStates, METH_VARARGS),
	METHOD(GetPlayerString, METH_VARARGS),
	METHOD(GetRadialMenuAnchor, METH_NOARGS),
	METHOD(GetRadialPage, METH_VARARGS),
	METHOD(GetRumour, METH_VARARGS),
	METHOD(GetSaveGames, METH_VARARGS),
	METHOD(GetSelectedActors, METH_NOARGS),
	METHOD(GetSelectedSize, METH_NOARGS),
	METHOD(GetSlotItem, METH_VARARGS),
	METHOD(GetSlotType, METH_VARARGS),
	METHOD(GetSlots, METH_VARARGS),
	METHOD(GetSpell, METH_VARARGS),
	METHOD(GetSpellCastOn, METH_VARARGS),
	METHOD(GetSpellFailure, METH_VARARGS),
	METHOD(GetSpelldata, METH_VARARGS),
	METHOD(GetSpelldataIndex, METH_VARARGS),
	METHOD(GetSprite, METH_VARARGS),
	METHOD(GetSprite, METH_VARARGS),
	METHOD(GetStore, METH_VARARGS),
	METHOD(GetStoreCure, METH_VARARGS),
	METHOD(GetStoreDrink, METH_VARARGS),
	METHOD(GetStoreItem, METH_VARARGS),
	METHOD(GetString, METH_VARARGS),
	METHOD(GetSystemVariable, METH_VARARGS),
	METHOD(GetToken, METH_VARARGS),
	METHOD(GetVar, METH_VARARGS),
	METHOD(GetView, METH_VARARGS),
	METHOD(HardEndPL, METH_NOARGS),
	METHOD(HasFeat, METH_VARARGS),
	METHOD(HasResource, METH_VARARGS),
	METHOD(HasSpecialItem, METH_VARARGS),
	METHOD(HasSpecialSpell, METH_VARARGS),
	METHOD(IncreaseReputation, METH_VARARGS),
	METHOD(IsDraggingItem, METH_NOARGS),
	METHOD(IsDualWielding, METH_VARARGS),
	METHOD(IsValidStoreItem, METH_VARARGS),
	METHOD(LearnSpell, METH_VARARGS),
	METHOD(LeaveContainer, METH_VARARGS),
	METHOD(LeaveParty, METH_VARARGS),
	METHOD(LeaveStore, METH_VARARGS),
	METHOD(LoadGame, METH_VARARGS),
	METHOD(LoadMusicPL, METH_VARARGS),
	METHOD(LoadRighthandStore, METH_VARARGS),
	METHOD(LoadSymbol, METH_VARARGS),
	METHOD(LoadTable, METH_VARARGS),
	METHOD(LoadWindow, METH_VARARGS),
	METHOD(Log, METH_VARARGS),
	METHOD(MemorizeSpell, METH_VARARGS),
	METHOD(ModifyEffect, METH_VARARGS),
	METHOD(MoveToArea, METH_VARARGS),
	METHOD(PlayMovie, METH_VARARGS),
	METHOD(PlaySound, METH_VARARGS),
	METHOD(PrepareSpontaneousCast, METH_VARARGS),
	METHOD(GetCombat5e, METH_VARARGS),
	METHOD(GetReactions5e, METH_VARARGS),
	METHOD(SetReaction5e, METH_VARARGS),
	METHOD(GetReactionPrompts5e, METH_NOARGS),
	METHOD(GetTurnBased5e, METH_NOARGS),
	METHOD(AnswerReaction5e, METH_VARARGS),
	METHOD(Disengage5e, METH_VARARGS),
	METHOD(GetFeatureChoices5e, METH_VARARGS),
	METHOD(ChooseFeature5e, METH_VARARGS),
	METHOD(EndTurn5e, METH_NOARGS),
	METHOD(RollAbilities5e, METH_VARARGS),
	METHOD(GetBackgrounds5e, METH_NOARGS),
	METHOD(CheckBackground5e, METH_VARARGS),
	METHOD(ApplyBackground5e, METH_VARARGS),
	METHOD(SavePregenerated5e, METH_VARARGS),
	METHOD(CheckImport5e, METH_VARARGS),
	METHOD(GetPool5e, METH_VARARGS),
	METHOD(Upcast5e, METH_VARARGS),
	METHOD(Prepare5e, METH_VARARGS),
	METHOD(GetSlotPool5e, METH_VARARGS),
	METHOD(GetGameOptions5e, METH_VARARGS),
	METHOD(SetGameOption5e, METH_VARARGS),
	METHOD(Quit, METH_NOARGS),
	METHOD(QuitGame, METH_NOARGS),
	METHOD(RemoveEffects, METH_VARARGS),
	METHOD(RemoveItem, METH_VARARGS),
	METHOD(RemoveScriptingRef, METH_VARARGS),
	METHOD(RemoveSpell, METH_VARARGS),
	METHOD(RemoveView, METH_VARARGS),
	METHOD(RestParty, METH_VARARGS),
	METHOD(RevealArea, METH_VARARGS),
	METHOD(Roll, METH_VARARGS),
	METHOD(RunRestScripts, METH_NOARGS),
	METHOD(SaveCharacter, METH_VARARGS),
	METHOD(SaveConfig, METH_NOARGS),
	METHOD(CanSave, METH_NOARGS),
	METHOD(SaveGame, METH_VARARGS),
	METHOD(SetDefaultActions, METH_VARARGS),
	METHOD(SetEquippedQuickSlot, METH_VARARGS),
	METHOD(SetFeat, METH_VARARGS),
	METHOD(SetFeature, METH_VARARGS),
	METHOD(SetFullScreen, METH_VARARGS),
	METHOD(SetGamma, METH_VARARGS),
	METHOD(SetGlobal, METH_VARARGS),
	METHOD(SetJournalEntry, METH_VARARGS),
	METHOD(SetMapAnimation, METH_VARARGS),
	METHOD(SetMapDoor, METH_VARARGS),
	METHOD(SetMapExit, METH_VARARGS),
	METHOD(SetMapRegion, METH_VARARGS),
	METHOD(SetMapnote, METH_VARARGS),
	METHOD(SetMasterScript, METH_VARARGS),
	METHOD(GetCampaign, METH_NOARGS),
	METHOD(GetCampaigns, METH_NOARGS),
	METHOD(SelectCampaign, METH_VARARGS),
	METHOD(SetMazeData, METH_VARARGS),
	METHOD(SetMazeEntry, METH_VARARGS),
	METHOD(SetMemorizableSpellsCount, METH_VARARGS),
	METHOD(SetModalState, METH_VARARGS),
	METHOD(SetMouseScrollSpeed, METH_VARARGS),
	METHOD(SetNextScript, METH_VARARGS),
	METHOD(SetPlayerDialog, METH_VARARGS),
	METHOD(SetPlayerName, METH_VARARGS),
	METHOD(SetPlayerScript, METH_VARARGS),
	METHOD(SetPlayerSound, METH_VARARGS),
	METHOD(SetPlayerStat, METH_VARARGS),
	METHOD(SetPlayerString, METH_VARARGS),
	METHOD(SetPurchasedAmount, METH_VARARGS),
	METHOD(SetRadialMenu, METH_VARARGS),
	METHOD(SetRadialMenuSelection, METH_VARARGS),
	METHOD(SetTimedEvent, METH_VARARGS),
	METHOD(SetTimer, METH_VARARGS),
	METHOD(GetSessionInfo, METH_NOARGS),
	METHOD(SessionNewGame, METH_VARARGS),
	METHOD(SessionStartGame, METH_NOARGS),
	METHOD(SessionContinue, METH_VARARGS),
	METHOD(SessionRollAbilities, METH_VARARGS),
	METHOD(SessionDescribe, METH_VARARGS),
	METHOD(SessionSubmitCharacter, METH_VARARGS),
	METHOD(SessionCreateLocal, METH_VARARGS),
	METHOD(SessionHold, METH_VARARGS),
	METHOD(SessionCharacterFiles, METH_NOARGS),
	METHOD(SessionOfferPortrait, METH_VARARGS),
	METHOD(SessionOfferVoiceSet, METH_VARARGS),
	METHOD(SessionImportCharacter, METH_VARARGS),
	METHOD(SessionConvertImport, METH_VARARGS),
	METHOD(IsConverted5e, METH_VARARGS),
	METHOD(SessionExportCharacter, METH_VARARGS),
	METHOD(SessionRequestFile, METH_VARARGS),
	METHOD(SessionPickedFile, METH_NOARGS),
	METHOD(SessionLevelUp, METH_VARARGS),
	METHOD(SessionLevelUpInfo, METH_VARARGS),
	METHOD(SetToken, METH_VARARGS),
	METHOD(SetVar, METH_VARARGS),
	METHOD(SetupMaze, METH_VARARGS),
	METHOD(SetupQuickItemSlot, METH_VARARGS),
	METHOD(SetupQuickSlot, METH_VARARGS),
	METHOD(SetupQuickSpell, METH_VARARGS),
	METHOD(SoftEndPL, METH_NOARGS),
	METHOD(SpellCast, METH_VARARGS),
	METHOD(TakeClassLevel5e, METH_VARARGS),
	METHOD(StealFailed, METH_NOARGS),
	METHOD(StoreService, METH_VARARGS),
	METHOD(StoreTrade, METH_VARARGS),
	METHOD(UnmemorizeSpell, METH_VARARGS),
	METHOD(UpdateTooltipDelay, METH_VARARGS),
	METHOD(UpdateVolume, METH_VARARGS),
	METHOD(UpdateWorldMap, METH_VARARGS),
	METHOD(UseItem, METH_VARARGS),
	METHOD(ValidTarget, METH_VARARGS),
	METHOD(VerbalConstant, METH_VARARGS),
	// terminating entry
	{ nullptr, nullptr, 0, nullptr }
};

static PyMethodDef GemRBInternalMethods[] = {
	METHOD(Button_EnableBorder, METH_VARARGS),
	METHOD(Button_SetActionIcon, METH_VARARGS),
	METHOD(Button_SetAnchor, METH_VARARGS),
	METHOD(Button_SetAnimation, METH_VARARGS),
	METHOD(Button_SetBorder, METH_VARARGS),
	METHOD(Button_SetHotKey, METH_VARARGS),
	METHOD(Button_SetItemIcon, METH_VARARGS),
	METHOD(Button_SetOverlay, METH_VARARGS),
	METHOD(Button_SetPLT, METH_VARARGS),
	METHOD(Button_SetPicture, METH_VARARGS),
	METHOD(Button_SetPictureClipping, METH_VARARGS),
	METHOD(Button_SetPushOffset, METH_VARARGS),
	METHOD(Button_SetSpellIcon, METH_VARARGS),
	METHOD(Button_SetSprites, METH_VARARGS),
	METHOD(Button_SetState, METH_VARARGS),
	METHOD(Control_QueryText, METH_VARARGS),
	METHOD(Control_SetAction, METH_VARARGS),
	METHOD(Control_SetActionInterval, METH_VARARGS),
	METHOD(Control_SetColor, METH_VARARGS),
	METHOD(Control_SetFont, METH_VARARGS),
	METHOD(Control_SetStatus, METH_VARARGS),
	METHOD(Control_SetText, METH_VARARGS),
	METHOD(Control_SetValue, METH_VARARGS),
	METHOD(Control_SetVarAssoc, METH_VARARGS),
	METHOD(SaveGame_GetDate, METH_VARARGS),
	METHOD(SaveGame_GetGameDate, METH_VARARGS),
	METHOD(SaveGame_GetName, METH_VARARGS),
	METHOD(SaveGame_GetPortrait, METH_VARARGS),
	METHOD(SaveGame_GetPreview, METH_VARARGS),
	METHOD(SaveGame_GetSaveID, METH_VARARGS),
	METHOD(Scrollable_Scroll, METH_VARARGS),
	METHOD(Symbol_GetValue, METH_VARARGS),
	METHOD(Table_FindValue, METH_VARARGS),
	METHOD(Table_GetColumnCount, METH_VARARGS),
	METHOD(Table_GetColumnIndex, METH_VARARGS),
	METHOD(Table_GetColumnName, METH_VARARGS),
	METHOD(Table_GetRowCount, METH_VARARGS),
	METHOD(Table_GetRowIndex, METH_VARARGS),
	METHOD(Table_GetRowName, METH_VARARGS),
	METHOD(Table_GetValue, METH_VARARGS),
	METHOD(TextArea_Append, METH_VARARGS),
	METHOD(TextArea_ListResources, METH_VARARGS),
	METHOD(TextArea_SetChapterText, METH_VARARGS),
	METHOD(TextArea_SetOptions, METH_VARARGS),
	METHOD(TextEdit_SetBufferLength, METH_VARARGS),
	METHOD(View_AddAlias, METH_VARARGS),
	METHOD(View_AddSubview, METH_VARARGS),
	METHOD(View_Focus, METH_VARARGS),
	METHOD(View_GetFrame, METH_VARARGS),
	METHOD(View_SetBackground, METH_VARARGS),
	METHOD(View_SetEventProxy, METH_VARARGS),
	METHOD(View_SetFlags, METH_VARARGS),
	METHOD(View_SetFrame, METH_VARARGS),
	METHOD(View_SetResizeFlags, METH_VARARGS),
	METHOD(View_SetTooltip, METH_VARARGS),
	METHOD(Window_Focus, METH_VARARGS),
	METHOD(Window_SetAction, METH_VARARGS),
	METHOD(Window_SetupEquipmentIcons, METH_VARARGS),
	METHOD(Window_ShowModal, METH_VARARGS),
	METHOD(WorldMap_GetDestinationArea, METH_VARARGS),
	// terminating entry
	{ nullptr, nullptr, 0, nullptr }
};

GUIScript::GUIScript(void)
{
	gs = this;
}

GUIScript::~GUIScript(void)
{
	if (Py_IsInitialized()) {
		if (pModule) {
			Py_DECREF(pModule);
		}
		Py_Finalize();
	}

	GUIAction[0] = -1; // recache when running multiple gametype tests

	// free the memory from the global scrollbar template
	auto view = ScriptingRefCast<View>(ScriptEngine::GetScriptingRef("SBGLOB", 0));
	delete view;
}

PyDoc_STRVAR(GemRB__doc,
	     "Module exposing GemRB data and engine internals\n\n"
	     "This module exposes to python GUIScripts GemRB engine data and internals. "
	     "It's implemented in gemrb/plugins/GUIScript/GUIScript.cpp");

PyDoc_STRVAR(GemRB_internal__doc,
	     "Internal module for GemRB metaclasses.\n\n"
	     "This module is only for implementing GUIClass.py."
	     "It's implemented in gemrb/plugins/GUIScript/GUIScript.cpp");

/** Initialization Routine */

PyMODINIT_FUNC PyInit__GemRB();
PyMODINIT_FUNC PyInit_GemRB();

PyMODINIT_FUNC
	PyInit__GemRB()
{
	static PyModuleDef moddef = {
		PyModuleDef_HEAD_INIT,
		"_GemRB", /* m_name */
		GemRB_internal__doc, /* m_doc */
		-1, /* m_size */
		GemRBInternalMethods, /* m_methods */
		nullptr, /* m_reload */
		nullptr, /* m_traverse */
		nullptr, /* m_clear */
		nullptr, /* m_free */
	};
	return PyModule_Create(&moddef);
}

PyMODINIT_FUNC
	PyInit_GemRB()
{
	static PyModuleDef moddef = {
		PyModuleDef_HEAD_INIT,
		"GemRB", /* m_name */
		GemRB__doc, /* m_doc */
		-1, /* m_size */
		GemRBMethods, /* m_methods */
		nullptr, /* m_reload */
		nullptr, /* m_traverse */
		nullptr, /* m_clear */
		nullptr, /* m_free */
	};
	return PyModule_Create(&moddef);
}

bool GUIScript::Init(void)
{
	// Add built-in modules, before Py_Initialize
	if (PyImport_AppendInittab("GemRB", PyInit_GemRB) == -1) {
		return false;
	}
	if (PyImport_AppendInittab("_GemRB", PyInit__GemRB) == -1) {
		return false;
	}

	Py_Initialize();
	if (!Py_IsInitialized()) {
		return false;
	}

	PyObject* pGemRB = PyImport_ImportModule("GemRB");
	PyObject* pMainMod = PyImport_AddModule("__main__");
	/* pMainMod is a borrowed reference */
	pMainDic = PyModule_GetDict(pMainMod);
	/* pMainDic is a borrowed reference */

	path_t path = PathJoin(core->config.GUIScriptsPath, "GUIScripts");

	char string[256] = "path";
	PyObject* sysPath = PySys_GetObject(string);
	if (!sysPath) {
		Log(ERROR, "GUIScripts", "Unable to set 'sys.path'.");
		return false;
	}

	// Add generic script path early, so GameType detection works
	PyObject* pyPath = PyString_FromStringObj(path);
	PyList_Insert(sysPath, 0, pyPath);
	Py_DecRef(pyPath);

	PyModule_AddStringConstant(pGemRB, "GEMRB_VERSION", GEMRB_STRING);

	path_t main = PathJoin(path, "Main.py");
	if (!ExecFile(main.c_str())) {
		Log(ERROR, "GUIScript", "Failed to execute {}", main);
		return false;
	}

	snprintf(string, 255, "GemRB.Version = '%s'", VERSION_GEMRB);
	PyRun_SimpleString(string);

	// Detect GameType if it was set to auto
	if (core->config.GameType == "auto") {
		Autodetect();
	}

	// use the iwd guiscripts for how, but leave its override
	// same for bg2 vs bg2ee and bg1ee, while iwdee might need a different approach
	path_t path2;
	if (core->config.GameType == "how") {
		path2 = PathJoin(path, "iwd");
	} else if (core->config.GameType == "bg2ee" || core->config.GameType == "bgee") {
		path2 = PathJoin(path, "bg2");
	} else {
		path2 = PathJoin(path, core->config.GameType);
	}

	// GameType-specific import path must have a higher priority than
	// the generic one, so insert it before it
	PyList_Insert(sysPath, 0, PyString_FromStringObj(path2));
	// also add python/ as a game path subdir for mod provided python overrides
	path2 = PathJoin(core->config.GamePath, "python");
	PyList_Insert(sysPath, 0, PyString_FromStringObj(path2));
	// the final python search path order is: mod, game, shared, system

	PyModule_AddStringConstant(pGemRB, "GameType", core->config.GameType.c_str());

	PyObject* pClassesMod = PyImport_AddModule("GUIClasses");
	/* pClassesMod is a borrowed reference */
	pGUIClasses = PyModule_GetDict(pClassesMod);
	/* pGUIClasses is a borrowed reference */

	PyObject* pFunc = PyDict_GetItemString(pMainDic, "Init");
	if (!CallObjectWrapper(pFunc, nullptr)) {
		Log(ERROR, "GUIScript", "Failed to execute Init() in {}", main);
		PyErr_Print();
		return false;
	}

	return true;
}

bool GUIScript::Autodetect(void)
{
	Log(MESSAGE, "GUIScript", "Detecting GameType.");

	DirectoryIterator iter(PathJoin(core->config.GUIScriptsPath, "GUIScripts"));
	if (!iter)
		return false;

	iter.SetFlags(DirectoryIterator::Directories);
	do {
		const path_t& dirent = iter.GetName();
		path_t moduleName = PathJoin(core->config.GUIScriptsPath, "GUIScripts", dirent, "Autodetect.py");
		ExecFile(moduleName.c_str());
	} while (++iter);

	if (!gameTypeHint.empty()) {
		Log(MESSAGE, "GUIScript", "Detected GameType: {}", gameTypeHint);
		core->config.GameType = gameTypeHint;
		return true;
	} else {
		Log(ERROR, "GUIScript", "Failed to detect game type.");
		return false;
	}
}

bool GUIScript::LoadScript(const std::string& filename)
{
	if (!Py_IsInitialized()) {
		return false;
	}
	Log(MESSAGE, "GUIScript", "Loading Script {}.", filename);

	PyObject* pName = PyString_FromStringObj(filename);
	/* Error checking of pName left out */
	if (!pName) {
		Log(ERROR, "GUIScript", "Failed to create filename for script \"{}\".", filename);
		return false;
	}

	if (pModule) {
		Py_DECREF(pModule);
	}

	pModule = PyImport_Import(pName);
	Py_DECREF(pName);

	if (pModule) {
		pDict = PyModule_GetDict(pModule);
		if (PyDict_Merge(pDict, pMainDic, false) == -1)
			return false;
		/* pDict is a borrowed reference */
	} else {
		PyErr_Print();
		Log(ERROR, "GUIScript", "Failed to load script \"{}\".", filename);
		return false;
	}
	return true;
}

static PyObject* ParamToPython(const GUIScript::Parameter& p)
{
	const std::type_info& type = p.Type();

	if (type == typeid(char*)) {
		return PyString_FromString(p.Value<char*>());
	} else if (type == typeid(String&)) {
		return PyString_FromStringObj(p.Value<String>());
	} else if (type == typeid(std::string&)) {
		return PyString_FromStringObj(p.Value<std::string>());
	} else if (type == typeid(long)) {
		return PyLong_FromLong(p.Value<long>());
	} else if (type == typeid(unsigned long)) {
		return PyLong_FromUnsignedLong(p.Value<unsigned long>());
	} else if (type == typeid(std::nullptr_t)) {
		Py_RETURN_NONE;
	} else if (type == typeid(bool)) {
		return PyBool_FromLong(p.Value<bool>());
	} else if (type == typeid(Point)) {
		const Point& point = p.Value<Point>();
		return Py_BuildValue("{s:i,s:i}", "x", point.x, "y", point.y);
	} else if (type == typeid(Region)) {
		const Region& rgn = p.Value<Region>();
		return Py_BuildValue("{s:i,s:i,s:i,s:i}", "x", rgn.x, "y", rgn.y, "w", rgn.w, "h", rgn.h);
	} else if (type == typeid(View*)) {
		const View* view = p.Value<View*>();
		return gs->ConstructObjectForScriptable(view->GetScriptingRef());
	} else if (type == typeid(PyObject*)) {
		return p.Value<PyObject*>();
	} else {
		Log(ERROR, "GUIScript", "Unknown parameter type: %s", type.name());
		// need to insert a None placeholder so remaining parameters are correct
		Py_RETURN_NONE;
	}
}

GUIScript::Parameter GUIScript::RunFunction(const char* Modulename, const char* FunctionName, const FunctionParameters& params, bool report_error)
{
	// convert PyObject to C++ object
	PyObject* pyret = RunPyFunction(Modulename, FunctionName, params, report_error);
	Parameter ret; // failure state

	if (pyret) {
		if (PyBool_Check(pyret)) {
			ret = Parameter(bool(PyObject_IsTrue(pyret)));
		} else if (PyLong_Check(pyret)) {
			ret = Parameter(PyLong_AsLong(pyret));
		} else if (PyUnicode_Check(pyret)) {
			ret = Parameter(PyString_AsStringObj(pyret));
		} else if (pyret == Py_None) {
			// any python function that doesnt return a value returns None
			ret = Parameter(pyret);
		} else {
			Log(ERROR, "GUIScript", "Unhandled return type in {}::{}", Modulename, FunctionName);
			// this is a success, but we dont know how to convert it
			// still needs a value of some kind
			ret = Parameter(pyret);
		}
		Py_DecRef(pyret);
	}

	return ret;
}

/* Similar to RunFunction, but with parameters, and doesn't necessarily fail */
PyObject* GUIScript::RunPyFunction(const char* Modulename, const char* FunctionName, const FunctionParameters& params, bool report_error)
{
	size_t size = params.size();

	if (size) {
		auto pyParams = DecRef(PyTuple_New, size);

		for (size_t i = 0; i < size; ++i) {
			PyObject* pyParam = ParamToPython(params[i]); // a "stolen" reference for PyTuple_SetItem
			Py_INCREF(pyParam); // could depend on Python version, see #2198
			PyTuple_SetItem(pyParams, i, pyParam);
		}
		return RunPyFunction(Modulename, FunctionName, pyParams, report_error);
	} else {
		return RunPyFunction(Modulename, FunctionName, nullptr, report_error);
	}
}

PyObject* GUIScript::RunPyFunction(const char* moduleName, const char* functionName, PyObject* pArgs, bool report_error)
{
	if (!Py_IsInitialized()) {
		return nullptr;
	}

	PyObject* pyModule;
	if (moduleName) {
		pyModule = PyImport_ImportModule(moduleName);
	} else {
		pyModule = pModule;
		Py_XINCREF(pyModule);
	}
	if (!pyModule) {
		PyErr_Print();
		return nullptr;
	}
	PyObject* dict = PyModule_GetDict(pyModule);

	PyObject* pFunc = PyDict_GetItemString(dict, functionName);

	/* pFunc: Borrowed reference */
	if (!PyCallable_Check(pFunc)) {
		if (report_error) {
			Log(ERROR, "GUIScript", "Missing function: {} from {}", functionName, moduleName);
		}
		Py_DECREF(pyModule);
		return nullptr;
	}

	PyObject* pValue = CallObjectWrapper(pFunc, pArgs);
	if (!pValue) {
		if (PyErr_Occurred()) {
			PyErr_Print();
		}
	}
	Py_DECREF(pyModule);
	return pValue;
}

bool GUIScript::ExecFile(const char* file)
{
	FileStream fs;
	if (!fs.Open(file))
		return false;

	size_t len = fs.Remains();
	if (len <= 0)
		return false;

	std::string buffer(len, '\0');
	if (fs.Read(&buffer[0], len) == GEM_ERROR) {
		return false;
	}

	return ExecString(buffer);
}

/** Exec a single String */
bool GUIScript::ExecString(const std::string& string, bool feedback)
{
	PyObject* run = PyRun_String(string.c_str(), Py_file_input, pMainDic, pMainDic);

	if (run) {
		// success
		if (!feedback) {
			Py_DECREF(run);
			return true;
		}

		PyObject* pyGUI = PyImport_ImportModule("GUICommon");
		if (pyGUI) {
			PyObject* catcher = PyObject_GetAttrString(pyGUI, "outputFunnel");
			if (catcher) {
				PyObject* output = PyObject_GetAttrString(catcher, "lastLine");
				displaymsg->DisplayString(PyString_AsStringObj(output), GUIColors::WHITE, nullptr);
				Py_DECREF(catcher);
			}
			Py_DECREF(pyGUI);
		}

		Py_DECREF(run);
		return true;
	} else {
		// failure
		PyObject *ptype, *pvalue, *ptraceback;
		PyErr_Fetch(&ptype, &pvalue, &ptraceback);

		// the message: the exception as text (pvalue is the exception object, or none)
		String errorString = u"unknown error";
		PyObject* text = pvalue ? PyObject_Str(pvalue) : nullptr;
		if (text && PyUnicode_Check(text)) errorString = PyString_AsStringObj(text);
		Py_XDECREF(text);
		PyErr_Clear();
		Log(ERROR, "GUIScript", "{}", fmt::WideToChar { errorString });
		if (displaymsg) displaymsg->DisplayString(u"Error: " + errorString, GUIColors::RED, nullptr);

		Py_XDECREF(ptype);
		Py_XDECREF(pvalue);
		Py_XDECREF(ptraceback);
	}
	PyErr_Clear();
	return false;
}

void GUIScript::AssignViewAttributes(PyObject* obj, View* view) const
{
	static PyObject* controlClass = PyDict_GetItemString(pGUIClasses, "GControl");
	static PyObject* windowClass = PyDict_GetItemString(pGUIClasses, "GWindow");

	PyObject_SetAttrString(obj, "Flags", DecRef(PyLong_FromLong, view->Flags()));
	Window* win = view->GetWindow();
	if (win) {
		PyObject* pywin = ConstructObjectForScriptable(win->GetScriptingRef());
		PyObject_SetAttrString(obj, "Window", pywin);
		Py_DecRef(pywin);
	} else {
		PyObject_SetAttrString(obj, "Window", Py_None);
	}

	if (PyObject_IsInstance(obj, controlClass)) {
		const Control* ctl = static_cast<Control*>(view);
		PyObject_SetAttrString(obj, "ControlID", DecRef(PyLong_FromUnsignedLong, ctl->ControlID));
		PyObject_SetAttrString(obj, "VarName", DecRef(PyString_FromStringView, ctl->DictVariable()));
		Control::value_t val = ctl->GetValue();
		if (val == Control::INVALID_VALUE) {
			PyObject_SetAttrString(obj, "Value", Py_None);
		} else {
			PyObject_SetAttrString(obj, "Value", DecRef(PyLong_FromUnsignedLong, val));
		}
	} else if (PyObject_IsInstance(obj, windowClass)) {
		const Window* win = static_cast<Window*>(view);
		PyObject_SetAttrString(obj, "HasFocus", DecRef(PyBool_FromLong, win->HasFocus()));
	}
}

PyObject* GUIScript::ConstructObjectForScriptable(const ScriptingRefBase* ref) const
{
	if (!ref) return RuntimeError("Cannot construct object with null ref.");

	PyObject* obj = ConstructObject(ref->ScriptingClass(), ref->Id);
	if (!obj) return RuntimeError("Failed to construct object");

	static PyObject* viewClass = PyDict_GetItemString(pGUIClasses, "GView");
	if (PyObject_IsInstance(obj, viewClass)) {
		PyObject_SetAttrString(obj, "SCRIPT_GROUP", DecRef(PyString_FromASCII<ScriptingGroup_t>, ref->ScriptingGroup()));
		View* view = ScriptingRefCast<View>(ref);
		AssignViewAttributes(obj, view);
	}

	return obj;
}

PyObject* GUIScript::ConstructObject(const std::string& pyclassname, ScriptingId id) const
{
	PyObject* kwargs = Py_BuildValue("{s:K}", "ID", id);
	PyObject* ret = gs->ConstructObject(pyclassname, nullptr, kwargs);
	Py_DECREF(kwargs);
	return ret;
}

PyObject* GUIScript::ConstructObject(const std::string& pyclassname, PyObject* pArgs, PyObject* kwArgs) const
{
	std::string classname = "G" + pyclassname;
	if (!pGUIClasses) {
		return RuntimeError(fmt::format("Tried to use an object ({}) before script compiled!", classname));
	}

	PyObject* cobj = PyDict_GetItemString(pGUIClasses, classname.c_str());
	if (!cobj) {
		return RuntimeError(fmt::format("Failed to lookup name '{}'", classname));
	}
	if (!pArgs) {
		// PyObject_Call requires pArgs not be NULL
		pArgs = PyTuple_New(0);
	} else {
		Py_INCREF(pArgs);
	}
	PyObject* ret = PyObject_Call(cobj, pArgs, kwArgs);
	Py_DECREF(pArgs);
	if (!ret) {
		return RuntimeError("Failed to call constructor");
	}
	return ret;
}

#include "plugindef.h"

GEMRB_PLUGIN(0x1B01BE6B, "GUI Script Engine (Python)")
PLUGIN_CLASS(IE_GUI_SCRIPT_CLASS_ID, GUIScript)
END_PLUGIN()
