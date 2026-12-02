/* carhacks/carselect.c — the carhacks car-select menu (see carhacks.h).
 *
 * A JERICHO frontend menu that REPLACES the stock "Choose A Ride" car-select
 * screen for a single-player Take a Ride. The reason is one row the stock screen
 * has no room for: WHICH CITY'S ROSTER the car list is drawn from.
 *
 *   < CAR >       left/right cycles the car inside the roster below
 *   < CITY: X >   left/right cycles CHICAGO/HAVANA/VEGAS/RIO - the roster (NEW)
 *   Ride          start the level with the picked car
 *   Back          back to whatever opened the car screen (Day/Night)
 *   Triangle      the same back, from any row (the engine's own back)
 *
 * The roster row sits directly BELOW the car row, as asked. The stock screen only
 * ever shows the LEVEL's own car list (carNumLookup[GameLevel]); this one lets
 * the player browse any of the four cities' lists. The icon is the engine's
 * own car-select art for the car's OWN city (JER_FE_MENU.get_preview), so a
 * Havana car previews with Havana's art while the level is Chicago. A bank or
 * a Driver 1 city has no CCARS.RAW: the host draws page <model> of
 * <LEV stem>.RAW beside the city's .LEV when that page is not empty, else
 * <LEV stem>.portraits/<model>.raw, else the shared CARHACKS fallback
 * (see docs/PORTRAITS.md). This menu only names the city and the model.
 *
 * Nothing about the engine's ASSET LOADING is changed. The stock screen still
 * runs its setup - which is what computes CarAvailability and loads the icon
 * background/palette - and we then show this menu in its place; Ride makes the
 * same call the stock screen's Select makes (SetState(STATE_GAMESTART)) with
 * wantedCar[] set the same way. Only the CHOICE is ours.
 *
 * The menu is shown by REPLACING the stock car screen on the nav stack
 * (jer_frontend_open_replace), not stacking over it, so Back/Triangle from this
 * menu return to whatever opened the car screen - the same destination the stock
 * car screen's own back gives. A push would leave the car screen on the back
 * stack and trap the player in a loop.
 *
 * With a multiplayer session live the stock car screen is replaced too: mp seats
 * players on its own chain, and the roster is offered so a joining player picks a
 * car, but Ride hands the launch back to mp rather than starting it
 * (JER_EVENT_MP_FRONTEND). See MP_ADAPTER.md.
 *
 * ROLE CARS. A session whose game mode wants one car per role (jer_carquery.h
 * JER_CARQ_ROLES; Cops n Robbers: a patrol car, then a getaway car) gets the
 * same menu once per role: the heading names the role, the roster shows only
 * the role's pool (police / not police, the engine's JerCarIsPolice), and the
 * Ride row reads Next until the last role. Each confirmed pick is reported
 * (JER_CARQ_ROLEPICK); only the last launches, with the car of the role the
 * session names (`launch`). Triangle steps back one role. A session that does
 * not answer, or a mode without roles, gets exactly the one-pick menu.
 */

#include "driver2.h"
#include "dr2types.h"		/* GAMETYPE / GAME_TAKEADRIVE */

#include "jericho.h"
#include "jer_console.h"	/* the unified status console: carhacks' player-facing lines */
#include "jer_events.h"
#include "jer_frontend.h"
#include "jer_net.h"		/* jer_net_is_active - a live session owns the car screen */

#include "system.h"		/* LevelNames[] */
#include "mission.h"		/* GameLevel, GameType, NumPlayers, wantedCar */
#include "state.h"		/* SetState, STATE_GAMESTART */

#include "carhacks.h"
#include "carid.h"
#include "cars.h"		/* CarModelPaletteCount: how many palettes a model has */
#include "carimport.h"
#include "net.h"
#include "models.h"		/* JerCarIsPolice: a role's pool (police / not police) */
#include "jer_carquery.h"	/* JER_CARQ_ROLES / JER_CARQ_ROLEPICK: the session's role cars */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Engine globals the menu reads (exported as C++ data symbols; the mod is
 * compiled C++, so a plain extern matches the export - the same pattern
 * carhacks.c already uses for these two). */
extern int  CarAvailability[CITY_COUNT][10];	/* frontend car list: [level][slot] */
extern char carNumLookup[CITY_COUNT][10];	/* frontend slot -> model number */

#define CHK_CITY_COUNT		CITY_COUNT	/* the engine's own table: D2's four, then the D1 car-data cities. Not a literal - a module that hardcodes 4 cannot see a city the game has grown. */
#define CHK_SLOTS		10	/* frontend slots per city (carNumLookup[city][0..9]) */
#define CHK_ROSTER_MAX		CHK_SLOTS

/* The stock frontend screen indices this flow is part of. They come from the
 * runtime screen table (DATA/SCRS.BIN): 0 main menu, 1 city, 3 time of day,
 * 14 car select - the "Take a Ride" chain. */
