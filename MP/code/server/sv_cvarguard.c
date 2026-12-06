/*
===========================================================================

Return to Castle Wolfenstein multiplayer GPL Source Code
Copyright (C) 1999-2010 id Software LLC, a ZeniMax Media company.

This file is part of the Return to Castle Wolfenstein multiplayer GPL Source Code (RTCW MP Source Code).

RTCW MP Source Code is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

RTCW MP Source Code is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with RTCW MP Source Code.  If not, see <http://www.gnu.org/licenses/>.

In addition, the RTCW MP Source Code is also subject to certain additional terms. You should have received a copy of these additional terms immediately following the terms and conditions of the GNU General Public License which accompanied the RTCW MP Source Code.  If not, please request a copy in writing from id Software at the address below.

If you have questions concerning this license or the applicable additional terms, you may contact in writing id Software LLC, c/o ZeniMax Media Inc., Suite 120, Rockville, Maryland 20850 USA.

===========================================================================
*/

// sv_cvarguard.c -- the server's rules for client cvars (sv_cvar), in
// place of PunkBuster's pb_sv_cvar, with the same arguments

#include "server.h"

// how often an iortcw client is asked about the cvars the rules check;
// it also answers by itself when one of them changes
#define CVAR_CHECK_MSEC         30000
// how often a player breaking the rules is warned and asked again
#define CVAR_WARNING_MSEC       5000
// a client that hasn't answered this long after it was first asked
// breaks the rules
#define CVAR_ANSWER_MSEC        10000
// a client that sends nothing for longer has stalled: its packet rate
// isn't measured for the window (SV_CvarGuardNetStats)
#define CVAR_STALL_MSEC         1000
// how often a player may ask for their violations
#define CVAR_VIOLATIONS_MSEC    1000
// how often the server console may hear that a player starts or stops
// breaking rules it only watches (sv_cvarEnforce 0), so that flipping a
// cvar back and forth can't flood it
#define CVAR_WATCH_LOG_MSEC     60000

static cvar_t *sv_cvarGrace;            // seconds to fix a broken rule before the kick
static cvar_t *sv_cvarUnchecked;        // clients that can't answer may play
static cvar_t *sv_cvarEnforce;          // 0: watch the rules, warning and kicking no one

typedef enum {
	CVAR_RULE_IN,           // a number from low to high
	CVAR_RULE_OUT,          // a number below low or above high
	CVAR_RULE_INCLUDE,      // text containing text
	CVAR_RULE_EXCLUDE,      // text not containing text
	CVAR_RULE_IS            // one of a few numbers
} cvarRuleType_t;

static const char *cvarRuleTypeNames[] = { "in", "out", "include", "exclude", "is" };

// the most numbers an "is" rule takes
#define CVAR_RULE_MAX_VALUES    8

typedef struct {
	char name[CVAR_CHECK_NAME_LEN];
	cvarRuleType_t type;
	float low, high;                    // in, out; is: its lowest and highest number
	float values[CVAR_RULE_MAX_VALUES]; // is: its numbers, lowest first, each once
	int numValues;
	char text[CVAR_CHECK_VALUE_LEN];    // include, exclude
} cvarRule_t;

static cvarRule_t svCvarRules[CVAR_CHECK_MAX];
static int svNumCvarRules;
static int svCvarRulesVersion;          // changes when the rules do (SV_UpdateCvarRulesVersion)

// the rules as of svCvarRulesVersion, and whether a command has edited
// them since (SV_UpdateCvarRulesVersion)
static cvarRule_t svVersionedCvarRules[CVAR_CHECK_MAX];
static int svNumVersionedCvarRules;
static qboolean svCvarRulesEdited;

// the rules for rate and snaps, which the server clamps itself
static const cvarRule_t *svRateRule;
static const cvarRule_t *svSnapsRule;

// the rule for cl_maxpackets, if it sets a minimum the server can
// measure (SV_CvarGuardNetStats): an "in" or "is" rule whose lowest
// number is above 0
static const cvarRule_t *svMaxPacketsRule;

static void SV_WarnOrKick( client_t *cl );

/*
==================
SV_FindCvarRule
==================
*/
static cvarRule_t *SV_FindCvarRule( const char *name ) {
	int i;

	for ( i = 0; i < svNumCvarRules; i++ ) {
		if ( !Q_stricmp( svCvarRules[i].name, name ) ) {
			return &svCvarRules[i];
		}
	}
	return NULL;
}

/*
==================
SV_SameCvarRule

Whether two rules are the same, comparing names and texts ignoring case
as they are used (an "is" rule's numbers are kept in order)
==================
*/
static qboolean SV_SameCvarRule( const cvarRule_t *a, const cvarRule_t *b ) {
	int i;

	if ( Q_stricmp( a->name, b->name ) || a->type != b->type || a->low != b->low || a->high != b->high
		 || a->numValues != b->numValues || Q_stricmp( a->text, b->text ) ) {
		return qfalse;
	}
	for ( i = 0; i < a->numValues; i++ ) {
		if ( a->values[i] != b->values[i] ) {
			return qfalse;
		}
	}
	return qtrue;
}

/*
==================
SV_FindServerCvarRules

Find the rules the server applies itself
==================
*/
static void SV_FindServerCvarRules( void ) {
	svRateRule = SV_FindCvarRule( "rate" );
	svSnapsRule = SV_FindCvarRule( "snaps" );
	svMaxPacketsRule = SV_FindCvarRule( "cl_maxpackets" );
	if ( svMaxPacketsRule && ( ( svMaxPacketsRule->type != CVAR_RULE_IN && svMaxPacketsRule->type != CVAR_RULE_IS )
							   || svMaxPacketsRule->low <= 0 ) ) {
		svMaxPacketsRule = NULL;
	}
}

/*
==================
SV_CvarRulesChanged
==================
*/
static void SV_CvarRulesChanged( void ) {
	SV_FindServerCvarRules();
	svCvarRulesEdited = qtrue;
}

/*
==================
SV_IsClientCvarRule

Whether a rule is for a cvar only the client can tell, which iortcw
clients are asked about, rather than rate or snaps, which the server
clamps
==================
*/
static qboolean SV_IsClientCvarRule( const cvarRule_t *rule ) {
	return rule != svRateRule && rule != svSnapsRule;
}

/*
==================
SV_ClampToCvarRule

value within an "in" rule's range, rounded inwards; limits beyond what
the engine takes (min to max) act as its ends
==================
*/
static int SV_ClampToCvarRule( const cvarRule_t *rule, int value, int min, int max ) {
	float low, high;

	if ( rule ) {
		low = Com_Clamp( min, max, rule->low );
		high = Com_Clamp( min, max, rule->high );
		if ( value < low ) {
			value = (int)ceil( low );
		}
		if ( value > high ) {
			value = (int)floor( high );
		}
	}
	return value;
}

