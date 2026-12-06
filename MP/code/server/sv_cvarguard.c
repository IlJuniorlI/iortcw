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

Forget a client's answers when the rules change, and ask again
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
	int i;

	SV_SyncCvarCheck( cl );
	for ( i = 1; i + 1 < Cmd_Argc(); i += 2 ) {
		rule = SV_FindCvarRule( Cmd_Argv( i ) );
		if ( rule && SV_IsClientCvarRule( rule ) && SV_ParseCvarAnswer( Cmd_Argv( i + 1 ), &answer ) ) {
			cl->cvarCheck.answers[rule - svCvarRules] = answer;
		}
	}
}

/*
==================
SV_AskAboutCvars

Ask an iortcw client about the cvars the rules check when it enters the
game, when the rules change, and every CVAR_CHECK_MSEC; tell it when the
rules no longer name any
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
		check->nextQueryTime = svs.time + CVAR_CHECK_MSEC;
	} else if ( !clientRules && check->watching ) {
		// it can stop watching them
		SV_SendServerCommand( cl, "cvarcheck new" );
		check->watching = qfalse;
	}
}

/*
==================
SV_CvarGuardFrame
==================
*/
void SV_CvarGuardFrame( void ) {
	client_t *cl;
	int i, clientRules;

	for ( i = 0, clientRules = 0; i < svNumCvarRules; i++ ) {
		clientRules += SV_IsClientCvarRule( &svCvarRules[i] );
	}

	for ( i = 0, cl = svs.clients; i < sv_maxclients->integer; i++, cl++ ) {
		if ( !SV_IsGuardedClient( cl ) ) {
			// ask again once it is in the game
			cl->cvarCheck.firstQueryTime = 0;
			cl->cvarCheck.nextQueryTime = 0;
			continue;
		}
		SV_SyncCvarCheck( cl );
		SV_AskAboutCvars( cl, clientRules );
	}
}

/*
==================
SV_InitCvarGuard
==================
*/
void SV_InitCvarGuard( void ) {
	Cmd_AddCommand( "sv_cvar", SV_Cvar_f );
	Cmd_AddCommand( "sv_cvarClear", SV_CvarClear_f );
}