#define CHK_FE_SCREEN_MAIN	0
#define CHK_FE_SCREEN_TIMEOFDAY	3
#define CHK_FE_SCREEN_CAR	14

/* Menu rows. */
#define CHK_ROW_CAR		0
#define CHK_ROW_CITY		1
#define CHK_ROW_PALETTE		2
#define CHK_ROW_RIDE		3
#define CHK_ROW_BACK		4
#define CHK_ROW_COUNT		5

typedef struct CHK_ROSTER_ENTRY
{
	int slot;		/* frontend slot 0..9 */
	int model;		/* the model number that slot maps to */
} CHK_ROSTER_ENTRY;

/* ---------------------------------------------------------------------------
 * Menu state
 * ------------------------------------------------------------------------- */

static int gChkRosterCity;	/* which city's roster the car list is drawn from */
static int gChkCarIdx;		/* cursor into that roster */

static int gChkArmed;		/* the stock car screen has run its setup: show ours */
static int gChkWalked;		/* harness: the walk to the car screen happened */
static int gChkInFrontend;	/* a level has not started since we entered the menus */
static int gChkFrontendFrames;	/* frames since entering the menus (harness settle) */
static int gChkRode;		/* the harness has ridden once */
static int gChkSessionSeen;	/* a live mp session has been seen this run */
static int gChkAfterSession;	/* the session ended; GameType/NumPlayers are now stale */

static int gChkForceCity = -1;	/* harness: CHK_FORCE_ROSTER_CITY */
static int gChkForceCar = -1;	/* harness: CHK_FORCE_CAR */
static int gChkForceLevel = -1;	/* harness: CHK_FORCE_LEVEL (the synthetic level city) */
static int gChkForceMenu;	/* harness: CHK_FORCE_MENU - walk to the car screen */
static int gChkRosterLoggedCity = -1;	/* the city whose roster was last described */
static int gChkRosterLoggedCount = -1;	/* ...and what it offered then */

/* Role cars (JER_CARQ_ROLES): 0 = one ordinary pick. */
static JER_CARQ_ROLES_ARGS gChkRoles;
static int gChkRoleStep;			/* the role being picked, 0..count-1 */
static int gChkRolePickCity[JER_CARQ_ROLES_MAX];
static int gChkRolePickModel[JER_CARQ_ROLES_MAX];
static int gChkRolePickPalette[JER_CARQ_ROLES_MAX];

static JER_FE_ITEM gChkItems[CHK_ROW_COUNT];
static JER_FE_MENU gChkMenu =
{
	"chk.car",		/* id */
	gChkItems,		/* items */
	CHK_ROW_COUNT,		/* item_count */
	NULL,			/* on_enter */
	NULL,			/* userdata */
	"SELECT CAR",		/* title */
	NULL,			/* get_preview (set below, keeps the initializer readable) */
	NULL,			/* on_back (none - the engine's own back applies) */
	0,			/* row_w: the stock box (labels right-align at 590) */
	0,			/* row_step */
	2,			/* bottom_items: Ride and Back sit bottom-right */
	0, 0, 0
};

/* ---------------------------------------------------------------------------
 * The roster: the city's OWN frontend car list, filtered to what is available.
 *
 * The stock car screen builds CarAvailability for the level (its bSetup), which
 * is why this menu is only shown once that setup has run - reading it any
 * earlier would hand back the previous level's list.
 * ------------------------------------------------------------------------- */

/* The pool of the role being picked; ANY outside a role step. */
static int chkRolePool(void)
{
	if (gChkRoles.count <= 0 || gChkRoleStep < 0 || gChkRoleStep >= gChkRoles.count)
		return JER_CARQ_POOL_ANY;

	return gChkRoles.roles[gChkRoleStep].pool;
}

static int chkPoolKeeps(int pool, int city, int model)
{
	switch (pool)
	{
	case JER_CARQ_POOL_POLICE:
		return JerCarIsPolice(city, model) != 0;
	case JER_CARQ_POOL_CIVILIAN:
		return JerCarIsPolice(city, model) == 0;
	default:
		return 1;
	}
}

/* The heading: the role's title in a role step, the stock one otherwise. */
static void chkRoleTitle(void)
{
	gChkMenu.title = (gChkRoles.count > 0 && gChkRoleStep >= 0 && gChkRoleStep < gChkRoles.count)
		? gChkRoles.roles[gChkRoleStep].title : "SELECT CAR";
}