/*
==================
SV_ClampRate

A client's rate within the rule for rate, if there is one
==================
*/
int SV_ClampRate( int rate ) {
	return SV_ClampToCvarRule( svRateRule, rate, 1000, SV_MAX_CLIENT_RATE );
}

/*
==================
SV_ClampSnaps

A client's snaps within the rule for snaps; snaps 0 (none given) when
there is no rule
==================
*/
int SV_ClampSnaps( int snaps ) {
	if ( !svSnapsRule ) {
		return snaps;
	}
	return SV_ClampToCvarRule( svSnapsRule, snaps < 1 ? 20 : snaps, 1, 1000 );
}

/*
==================
SV_IsNumber

Whether s is a plain decimal number a float can hold, as in "-50",
"0.005" or "1e-3" (not hex, nan or inf)
==================
*/
static qboolean SV_IsNumber( const char *s ) {
	const char *start = s;
	int digits = 0;

	if ( *s == '-' || *s == '+' ) {
		s++;
	}
	for ( ; isdigit( (unsigned char)*s ); s++ ) {
		digits++;
	}
	if ( *s == '.' ) {
		for ( s++; isdigit( (unsigned char)*s ); s++ ) {
			digits++;
		}
	}
	if ( !digits ) {
		return qfalse;
	}
	if ( *s == 'e' || *s == 'E' ) {
		s++;
		if ( *s == '-' || *s == '+' ) {
			s++;
		}
		if ( !isdigit( (unsigned char)*s ) ) {
			return qfalse;
		}
		while ( isdigit( (unsigned char)*s ) ) {
			s++;
		}
	}
	return !*s && fabs( atof( start ) ) <= 3.0e38;
}

/*
==================
SV_ValidCvarRuleName
==================
*/
static qboolean SV_ValidCvarRuleName( const char *name ) {
	const char *s;

	if ( !*name || strlen( name ) >= CVAR_CHECK_NAME_LEN ) {
		return qfalse;
	}
	for ( s = name; *s; s++ ) {
		if ( !isalnum( (unsigned char)*s ) && *s != '_' ) {
			return qfalse;
		}
	}
	return qtrue;
}

/*
==================
SV_ListCvarRules
==================
*/
static void SV_ListCvarRules( void ) {
	const cvarRule_t *rule;
	int i, j;

	if ( !svNumCvarRules ) {
		Com_Printf( "No cvar rules.\n" );
		return;
	}
	Com_Printf( "Cvar rules:\n" );
	for ( i = 0, rule = svCvarRules; i < svNumCvarRules; i++, rule++ ) {
		if ( rule->type == CVAR_RULE_IN || rule->type == CVAR_RULE_OUT ) {
			Com_Printf( "  %s %s %g %g", rule->name, cvarRuleTypeNames[rule->type], rule->low, rule->high );
		} else if ( rule->type == CVAR_RULE_IS ) {
			Com_Printf( "  %s %s", rule->name, cvarRuleTypeNames[rule->type] );
			for ( j = 0; j < rule->numValues; j++ ) {
				Com_Printf( " %g", rule->values[j] );
			}
		} else {
			Com_Printf( "  %s %s \"%s\"", rule->name, cvarRuleTypeNames[rule->type], rule->text );
		}
		Com_Printf( "%s\n", rule == svRateRule || rule == svSnapsRule ? " (clamped by the server)" : "" );
	}
}

/*
==================
SV_CvarUsage
==================
*/
static void SV_CvarUsage( void ) {
	Com_Printf( "usage: sv_cvar <name> <in|out|include|exclude> <value> [value2]\n"
				"       sv_cvar <name> is <value> [value ...]\n" );
}

/*
==================
SV_AddCvarRuleValue

Adds a number to an "is" rule, keeping them in order, each once
==================
*/
static void SV_AddCvarRuleValue( cvarRule_t *rule, float value ) {
	int i = 0;

	while ( i < rule->numValues && rule->values[i] < value ) {
		i++;
	}
	if ( i < rule->numValues && rule->values[i] == value ) {
		return;     // given twice
	}
	memmove( rule->values + i + 1, rule->values + i, ( rule->numValues - i ) * sizeof( rule->values[0] ) );
	rule->values[i] = value;
	rule->numValues++;
}

/*
==================
SV_Cvar_f

sv_cvar <name> <in|out|include|exclude> <value> [value2]
sv_cvar <name> is <value> [value ...]

Sets the rule for a client cvar, replacing any earlier one for it:
- in, out: the value must be a number from value to value2 (or just
  value), or outside that range
- is: the value must be one of the numbers (up to CVAR_RULE_MAX_VALUES)
- include, exclude: the value must contain the text, or must not
  (case does not matter); printable ASCII without quotes or '%', all
  a client reports
rate and snaps take only in: the server clamps them to the range.
Without arguments, lists the rules.
==================
*/
static void SV_Cvar_f( void ) {
	cvarRule_t rule, *slot;
	const char *name, *value, *value2, *s;
	int type, i;

	if ( Cmd_Argc() < 2 ) {
		SV_CvarUsage();
		SV_ListCvarRules();
		return;
	}
	name = Cmd_Argv( 1 );
	value = Cmd_Argv( 3 );
	value2 = Cmd_Argc() > 4 ? Cmd_Argv( 4 ) : value;

	for ( type = 0; type < (int)ARRAY_LEN( cvarRuleTypeNames ); type++ ) {
		if ( !Q_stricmp( Cmd_Argv( 2 ), cvarRuleTypeNames[type] ) ) {
			break;
		}
	}
	if ( Cmd_Argc() < 4 || ( Cmd_Argc() > 5 && type != CVAR_RULE_IS ) || type == (int)ARRAY_LEN( cvarRuleTypeNames ) ) {
		SV_CvarUsage();
		return;
	}
	if ( !SV_ValidCvarRuleName( name ) ) {
		Com_Printf( "sv_cvar: bad cvar name \"%s\" (letters, digits and _, up to %i)\n", name, CVAR_CHECK_NAME_LEN - 1 );
		return;
	}

	Com_Memset( &rule, 0, sizeof( rule ) );
	Q_strncpyz( rule.name, name, sizeof( rule.name ) );
	rule.type = type;
	if ( type == CVAR_RULE_IN || type == CVAR_RULE_OUT ) {
		if ( !SV_IsNumber( value ) || !SV_IsNumber( value2 ) ) {
			Com_Printf( "sv_cvar: %s takes numbers\n", cvarRuleTypeNames[type] );
			return;
		}
		rule.low = atof( value );
		rule.high = atof( value2 );
		if ( rule.low > rule.high ) {
			float swap = rule.low;
			rule.low = rule.high;
			rule.high = swap;
		}
	} else if ( type == CVAR_RULE_IS ) {
		if ( Cmd_Argc() - 3 > CVAR_RULE_MAX_VALUES ) {
			Com_Printf( "sv_cvar: is takes up to %i numbers\n", CVAR_RULE_MAX_VALUES );
			return;
		}
		for ( i = 3; i < Cmd_Argc(); i++ ) {
			if ( !SV_IsNumber( Cmd_Argv( i ) ) ) {
				Com_Printf( "sv_cvar: is takes numbers\n" );
				return;
			}
			SV_AddCvarRuleValue( &rule, atof( Cmd_Argv( i ) ) );
		}
		rule.low = rule.values[0];
		rule.high = rule.values[rule.numValues - 1];
	} else {
		if ( Cmd_Argc() > 4 || !*value || strlen( value ) >= CVAR_CHECK_VALUE_LEN ) {
			Com_Printf( "sv_cvar: %s takes one text of up to %i characters\n", cvarRuleTypeNames[type], CVAR_CHECK_VALUE_LEN - 1 );
			return;
		}
		for ( s = value; *s; s++ ) {
			if ( *s == '"' || *s == '%' || (unsigned char)*s < ' ' || (unsigned char)*s > '~' ) {
				Com_Printf( "sv_cvar: texts are printable ASCII without quotes or %%, all a client reports\n" );
				return;
			}
		}
		Q_strncpyz( rule.text, value, sizeof( rule.text ) );
	}
	if ( ( !Q_stricmp( name, "rate" ) || !Q_stricmp( name, "snaps" ) ) && type != CVAR_RULE_IN ) {
		Com_Printf( "sv_cvar: %s takes only in: the server clamps it\n", name );
		return;
	}

	slot = SV_FindCvarRule( name );
	if ( slot && SV_SameCvarRule( slot, &rule ) ) {
		return;     // the same rule again
	}
	if ( !slot ) {
		if ( svNumCvarRules == CVAR_CHECK_MAX ) {
			Com_Printf( "sv_cvar: no room for more than %i rules\n", CVAR_CHECK_MAX );
			return;
		}
		slot = &svCvarRules[svNumCvarRules++];
	}
	*slot = rule;
	SV_CvarRulesChanged();
}