static int chkRosterBuild(int city, CHK_ROSTER_ENTRY* out, int max)
{
	int n = 0, slot;

	if (city < 0 || city >= CHK_CITY_COUNT)
		return 0;

	/* A role step shows the role's pool only. A pool this city cannot fill (no
	 * police car in its list) shows the whole list instead of nothing: the
	 * session refuses that pick and puts the player in a car of its own at the
	 * round start (mp's MpModeFilterPool makes the same call). */
	{
		int pool = chkRolePool();
		int want = 0;

		for (slot = 0; pool != JER_CARQ_POOL_ANY && slot < CHK_SLOTS; slot++)
			if (CarAvailability[city][slot] != 0 &&
				chkPoolKeeps(pool, city, (int)(unsigned char)carNumLookup[city][slot]))
				want++;

		if (want == 0)
			pool = JER_CARQ_POOL_ANY;

		for (slot = 0; slot < CHK_SLOTS; slot++)
		{
			int model = (int)(unsigned char)carNumLookup[city][slot];

			if (CarAvailability[city][slot] == 0)
				continue;

			if (!chkPoolKeeps(pool, city, model))
				continue;

			if (out != NULL && n < max)
			{
				out[n].slot = slot;
				out[n].model = model;
			}

			n++;
		}
	}

	/* Say what is NOT on offer, when a city's roster CHANGES rather than once per city: the
	 * screen builds a roster before the frontend's availability hook has filled the table, so
	 * the first read is the stock four cars and the next is the real list. Logging on change
	 * shows both, which is exactly the before-and-after worth having in a log. The reason
	 * comes from the same query that fills the table, so the two cannot disagree. */
	if (gChkRosterLoggedCity != city || gChkRosterLoggedCount != n)
	{
		char hidden[160];
		int first = 1;

		gChkRosterLoggedCity = city;
		gChkRosterLoggedCount = n;
		hidden[0] = 0;

		for (slot = 0; slot < CHK_SLOTS; slot++)
		{
			CHK_OFFER why = chkImportCanOffer(city, slot);
			size_t used;

			if (why == CHK_OFFER_OK)
				continue;

			used = strlen(hidden);

			if (used >= sizeof(hidden) - 32)
				continue;

			snprintf(hidden + used, sizeof(hidden) - used, "%s[%d] %s",
				first ? "" : ", ", slot, chkOfferReason(why));
			first = 0;
		}

		printInfo("[carhacks] car select: %s offers %d of %d slot(s)%s%s\n",
			chkCityName(city), n, CHK_SLOTS,
			(hidden[0] != 0) ? "; hidden: " : "", hidden);
	}

	return n;
}

static int chkRosterCount(int city)
{
	return chkRosterBuild(city, NULL, 0);
}

static void chkClampCursor(void)
{
	int n = chkRosterCount(gChkRosterCity);

	if (n <= 0)
		gChkCarIdx = 0;
	else if (gChkCarIdx >= n)
		gChkCarIdx = n - 1;
	else if (gChkCarIdx < 0)
		gChkCarIdx = 0;
}

/* ---------------------------------------------------------------------------
 * Menu rows
 * ------------------------------------------------------------------------- */

/* "< CAR 3 >" - the position in the roster; the icon shows which car. */
static void chkCarLabel(void* ud, char* out, int max)
{
	(void)ud;

	if (chkRosterCount(gChkRosterCity) <= 0)
	{
		snprintf(out, max, "< no cars >");
		return;
	}

	snprintf(out, max, "< CAR %d >", gChkCarIdx + 1);
}

/* "< CITY: CHICAGO >" - the new row, directly below the car row. */
static void chkCityLabel(void* ud, char* out, int max)
{
	(void)ud;

	snprintf(out, max, "< CITY: %s >", chkCityName(gChkRosterCity));
}

/* ---------------------------------------------------------------------------
 * Palette: the colour variant the player's car spawns in (main.c's
 * defaultPlayerPalette, which InitCar clamps to the model and mp saves as [mp]
 * palette). The count is CarModelPaletteCount for the selected model. A Driver 2
 * special is 1/1. A Driver 1 body (models 1..4 and 8..12) is 6/6; a column the
 * lump never wrote repeats at draw, it is not another car's paint.
 * ------------------------------------------------------------------------- */
extern u_char defaultPlayerPalette;

static int chkSelPaletteCount(void)
{
	CHK_ROSTER_ENTRY list[CHK_ROSTER_MAX];
	int n = chkRosterBuild(gChkRosterCity, list, CHK_ROSTER_MAX);

	if (n <= 0 || gChkCarIdx < 0 || gChkCarIdx >= n)
		return 1;

	return CarModelPaletteCount(gChkRosterCity, list[gChkCarIdx].model);
}

static void chkPaletteLabel(void* ud, char* out, int max)
{
	int n = chkSelPaletteCount();
	int cur = ((int)defaultPlayerPalette < n) ? (int)defaultPlayerPalette : 0;

	(void)ud;
	snprintf(out, max, "< PALETTE %d/%d >", cur + 1, n);
}

/* Left/Right: the car row moves the cursor, the city row moves the roster. */
static int chkSelAdjust(void* ud, int dir)
{
	int row = (int)(size_t)ud;

	if (row == CHK_ROW_CITY)
	{
		/* Step to a city this install can actually serve: a Driver 1 city whose data
		 * is not here is not offered at all (chkCityAssetsPresent), and neither is a
		 * configured runtime bank that is not installed, so the row must never rest
		 * on one and show an empty list. Driver 2's own four always answer yes, so
		 * the loop always terminates.
		 *
		 * JERICHO: wrap against the number of cities this install HAS
		 * (chkCityCount), not the row capacity - the bank rows are a range with
		 * holes in it, and wrapping at the capacity would step through rows that do
		 * not exist. */
		int step, pos = 0;
		int order[CITY_COUNT];
		int n = chkCityMenuOrder(order, CITY_COUNT);

		/* JERICHO: walk the forced menu order (PS1, PC, BETA, other banks), not row order. */
		for (step = 0; step < n; step++)
			if (order[step] == gChkRosterCity)
				pos = step;

		for (step = 0; step < n; step++)
		{
			pos = (pos + dir + n) % n;
			gChkRosterCity = order[pos];

			if (chkCitySelectable(gChkRosterCity))
				break;
		}

		chkClampCursor();

		printInfo("[carhacks] car select: roster city %s (%d car(s) available)\n",
			chkCityName(gChkRosterCity), chkRosterCount(gChkRosterCity));
	}
	else if (row == CHK_ROW_PALETTE)
	{
		int n = chkSelPaletteCount();
		int cur = ((int)defaultPlayerPalette < n) ? (int)defaultPlayerPalette : 0;

		if (n <= 1)
			return 1;	/* single-palette car: nothing to cycle, the choice is kept */

		defaultPlayerPalette = (u_char)((cur + dir + n) % n);
		printInfo("[carhacks] car select: palette %d/%d\n", (int)defaultPlayerPalette + 1, n);
	}
	else if (row == CHK_ROW_CAR)
	{
		int n = chkRosterCount(gChkRosterCity);

		if (n <= 0)
			return 0;

		gChkCarIdx = (gChkCarIdx + dir + n) % n;

		{
			CHK_ROSTER_ENTRY list[CHK_ROSTER_MAX];

			chkRosterBuild(gChkRosterCity, list, CHK_ROSTER_MAX);

			printInfo("[carhacks] car select: %s slot %d -> model %d\n",
				chkCityName(gChkRosterCity), list[gChkCarIdx].slot, list[gChkCarIdx].model);
		}
	}
	else
	{
		return 0;
	}

	/* the label AND the icon follow the cursor */
	jer_frontend_refresh();
	return 1;
}

/* The car icon: the picked car's OWN city + model, so the engine draws that
 * city's art whatever level we are in. The host prefers <stem>.RAW page
 * <model>, then <stem>.portraits/<model>.raw. A Driver 2 city with neither
 * keeps the stock slot page. A bank or a Driver 1 city with neither draws
 * the shared CARHACKS fallback. */
static void chkSelPreview(void* ud, int* city, int* model)
{
	CHK_ROSTER_ENTRY list[CHK_ROSTER_MAX];
	int n;

	(void)ud;

	*city = -1;
	*model = -1;

	n = chkRosterBuild(gChkRosterCity, list, CHK_ROSTER_MAX);

	if (gChkCarIdx < 0 || gChkCarIdx >= n)
		return;

	*city = gChkRosterCity;
	*model = list[gChkCarIdx].model;
}

/* ---------------------------------------------------------------------------
 * Ride
 * ------------------------------------------------------------------------- */

/* Start the level with the car at `idx` of `city`'s roster.
 *
 * This is the stock car screen's Select, exactly: wantedCar[] is what the engine
 * matches against residentCarModels[] to decide which slot to spawn the player
 * in (players.c, InitPlayer). Nothing else about the launch changes, so the
 * level's asset loading is untouched - which is the whole reason the choice can
 * be replaced without touching the load. */
static int chkRideModel(int city, int model);

static int chkRideWith(int city, int idx)
{
	CHK_ROSTER_ENTRY list[CHK_ROSTER_MAX];
	int n;

	if (city < 0 || city >= CHK_CITY_COUNT)
		return 0;

	n = chkRosterBuild(city, list, CHK_ROSTER_MAX);

	if (idx < 0 || idx >= n)
	{
		/* Player-facing: the pick could not be started, so tell them (the menu
		 * normally prevents this, but a refused Ride must not be silent). */
		jer_console_log("[carhacks] car select: ride refused - no car %d in %s's roster (%d available)",
			idx, chkCityName(city), n);
		return 0;
	}

	gChkRosterCity = city;
	chkClampCursor();

	printInfo("[carhacks] car select: RIDE %s slot %d -> model %d\n",
		chkCityName(city), list[idx].slot, list[idx].model);

	return chkRideModel(city, list[idx].model);
}