/*
==================
SV_CvarClear_f

sv_cvarClear [name]: removes the rule for a cvar, or every rule
==================
*/
static void SV_CvarClear_f( void ) {
	cvarRule_t *rule;

	if ( Cmd_Argc() < 2 ) {
		svNumCvarRules = 0;
	} else {
		rule = SV_FindCvarRule( Cmd_Argv( 1 ) );
		if ( !rule ) {
			Com_Printf( "sv_cvarClear: no rule for %s\n", Cmd_Argv( 1 ) );
			return;
		}
		memmove( rule, rule + 1, ( svCvarRules + svNumCvarRules - ( rule + 1 ) ) * sizeof( *rule ) );
		svNumCvarRules--;
	}
	SV_CvarRulesChanged();
}

/*
==================
SV_IsGuardedClient

Whether the rules check a client (rate and snaps are clamped for every
one): every one in the game but bots and a listen server's own player. A
client is in the game once it has sent a move there: map_restart makes
every connected client active, even one still loading or downloading,
which can't answer yet. It is out of it again from a map_restart until
the server takes one of its messages: until its cgame has seen the
restart (which a full-screen menu holds back) the client sends the old
map's serverId, and the server ignores what it sends, answers included,
so it can't be judged as not answering. The client sends those answers
again, and they count once it is back.
==================
*/
static qboolean SV_IsGuardedClient( const client_t *cl ) {
	return cl->state == CS_ACTIVE && cl->lastUsercmd.serverTime != 0
		   && cl->cvarCheck.acceptedServerId == sv.serverId
		   && cl->netchan.remoteAddress.type != NA_BOT && cl->netchan.remoteAddress.type != NA_LOOPBACK;
}

/*
==================
SV_SameCvarRules

Whether the rules are those of svCvarRulesVersion, in any order
==================
*/
static qboolean SV_SameCvarRules( void ) {
	const cvarRule_t *rule;
	int i;

	if ( svNumCvarRules != svNumVersionedCvarRules ) {
		return qfalse;
	}
	for ( i = 0; i < svNumVersionedCvarRules; i++ ) {
		rule = SV_FindCvarRule( svVersionedCvarRules[i].name );
		if ( !rule || !SV_SameCvarRule( rule, &svVersionedCvarRules[i] ) ) {
			return qfalse;
		}
	}
	return qtrue;
}

/*
==================
SV_UpdateCvarRulesVersion

Start a new version of the rules if commands edited them into something
different. The commands of a config run together, so only their result
counts: one that clears the rules, or some of them, and sets the same
ones again changes nothing, whatever their order or case.
==================
*/
static void SV_UpdateCvarRulesVersion( void ) {
	if ( !svCvarRulesEdited ) {
		return;
	}
	svCvarRulesEdited = qfalse;
	if ( SV_SameCvarRules() ) {
		// a rule cleared and set again went to the end, maybe in another
		// case: put the rules back as they were, as the clients' answers
		// are kept in their order
		Com_Memcpy( svCvarRules, svVersionedCvarRules, sizeof( svCvarRules ) );
		SV_FindServerCvarRules();
		return;
	}
	Com_Memcpy( svVersionedCvarRules, svCvarRules, sizeof( svVersionedCvarRules ) );
	svNumVersionedCvarRules = svNumCvarRules;
	svCvarRulesVersion++;
}

/*
==================
SV_SyncCvarCheck

Forget a client's answers when the rules change, and ask again; its
grace starts afresh, and what it broke of the old rules is over,
uncharged, which it is told if it was last told it breaks them (breaking
the new ones warns anew; with the rules only watched, SV_WatchCvarRules
tells it instead that they are no longer enforced), as is the server
console
==================
*/
static void SV_SyncCvarCheck( client_t *cl ) {
	cvarCheck_t *check = &cl->cvarCheck;

	SV_UpdateCvarRulesVersion();
	if ( check->rulesVersion != svCvarRulesVersion ) {
		Com_Memset( check->answers, 0, sizeof( check->answers ) );
		check->firstQueryTime = 0;
		check->nextQueryTime = 0;
		check->rulesVersion = svCvarRulesVersion;
		check->usedMsec = 0;
		check->lowPacketWindows = 0;    // counted against the old cl_maxpackets rule
		if ( check->violationTime || check->loggedViolation ) {
			Com_Printf( "The cvar rules changed: %s" S_COLOR_WHITE " starts afresh\n", cl->name );
		}
		if ( ( check->violationTime || check->warnedViolation ) && sv_cvarEnforce->integer ) {
			SV_SendServerCommand( cl, "cp \"^2The server's cvar rules changed\n\"" );
			SV_SendServerCommand( cl, "print \"The server's cvar rules changed, so you start afresh.\n\"" );
			check->warnedViolation = qfalse;
		}
		check->violationTime = 0;
		check->loggedViolation = qfalse;
		check->nextWatchLogTime = 0;
	}
}