/* Start the level with (city, model): the part of Ride after the roster lookup,
 * shared with a role step's launch. */
static int chkRideModel(int city, int model)
{
	if (city < 0 || city >= CHK_CITY_COUNT || model < 0)
		return 0;

	/* the pick is the module's single source of truth for "the player's car":
	 * carhacks.c turns it into the level's cross-city import (carimport.c) */
	chkImportSetLocalPick(city, model);

	/* and tell a session, so the host can fold it into the agreed set (net.c) */
	chkNetAdvertisePick(city, model);

	/* wantedCar[] holds a MODEL (mission.c matches it against the model each resident slot
	 * carries, and players.c derives the slot from it), which is why the menu writes the
	 * model and not the slot the import will use - that slot does not exist yet at Ride
	 * time, and the engine's own import preference resolves the model to it later. A change
	 * that wrote the slot here (and at the import) has been reverted: it made a guest pick
	 * resolve to no model and fall back to the level's first car. */
	wantedCar[0] = model;

	printInfo("[carhacks] car select: RIDE %s model %d (level city %s) wantedCar=%d\n",
		chkCityName(city), model, chkCityName(GameLevel), wantedCar[0]);

	/* A LIVE SESSION OWNS THE LAUNCH. mp seats players on its own car screen and
	 * claims the frontend's START, so starting the level from here would load it
	 * without the session's level, car agreement and spawn. Firing the same event
	 * the stock frontend raises hands the press to mp, which launches on our
	 * behalf (MpOnMpFrontend: MpClientLaunch for a client, MpStartMatch for the
	 * host) and picks the pick up from wantedCar[0] on the way. Nothing is
	 * launched twice: mp is the only caller of SetState in this path. */
	if (jer_net_is_active())
	{
		JER_ARGS_MP_FRONTEND fe;

		fe.action = JER_MP_FE_START;
		fe.query = 0;
		fe.claimed = 0;
		fe.passthrough = 0;

		jer_fire(JER_EVENT_MP_FRONTEND, &fe);

		if (fe.claimed)
		{
			printInfo("[carhacks] car select: the session took the launch (player %d, model %d)\n",
				jer_net_local_player(), wantedCar[0]);
			return 1;
		}

		/* The session exists but would not launch (a refused join is the real
		 * case). Player-facing, because the alternative is a Ride that looks
		 * accepted and does nothing. */
		jer_console_log("[carhacks] car select: the session did not take the launch - starting the level directly");
	}

	SetState(STATE_GAMESTART);
	return 1;
}

/* "Ride", or "Next" while a role step has more roles after it. */
static void chkRideLabel(void* ud, char* out, int max)
{
	(void)ud;

	if (gChkRoles.count > 0 && gChkRoleStep < gChkRoles.count - 1)
		snprintf(out, max, "Next");
	else
		snprintf(out, max, "Ride");
}

/* A role step's Ride: keep the pick, tell the session, and either move on to the
 * next role or launch with the car of the role the session named. */
static int chkRoleRide(int city, int idx)
{
	CHK_ROSTER_ENTRY list[CHK_ROSTER_MAX];
	JER_CARQ_ROLEPICK_ARGS pick;
	int n, step = gChkRoleStep, launch;

	n = chkRosterBuild(city, list, CHK_ROSTER_MAX);

	if (idx < 0 || idx >= n)
	{
		jer_console_log("[carhacks] car select: %s refused - no car %d in %s's roster (%d available)",
			gChkRoles.roles[step].title, idx, chkCityName(city), n);
		return 0;
	}

	gChkRolePickCity[step] = city;
	gChkRolePickModel[step] = list[idx].model;
	gChkRolePickPalette[step] = (int)defaultPlayerPalette;

	memset(&pick, 0, sizeof(pick));
	pick.role = step;
	pick.city = city;
	pick.model = list[idx].model;
	pick.palette = (int)defaultPlayerPalette;
	jer_fire(JER_CARQ_ROLEPICK, &pick);

	printInfo("[carhacks] car select: %s = %s slot %d -> model %d (%s)\n",
		gChkRoles.roles[step].title, chkCityName(city), list[idx].slot, list[idx].model,
		pick.ok ? "the session kept it" : "the session did not keep it");

	if (step < gChkRoles.count - 1)
	{
		gChkRoleStep = step + 1;
		gChkCarIdx = 0;
		chkRoleTitle();
		chkClampCursor();
		jer_frontend_refresh();
		return 1;
	}

	/* the last role: launch with the session's named role's car */
	launch = (gChkRoles.launch >= 0 && gChkRoles.launch < gChkRoles.count) ? gChkRoles.launch : 0;
	defaultPlayerPalette = (u_char)gChkRolePickPalette[launch];

	printInfo("[carhacks] car select: %d role car(s) picked - launching with the %s\n",
		gChkRoles.count, gChkRoles.roles[launch].title);

	return chkRideModel(gChkRolePickCity[launch], gChkRolePickModel[launch]);
}