/*
==================
SV_SendCvarCheck

Ask a client's engine about the cvars the rules check: "cvarcheck new"
and their names, continued in "cvarcheck more" commands if they don't
fit in one
==================
*/
static void SV_SendCvarCheck( client_t *cl ) {
	char cmd[MAX_STRING_CHARS];
	const cvarRule_t *rule;
	int i;

	Q_strncpyz( cmd, "cvarcheck new", sizeof( cmd ) );
	for ( i = 0, rule = svCvarRules; i < svNumCvarRules; i++, rule++ ) {
		if ( !SV_IsClientCvarRule( rule ) ) {
			continue;
		}
		if ( strlen( cmd ) + 1 + strlen( rule->name ) >= 1000 ) {
			SV_SendServerCommand( cl, "%s", cmd );
			Q_strncpyz( cmd, "cvarcheck more", sizeof( cmd ) );
		}
		Q_strcat( cmd, sizeof( cmd ), va( " %s", rule->name ) );
	}
	SV_SendServerCommand( cl, "%s", cmd );
}

/*
==================
SV_ParseCvarAnswer

Read a client's answer about a cvar (CL_CvarCheckAnswer): "-", or "="
("+" when the client cut the text), the value and integer its engine
reads from the cvar, and the cvar's text; qfalse if it is malformed. The
text goes into messages, so quotes and control characters become '?'.
==================
*/
static qboolean SV_ParseCvarAnswer( const char *s, cvarAnswer_t *answer ) {
	char number[32];
	const char *space;
	char *out, *end;
	int len;

	Com_Memset( answer, 0, sizeof( *answer ) );
	if ( !strcmp( s, "-" ) ) {
		answer->text[0] = '-';
		return qtrue;
	}
	if ( *s != '=' && *s != '+' ) {
		return qfalse;
	}
	answer->text[0] = *s++;

	space = strchr( s, ' ' );
	len = space ? space - s : 0;
	if ( len <= 0 || len >= (int)sizeof( number ) ) {
		return qfalse;
	}
	Q_strncpyz( number, s, len + 1 );
	answer->number = SV_IsNumber( number );
	answer->value = atof( number );

	s = space + 1;
	answer->integer = strtol( s, &end, 10 );
	if ( end == s || *end != ' ' ) {
		return qfalse;
	}

	for ( s = end + 1, out = answer->text + 1; *s && out < answer->text + sizeof( answer->text ) - 1; s++ ) {
		*out++ = ( *s == '"' || (unsigned char)*s < ' ' ) ? '?' : *s;
	}
	*out = 0;
	return qtrue;
}

/*
==================
SV_CvarValues_f

"cvarvalues <name> <answer> ...": a client's engine telling about the
cvars the rules check, as asked or because they changed (every value
since it last sent them, in order, with a ";" name, which no rule has,
between two client frames' answers)
==================
*/
void SV_CvarValues_f( client_t *cl ) {
	const cvarRule_t *rule;
	cvarAnswer_t answer;
	qboolean fresh = qfalse;    // answers taken since the last judgment
	int i;

	SV_SyncCvarCheck( cl );
	for ( i = 1; i + 1 < Cmd_Argc(); i += 2 ) {
		if ( !strcmp( Cmd_Argv( i ), ";" ) ) {
			// the end of a client frame: judge the values the client held
			// then, before the next frame's replace them, so that even a
			// value held for a single frame counts (if none came since the
			// last judgment, it would come out the same)
			if ( fresh ) {
				SV_WarnOrKick( cl );
				if ( cl->state == CS_ZOMBIE ) {
					return;     // kicked
				}
				fresh = qfalse;
			}
			continue;
		}
		rule = SV_FindCvarRule( Cmd_Argv( i ) );
		if ( rule && SV_IsClientCvarRule( rule ) && SV_ParseCvarAnswer( Cmd_Argv( i + 1 ), &answer ) ) {
			cl->cvarCheck.answers[rule - svCvarRules] = answer;
			fresh = qtrue;
		}
	}

	// at once, so that a rule broken only between two server frames is seen
	SV_WarnOrKick( cl );
}

/*
==================
SV_CvarRuleText

What a rule allows, for messages: "-50 to 0", "125 or 250"
==================
*/
static const char *SV_CvarRuleText( const cvarRule_t *rule ) {
	static char text[256];
	char number[32];
	int i;

	switch ( rule->type ) {
	case CVAR_RULE_IN:
		if ( rule->low == rule->high ) {
			return va( "%g", rule->low );
		}
		return va( "%g to %g", rule->low, rule->high );
	case CVAR_RULE_OUT:
		if ( rule->low == rule->high ) {
			return va( "not %g", rule->low );
		}
		return va( "not %g to %g", rule->low, rule->high );
	case CVAR_RULE_IS:
		text[0] = 0;
		for ( i = 0; i < rule->numValues; i++ ) {
			Com_sprintf( number, sizeof( number ), "%s%g", !i ? "" : i < rule->numValues - 1 ? ", " : " or ",
						 rule->values[i] );
			Q_strcat( text, sizeof( text ), number );
		}
		return text;
	case CVAR_RULE_INCLUDE:
		return va( "containing %s", rule->text );
	default:
		return va( "not containing %s", rule->text );
	}
}

/*
==================
SV_CvarAnswerText

A client's answer about a cvar ("=" or "+"), for messages
==================
*/
static const char *SV_CvarAnswerText( const cvarAnswer_t *answer ) {
	if ( !answer->text[1] ) {
		return "(empty)";
	}
	return va( "%s%s", answer->text + 1, answer->text[0] == '+' ? "..." : "" );
}