/* Triangle in a role step past the first: back to the previous role. Otherwise
 * the engine's own back (the screen this menu stands in for). */
static int chkSelBack(void* ud)
{
	(void)ud;

	if (gChkRoles.count > 0 && gChkRoleStep > 0)
	{
		gChkRoleStep--;
		gChkCarIdx = 0;
		chkRoleTitle();
		chkClampCursor();
		jer_frontend_refresh();
		return 1;
	}

	return 0;
}

/* Cross on a row. Back is NOT here: the Back row is an engine is_back row and
 * Triangle is the engine's own back, so both take the stock car screen's own
 * previous-screen pop - the menu replaced that screen (jer_frontend_open_replace)
 * and must inherit its back, not pick a destination of its own. */
static int chkSelActivate(void* ud)
{
	int row = (int)(size_t)ud;

	if (row == CHK_ROW_RIDE)
	{
		if (gChkRoles.count > 0)
			return chkRoleRide(gChkRosterCity, gChkCarIdx);

		return chkRideWith(gChkRosterCity, gChkCarIdx);
	}

	return 0;
}

/* ---------------------------------------------------------------------------
 * The intercept: replace the stock car screen with this menu
 * ------------------------------------------------------------------------- */

/* A padless run needs a few frontend frames before the screens are usable - the
 * same reason jer_frontend_open is retried until the engine reports the menu. */
#define CHK_HARNESS_SETTLE	8

static int chkOurMenuOnScreen(void)
{
	int idx = jer_frontend_find(gChkMenu.id);

	return (idx >= 0) && (jer_frontend_current_menu() == idx);
}

/* Called from carhacks.c's JER_EVENT_CAR_AVAILABILITY hook: the stock car screen
 * has just STARTED its setup. That setup is what computes CarAvailability, so
 * the menu is opened on the next frame rather than from here. */
void chkCarSelectArm(void)
{
	int inSession = jer_net_is_active();
	int afterSession = gChkAfterSession;

	gChkAfterSession = 0;

	/* A single-player Take a Ride is the ordinary case: 2-player split-screen and
	 * a mission's own car pick keep the stock screen.
	 *
	 * INSIDE A SESSION those gates say nothing. The LAN flow leaves NumPlayers at
	 * 2 (its split-screen chain sets it) and a joiner's GameType is still
	 * GAME_MISSION until mp launches -- so the old condition bailed every time a
	 * session was live, silently, which is why a joining player never saw the
	 * roster. With a session up, the only question that matters is whether the
	 * session wants the pick, and mp's own screen is what we replace -- so the
	 * menu is offered here and Ride hands the launch back (see chkRideWith).
	 *
	 * AFTER a session the same two values are stale for the same reason: the LAN
	 * flow set NumPlayers=2 and mp may leave GameType at GAME_MISSION. The car
	 * screen the player opens next is an ordinary Take a Ride, so arm on the
	 * transition even though the values still look like a session's. */
	if (!inSession && !afterSession && (GameType != GAME_TAKEADRIVE || NumPlayers != 1))
		return;

	/* the roster opens on the level's own city, i.e. exactly the stock list */
	gChkRosterCity = (GameLevel >= 0 && GameLevel < CHK_CITY_COUNT) ? GameLevel : 0;
	gChkCarIdx = 0;
	gChkArmed = 1;

	/* Role cars: ask the session (mp answers from its game mode). Nobody
	 * answering - no session, a mode without roles - is count 0: one pick. */
	memset(&gChkRoles, 0, sizeof(gChkRoles));
	gChkRoleStep = 0;

	if (inSession)
	{
		jer_fire(JER_CARQ_ROLES, &gChkRoles);

		if (gChkRoles.count < 0 || gChkRoles.count > JER_CARQ_ROLES_MAX)
			gChkRoles.count = 0;

		if (gChkRoles.count > 0)
		{
			int i;

			for (i = 0; i < gChkRoles.count; i++)
				gChkRoles.roles[i].title[JER_CARQ_ROLE_TITLE_MAX - 1] = 0;

			printInfo("[carhacks] car select: the session wants %d role car(s): %s%s%s (launch with %d)\n",
				gChkRoles.count, gChkRoles.roles[0].title,
				gChkRoles.count > 1 ? ", then " : "", gChkRoles.count > 1 ? gChkRoles.roles[1].title : "",
				gChkRoles.launch);
		}
	}

	chkRoleTitle();

	printInfo("[carhacks] car select: armed for level %s (%s)\n",
		chkCityName(gChkRosterCity),
		inSession ? "in a session - the roster is offered, Ride hands the launch to mp"
			: "its car screen is showing");
}

/* JER_EVENT_FRAME - fires every frame in the frontend AND in a level; every
 * branch below is gated so gameplay is never touched. */
static int chkSelOnFrame(void* ud, void* args)
{
	(void)ud;
	(void)args;

	/* A session leaving GameType/NumPlayers behind is what stopped the stock car
	 * screen being replaced after an online match: the session is over, but the
	 * LAN flow left NumPlayers at 2 (or a joiner's GameType at GAME_MISSION), so
	 * the single-player gate below bailed. Remember the transition, and let the
	 * next car screen arm regardless of those stale values. */
	if (jer_net_is_active())
		gChkSessionSeen = 1;
	else if (gChkSessionSeen)
	{
		gChkSessionSeen = 0;
		gChkAfterSession = 1;
	}

	if (gChkInFrontend)
		gChkFrontendFrames++;

	/* the real path: the stock car screen's setup has finished, so show ours in
	 * its place (one frame late - the setup computes CarAvailability) */
	if (gChkArmed)
	{
		int idx = jer_frontend_find(gChkMenu.id);

		gChkArmed = 0;

		if (idx >= 0)
		{
			/* REPLACE the stock car screen, don't stack over it: this menu
			 * stands in for screen 14, so Back/Triangle must return to whatever
			 * opened the car screen (the Day/Night screen, or mp's own screen in
			 * a session), not to the stock car screen we replaced. A push here
			 * would leave the car screen on the back stack and trap the player. */
			jer_frontend_open_replace(idx);
			printInfo("[carhacks] car select: opening the menu over the stock car screen (level %s, %d car(s) in its roster)\n",
				chkCityName(gChkRosterCity), chkRosterCount(gChkRosterCity));
		}
	}

	/* harness, step 1: walk to the car screen - reaching it is what arms the
	 * menu, so this is how the intercept is exercised without a pad */
	if (gChkForceMenu && !gChkWalked && gChkInFrontend && gChkFrontendFrames >= CHK_HARNESS_SETTLE)
	{
		gChkWalked = 1;

		GameType = GAME_TAKEADRIVE;
		NumPlayers = 1;

		if (gChkForceLevel >= 0 && gChkForceLevel < CHK_CITY_COUNT)
			GameLevel = gChkForceLevel;

		printInfo("[carhacks] car select: harness - walking to the car screen (level %s)\n",
			chkCityName(GameLevel));

		jer_frontend_goto(CHK_FE_SCREEN_CAR);
		return JER_RESULT_CONTINUE;
	}

	/* harness, step 2: ride without a pad. Through the menu when it is on screen
	 * (the faithful path); directly when it is not, so the Ride path itself can
	 * be exercised on its own. */
	if ((gChkForceCity >= 0 || gChkForceCar >= 0) && !gChkRode && gChkInFrontend &&
		gChkFrontendFrames >= CHK_HARNESS_SETTLE)
	{
		int city = (gChkForceCity >= 0) ? gChkForceCity : gChkRosterCity;
		int car = (gChkForceCar >= 0) ? gChkForceCar : gChkCarIdx;

		if (!chkOurMenuOnScreen() && gChkForceMenu)
			return JER_RESULT_CONTINUE;	/* wait for the menu to come up */

		gChkRode = 1;
		gChkInFrontend = 0;

		GameType = GAME_TAKEADRIVE;
		NumPlayers = 1;

		if (gChkForceLevel >= 0 && gChkForceLevel < CHK_CITY_COUNT)
			GameLevel = gChkForceLevel;

		gChkRosterCity = city;
		chkClampCursor();

		/* a session with role cars: one pick per role, the first car of each
		 * role's pool, through the role Ride so the session is told each pick */
		if (gChkRoles.count > 0)
		{
			while (gChkRoleStep < gChkRoles.count - 1 && chkRoleRide(city, 0))
				;

			chkRoleRide(city, 0);
		}
		else
			chkRideWith(city, car);
	}

	return JER_RESULT_CONTINUE;
}

/* JER_EVENT_FRONTEND_ENTERED - back in the menus (or here for the first time):
 * allow the flow again and drop a half-made selection.
 *
 * It deliberately does NOT release the cross-city placement. That was tried, on the
 * reasoning that the menus need no imported car textures -- and it broke the frontend:
 * the engine's own page lists, CLUT rows and import buffers are still referenced by the
 * draw path while the menus are up (the frontend draws a car), so giving them back there
 * damages state that is not ours to free. The release belongs where the map really goes
 * away: the session ending (chkImportReleaseAll) or the next level load replacing it. */
static int chkSelOnFrontendEntered(void* ud, void* args)
{
	(void)ud;
	(void)args;

	gChkInFrontend = 1;
	gChkFrontendFrames = 0;
	gChkCarIdx = 0;
	gChkRoleStep = 0;
	chkRoleTitle();

	return JER_RESULT_CONTINUE;
}