/*
==================
SV_CvarRuleBroken

Whether a client's answer ("=" or "+") breaks a rule. A number must keep
it both as the float and as the integer the client's engine reads from
the cvar (the game reads some cvars one way, some the other): for "in"
the integer must be within the range rounded outwards, so "1000e-1"
breaks "in 43 125"; for "out" it must be outside the range too, but only
when both ends are whole numbers, since ends with a fraction are for a
cvar read as a float, whose integer means nothing (m_pitch 0.022 reads
as 0, inside "out -0.015 0.015"); for "is" the float must equal one of
the numbers, and the integer that number rounded either way. One that
isn't a plain finite number breaks it. Text is compared ignoring
case; text the client cut breaks an exclude rule, and an include rule
whose text isn't in the part it sent, since the rest can't be checked.
==================
*/
static qboolean SV_CvarRuleBroken( const cvarRule_t *rule, const cvarAnswer_t *answer ) {
	const char *text = answer->text + 1;
	int i;

	switch ( rule->type ) {
	case CVAR_RULE_IN:
		return !answer->number || !( answer->value >= rule->low && answer->value <= rule->high )
			   || answer->integer < floor( rule->low ) || answer->integer > ceil( rule->high );
	case CVAR_RULE_OUT:
		return !answer->number || ( answer->value >= rule->low && answer->value <= rule->high )
			   || ( rule->low == floor( rule->low ) && rule->high == floor( rule->high )
					&& answer->integer >= rule->low && answer->integer <= rule->high );
	case CVAR_RULE_IS:
		for ( i = 0; i < rule->numValues; i++ ) {
			if ( answer->number && answer->value == rule->values[i]
				 && answer->integer >= floor( rule->values[i] ) && answer->integer <= ceil( rule->values[i] ) ) {
				return qfalse;
			}
		}
		return qtrue;
	case CVAR_RULE_INCLUDE:
		return !Q_stristr( text, rule->text );
	default:
		return answer->text[0] == '+' || Q_stristr( text, rule->text ) != NULL;
	}
}

/*
==================
SV_NumClientCvarRules
==================
*/
static int SV_NumClientCvarRules( void ) {
	int i, count;

	for ( i = 0, count = 0; i < svNumCvarRules; i++ ) {
		count += SV_IsClientCvarRule( &svCvarRules[i] );
	}
	return count;
}

/*
==================
SV_CvarViolation

How a client breaks the rules, for the messages to it and the kick
reason, or NULL if it keeps them: the first way, and how many more.
pending tells whether a rule can't be judged yet: it has yet to answer
about some cvar, but still has time to, or its packet rate wasn't
measured in the last netstats window or since it entered the game
(SV_CvarGuardNetStats).
==================
*/
static const char *SV_CvarViolation( const client_t *cl, qboolean *pending ) {
	static char why[MAX_STRING_CHARS];
	const cvarCheck_t *check = &cl->cvarCheck;
	const cvarRule_t *rule;
	const cvarAnswer_t *answer;
	qboolean unanswered = qfalse;
	int i;
	// the ways it breaks them; only the first is put into words, as a
	// client can have its answers judged many times a frame (SV_CvarValues_f)
	int count = 0;

	*pending = qfalse;

	if ( svMaxPacketsRule && check->packetsUnmeasured ) {
		*pending = qtrue;
	} else if ( svMaxPacketsRule && check->lowPacketWindows >= 2 ) {
		count++;
		Q_strncpyz( why, va( "sending %i packets/s (needs cl_maxpackets %g or more)",
							 check->packetRate, svMaxPacketsRule->low ), sizeof( why ) );
	}

	if ( SV_NumClientCvarRules() && !( cl->netcaps & NETCAP_CVAR_CHECK ) ) {
		if ( !sv_cvarUnchecked->integer && !count++ ) {
			Q_strncpyz( why, "client can't report its cvars (needs an up-to-date iortcw)", sizeof( why ) );
		}
	} else {
		for ( i = 0, rule = svCvarRules; i < svNumCvarRules; i++, rule++ ) {
			if ( !SV_IsClientCvarRule( rule ) ) {
				continue;
			}
			answer = &check->answers[i];
			if ( ( answer->text[0] == '=' || answer->text[0] == '+' ) && SV_CvarRuleBroken( rule, answer ) ) {
				if ( !count++ ) {
					Q_strncpyz( why, va( "%s %s (allowed: %s)", rule->name, SV_CvarAnswerText( answer ),
										 SV_CvarRuleText( rule ) ), sizeof( why ) );
				}
			} else if ( !answer->text[0] ) {
				if ( check->firstQueryTime && svs.time - check->firstQueryTime > CVAR_ANSWER_MSEC ) {
					unanswered = qtrue;
				} else {
					*pending = qtrue;
				}
			}
		}
		if ( unanswered && !count++ ) {
			Q_strncpyz( why, "client didn't answer the cvar check", sizeof( why ) );
		}
	}

	if ( !count ) {
		return NULL;
	}
	if ( count > 1 ) {
		Q_strcat( why, sizeof( why ), va( ", and %i more", count - 1 ) );
	}
	return why;
}

/*
==================
SV_CvarGraceMsec

sv_cvarGrace in ms, up to a day
==================
*/
static int SV_CvarGraceMsec( void ) {
	return (int)Com_Clamp( 0, 86400, sv_cvarGrace->integer ) * 1000;
}

/*
==================
SV_CvarTimeLeft

ms a client has left to fix the rules it breaks: sv_cvarGrace, less the
time it has broken them since it connected or the rules last changed
(SV_EndCvarViolation), an open violation counted up to the last time it
was seen to break them
==================
*/
static int SV_CvarTimeLeft( const client_t *cl ) {
	const cvarCheck_t *check = &cl->cvarCheck;

	return SV_CvarGraceMsec() - check->usedMsec
		   - ( check->violationTime ? check->lastBrokenTime - check->violationTime : 0 );
}

/*
==================
SV_EndCvarViolation

A client stopped breaking the rules, or left the game: charge the time
it broke them to its grace, up to the last time it was seen to (not the
time since, out of the game, SV_CvarGuardFrame), at least
CVAR_WARNING_MSEC, so that breaking them again and again (a bind) soon
uses the grace up
==================
*/
static void SV_EndCvarViolation( client_t *cl ) {
	cvarCheck_t *check = &cl->cvarCheck;

	if ( check->violationTime ) {
		check->usedMsec += MAX( check->lastBrokenTime - check->violationTime, CVAR_WARNING_MSEC );
		check->violationTime = 0;
	}
}

/*
==================
SV_WatchCvarRules

With sv_cvarEnforce 0: tell the server console when a client starts and
stops breaking the rules, at most every CVAR_WATCH_LOG_MSEC (a change in
between is told when the time is up, if it still holds), but warn and
kick no one and use up no grace. Keeping them is told only once every
rule can be judged (SV_CvarViolation's pending). What it broke while
they were enforced is over, uncharged, which it is told if it was last
told it breaks them; the console, told then that it breaks them, next
hears of it when it keeps them.
==================
*/
static void SV_WatchCvarRules( client_t *cl, const char *why, qboolean pending ) {
	cvarCheck_t *check = &cl->cvarCheck;
	const qboolean broken = why != NULL;

	if ( check->violationTime || check->warnedViolation ) {
		check->violationTime = 0;
		check->warnedViolation = qfalse;
		SV_SendServerCommand( cl, "cp \"^2The server no longer enforces its cvar rules\n\"" );
		SV_SendServerCommand( cl, "print \"The server no longer enforces its cvar rules.\n\"" );
	}
	if ( broken == check->loggedViolation || ( !broken && pending ) || svs.time < check->nextWatchLogTime ) {
		return;
	}
	check->loggedViolation = broken;
	check->nextWatchLogTime = svs.time + CVAR_WATCH_LOG_MSEC;
	if ( broken ) {
		Com_Printf( "%s" S_COLOR_WHITE " breaks the cvar rules (not enforced): %s\n", cl->name, why );
	} else {
		Com_Printf( "%s" S_COLOR_WHITE " keeps the cvar rules again (not enforced)\n", cl->name );
	}
}

/*
==================
SV_NeedsNewerClient

Whether a client breaks the rules by not being able to report its cvars,
which no setting fixes
==================
*/
static qboolean SV_NeedsNewerClient( const client_t *cl ) {
	return !sv_cvarUnchecked->integer && SV_NumClientCvarRules() && !( cl->netcaps & NETCAP_CVAR_CHECK );
}

/*
==================
SV_WarnOrKick

Warn a client that breaks the rules at once and every
CVAR_WARNING_MSEC, and kick it once its grace is used up
(SV_CvarTimeLeft); tell it, and the server console, when it keeps them
again (but not while a rule can't be judged yet), also when the
violation they were told of ended as it left the game (SV_CvarGuardFrame)
for a map load or restart; the console also when it ended as enforcement
was turned off. With sv_cvarEnforce 0 only watch (SV_WatchCvarRules).
==================
*/
static void SV_WarnOrKick( client_t *cl ) {
	cvarCheck_t *check = &cl->cvarCheck;
	qboolean pending;
	const char *why;
	int left;

	if ( !SV_IsGuardedClient( cl ) ) {
		return;     // also when asking it overflowed its commands and dropped it
	}

	why = SV_CvarViolation( cl, &pending );
	if ( !sv_cvarEnforce->integer ) {
		SV_WatchCvarRules( cl, why, pending );
		return;
	}
	check->nextWatchLogTime = 0;

	if ( !why ) {
		// what it broke is over, also while a rule can't be judged yet,
		// so that breaking the rules again meanwhile starts a new
		// violation instead of charging the time it kept them; but it
		// is told it keeps them only once every rule can be judged
		SV_EndCvarViolation( cl );
		if ( pending ) {
			return;
		}
		if ( check->loggedViolation ) {
			Com_Printf( "%s" S_COLOR_WHITE " keeps the cvar rules again\n", cl->name );
			check->loggedViolation = qfalse;
		}
		if ( check->warnedViolation ) {
			// a client that can't report may have broken them by that
			// alone, which no setting of its own fixed
			const char *keep = ( cl->netcaps & NETCAP_CVAR_CHECK ) ? "Your settings keep" : "You keep";

			check->warnedViolation = qfalse;
			SV_SendServerCommand( cl, "cp \"^2%s the server's rules\n\"", keep );
			SV_SendServerCommand( cl, "print \"%s the server's rules again (%i s of grace left).\n\"", keep,
								  MAX( ( SV_CvarTimeLeft( cl ) + 999 ) / 1000, 0 ) );
		}
		return;
	}

	check->lastBrokenTime = svs.time;
	if ( !check->violationTime ) {
		check->violationTime = svs.time;
		check->nextWarningTime = svs.time;
		Com_Printf( "%s" S_COLOR_WHITE " breaks the cvar rules: %s\n", cl->name, why );
		check->loggedViolation = qtrue;
		// ask again sooner, to see a fix
		if ( check->nextQueryTime > svs.time + CVAR_WARNING_MSEC ) {
			check->nextQueryTime = svs.time + CVAR_WARNING_MSEC;
		}
	}

	left = SV_CvarTimeLeft( cl );
	if ( left <= 0 ) {
		Com_Printf( "%s" S_COLOR_WHITE " kicked for breaking the cvar rules: %s\n", cl->name, why );
		SV_DropClient( cl, va( "broke the server's cvar rules: %s", why ) );
		return;
	}
	if ( svs.time >= check->nextWarningTime ) {
		check->nextWarningTime = svs.time + CVAR_WARNING_MSEC;
		left = ( left + 999 ) / 1000;
		if ( SV_NeedsNewerClient( cl ) ) {
			// no setting fixes this
			SV_SendServerCommand( cl, "cp \"^3This server needs an up-to-date iortcw client:\n^7yours can't report its cvars.\nYou will be kicked in %i s.\n\"", left );
			SV_SendServerCommand( cl, "print \"^3This server needs an up-to-date iortcw client: ^7yours can't report its cvars. You will be kicked in %i s.\n\"", left );
		} else {
			SV_SendServerCommand( cl, "cp \"^3Fix within %i s or be kicked:\n^7%s\n/violations for details\n\"", left, why );
			SV_SendServerCommand( cl, "print \"^3Your settings break the server's rules: ^7%s. Fix them within %i s or you will be kicked (/violations for details).\n\"",
								  why, left );
		}
		check->warnedViolation = qtrue;
	}
}

/*
==================
SV_CvarGuardNetStats

At the end of each netstats window of msec ms, measure the packet rate
of each client that was in the game for all of it, counting only the
packets the netchan took in sequence (not duplicates or ones that came
out of order). With a cl_maxpackets
rule, sending fewer than half its minimum for two windows in a row
breaks the rules (the client may also be too slow to send that many,
which plays as badly). The margin is for unpatched clients, whose send
rule rounds the interval up to whole frames: at cl_maxpackets 30 one
sends about 25/s at 76-125 fps and 20/s at 40 fps. A window the client
stalled in (sent nothing for over CVAR_STALL_MSEC: a lost connection,
sv_timeout's business, or a client held up, as by a vid_restart), the
one a stall ends in included, and the one it begins in if it has lasted
that long by the window's end (a shorter pause can't be told from a
stall yet, and counts as any other does), and one it wasn't in the game
for all of (cut short by a map load) don't count either way: the count
carries over, and the rule waits for the next window measured
(SV_CvarViolation's pending), from the moment the client stalls or
leaves the game (SV_CvarGuardFrame).
==================
*/
void SV_CvarGuardNetStats( int msec ) {
	client_t *cl;
	cvarCheck_t *check;
	int i, packets;

	for ( i = 0, cl = svs.clients; i < sv_maxclients->integer; i++, cl++ ) {
		check = &cl->cvarCheck;
		packets = cl->netStatsLast.packetsAccepted;
		if ( check->measuring && SV_IsGuardedClient( cl ) && msec > 0 && packets > 0 ) {
			check->packetRate = ( packets * 1000 + msec / 2 ) / msec;
			if ( svMaxPacketsRule && packets * 1000.0f / msec < svMaxPacketsRule->low / 2 ) {
				check->lowPacketWindows++;
			} else {
				check->lowPacketWindows = 0;
			}
			check->packetsUnmeasured = qfalse;
		} else {
			check->packetsUnmeasured = qtrue;
		}
		check->measuring = SV_IsGuardedClient( cl );
	}
}