/* ---------------------------------------------------------------------------
 * Registration
 * ------------------------------------------------------------------------- */

/* The harness levers, read once: a padless run cannot drive a module menu (the
 * screens ignore input with no pad), so these let a headless run pick the
 * roster city / car the same way CC_FORCE_* does for the CC select. */
static void chkReadHarness(void)
{
	const char* e;

	e = getenv("CHK_FORCE_ROSTER_CITY");

	if (e != NULL)
		gChkForceCity = atoi(e);

	e = getenv("CHK_FORCE_CAR");

	if (e != NULL)
		gChkForceCar = atoi(e);

	e = getenv("CHK_FORCE_LEVEL");

	if (e != NULL)
		gChkForceLevel = atoi(e);

	e = getenv("CHK_FORCE_MENU");

	if (e != NULL)
		gChkForceMenu = (atoi(e) != 0);
}

int chkCarSelectPickCity(void)
{
	return chkImportLocalPickCity();
}

int chkCarSelectPickModel(void)
{
	return chkImportLocalPickModel();
}

void chkCarSelectRegister(JERICHO_CONTEXT* ctx)
{
	memset(gChkItems, 0, sizeof(gChkItems));

	/* < CAR > */
	gChkItems[CHK_ROW_CAR].get_label = chkCarLabel;
	gChkItems[CHK_ROW_CAR].userdata = (void*)(size_t)CHK_ROW_CAR;
	gChkItems[CHK_ROW_CAR].on_adjust = chkSelAdjust;
	gChkItems[CHK_ROW_CAR].submenu = -1;

	/* < CITY > - the extra row, below the car row */
	gChkItems[CHK_ROW_CITY].get_label = chkCityLabel;
	gChkItems[CHK_ROW_CITY].userdata = (void*)(size_t)CHK_ROW_CITY;
	gChkItems[CHK_ROW_CITY].on_adjust = chkSelAdjust;
	gChkItems[CHK_ROW_CITY].submenu = -1;

	/* < PALETTE n/N > - the selected model's colour variants */
	gChkItems[CHK_ROW_PALETTE].get_label = chkPaletteLabel;
	gChkItems[CHK_ROW_PALETTE].userdata = (void*)(size_t)CHK_ROW_PALETTE;
	gChkItems[CHK_ROW_PALETTE].on_adjust = chkSelAdjust;
	gChkItems[CHK_ROW_PALETTE].submenu = -1;

	/* Ride */
	gChkItems[CHK_ROW_RIDE].get_label = chkRideLabel;	/* "Ride", or "Next" between role cars */
	gChkItems[CHK_ROW_RIDE].userdata = (void*)(size_t)CHK_ROW_RIDE;
	gChkItems[CHK_ROW_RIDE].on_activate = chkSelActivate;
	gChkItems[CHK_ROW_RIDE].submenu = -1;

	/* Back - the engine's own previous-screen pop (BTN_PREVIOUS_SCREEN), the same
	 * back every stock screen answers to: the menu replaced the stock car screen,
	 * so this returns to whatever opened the car screen (Day/Night, or mp's). */
	gChkItems[CHK_ROW_BACK].label = "Back";
	gChkItems[CHK_ROW_BACK].userdata = (void*)(size_t)CHK_ROW_BACK;
	gChkItems[CHK_ROW_BACK].is_back = 1;
	gChkItems[CHK_ROW_BACK].submenu = -1;

	gChkMenu.get_preview = chkSelPreview;
	gChkMenu.on_back = chkSelBack;	/* a role step steps back; otherwise the engine's own back */

	/* No on_back: Triangle falls through to the engine's own previous-screen pop
	 * (FEmain.c), which is exactly what Back does. A menu that stands in for a
	 * screen wants that screen's back, not a destination of its own. */

	chkReadHarness();
	chkClampCursor();

	/* register the menu once; the registry is cleared on every reload, so this
	 * runs again on a re-activation and must stay idempotent */
	jer_frontend_register_menu(&gChkMenu);

	/* the intercept + the frontend re-entry reset */
	ctx->jer_register_hook(ctx, JER_EVENT_FRAME, chkSelOnFrame, NULL, 0);
	ctx->jer_register_hook(ctx, JER_EVENT_FRONTEND_ENTERED, chkSelOnFrontendEntered, NULL, 0);

	ctx->jer_log(ctx, "[carhacks] car select: menu '%s' registered (%d rows: car, city, palette, ride, back; %s)\n",
		gChkMenu.id, gChkMenu.item_count,
		(gChkForceCity >= 0 || gChkForceCar >= 0 || gChkForceMenu) ? "harness overrides set" : "no harness overrides");
}

const char* chkCarSelectMenuId(void)
{
	return gChkMenu.id;
}