/*
==================
SV_AskAboutCvars

Ask an iortcw client about the cvars the rules check when it enters the
game, when the rules change, and every CVAR_CHECK_MSEC (CVAR_WARNING_MSEC
while a violation of them is open); tell it when the rules no longer
name any
==================
*/
static void SV_AskAboutCvars( client_t *cl, int clientRules ) {
	cvarCheck_t *check = &cl->cvarCheck;

	if ( !( cl->netcaps & NETCAP_CVAR_CHECK ) ) {
		return;
	}
	if ( clientRules && svs.time >= check->nextQueryTime ) {
		SV_SendCvarCheck( cl );
		check->watching = qtrue;
		if ( !check->firstQueryTime ) {
			check->firstQueryTime = svs.time;
		}
		check->nextQueryTime = svs.time + ( check->violationTime ? CVAR_WARNING_MSEC : CVAR_CHECK_MSEC );
	} else if ( !clientRules && check->watching ) {
		// it can stop watching them
		SV_SendServerCommand( cl, "cvarcheck new" );
		check->watching = qfalse;
	}
}

/*
==================
SV_CvarGuardFrame

Ask clients about their cvars (SV_AskAboutCvars), note stalls for the
packet rate (SV_CvarGuardNetStats), and warn or kick those that break the
rules
==================
*/
void SV_CvarGuardFrame( void ) {
	client_t *cl;
	int i, clientRules = SV_NumClientCvarRules();

	for ( i = 0, cl = svs.clients; i < sv_maxclients->integer; i++, cl++ ) {
		if ( !SV_IsGuardedClient( cl ) ) {
			// ask again once it is in the game, and use no grace while
			// it is out of it (nor for the time a map_restart skips:
			// every client is out of the game from the restart on; none
			// at all if the rules are only watched: enforcement may have
			// been turned off this frame). What the console was told
			// stays, so that with the rules only watched one who still
			// breaks them after a map change isn't reported again
			// (enforced, they are, with their new time to fix them).
			cl->cvarCheck.firstQueryTime = 0;
			cl->cvarCheck.nextQueryTime = 0;
			// its packet rate waits for a window it is in for all of
			cl->cvarCheck.measuring = qfalse;
			cl->cvarCheck.packetsUnmeasured = qtrue;
			if ( sv_cvarEnforce->integer ) {
				SV_EndCvarViolation( cl );
			} else {
				cl->cvarCheck.violationTime = 0;
			}
			continue;
		}
		if ( svs.time - cl->lastPacketTime > CVAR_STALL_MSEC ) {
			// stalled: nor for a window it stalls in
			cl->cvarCheck.measuring = qfalse;
			cl->cvarCheck.packetsUnmeasured = qtrue;
		}
		SV_SyncCvarCheck( cl );
		SV_AskAboutCvars( cl, clientRules );
		SV_WarnOrKick( cl );
	}
}

// what the violations command tells a player, sent in print commands of
// up to this many characters
static char svViolationsText[900];

/*
==================
SV_ViolationsFlush
==================
*/
static void SV_ViolationsFlush( client_t *cl ) {
	if ( svViolationsText[0] ) {
		SV_SendServerCommand( cl, "print \"%s\"", svViolationsText );
		svViolationsText[0] = 0;
	}
}

/*
==================
SV_ViolationsLine
==================
*/
static void QDECL SV_ViolationsLine( client_t *cl, const char *fmt, ... ) __attribute__ ((format (printf, 2, 3)));

static void QDECL SV_ViolationsLine( client_t *cl, const char *fmt, ... ) {
	char line[sizeof( svViolationsText ) - 1];
	va_list argptr;

	va_start( argptr, fmt );
	Q_vsnprintf( line, sizeof( line ) - 1, fmt, argptr );
	va_end( argptr );
	Q_strcat( line, sizeof( line ), "\n" );

	if ( strlen( svViolationsText ) + strlen( line ) >= sizeof( svViolationsText ) ) {
		SV_ViolationsFlush( cl );
	}
	Q_strcat( svViolationsText, sizeof( svViolationsText ), line );
}

/*
==================
SV_PlayerViolations_f

"violations" from a player: every rule, what it allows, the player's
value and whether it breaks the rule, and how long they have to fix it
==================
*/
void SV_PlayerViolations_f( client_t *cl ) {
	cvarCheck_t *check = &cl->cvarCheck;
	// a listen server's own player isn't asked (SV_IsGuardedClient)
	const qboolean own = cl->netchan.remoteAddress.type == NA_LOOPBACK;
	const qboolean answers = ( cl->netcaps & NETCAP_CVAR_CHECK ) && !own;
	const cvarRule_t *rule;
	const cvarAnswer_t *answer;
	const char *why;
	char suffix[64];
	qboolean pending, unreported;
	int i, used;

	if ( svs.time < check->nextViolationsTime ) {
		return;
	}
	check->nextViolationsTime = svs.time + CVAR_VIOLATIONS_MSEC;

	if ( !svNumCvarRules ) {
		SV_ViolationsLine( cl, "This server has no cvar rules." );
		SV_ViolationsFlush( cl );
		return;
	}

	SV_SyncCvarCheck( cl );
	if ( sv_cvarEnforce->integer ) {
		SV_ViolationsLine( cl, "Cvar rules (%i s of grace per connection to fix broken ones):", SV_CvarGraceMsec() / 1000 );
	} else {
		SV_ViolationsLine( cl, "Cvar rules (the server watches them but doesn't enforce them):" );
	}
	for ( i = 0, rule = svCvarRules; i < svNumCvarRules; i++, rule++ ) {
		suffix[0] = 0;
		if ( rule == svMaxPacketsRule && check->packetRate > 0 ) {
			Com_sprintf( suffix, sizeof( suffix ), "; you sent %i packets/s%s", check->packetRate,
						 check->packetsUnmeasured ? " when last measured"
						 : check->lowPacketWindows >= 2 ? " ^1(too few)^7" : "" );
		}

		if ( rule == svRateRule || rule == svSnapsRule ) {
			// what the player set (on a LAN cl->rate may be the server's
			// choice), or the default for none (SV_UserinfoChanged)
			const char *rate = Info_ValueForKey( cl->userinfo, "rate" );
			int asked = rule == svRateRule ? ( *rate ? atoi( rate ) : 5000 )
						: ( cl->snapsRequested < 1 ? 20 : cl->snapsRequested );
			// as in SV_SendClientMessages
			const char *lan = rule == svRateRule && sv_lanForceRate->integer
							  && Sys_IsLANAddress( cl->netchan.remoteAddress )
							  ? "; snapshots aren't rate-limited on a LAN" : "";

			used = rule == svRateRule ? SV_ClientRate( cl ) : SV_ClientSnaps( cl );
			if ( used != asked ) {
				SV_ViolationsLine( cl, "  %s %i, taken as %i (allowed: %s)%s", rule->name, asked, used,
								   SV_CvarRuleText( rule ), lan );
			} else {
				SV_ViolationsLine( cl, "  %s %i (allowed: %s)%s", rule->name, asked, SV_CvarRuleText( rule ), lan );
			}
			continue;
		}

		answer = &check->answers[i];
		if ( !answers ) {
			SV_ViolationsLine( cl, "  %s (allowed: %s)%s", rule->name, SV_CvarRuleText( rule ), suffix );
		} else if ( answer->text[0] == '=' || answer->text[0] == '+' ) {
			SV_ViolationsLine( cl, "  %s %s (allowed: %s)%s%s", rule->name, SV_CvarAnswerText( answer ),
							   SV_CvarRuleText( rule ),
							   SV_CvarRuleBroken( rule, answer ) ? " ^1breaks the rule^7" : "", suffix );
		} else {
			SV_ViolationsLine( cl, "  %s %s (allowed: %s)%s", rule->name,
							   answer->text[0] ? "not reported" : "not answered yet", SV_CvarRuleText( rule ), suffix );
		}
	}

	unreported = !answers && !own && SV_NumClientCvarRules();
	if ( unreported ) {
		SV_ViolationsLine( cl, "Your client can't report its cvars, so the server checks only what it sees itself%s.",
						   sv_cvarUnchecked->integer ? "" : ", and needs an up-to-date iortcw client that can" );
	}

	why = SV_CvarViolation( cl, &pending );
	if ( own ) {
		SV_ViolationsLine( cl, "Your cvars aren't checked: you are the server's own player." );
	} else if ( !SV_IsGuardedClient( cl ) ) {
		SV_ViolationsLine( cl, "The rules are checked once you are in the game." );
	} else if ( why && SV_NeedsNewerClient( cl ) ) {
		// no setting fixes it: the line above says why
		if ( sv_cvarEnforce->integer ) {
			SV_ViolationsLine( cl, "^3You will be kicked in %i s.", MAX( ( SV_CvarTimeLeft( cl ) + 999 ) / 1000, 0 ) );
		} else {
			SV_ViolationsLine( cl, "^3Your client breaks the rules." );
		}
	} else if ( why && !sv_cvarEnforce->integer ) {
		SV_ViolationsLine( cl, "^3Your settings break the rules: ^7%s.", why );
	} else if ( why ) {
		SV_ViolationsLine( cl, "^3Your settings break the rules: ^7%s. Fix them within %i s or you will be kicked.",
						   why, MAX( ( SV_CvarTimeLeft( cl ) + 999 ) / 1000, 0 ) );
	} else if ( pending ) {
		SV_ViolationsLine( cl, "Waiting for %s.", svMaxPacketsRule && check->packetsUnmeasured
						   ? "your packet rate to be measured" : "your client's answers" );
	} else if ( check->usedMsec && sv_cvarEnforce->integer ) {
		SV_ViolationsLine( cl, "^2Your settings keep the rules%s^7 (%i s of grace left).",
						   unreported ? " the server checks" : "",
						   MAX( ( SV_CvarTimeLeft( cl ) + 999 ) / 1000, 0 ) );
	} else {
		SV_ViolationsLine( cl, "^2Your settings keep the rules%s.", unreported ? " the server checks" : "" );
	}
	SV_ViolationsFlush( cl );
}

/*
==================
SV_Violations_f

"violations" in the server console or rcon: the players breaking the
rules and the time each has left. In a player's console, where the
server isn't running, it goes to the server they play on.
==================
*/
static void SV_Violations_f( void ) {
	client_t *cl;
	const char *why;
	qboolean pending;
	int i, count = 0, unchecked = 0;

	if ( !com_sv_running->integer ) {
		if ( !com_dedicated->integer ) {
			CL_ForwardCommandToServer( Cmd_Cmd() );
		} else {
			Com_Printf( "Server is not running.\n" );
		}
		return;
	}
	if ( !svNumCvarRules ) {
		Com_Printf( "No cvar rules.\n" );
		return;
	}

	// first, so that what a rule change tells comes before the list
	for ( i = 0, cl = svs.clients; i < sv_maxclients->integer; i++, cl++ ) {
		if ( SV_IsGuardedClient( cl ) ) {
			SV_SyncCvarCheck( cl );
		}
	}

	for ( i = 0, cl = svs.clients; i < sv_maxclients->integer; i++, cl++ ) {
		if ( !SV_IsGuardedClient( cl ) ) {
			continue;
		}
		why = SV_CvarViolation( cl, &pending );
		if ( why ) {
			if ( !count++ ) {
				Com_Printf( "Players breaking the cvar rules%s:\n",
							sv_cvarEnforce->integer ? "" : " (not enforced: sv_cvarEnforce 0)" );
			}
			if ( sv_cvarEnforce->integer ) {
				Com_Printf( "%2i %s" S_COLOR_WHITE ": %i s left: %s\n", i, cl->name,
							MAX( ( SV_CvarTimeLeft( cl ) + 999 ) / 1000, 0 ), why );
			} else {
				Com_Printf( "%2i %s" S_COLOR_WHITE ": %s\n", i, cl->name, why );
			}
		}
		if ( !( cl->netcaps & NETCAP_CVAR_CHECK ) ) {
			unchecked++;
		}
	}
	if ( !count ) {
		Com_Printf( "No player breaks the cvar rules.\n" );
	}
	if ( unchecked && SV_NumClientCvarRules() ) {
		Com_Printf( "%i player%s can't report their cvars%s.\n", unchecked, unchecked == 1 ? "" : "s",
					sv_cvarUnchecked->integer ? " (sv_cvarUnchecked lets them play)" : "" );
	}
}

/*
==================
SV_InitCvarGuard
==================
*/
void SV_InitCvarGuard( void ) {
	sv_cvarGrace = Cvar_Get( "sv_cvarGrace", "30", CVAR_ARCHIVE );
	sv_cvarUnchecked = Cvar_Get( "sv_cvarUnchecked", "1", CVAR_ARCHIVE );
	sv_cvarEnforce = Cvar_Get( "sv_cvarEnforce", "1", CVAR_ARCHIVE );
	Cmd_AddCommand( "sv_cvar", SV_Cvar_f );
	Cmd_AddCommand( "sv_cvarClear", SV_CvarClear_f );
	Cmd_AddCommand( "violations", SV_Violations_f );
}
