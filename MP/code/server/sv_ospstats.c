/*
===========================================================================
iortcwOSP: OSP round stats for rtcwPro's stats site (sv_ospStats)

A port of ospstats.py 1.0, OSP 0.9.2's stats uploader (fixes/ospstats in
the OSP 0.9.3 tree), into the server. With sv_ospStats 1 the server follows
the lines OSP writes to its g_log file as the game writes them, tracks
rounds and players as ospstats does, and saves an rtcwPro stats file (JSON)
for every round played to its end: byte for byte the file ospstats.py makes
of the same log, but for the player ids (every player goes under their OSP
id here, never their cl_guid, which players who share a CD key share) and
for a line break inside one write of the game's (read as a space: see
SV_OspStatsGameWrite). Names and comments follow ospstats.py, so the two
read side by side.

What ospstats.py needs to read a log from outside (offsets, a log cut or
replaced, starting again in a round) has no place here: the server sees
each line once, as the game writes it, and a round the server stops in is
lost, as it is for the game.

Python's numbers are unbounded; here they are 64 bits, more than OSP's
32-bit numbers can add up to. The two floats in the file (accuracy and
efficiency) are worked out with integers and printed as Python prints a
float, so they come out the same whatever the FPU or the compiler flags.
===========================================================================
*/

#include "server.h"
#include <errno.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <sys/utime.h>
#define OS_Touch( path ) _utime( path, NULL )
#else
#include <unistd.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <utime.h>
#define OS_Touch( path ) utime( path, NULL )
#endif

#define OS_JSON_VERSION		"0.1.3"		// rtcwPro's stats file format: "stats" is a list of players
#define OS_DONE_KEPT		500			// keys of the rounds handled last
#define OS_OLD_ROUND		86400		// a round that started this much before the newest handled is old
#define OS_MAX_UNIX			2147483648LL	// OSP's times are 32-bit: a larger one is not a time
#define OS_MATCH_GAP		( 3 * 3600 )	// most seconds between a stopwatch match's two rounds
#define OS_ID_MARK			"05900590"	// every public OSP id starts with it, and no cl_guid the server logs
#define OS_MAX_LINE			65536		// a longer log line is not read (no line OSP writes comes near)
#define OS_DEFAULT_URL		"https://rtcwproapi.donkanator.com/submit"	// rtcwPro's stats site, as ospstats'

// OSP's weapon stat slots (WeaponStats lines). 11 (health packs given) and 18
// (ammo packs given) are not weapons: they become healthgiven / ammogiven.
#define OS_NUM_W		19
#define OS_W_KNIFE		0
#define OS_W_HEALTH		11
#define OS_W_SYRINGE	17
#define OS_W_AMMO		18
static const char *os_weapons[OS_NUM_W] = {
	"Knife", "Luger", "Colt", "MP-40", "Thompson", "Sten", "Mauser", "MG-42 Gun", "Panzer", "Venom",
	"F.Thrower", NULL, "Grenade", "Mortar", "Dynamite", "Airstrike", "Artillery", "Syringe", NULL
};
static const int os_accuracyWeapons[] = { 1, 2, 3, 4, 5, 6, 7, 9 };	// hitscan guns: hits / shots

// OSP 0.9's means of death (Kill lines), by number
static const char *os_mods[] = {
	"MOD_UNKNOWN", "MOD_SHOTGUN", "MOD_GAUNTLET", "MOD_MACHINEGUN", "MOD_GRENADE",
	"MOD_GRENADE_SPLASH", "MOD_ROCKET", "MOD_ROCKET_SPLASH", "MOD_RAILGUN", "MOD_LIGHTNING",
	"MOD_BFG", "MOD_BFG_SPLASH", "MOD_KNIFE", "MOD_KNIFE2", "MOD_KNIFE_STEALTH", "MOD_LUGER",
	"MOD_COLT", "MOD_MP40", "MOD_THOMPSON", "MOD_STEN", "MOD_MAUSER", "MOD_SNIPERRIFLE", "MOD_GARAND",
	"MOD_SNOOPERSCOPE", "MOD_SILENCER", "MOD_AKIMBO", "MOD_BAR", "MOD_FG42", "MOD_FG42SCOPE",
	"MOD_PANZERFAUST", "MOD_ROCKET_LAUNCHER", "MOD_GRENADE_LAUNCHER", "MOD_VENOM", "MOD_VENOM_FULL",
	"MOD_FLAMETHROWER", "MOD_TESLA", "MOD_SPEARGUN", "MOD_SPEARGUN_CO2", "MOD_GRENADE_PINEAPPLE",
	"MOD_CROSS", "MOD_MORTAR", "MOD_MORTAR_SPLASH", "MOD_KICKED", "MOD_GRABBER", "MOD_DYNAMITE",
	"MOD_DYNAMITE_SPLASH", "MOD_AIRSTRIKE", "MOD_SYRINGE", "MOD_AMMO", "MOD_ARTY", "MOD_WATER",
	"MOD_SLIME", "MOD_LAVA", "MOD_CRUSH", "MOD_TELEFRAG", "MOD_FALLING", "MOD_SUICIDE",
	"MOD_TARGET_LASER", "MOD_TRIGGER_HURT", "MOD_GRAPPLE", "MOD_EXPLOSIVE", "MOD_POISONGAS",
	"MOD_ZOMBIESPIT", "MOD_ZOMBIESPIT_SPLASH", "MOD_ZOMBIESPIRIT", "MOD_ZOMBIESPIRIT_SPLASH",
	"MOD_LOPER_LEAP", "MOD_LOPER_GROUND", "MOD_LOPER_HIT", "MOD_LT_ARTILLERY", "MOD_LT_AIRSTRIKE",
	"MOD_ENGINEER", "MOD_MEDIC", "MOD_BAT", "MOD_SWITCHTEAM"
};
// the weapon a kill by each of os_mods counts for (NULL: the mod's own name)
static const char *os_modWeapons[] = {
	NULL, NULL, NULL, "MG-42 Gun", "Grenade", "Grenade", "Panzer", "Panzer", NULL, NULL, NULL, NULL,
	"Knife", "Knife", "Knife", "Luger", "Colt", "MP-40", "Thompson", "Sten", "Mauser", "Mauser",
	"Mauser", "Mauser", NULL, NULL, NULL, "FG-42", "FG-42", "Panzer", "Panzer", "Grenade", "Venom",
	"Venom", "F.Thrower", NULL, NULL, NULL, "Grenade", NULL, "Mortar", "Mortar", NULL, NULL,
	"Dynamite", "Dynamite", "Airstrike", "Syringe", NULL, "Artillery", NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
	NULL, NULL, NULL, NULL
};
#define OS_NUM_MODS			ARRAY_LEN( os_mods )
#define OS_MOD_SUICIDE		56
#define OS_MOD_SWITCHTEAM	74

#define OS_TEAM_AXIS	1
#define OS_TEAM_ALLIES	2
#define OS_GS_PLAYING	0
#define OS_STOPWATCH	6

// the stat fields after the weapons in a WeaponStats line
enum { OS_DMG_GIVEN, OS_DMG_RECEIVED, OS_TEAM_DMG, OS_GIBS, OS_NUM_FIELDS };
// per-player numbers counted from the log's events, and with the score, added up over rounds
enum { OS_SUICIDES, OS_TEAMKILLS, OS_DYN_PLANTED, OS_DYN_DEFUSED, OS_OBJ_DESTROYED, OS_SCORE, OS_NUM_COUNTERS };
#define OS_NUM_EVENT_COUNTERS	OS_SCORE

cvar_t *sv_ospStats;
cvar_t *sv_ospStatsDir;
cvar_t *sv_ospStatsServerName;
cvar_t *sv_ospStatsServerIp;
cvar_t *sv_ospStatsCountry;
cvar_t *sv_ospStatsGametypes;
cvar_t *sv_ospStatsMinPlayers;
cvar_t *sv_ospStatsMinRoundSecs;
cvar_t *sv_ospStatsKeepSentDays;
cvar_t *sv_ospStatsUrl;
cvar_t *sv_ospStatsKeyFile;
cvar_t *sv_ospStatsSend;
cvar_t *sv_ospStatsTimeout;
cvar_t *sv_ospStatsRetryMinutes;

/*
=============================================================================

SMALL HELPERS

=============================================================================
*/

static void *OS_Alloc( size_t size ) {
	void *p = calloc( 1, size ? size : 1 );

	if ( !p ) {
		Com_Error( ERR_FATAL, "ospstats: out of memory" );
	}
	return p;
}

static void *OS_Realloc( void *p, size_t size ) {
	p = realloc( p, size ? size : 1 );
	if ( !p ) {
		Com_Error( ERR_FATAL, "ospstats: out of memory" );
	}
	return p;
}

// makes room for one more item in a growing array
#define OS_GROW( arr, num, cap ) do { \
	if ( ( num ) >= ( cap ) ) { \
		( cap ) = ( cap ) ? ( cap ) * 2 : 8; \
		( arr ) = OS_Realloc( ( arr ), ( cap ) * sizeof( *( arr ) ) ); \
	} \
} while ( 0 )

static char *OS_StrNDup( const char *s, int n ) {
	char *p = OS_Alloc( n + 1 );

	Com_Memcpy( p, s, n );
	p[n] = 0;
	return p;
}

static char *OS_StrDup( const char *s ) {
	return OS_StrNDup( s, strlen( s ) );
}

// whitespace as Python's str methods see it in a line read as latin-1
static qboolean OS_IsSpace( unsigned char c ) {
	return c == ' ' || ( c >= '\t' && c <= '\r' ) || ( c >= 0x1c && c <= 0x1f ) || c == 0x85 || c == 0xa0;
}

static qboolean OS_IsDigit( char c ) {
	return c >= '0' && c <= '9';
}

// the decimal digits of v
static const char *OS_I64( int64_t v, char *buf ) {
	char tmp[24];
	int n = 0, i = 0;
	uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;

	do {
		tmp[n++] = '0' + (int)( u % 10 );
		u /= 10;
	} while ( u );
	if ( v < 0 ) {
		buf[i++] = '-';
	}
	while ( n ) {
		buf[i++] = tmp[--n];
	}
	buf[i] = 0;
	return buf;
}

// Python's a // b (rounded down)
static int64_t OS_FloorDiv( int64_t a, int64_t b ) {
	int64_t q = a / b;

	if ( ( a % b != 0 ) && ( ( a < 0 ) != ( b < 0 ) ) ) {
		q--;
	}
	return q;
}

/*
==================
OS_ToInt

Python's int(s) on [s, end): spaces around it, a sign, digits (an
underscore between two of them). qfalse when it is not a number. Beyond
64 bits it stops at the largest number of its sign.
==================
*/
static qboolean OS_ToIntN( const char *s, const char *end, int64_t *out ) {
	qboolean neg = qfalse;
	uint64_t v = 0, limit;
	int digits = 0;

	while ( s < end && OS_IsSpace( *s ) ) {
		s++;
	}
	while ( end > s && OS_IsSpace( end[-1] ) ) {
		end--;
	}
	if ( s < end && ( *s == '+' || *s == '-' ) ) {
		neg = *s == '-';
		s++;
	}
	limit = neg ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
	for ( ; s < end; s++ ) {
		if ( *s == '_' && digits && s + 1 < end && OS_IsDigit( s[1] ) ) {
			continue;
		}
		if ( !OS_IsDigit( *s ) ) {
			return qfalse;
		}
		digits++;
		if ( v > ( limit - ( *s - '0' ) ) / 10 ) {
			v = limit;
		} else {
			v = v * 10 + ( *s - '0' );
		}
	}
	if ( !digits ) {
		return qfalse;
	}
	*out = neg ? (int64_t)( (uint64_t)0 - v ) : (int64_t)v;
	return qtrue;
}

static int64_t OS_ToInt( const char *s, int64_t def ) {
	int64_t v;

	if ( !s || !OS_ToIntN( s, s + strlen( s ), &v ) ) {
		return def;
	}
	return v;
}

/*
==================
OS_ToFloat

ospstats' to_float: Python's float(s) when it is a finite number, else def.
==================
*/
static double OS_StrToD( const char *s, char **end ) {
#ifdef __MINGW32__
	return __mingw_strtod( s, end );	// msvcrt's is not always rounded right
#else
	return strtod( s, end );
#endif
}

static double OS_ToFloat( const char *s, double def ) {
	char buf[128], *end;
	const char *e;
	int n = 0;
	double v;

	if ( !s ) {
		return def;
	}
	while ( OS_IsSpace( *s ) ) {
		s++;
	}
	e = s + strlen( s );
	while ( e > s && OS_IsSpace( e[-1] ) ) {
		e--;
	}
	if ( e == s || e - s >= sizeof( buf ) ) {
		return def;
	}
	// what Python takes for a finite number: digits, a point, an exponent
	// (inf and nan are not finite; hex is not Python's)
	for ( ; s < e; s++ ) {
		if ( *s == '_' ) {
			if ( !n || !OS_IsDigit( buf[n - 1] ) || s + 1 >= e || !OS_IsDigit( s[1] ) ) {
				return def;
			}
			continue;
		}
		if ( !OS_IsDigit( *s ) && !strchr( "+-.eE", *s ) ) {
			return def;
		}
		buf[n++] = *s;
	}
	buf[n] = 0;
	errno = 0;
	v = OS_StrToD( buf, &end );
	if ( end == buf || *end ) {
		return def;
	}
	if ( errno == ERANGE && ( v > 1.0 || v < -1.0 ) ) {
		return def;		// beyond a double: Python's inf
	}
	return v;
}

/*
==================
OS_Div

The double nearest num / den (den not 0), rounded as IEEE division rounds
(half to even), worked out with integers: Python's float division of two
ints, the same on an x87 or with -ffast-math.
==================
*/
static double OS_Div( int64_t num, int64_t den ) {
	qboolean neg = ( num < 0 ) != ( den < 0 );
	uint64_t n = num < 0 ? (uint64_t)0 - (uint64_t)num : (uint64_t)num;
	uint64_t d = den < 0 ? (uint64_t)0 - (uint64_t)den : (uint64_t)den;
	uint64_t q, r, mant;
	int exp, bits;
	qboolean half, sticky;
	double v;

	if ( !n ) {
		return neg ? -0.0 : 0.0;
	}
	// mant gets the quotient's first 54 bits (53 and a rounding bit), exp
	// the power of two of its last one
	q = n / d;
	r = n % d;
	mant = 0;
	exp = 0;
	bits = 0;
	if ( q ) {
		int top = 63;

		while ( !( q >> top ) ) {
			top--;
		}
		bits = top + 1;
		if ( bits > 54 ) {
			// more integer bits than we keep: the rest is sticky
			int drop = bits - 54;

			mant = q >> drop;
			sticky = ( q & ( ( (uint64_t)1 << drop ) - 1 ) ) || r;
			exp = drop;
			goto rounded;
		}
		mant = q;
	}
	// fraction bits, one at a time, until there are 54 significant ones
	while ( bits < 54 ) {
		qboolean bit;

		// r < d <= 2^63, so 2r fits when d <= 2^63
		if ( r >= ( (uint64_t)1 << 63 ) ) {
			bit = qtrue;
			r = r - ( d - r );
		} else {
			r <<= 1;
			bit = r >= d;
			if ( bit ) {
				r -= d;
			}
		}
		mant = ( mant << 1 ) | ( bit ? 1 : 0 );
		exp--;
		if ( mant ) {
			bits++;
		}
	}
	sticky = r != 0;
rounded:
	// mant has 54 bits: drop the last, rounding half to even
	half = mant & 1;
	mant >>= 1;
	exp++;
	if ( half && ( sticky || ( mant & 1 ) ) ) {
		mant++;
	}
	v = ldexp( (double)mant, exp );		// mant fits in 53 bits (or is 2^53): exact
	return neg ? -v : v;
}

/*
==================
OS_FloatRepr

Python's repr( v ) of a finite double: the shortest digits that read back
as v, fixed notation for exponents from -4 to 15, else d.ddde+XX.
==================
*/
static void OS_FloatRepr( double v, char *out, int size ) {
	char buf[40], digits[24], *p;
	int prec, nd, exp, i, o;
	volatile double back;
	qboolean neg;

	if ( v == 0.0 ) {
		Q_strncpyz( out, signbit( v ) ? "-0.0" : "0.0", size );
		return;
	}
	for ( prec = 1; prec <= 17; prec++ ) {
#ifdef __MINGW32__
		__mingw_snprintf( buf, sizeof( buf ), "%.*e", prec - 1, v );
#else
		snprintf( buf, sizeof( buf ), "%.*e", prec - 1, v );
#endif
		back = OS_StrToD( buf, NULL );
		if ( back == v ) {
			break;
		}
	}
	// buf: [-]d[.ddd]e[+-]XX
	p = buf;
	neg = *p == '-';
	if ( neg ) {
		p++;
	}
	nd = 0;
	for ( ; *p && *p != 'e'; p++ ) {
		if ( OS_IsDigit( *p ) ) {
			digits[nd++] = *p;
		}
	}
	exp = *p == 'e' ? atoi( p + 1 ) : 0;
	while ( nd > 1 && digits[nd - 1] == '0' ) {
		nd--;
	}
	digits[nd] = 0;

	o = 0;
	if ( neg ) {
		buf[o++] = '-';
	}
	if ( exp >= -4 && exp < 16 ) {
		if ( exp >= 0 ) {
			for ( i = 0; i <= exp; i++ ) {
				buf[o++] = i < nd ? digits[i] : '0';
			}
			buf[o++] = '.';
			if ( nd > exp + 1 ) {
				for ( i = exp + 1; i < nd; i++ ) {
					buf[o++] = digits[i];
				}
			} else {
				buf[o++] = '0';
			}
		} else {
			buf[o++] = '0';
			buf[o++] = '.';
			for ( i = 0; i < -exp - 1; i++ ) {
				buf[o++] = '0';
			}
			for ( i = 0; i < nd; i++ ) {
				buf[o++] = digits[i];
			}
		}
		buf[o] = 0;
	} else {
		buf[o++] = digits[0];
		if ( nd > 1 ) {
			buf[o++] = '.';
			for ( i = 1; i < nd; i++ ) {
				buf[o++] = digits[i];
			}
		}
		buf[o] = 0;
		Q_strcat( buf, sizeof( buf ), va( "e%c%02d", exp < 0 ? '-' : '+', exp < 0 ? -exp : exp ) );
	}
	Q_strncpyz( out, buf, size );
}

/*
==================
OS_InfoGet

ospstats' parse_info( s ).get( key ): the value of key in \k\v\k\v (the
first backslash optional), the last one when key is there twice. qfalse
when it is not there.
==================
*/
static qboolean OS_InfoGet( const char *s, const char *key, const char **val, int *len ) {
	const char *k, *ke, *v, *ve;
	int klen = strlen( key );
	qboolean found = qfalse;

	if ( !s ) {
		return qfalse;
	}
	if ( *s == '\\' ) {
		s++;
	}
	for ( k = s; ; k = ve + 1 ) {
		ke = strchr( k, '\\' );
		if ( !ke ) {
			break;		// a key without a value
		}
		v = ke + 1;
		ve = strchr( v, '\\' );
		if ( !ve ) {
			ve = v + strlen( v );
		}
		if ( ke - k == klen && !strncmp( k, key, klen ) ) {
			*val = v;
			*len = ve - v;
			found = qtrue;
		}
		if ( !*ve ) {
			break;
		}
	}
	return found;
}

// the value as a string of its own (NULL when it is not there)
static char *OS_InfoDup( const char *s, const char *key ) {
	const char *v;
	int len;

	if ( !OS_InfoGet( s, key, &v, &len ) ) {
		return NULL;
	}
	return OS_StrNDup( v, len );
}

static int64_t OS_InfoInt( const char *s, const char *key, int64_t def ) {
	const char *v;
	int len;
	int64_t n;

	if ( !OS_InfoGet( s, key, &v, &len ) || !OS_ToIntN( v, v + len, &n ) ) {
		return def;
	}
	return n;
}

static double OS_InfoFloat( const char *s, const char *key, double def ) {
	char *v = OS_InfoDup( s, key );
	double f = OS_ToFloat( v, def );

	free( v );
	return f;
}

static qboolean OS_IsUnix( int64_t v ) {
	return v > 0 && v < OS_MAX_UNIX;
}

// t as a local time, for messages
static const char *OS_TimeText( int64_t t, const char *fmt ) {
	static char buf[2][64];
	static int which;
	time_t tt = (time_t)t;
	struct tm *tm;

	which ^= 1;
	tm = localtime( &tt );
	if ( !tm || !strftime( buf[which], sizeof( buf[which] ), fmt, tm ) ) {
		char n[24];

		Q_strncpyz( buf[which], OS_I64( t, n ), sizeof( buf[which] ) );
	}
	return buf[which];
}

// latin-1 lower case (Python's str.lower on a line read as latin-1)
static int OS_Lower( unsigned char c ) {
	if ( ( c >= 'A' && c <= 'Z' ) || ( c >= 0xc0 && c <= 0xde && c != 0xd7 ) ) {
		return c + 0x20;
	}
	return c;
}

static qboolean OS_SameLower( const char *a, const char *b ) {
	while ( *a && OS_Lower( *a ) == OS_Lower( *b ) ) {
		a++;
		b++;
	}
	return OS_Lower( *a ) == OS_Lower( *b );
}

/*
==================
OS_CleanName / OS_Printable

A player name without colour codes (^x) or control characters, without
spaces around it; and one only without control characters.
==================
*/
static char *OS_CleanName( const char *name ) {
	char *out = OS_Alloc( strlen( name ) + 1 ), *s, *e;
	int n = 0;

	while ( *name ) {
		unsigned char c = *name;

		if ( c == '^' && name[1] && name[1] != '^' ) {
			name += 2;
			continue;
		}
		if ( c >= 32 && c != 0x7f ) {
			out[n++] = c;
		}
		name++;
	}
	out[n] = 0;
	for ( s = out; OS_IsSpace( *s ); s++ ) {
	}
	for ( e = out + n; e > s && OS_IsSpace( e[-1] ); e-- ) {
	}
	memmove( out, s, e - s );
	out[e - s] = 0;
	return out;
}

static char *OS_Printable( const char *name ) {
	char *out = OS_Alloc( strlen( name ) + 1 );
	int n = 0;

	for ( ; *name; name++ ) {
		if ( (unsigned char)*name >= 32 && *name != 0x7f ) {
			out[n++] = *name;
		}
	}
	out[n] = 0;
	return out;
}

/*
==================
OS_ValidId

A player id from a ClientGuid line (32 hex digits, not all zeros) in lower
case into out (33 bytes); qfalse when it is not one.
==================
*/
static qboolean OS_ValidId( const char *s, int len, char *out ) {
	int i;
	qboolean zeros = qtrue;

	if ( len != 32 ) {
		return qfalse;
	}
	for ( i = 0; i < 32; i++ ) {
		char c = s[i];

		if ( !( OS_IsDigit( c ) || ( c >= 'a' && c <= 'f' ) || ( c >= 'A' && c <= 'F' ) ) ) {
			return qfalse;
		}
		out[i] = OS_Lower( c );
		zeros = zeros && c == '0';
	}
	out[32] = 0;
	return !zeros;
}

/*
=============================================================================

TEXT AND JSON

=============================================================================
*/

typedef struct {
	char *s;
	int len, cap;
} osBuf_t;

static void OB_Add( osBuf_t *b, const char *s, int n ) {
	if ( b->len + n + 1 > b->cap ) {
		b->cap = ( b->len + n + 1 ) * 2;
		b->s = OS_Realloc( b->s, b->cap );
	}
	Com_Memcpy( b->s + b->len, s, n );
	b->len += n;
	b->s[b->len] = 0;
}

static void OB_Str( osBuf_t *b, const char *s ) {
	OB_Add( b, s, strlen( s ) );
}

static void OB_Int( osBuf_t *b, int64_t v ) {
	char n[24];

	OB_Str( b, OS_I64( v, n ) );
}

static void OB_Float( osBuf_t *b, double v ) {
	char f[40];

	OS_FloatRepr( v, f, sizeof( f ) );
	OB_Str( b, f );
}

static void OB_Free( osBuf_t *b ) {
	free( b->s );
	b->s = NULL;
	b->len = b->cap = 0;
}

// a JSON string as Python's json.dumps( ensure_ascii=True ) writes a str
// read as latin-1: printable ASCII as it is, the rest escaped
static void OB_JsonStrN( osBuf_t *b, const char *s, int len ) {
	static const char hex[] = "0123456789abcdef";
	char e[8];
	int i;

	OB_Add( b, "\"", 1 );
	for ( i = 0; i < len; i++ ) {
		unsigned char c = s[i];

		switch ( c ) {
		case '"': OB_Add( b, "\\\"", 2 ); continue;
		case '\\': OB_Add( b, "\\\\", 2 ); continue;
		case '\n': OB_Add( b, "\\n", 2 ); continue;
		case '\r': OB_Add( b, "\\r", 2 ); continue;
		case '\t': OB_Add( b, "\\t", 2 ); continue;
		case '\b': OB_Add( b, "\\b", 2 ); continue;
		case '\f': OB_Add( b, "\\f", 2 ); continue;
		}
		if ( c >= 0x20 && c <= 0x7e ) {
			OB_Add( b, (const char *)&s[i], 1 );
			continue;
		}
		e[0] = '\\';
		e[1] = 'u';
		e[2] = '0';
		e[3] = '0';
		e[4] = hex[c >> 4];
		e[5] = hex[c & 15];
		OB_Add( b, e, 6 );
	}
	OB_Add( b, "\"", 1 );
}

static void OB_JsonStr( osBuf_t *b, const char *s ) {
	OB_JsonStrN( b, s, strlen( s ) );
}

// "key": (separators ', ' and ': ', as ospstats writes its files)
static void OB_Key( osBuf_t *b, qboolean first, const char *key ) {
	if ( !first ) {
		OB_Add( b, ", ", 2 );
	}
	OB_JsonStr( b, key );
	OB_Add( b, ": ", 2 );
}

static void OB_KeyStr( osBuf_t *b, qboolean first, const char *key, const char *val ) {
	OB_Key( b, first, key );
	OB_JsonStr( b, val );
}

static void OB_KeyInt( osBuf_t *b, qboolean first, const char *key, int64_t val ) {
	OB_Key( b, first, key );
	OB_Int( b, val );
}

static void OB_KeyIntStr( osBuf_t *b, qboolean first, const char *key, int64_t val ) {
	char n[24];

	OB_KeyStr( b, first, key, OS_I64( val, n ) );
}

/*
=============================================================================

STATS

=============================================================================
*/

// a player's WeaponStats numbers: per weapon slot hits, shots, kills,
// deaths, headshots, then the damage and gib fields
typedef struct {
	qboolean has[OS_NUM_W];
	int64_t w[OS_NUM_W][5];
	int64_t f[OS_NUM_FIELDS];
} osStats_t;

static void OS_StatsAdd( osStats_t *out, const osStats_t *a, const osStats_t *b ) {
	osStats_t r;
	int i, k;

	Com_Memset( &r, 0, sizeof( r ) );
	for ( i = 0; i < OS_NUM_W; i++ ) {
		if ( a->has[i] || b->has[i] ) {
			r.has[i] = qtrue;
			for ( k = 0; k < 5; k++ ) {
				r.w[i][k] = ( a->has[i] ? a->w[i][k] : 0 ) + ( b->has[i] ? b->w[i][k] : 0 );
			}
		}
	}
	for ( k = 0; k < OS_NUM_FIELDS; k++ ) {
		r.f[k] = a->f[k] + b->f[k];
	}
	*out = r;
}

static void OS_StatsSub( osStats_t *out, const osStats_t *a, const osStats_t *b ) {
	osStats_t r;
	int i, k;

	Com_Memset( &r, 0, sizeof( r ) );
	for ( i = 0; i < OS_NUM_W; i++ ) {
		int64_t d[5];
		qboolean any = qfalse;

		if ( !a->has[i] && !b->has[i] ) {
			continue;
		}
		for ( k = 0; k < 5; k++ ) {
			int64_t x = a->has[i] ? a->w[i][k] : 0, y = b->has[i] ? b->w[i][k] : 0;

			d[k] = x - y > 0 ? x - y : 0;
			any = any || d[k];
		}
		if ( any ) {
			r.has[i] = qtrue;
			Com_Memcpy( r.w[i], d, sizeof( d ) );
		}
	}
	for ( k = 0; k < OS_NUM_FIELDS; k++ ) {
		r.f[k] = a->f[k] - b->f[k] > 0 ? a->f[k] - b->f[k] : 0;
	}
	*out = r;
}

/*
==================
OS_WentDown

Whether a number in a is lower than in b. OSP's numbers only go up, but for
shots (a shot that hits a body takes one back, a grenade can take several):
numbers lower than the last round's are another count, not this one's.
==================
*/
static qboolean OS_WentDown( const osStats_t *a, const osStats_t *b ) {
	int i, k;

	for ( i = 0; i < OS_NUM_W; i++ ) {
		if ( !b->has[i] ) {
			continue;
		}
		for ( k = 0; k < 5; k++ ) {
			if ( k != 1 && ( a->has[i] ? a->w[i][k] : 0 ) < b->w[i][k] ) {
				return qtrue;
			}
		}
	}
	for ( k = 0; k < OS_NUM_FIELDS; k++ ) {
		if ( a->f[k] < b->f[k] ) {
			return qtrue;
		}
	}
	return qfalse;
}

/*
==================
OS_ParseWeaponStats

A WeaponStats line: client slot, OSP's rounds, the mask of weapon slots,
five numbers per slot in the mask, the four fields.
==================
*/
static qboolean OS_ParseWeaponStats( const char *text, int *slot, int64_t *rounds, osStats_t *st ) {
	int64_t v[3 + 5 * OS_NUM_W + OS_NUM_FIELDS];
	int n = 0, bits = 0, i, k;
	int64_t mask;
	const char *p = text, *e;

	while ( 1 ) {
		while ( *p && OS_IsSpace( *p ) ) {
			p++;
		}
		if ( !*p ) {
			break;
		}
		for ( e = p; *e && !OS_IsSpace( *e ); e++ ) {
		}
		if ( n == ARRAY_LEN( v ) || !OS_ToIntN( p, e, &v[n] ) ) {
			return qfalse;		// more numbers than any mask has, or not a number
		}
		n++;
		p = e;
	}
	if ( n < 3 ) {
		return qfalse;
	}
	mask = v[2];
	if ( v[0] < 0 || v[0] >= MAX_CLIENTS || mask < 0 || ( mask >> OS_NUM_W ) ) {
		return qfalse;
	}
	for ( i = 0; i < OS_NUM_W; i++ ) {
		if ( mask & ( (int64_t)1 << i ) ) {
			bits++;
		}
	}
	if ( n != 3 + 5 * bits + OS_NUM_FIELDS ) {
		return qfalse;
	}
	Com_Memset( st, 0, sizeof( *st ) );
	for ( i = 0, k = 0; i < OS_NUM_W; i++ ) {
		if ( mask & ( (int64_t)1 << i ) ) {
			st->has[i] = qtrue;
			Com_Memcpy( st->w[i], &v[3 + 5 * k], sizeof( st->w[i] ) );
			k++;
		}
	}
	Com_Memcpy( st->f, &v[n - OS_NUM_FIELDS], sizeof( st->f ) );
	*slot = (int)v[0];
	*rounds = v[1];
	return qtrue;
}

/*
=============================================================================

ROUNDS

=============================================================================
*/

/*
One connection in a client slot, from ClientConnect (or the map start) to
ClientDisconnect. A player's records in a round belong to it; who they are
is what the slot's last ClientGuid line says (a server can change a
client's cvars mid-map). Counted references: the tracker's slot table and
the rounds that hold it.
*/
typedef struct osSlot_s {
	int refs;
	int num;
	int64_t since;
	qboolean gone;
	int64_t until;
	char *name;
	int64_t team;
	int playTeam;		// last Axis/Allies team
	char ospId[33];		// the OSP client's public id (the server logs only that); "" none
	char clGuid[33];	// "" none; not an id (a hash of the CD key, which players share), only in bkeys
} osSlot_t;

static osSlot_t *OS_NewSlot( int num, int64_t secs ) {
	osSlot_t *s = OS_Alloc( sizeof( *s ) );

	s->refs = 1;
	s->num = num;
	s->since = secs;
	s->name = OS_StrDup( "" );
	return s;
}

static osSlot_t *OS_Ref( osSlot_t *s ) {
	if ( s ) {
		s->refs++;
	}
	return s;
}

static void OS_Unref( osSlot_t *s ) {
	if ( s && --s->refs <= 0 ) {
		free( s->name );
		free( s );
	}
}

// key of the player's last WeaponStats (baselines): the same slot and ids
static void OS_BKey( const osSlot_t *s, char *out, int size ) {
	Com_sprintf( out, size, "%d|%s|%s", s->num, s->ospId[0] ? s->ospId : "-", s->clGuid[0] ? s->clGuid : "-" );
}

static qboolean OS_Overlaps( const osSlot_t *a, const osSlot_t *b ) {
	return ( b->gone ? a->since < b->until : qtrue ) && ( a->gone ? b->since < a->until : qtrue );
}

// a WeaponStats line of a player in a round
typedef struct {
	int64_t rounds;
	osStats_t st;
	char bkey[80];
	qboolean hasBase;	// the player's line at the last round end (baselines)
	int64_t baseRounds;
	osStats_t base;
	qboolean otherIds;
} osPart_t;

typedef struct {
	osSlot_t *slot;
	char *name;
	int team;
	osPart_t *parts;
	int numParts, capParts;
	int64_t c[OS_NUM_EVENT_COUNTERS];
	int64_t streak, killpeak;
} osPlayer_t;

typedef struct {
	int64_t secs;
	const char *label;
	osSlot_t *agent, *other;
	char *weapon;		// NULL: none
} osEvent_t;

typedef struct {
	osSlot_t *slot;
	int64_t score;
} osScore_t;

typedef enum {
	OS_NOT_PASSED_OVER,
	OS_PASSED_HANDLED,	// handled before
	OS_PASSED_OLD		// older than the newest round handled
} osPassedOver_t;

typedef struct {
	char *serverinfo;
	int64_t startUnix, roundIdx, startS;
	double nextTimeLimit;
	qboolean ended;
	int64_t endUnix, winner, defender, roundtime;
	qboolean hasEndTimelimit;
	double endTimelimit;	// the time limit when it ended (RoundEnd), when logged
	char *endLimbo[2];		// g_redlimbotime, g_bluelimbotime when it ended, when logged
	osEvent_t *events;
	int numEvents, capEvents;
	osPlayer_t *players;	// in the order they came
	int numPlayers, capPlayers;
	char ( *dups )[33];		// ids two connected slots had at the same time
	int numDups, capDups;
	osScore_t *scores;
	int numScores, capScores;
	qboolean afterCut;		// a round being played was cut since the last that ended
	osPassedOver_t passedOver;
} osRound_t;

static const char *os_limboKeys[2] = { "g_redlimbotime", "g_bluelimbotime" };

static void OS_FreeRound( osRound_t *r ) {
	int i;

	if ( !r ) {
		return;
	}
	for ( i = 0; i < r->numEvents; i++ ) {
		OS_Unref( r->events[i].agent );
		OS_Unref( r->events[i].other );
		free( r->events[i].weapon );
	}
	for ( i = 0; i < r->numPlayers; i++ ) {
		OS_Unref( r->players[i].slot );
		free( r->players[i].name );
		free( r->players[i].parts );
	}
	for ( i = 0; i < r->numScores; i++ ) {
		OS_Unref( r->scores[i].slot );
	}
	free( r->events );
	free( r->players );
	free( r->dups );
	free( r->scores );
	free( r->serverinfo );
	free( r->endLimbo[0] );
	free( r->endLimbo[1] );
	free( r );
}

// g_gametype from the serverinfo; qfalse when the log doesn't say
static qboolean OS_Gametype( const osRound_t *r, int64_t *gt ) {
	const char *v;
	int len;

	return OS_InfoGet( r->serverinfo, "g_gametype", &v, &len ) && OS_ToIntN( v, v + len, gt );
}

static const char *OS_Mapname( const osRound_t *r ) {
	static char buf[MAX_STRING_CHARS];
	const char *v;
	int len;

	if ( !OS_InfoGet( r->serverinfo, "mapname", &v, &len ) ) {
		return "";
	}
	Q_strncpyz( buf, v, len + 1 < sizeof( buf ) ? len + 1 : sizeof( buf ) );
	return buf;
}

static qboolean OS_Stopwatch( const osRound_t *r ) {
	int64_t gt;

	return !OS_Gametype( r, &gt ) || gt == OS_STOPWATCH;
}

static void OS_RoundKey( const osRound_t *r, char *out, int size ) {
	char a[24], b[24];

	Com_sprintf( out, size, "%s-%s-%s", OS_I64( r->startUnix, a ), OS_I64( r->roundIdx, b ), OS_Mapname( r ) );
}

static osPlayer_t *OS_Player( osRound_t *r, osSlot_t *slot ) {
	osPlayer_t *p = NULL;
	int i;

	for ( i = 0; i < r->numPlayers; i++ ) {
		if ( r->players[i].slot == slot ) {
			p = &r->players[i];
			break;
		}
	}
	if ( !p ) {
		OS_GROW( r->players, r->numPlayers, r->capPlayers );
		p = &r->players[r->numPlayers++];
		Com_Memset( p, 0, sizeof( *p ) );
		p->slot = OS_Ref( slot );
		p->name = OS_StrDup( slot->name );
		p->team = slot->playTeam;
	}
	if ( slot->name[0] ) {
		free( p->name );
		p->name = OS_StrDup( slot->name );
	}
	if ( slot->playTeam ) {
		p->team = slot->playTeam;
	}
	return p;
}

static void OS_AddEvent( osRound_t *r, int64_t secs, const char *label, osSlot_t *agent, osSlot_t *other, const char *weapon ) {
	osEvent_t *e;

	OS_GROW( r->events, r->numEvents, r->capEvents );
	e = &r->events[r->numEvents++];
	e->secs = secs;
	e->label = label;
	e->agent = OS_Ref( agent );
	e->other = OS_Ref( other );
	e->weapon = weapon ? OS_StrDup( weapon ) : NULL;
}

static qboolean OS_HasDup( const osRound_t *r, const char *id ) {
	int i;

	for ( i = 0; i < r->numDups; i++ ) {
		if ( !strcmp( r->dups[i], id ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

static void OS_AddDup( osRound_t *r, const char *id ) {
	if ( !id[0] || OS_HasDup( r, id ) ) {
		return;
	}
	OS_GROW( r->dups, r->numDups, r->capDups );
	Q_strncpyz( r->dups[r->numDups++], id, 33 );
}

static int64_t OS_UnixAt( const osRound_t *r, int64_t seconds ) {
	int64_t t = r->startUnix + ( seconds - r->startS > 0 ? seconds - r->startS : 0 );

	return t < OS_MAX_UNIX - 1 ? t : OS_MAX_UNIX - 1;
}

/*
=============================================================================

TRACKER

=============================================================================
*/

typedef struct {
	char bkey[80];
	int64_t rounds;
	osStats_t st;
} osBaseline_t;

// a player's numbers in a round (and both rounds of a stopwatch match)
typedef struct {
	char pid[33];
	int64_t c[OS_NUM_COUNTERS];
	osStats_t st;
	int64_t killpeak;
} osTotals_t;

// the stopwatch first round before this one
typedef struct {
	qboolean set;
	int64_t matchId;
	char *map;
	qboolean hasGametype;
	int64_t gametype;
	int64_t endUnix;
	qboolean saved;
	osTotals_t *players;
	int numPlayers;
	double timeToBeat[2];
	int numTimeToBeat;
} osLastMatch_t;

// the settings rounds are built and filtered with
typedef struct {
	char serverName[MAX_CVAR_VALUE_STRING];
	char serverIp[MAX_CVAR_VALUE_STRING];
	char country[3];
	int64_t gametypes[32];
	int numGametypes;
	int minPlayers;
	int minRoundSecs;
	// sending
	qboolean send;
	int timeout;
	int retryMinutes;
	int keepSentDays;
} osSettings_t;

typedef struct {
	const char *tag;			// what its messages start with
	char dir[MAX_OSPATH];		// its outbox/ and sent/ are in here
	osSettings_t s;

	osSlot_t *slots[MAX_CLIENTS];
	char *serverinfo;
	osRound_t *round;
	// Slot.bkey -> the player's WeaponStats at the last round end. Kept across
	// maps: OSP starts its numbers anew at the end of the first level on
	// another map (so without warmup, that level's round still holds the
	// last map's), and its rounds counter says which (round_part)
	osBaseline_t *baselines;
	int numBaselines, capBaselines;
	osLastMatch_t lastMatch;
	char **done;				// keys of the rounds handled last
	int numDone, capDone;
	int64_t newest;				// start time of the newest round handled
	// a round being played was cut (restarted, or its end lost) since the
	// last round that ended: OSP's numbers may hold what was played in it
	qboolean cut;
	qboolean starting;			// an InitGame without its GameInfo yet
	osRound_t **completed;		// finished rounds, handed out after the line
	int numCompleted, capCompleted;
	int rounds;					// rounds handed out (replay's count)
} osTracker_t;

static void QDECL OS_Say( const osTracker_t *tr, const char *fmt, ... ) __attribute__ ((format (printf, 2, 3)));

/*
==================
OS_Say

A message line: control characters (also in what came from the log)
escaped, as ospstats' emit.
==================
*/
static void QDECL OS_Say( const osTracker_t *tr, const char *fmt, ... ) {
	va_list ap;
	char text[2048];
	osBuf_t b;
	int i;

	va_start( ap, fmt );
	Q_vsnprintf( text, sizeof( text ), fmt, ap );
	va_end( ap );

	Com_Memset( &b, 0, sizeof( b ) );
	OB_Str( &b, tr ? tr->tag : "ospstats" );
	OB_Str( &b, ": " );
	for ( i = 0; text[i]; i++ ) {
		unsigned char c = text[i];

		if ( c < 0x20 || ( c >= 0x7f && c <= 0x9f ) ) {
			OB_Str( &b, va( "\\x%02x", c ) );
		} else {
			OB_Add( &b, &text[i], 1 );
		}
	}
	Com_Printf( "%s\n", b.s );
	OB_Free( &b );
}

static osSlot_t *OS_TrSlot( osTracker_t *tr, int n, int64_t secs ) {
	if ( !tr->slots[n] ) {
		tr->slots[n] = OS_NewSlot( n, secs );
	}
	return tr->slots[n];
}

static qboolean OS_Playing( const osTracker_t *tr ) {
	return tr->round && !tr->round->ended;
}

static void OS_DropBaseline( osTracker_t *tr, const char *bkey ) {
	int i;

	for ( i = 0; i < tr->numBaselines; i++ ) {
		if ( !strcmp( tr->baselines[i].bkey, bkey ) ) {
			tr->baselines[i] = tr->baselines[--tr->numBaselines];
			return;
		}
	}
}

static osBaseline_t *OS_FindBaseline( osTracker_t *tr, const char *bkey ) {
	int i;

	for ( i = 0; i < tr->numBaselines; i++ ) {
		if ( !strcmp( tr->baselines[i].bkey, bkey ) ) {
			return &tr->baselines[i];
		}
	}
	return NULL;
}

// whether a baseline's key is for client slot n
static qboolean OS_BaselineOfSlot( const osBaseline_t *b, int n ) {
	char prefix[16];

	Com_sprintf( prefix, sizeof( prefix ), "%d|", n );
	return !strncmp( b->bkey, prefix, strlen( prefix ) );
}

// s's OSP id, when another connected slot has it too
static void OS_AddSharedIds( osTracker_t *tr, osSlot_t *s, osRound_t *r ) {
	int i;

	for ( i = 0; i < MAX_CLIENTS && s->ospId[0]; i++ ) {
		osSlot_t *o = tr->slots[i];

		if ( o && o != s && !strcmp( o->ospId, s->ospId ) ) {
			OS_AddDup( r, s->ospId );
			return;
		}
	}
}

static void OS_FreeLastMatch( osLastMatch_t *lm ) {
	free( lm->map );
	free( lm->players );
	Com_Memset( lm, 0, sizeof( *lm ) );
}

// the round being followed is not sent: it was cut, and OSP's numbers may hold it
static void OS_Drop( osTracker_t *tr, const char *why ) {
	osRound_t *r = tr->round;

	tr->round = NULL;
	if ( r ) {
		const char *map = OS_Mapname( r );

		tr->cut = qtrue;
		OS_Say( tr, "round on %s (started %s) did not finish (%s); not sent",
			map[0] ? map : "?", OS_TimeText( r->startUnix, "%Y-%m-%d %H:%M" ), why );
		OS_FreeRound( r );
	}
}

/*
==================
OS_KeepBaselines

After a round: each player's WeaponStats, for their next round's share.
Only this round's: OSP counts the rounds a player watched as a spectator
(or played in a game type that logs no stats) too, so an older line could
look like the round before.
==================
*/
static void OS_KeepBaselines( osTracker_t *tr, const osRound_t *r ) {
	int i, j;

	tr->numBaselines = 0;
	for ( i = 0; i < r->numPlayers; i++ ) {
		const osPlayer_t *p = &r->players[i];

		if ( tr->slots[p->slot->num] != p->slot ) {
			continue;	// the connection is gone: a new one in the slot starts anew
		}
		for ( j = 0; j < p->numParts; j++ ) {
			const osPart_t *part = &p->parts[j];
			osBaseline_t *b = OS_FindBaseline( tr, part->bkey );

			if ( !b ) {
				OS_GROW( tr->baselines, tr->numBaselines, tr->capBaselines );
				b = &tr->baselines[tr->numBaselines++];
				Q_strncpyz( b->bkey, part->bkey, sizeof( b->bkey ) );
			}
			b->rounds = part->rounds;
			b->st = part->st;
		}
	}
}

static qboolean OS_IsDone( const osTracker_t *tr, const char *key ) {
	int i;

	for ( i = 0; i < tr->numDone; i++ ) {
		if ( !strcmp( tr->done[i], key ) ) {
			return qtrue;
		}
	}
	return qfalse;
}

/*
==================
OS_Finish

The round being followed is over: handed out if it ended, else dropped
(why). A round handled before, or an old one, is handed out passed over.
==================
*/
static void OS_Finish( osTracker_t *tr, const char *why ) {
	osRound_t *r = tr->round;
	char key[MAX_STRING_CHARS];
	int64_t now = (int64_t)time( NULL );

	if ( !r || !r->ended ) {
		OS_Drop( tr, why );
		return;
	}
	tr->round = NULL;
	// what it tells about the next rounds, now, while its players' slots are known
	OS_KeepBaselines( tr, r );
	tr->cut = qfalse;
	OS_RoundKey( r, key, sizeof( key ) );
	if ( OS_IsDone( tr, key ) ) {
		r->passedOver = OS_PASSED_HANDLED;
	} else if ( r->startUnix < ( tr->newest < now ? tr->newest : now ) - OS_OLD_ROUND ) {
		const char *map = OS_Mapname( r );

		r->passedOver = OS_PASSED_OLD;
		OS_Say( tr, "round on %s (started %s) is more than a day older than the newest round handled; not sent",
			map[0] ? map : "?", OS_TimeText( r->startUnix, "%Y-%m-%d %H:%M" ) );
	}
	if ( r->passedOver ) {
		// no next second round's first round, and an older first round read
		// before it is no longer the last
		OS_FreeLastMatch( &tr->lastMatch );
	}
	OS_GROW( tr->completed, tr->numCompleted, tr->capCompleted );
	tr->completed[tr->numCompleted++] = r;
}

/*
==================
OS_TimeToBeat

What OSP sets as the second round's time limit (g_nextTimeLimit, minutes;
logged in its GameInfo) at the end of first round r: the time limit when
the defenders held (the winner is the defender), the one RoundEnd logs (or,
without it, the round's own), else the time the round took; both when
RoundEnd doesn't tell (no winner or defender: OSP compares what the
configstrings hold).
==================
*/
static int OS_TimeToBeat( const osRound_t *r, double *out ) {
	qboolean known = ( r->winner == 0 || r->winner == 1 ) && r->defender != -1;
	int n = 0;

	if ( ( !known || r->winner != r->defender ) && r->roundtime > 0 && r->roundtime < OS_MAX_UNIX ) {
		out[n++] = OS_Div( r->roundtime, 60000 );
	}
	if ( !known || r->winner == r->defender ) {
		double tl = r->hasEndTimelimit ? r->endTimelimit : OS_InfoFloat( r->serverinfo, "timelimit", 0.0 );

		if ( tl > 0 && tl < OS_MAX_UNIX ) {
			out[n++] = tl;
		}
	}
	return n;
}

/*
==================
OS_Handled

After a round that wasn't passed over, saved or not: a stopwatch first
round is kept for the second (its players' numbers were kept when it ended).
==================
*/
static void OS_Handled( osTracker_t *tr, const osRound_t *r, const osTotals_t *totals, int numTotals,
	qboolean saved ) {
	char key[MAX_STRING_CHARS];

	OS_RoundKey( r, key, sizeof( key ) );
	OS_GROW( tr->done, tr->numDone, tr->capDone );
	tr->done[tr->numDone++] = OS_StrDup( key );
	if ( tr->numDone > OS_DONE_KEPT ) {
		free( tr->done[0] );
		memmove( tr->done, tr->done + 1, ( tr->numDone - 1 ) * sizeof( char * ) );
		tr->numDone--;
	}
	if ( r->startUnix > tr->newest ) {
		tr->newest = r->startUnix;
	}
	OS_FreeLastMatch( &tr->lastMatch );
	if ( OS_Stopwatch( r ) && r->roundIdx == 0 ) {
		osLastMatch_t *lm = &tr->lastMatch;

		lm->set = qtrue;
		lm->matchId = r->startUnix;
		lm->map = OS_StrDup( OS_Mapname( r ) );
		lm->hasGametype = OS_Gametype( r, &lm->gametype );
		lm->endUnix = r->endUnix;
		lm->saved = saved;
		lm->players = OS_Alloc( ( numTotals ? numTotals : 1 ) * sizeof( osTotals_t ) );
		Com_Memcpy( lm->players, totals, numTotals * sizeof( osTotals_t ) );
		lm->numPlayers = numTotals;
		lm->numTimeToBeat = OS_TimeToBeat( r, lm->timeToBeat );
	}
}

/*
==================
OS_InitTracker / OS_FreeTracker
==================
*/
static void OS_InitTracker( osTracker_t *tr, const char *tag, const char *dir, const osSettings_t *s ) {
	Com_Memset( tr, 0, sizeof( *tr ) );
	tr->tag = tag;
	Q_strncpyz( tr->dir, dir, sizeof( tr->dir ) );
	tr->s = *s;
}

static void OS_ClearSlots( osTracker_t *tr ) {
	int i;

	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		OS_Unref( tr->slots[i] );
		tr->slots[i] = NULL;
	}
}

static void OS_FreeTracker( osTracker_t *tr ) {
	int i;

	OS_ClearSlots( tr );
	OS_FreeRound( tr->round );
	for ( i = 0; i < tr->numCompleted; i++ ) {
		OS_FreeRound( tr->completed[i] );
	}
	for ( i = 0; i < tr->numDone; i++ ) {
		free( tr->done[i] );
	}
	OS_FreeLastMatch( &tr->lastMatch );
	free( tr->serverinfo );
	free( tr->baselines );
	free( tr->done );
	free( tr->completed );
	Com_Memset( tr, 0, sizeof( *tr ) );
}

/*
=============================================================================

LOG LINES

=============================================================================
*/

static void OS_OnInitGame( osTracker_t *tr, int64_t secs, const char *rest ) {
	OS_Finish( tr, "the map was restarted or changed" );
	free( tr->serverinfo );
	tr->serverinfo = OS_StrDup( rest );
	// the server logs every connected player again after InitGame
	// (ClientConnect, ClientUserinfoChanged, ClientGuid); players from before
	// a server restart are gone
	OS_ClearSlots( tr );
	tr->starting = qtrue;
}

static void OS_OnGameInfo( osTracker_t *tr, int64_t secs, const char *rest ) {
	osRound_t *r;
	int i;

	if ( !tr->starting ) {
		// its InitGame was not read: the server reads the log from when
		// the game opens it, before InitGame is written, so only when that
		// line was too long to read (in ospstats.py and ospstats_replay,
		// which read a log file, also when the log was cut between the two)
		OS_Say( tr, "GameInfo without its InitGame; round not tracked" );
		return;
	}
	tr->starting = qfalse;
	if ( OS_InfoInt( rest, "gamestate", -1 ) != OS_GS_PLAYING ) {
		return;
	}
	if ( !OS_IsUnix( OS_InfoInt( rest, "unixtime", 0 ) ) ) {
		OS_Say( tr, "GameInfo without a valid time; round not tracked" );
		return;
	}
	r = OS_Alloc( sizeof( *r ) );
	r->serverinfo = OS_StrDup( tr->serverinfo ? tr->serverinfo : "" );
	r->startUnix = OS_InfoInt( rest, "unixtime", 0 );
	r->roundIdx = OS_InfoInt( rest, "round", 0 );
	r->nextTimeLimit = OS_InfoFloat( rest, "nextTimeLimit", 0.0 );
	r->startS = secs;
	r->winner = -1;
	r->defender = -1;
	r->afterCut = tr->cut;
	OS_FreeRound( tr->round );
	tr->round = r;
	for ( i = 0; i < MAX_CLIENTS; i++ ) {
		if ( tr->slots[i] ) {
			OS_AddSharedIds( tr, tr->slots[i], r );
		}
	}
}

static void OS_OnClientConnect( osTracker_t *tr, int64_t secs, const char *rest ) {
	int64_t n = OS_ToInt( rest, -1 );
	osSlot_t *old;

	if ( n < 0 || n >= MAX_CLIENTS ) {
		return;
	}
	old = tr->slots[n];
	if ( old ) {
		// a new connection without a ClientDisconnect line
		char bkey[80];

		old->gone = qtrue;
		old->until = secs;
		OS_BKey( old, bkey, sizeof( bkey ) );
		OS_DropBaseline( tr, bkey );
		OS_Unref( old );
	}
	tr->slots[n] = OS_NewSlot( (int)n, secs );
}

// "-?\d+" from p: its end, or NULL
static const char *OS_MatchInt( const char *p, qboolean sign ) {
	if ( sign && *p == '-' ) {
		p++;
	}
	if ( !OS_IsDigit( *p ) ) {
		return NULL;
	}
	while ( OS_IsDigit( *p ) ) {
		p++;
	}
	return p;
}

// "\\" + word + "\\" at p: what follows, or NULL
static const char *OS_MatchKey( const char *p, const char *word ) {
	int len = strlen( word );

	if ( *p != '\\' || strncmp( p + 1, word, len ) || p[1 + len] != '\\' ) {
		return NULL;
	}
	return p + 2 + len;
}

// "[^\\]*" from p
static const char *OS_SkipValue( const char *p ) {
	while ( *p && *p != '\\' ) {
		p++;
	}
	return p;
}

/*
==================
OS_MatchUserinfoTail

What follows the name in a ClientUserinfoChanged line, from its "\t\":
    \t\(-?\d+)\model\[^\]*\head\[^\]*\c1\[^\]*\hc\-?\d+\w\-?\d+\l\-?\d+(?:\skill\[^\]*)?$
The team's digits in team, teamEnd.
==================
*/
static qboolean OS_MatchUserinfoTail( const char *p, const char **team, const char **teamEnd ) {
	if ( !( p = OS_MatchKey( p, "t" ) ) ) {
		return qfalse;
	}
	*team = p;
	if ( !( p = OS_MatchInt( p, qtrue ) ) ) {
		return qfalse;
	}
	*teamEnd = p;
	if ( !( p = OS_MatchKey( p, "model" ) ) ) {
		return qfalse;
	}
	p = OS_SkipValue( p );
	if ( !( p = OS_MatchKey( p, "head" ) ) ) {
		return qfalse;
	}
	p = OS_SkipValue( p );
	if ( !( p = OS_MatchKey( p, "c1" ) ) ) {
		return qfalse;
	}
	p = OS_SkipValue( p );
	if ( !( p = OS_MatchKey( p, "hc" ) ) || !( p = OS_MatchInt( p, qtrue ) ) ) {
		return qfalse;
	}
	if ( !( p = OS_MatchKey( p, "w" ) ) || !( p = OS_MatchInt( p, qtrue ) ) ) {
		return qfalse;
	}
	if ( !( p = OS_MatchKey( p, "l" ) ) || !( p = OS_MatchInt( p, qtrue ) ) ) {
		return qfalse;
	}
	if ( *p && ( p = OS_MatchKey( p, "skill" ) ) ) {
		p = OS_SkipValue( p );
	}
	return p && !*p;
}

static void OS_OnClientUserinfoChanged( osTracker_t *tr, int64_t secs, const char *rest ) {
	const char *sp = strchr( rest, ' ' ), *cs, *p, *team = NULL, *teamEnd = NULL, *nameEnd = NULL;
	int64_t n;
	osSlot_t *s;

	if ( !OS_ToIntN( rest, sp ? sp : rest + strlen( rest ), &n ) || n < 0 || n >= MAX_CLIENTS ) {
		return;
	}
	cs = sp ? sp + 1 : "";
	// ^n\\(.*)\\t\\...: the name runs to the last "\t\" the rest matches after
	if ( !strncmp( cs, "n\\", 2 ) ) {
		for ( p = cs + strlen( cs ); p >= cs + 2; p-- ) {
			if ( !strncmp( p, "\\t\\", 3 ) && OS_MatchUserinfoTail( p, &team, &teamEnd ) ) {
				nameEnd = p;
				break;
			}
		}
	}
	s = OS_TrSlot( tr, (int)n, secs );
	if ( nameEnd ) {
		free( s->name );
		s->name = OS_StrNDup( cs + 2, nameEnd - ( cs + 2 ) );
		if ( !OS_ToIntN( team, teamEnd, &s->team ) ) {
			s->team = 0;
		}
	} else {
		char *name = OS_InfoDup( cs, "n" );
		const char *v;
		int len;
		int64_t t;

		if ( name ) {
			free( s->name );
			s->name = name;
		}
		if ( OS_InfoGet( cs, "t", &v, &len ) && OS_ToIntN( v, v + len, &t ) ) {
			s->team = t;
		}
	}
	if ( s->team == OS_TEAM_AXIS || s->team == OS_TEAM_ALLIES ) {
		s->playTeam = (int)s->team;
	}
}

static void OS_OnClientGuid( osTracker_t *tr, int64_t secs, const char *rest ) {
	// ^(\d+) (\S+) (\S+)(?: duplicate (\d+))?$
	const char *p = rest, *num, *numEnd, *a, *aEnd, *b, *bEnd;
	qboolean duplicate = qfalse;
	int64_t n;
	osSlot_t *s;
	char id[33];

	num = p;
	if ( !( numEnd = OS_MatchInt( p, qfalse ) ) || *numEnd != ' ' ) {
		return;
	}
	a = numEnd + 1;
	for ( aEnd = a; *aEnd && !OS_IsSpace( *aEnd ); aEnd++ ) {
	}
	if ( aEnd == a || *aEnd != ' ' ) {
		return;
	}
	b = aEnd + 1;
	for ( bEnd = b; *bEnd && !OS_IsSpace( *bEnd ); bEnd++ ) {
	}
	if ( bEnd == b ) {
		return;
	}
	if ( *bEnd ) {
		const char *d;

		if ( strncmp( bEnd, " duplicate ", 11 ) || !( d = OS_MatchInt( bEnd + 11, qfalse ) ) || *d ) {
			return;
		}
		duplicate = qtrue;
	}
	if ( !OS_ToIntN( num, numEnd, &n ) || n < 0 || n >= MAX_CLIENTS ) {
		return;
	}
	s = OS_TrSlot( tr, (int)n, secs );
	// a public OSP id starts with OS_ID_MARK; a cl_guid that does is not kept
	// (a client can send anything as its cl_guid, and public ids are public;
	// the bkeys hold cl_guids as ospstats.py's state.json does)
	s->ospId[0] = 0;
	if ( OS_ValidId( a, aEnd - a, id ) && !strncmp( id, OS_ID_MARK, strlen( OS_ID_MARK ) ) ) {
		Q_strncpyz( s->ospId, id, sizeof( s->ospId ) );
	}
	s->clGuid[0] = 0;
	if ( OS_ValidId( b, bEnd - b, id ) && strncmp( id, OS_ID_MARK, strlen( OS_ID_MARK ) ) ) {
		Q_strncpyz( s->clGuid, id, sizeof( s->clGuid ) );
	}
	if ( tr->round ) {
		OS_AddSharedIds( tr, s, tr->round );
		if ( duplicate && s->ospId[0] ) {	// the server saw the same OSP key
			OS_AddDup( tr->round, s->ospId );
		}
	}
}

static void OS_OnClientDisconnect( osTracker_t *tr, int64_t secs, const char *rest ) {
	int64_t n = OS_ToInt( rest, -1 );
	osSlot_t *s;
	char bkey[80];

	s = n >= 0 && n < MAX_CLIENTS ? tr->slots[n] : NULL;
	if ( !s ) {
		// a connection from before stats were turned on: its numbers go too
		int i;

		for ( i = 0; i < tr->numBaselines; ) {
			if ( n >= 0 && n < MAX_CLIENTS && OS_BaselineOfSlot( &tr->baselines[i], (int)n ) ) {
				tr->baselines[i] = tr->baselines[--tr->numBaselines];
			} else {
				i++;
			}
		}
		return;
	}
	tr->slots[n] = NULL;
	s->gone = qtrue;
	s->until = secs;
	OS_BKey( s, bkey, sizeof( bkey ) );
	OS_DropBaseline( tr, bkey );
	if ( OS_Playing( tr ) && s->playTeam ) {
		OS_Player( tr->round, s );
		OS_AddEvent( tr->round, secs, "disconnect", s, NULL, NULL );
	}
	OS_Unref( s );
}

static void OS_OnKill( osTracker_t *tr, int64_t secs, const char *rest ) {
	// ^(\d+) (\d+) (\d+):
	const char *p = rest, *e;
	int64_t a, v, mod;
	osRound_t *r = tr->round;
	osSlot_t *vs, *ks;
	osPlayer_t *victim, *killer;
	const char *modname;

	if ( !OS_Playing( tr ) ) {
		return;
	}
	if ( !( e = OS_MatchInt( p, qfalse ) ) || *e != ' ' || !OS_ToIntN( p, e, &a ) ) {
		return;
	}
	p = e + 1;
	if ( !( e = OS_MatchInt( p, qfalse ) ) || *e != ' ' || !OS_ToIntN( p, e, &v ) ) {
		return;
	}
	p = e + 1;
	if ( !( e = OS_MatchInt( p, qfalse ) ) || *e != ':' || !OS_ToIntN( p, e, &mod ) ) {
		return;
	}
	if ( v >= MAX_CLIENTS || !tr->slots[v] || mod == OS_MOD_SWITCHTEAM ) {
		return;
	}
	vs = tr->slots[v];
	victim = OS_Player( r, vs );
	victim->streak = 0;
	modname = mod >= 0 && mod < OS_NUM_MODS ? os_mods[mod] : "MOD_UNKNOWN";
	if ( a == v || a >= MAX_CLIENTS || !tr->slots[a] || mod == OS_MOD_SUICIDE ) {
		victim->c[OS_SUICIDES]++;
		OS_AddEvent( r, secs, "suicide", vs, NULL, NULL );
		return;
	}
	ks = tr->slots[a];
	killer = OS_Player( r, ks );	// (may move the players array: victim is not used after this)
	if ( ks->team == vs->team ) {
		killer->c[OS_TEAMKILLS]++;
		OS_AddEvent( r, secs, "teamkill", ks, vs, modname );
	} else {
		const char *weapon = mod >= 0 && mod < OS_NUM_MODS && os_modWeapons[mod] ? os_modWeapons[mod] : modname;

		killer->streak++;
		if ( killer->streak > killer->killpeak ) {
			killer->killpeak = killer->streak;
		}
		OS_AddEvent( r, secs, "kill", ks, vs, weapon );
	}
}

static void OS_OnePlayerEvent( osTracker_t *tr, int64_t secs, const char *rest, const char *label, int counter ) {
	const char *sp;
	int64_t n;
	osSlot_t *s;

	if ( !OS_Playing( tr ) ) {
		return;
	}
	sp = strchr( rest, ' ' );
	if ( !OS_ToIntN( rest, sp ? sp : rest + strlen( rest ), &n ) || n < 0 || n >= MAX_CLIENTS || !tr->slots[n] ) {
		return;
	}
	s = tr->slots[n];
	OS_Player( tr->round, s )->c[counter]++;
	OS_AddEvent( tr->round, secs, label, s, NULL, NULL );
}

static void OS_OnMedicRevive( osTracker_t *tr, int64_t secs, const char *rest ) {
	const char *sp;
	int64_t a, v;
	osSlot_t *as, *vs;

	if ( !OS_Playing( tr ) ) {
		return;
	}
	sp = strchr( rest, ' ' );
	if ( !sp || strchr( sp + 1, ' ' ) ) {
		return;		// two words
	}
	as = OS_ToIntN( rest, sp, &a ) && a >= 0 && a < MAX_CLIENTS ? tr->slots[a] : NULL;
	vs = OS_ToIntN( sp + 1, sp + 1 + strlen( sp + 1 ), &v ) && v >= 0 && v < MAX_CLIENTS ? tr->slots[v] : NULL;
	if ( as && vs ) {
		OS_Player( tr->round, as );
		OS_AddEvent( tr->round, secs, "revive", as, vs, NULL );
	}
}

static void OS_OnRoundEnd( osTracker_t *tr, int64_t secs, const char *rest ) {
	osRound_t *r = tr->round;
	const char *v;
	int len, i;
	int64_t t;

	if ( !OS_Playing( tr ) ) {	// a second Exit: ignored
		return;
	}
	r->ended = qtrue;
	t = OS_InfoInt( rest, "unixtime", 0 );
	r->endUnix = OS_IsUnix( t ) ? t : OS_UnixAt( r, secs );
	r->winner = OS_InfoInt( rest, "winner", -1 );
	r->defender = OS_InfoInt( rest, "defender", -1 );
	r->roundtime = OS_InfoInt( rest, "roundtime", 0 );
	if ( OS_InfoGet( rest, "timelimit", &v, &len ) ) {
		r->hasEndTimelimit = qtrue;
		r->endTimelimit = OS_InfoFloat( rest, "timelimit", 0.0 );
	}
	for ( i = 0; i < 2; i++ ) {
		char *val = OS_InfoDup( rest, os_limboKeys[i] );

		if ( val ) {
			free( r->endLimbo[i] );
			r->endLimbo[i] = val;
		}
	}
	if ( OS_InfoGet( rest, "round", &v, &len ) ) {
		r->roundIdx = OS_InfoInt( rest, "round", r->roundIdx );
	}
}

static void OS_OnScore( osTracker_t *tr, int64_t secs, const char *rest ) {
	// ^(-?\d+)  ping: (-?\d+)  client: (\d+)(?: |$)
	const char *p = rest, *e;
	int64_t score, n;
	osSlot_t *s;
	osRound_t *r = tr->round;
	int i;

	if ( !r || !r->ended ) {
		return;
	}
	if ( !( e = OS_MatchInt( p, qtrue ) ) || strncmp( e, "  ping: ", 8 ) || !OS_ToIntN( p, e, &score ) ) {
		return;
	}
	if ( !( e = OS_MatchInt( e + 8, qtrue ) ) || strncmp( e, "  client: ", 10 ) ) {
		return;
	}
	p = e + 10;
	if ( !( e = OS_MatchInt( p, qfalse ) ) || ( *e && *e != ' ' ) || !OS_ToIntN( p, e, &n ) ) {
		return;
	}
	if ( n >= MAX_CLIENTS || !tr->slots[n] ) {
		return;
	}
	s = tr->slots[n];
	for ( i = 0; i < r->numScores; i++ ) {
		if ( r->scores[i].slot == s ) {
			r->scores[i].score = score;
			return;
		}
	}
	OS_GROW( r->scores, r->numScores, r->capScores );
	r->scores[r->numScores].slot = OS_Ref( s );
	r->scores[r->numScores++].score = score;
}

static void OS_OnWeaponStats( osTracker_t *tr, int64_t secs, const char *rest ) {
	osStats_t st;
	int64_t rounds;
	int n, i;
	osSlot_t *s;
	osPlayer_t *p;
	osPart_t *part;
	osBaseline_t *base;

	if ( !tr->round ) {
		return;
	}
	if ( !OS_ParseWeaponStats( rest, &n, &rounds, &st ) ) {
		OS_Say( tr, "a WeaponStats line could not be read" );
		return;
	}
	s = tr->slots[n];
	if ( !s || !s->playTeam ) {
		return;
	}
	p = OS_Player( tr->round, s );
	OS_GROW( p->parts, p->numParts, p->capParts );
	part = &p->parts[p->numParts++];
	Com_Memset( part, 0, sizeof( *part ) );
	part->rounds = rounds;
	part->st = st;
	// the baseline now: a player who leaves has their line logged, then loses their slot
	OS_BKey( s, part->bkey, sizeof( part->bkey ) );
	base = OS_FindBaseline( tr, part->bkey );
	if ( base ) {
		part->hasBase = qtrue;
		part->baseRounds = base->rounds;
		part->base = base->st;
	} else {
		for ( i = 0; i < tr->numBaselines; i++ ) {
			if ( OS_BaselineOfSlot( &tr->baselines[i], n ) ) {
				part->otherIds = qtrue;
				break;
			}
		}
	}
}

static void OS_OnWeaponStatsEnd( osTracker_t *tr, int64_t secs, const char *rest ) {
	if ( tr->round && tr->round->ended ) {
		OS_Finish( tr, "" );
	}
}

static void OS_HandleCompleted( osTracker_t *tr );

/*
==================
OS_Feed

One line of the log (without its line end): "  m:ss Command: rest".
==================
*/
static void OS_Feed( osTracker_t *tr, const char *line ) {
	const char *p = line, *e, *body, *colon;
	char cmd[32];
	int64_t mins, secs;
	int len;

	// ^ *(\d{1,9}):(\d)(\d) (.*)$
	while ( *p == ' ' ) {
		p++;
	}
	e = p;
	while ( OS_IsDigit( *e ) ) {
		e++;
	}
	if ( e == p || e - p > 9 || e[0] != ':' || !OS_IsDigit( e[1] ) || !OS_IsDigit( e[2] ) || e[3] != ' ' ) {
		return;
	}
	OS_ToIntN( p, e, &mins );
	secs = mins * 60 + ( e[1] - '0' ) * 10 + ( e[2] - '0' );
	body = e + 4;

	// "Command: rest", or "Command:" alone
	colon = strstr( body, ": " );
	if ( colon ) {
		len = colon - body;
	} else {
		len = strlen( body );
		if ( !len || body[len - 1] != ':' ) {
			return;
		}
		while ( len && body[len - 1] == ':' ) {
			len--;
		}
	}
	if ( !len || len >= sizeof( cmd ) ) {
		return;
	}
	Com_Memcpy( cmd, body, len );
	cmd[len] = 0;
	body = colon ? colon + 2 : "";

	if ( !strcmp( cmd, "InitGame" ) ) {
		OS_OnInitGame( tr, secs, body );
	} else if ( !strcmp( cmd, "GameInfo" ) ) {
		OS_OnGameInfo( tr, secs, body );
	} else if ( !strcmp( cmd, "ShutdownGame" ) ) {
		OS_Finish( tr, "the map was restarted or changed" );
	} else if ( !strcmp( cmd, "ClientConnect" ) ) {
		OS_OnClientConnect( tr, secs, body );
	} else if ( !strcmp( cmd, "ClientUserinfoChanged" ) ) {
		OS_OnClientUserinfoChanged( tr, secs, body );
	} else if ( !strcmp( cmd, "ClientGuid" ) ) {
		OS_OnClientGuid( tr, secs, body );
	} else if ( !strcmp( cmd, "ClientDisconnect" ) ) {
		OS_OnClientDisconnect( tr, secs, body );
	} else if ( !strcmp( cmd, "Kill" ) ) {
		OS_OnKill( tr, secs, body );
	} else if ( !strcmp( cmd, "Medic_Revive" ) ) {
		OS_OnMedicRevive( tr, secs, body );
	} else if ( !strcmp( cmd, "Dynamite_Plant" ) ) {
		OS_OnePlayerEvent( tr, secs, body, "ObjDynPlanted", OS_DYN_PLANTED );
	} else if ( !strcmp( cmd, "Dynamite_Diffuse" ) ) {
		OS_OnePlayerEvent( tr, secs, body, "ObjDynDefused", OS_DYN_DEFUSED );
	} else if ( !strcmp( cmd, "Objective_Destroy" ) ) {
		OS_OnePlayerEvent( tr, secs, body, "ObjDestroyed", OS_OBJ_DESTROYED );
	} else if ( !strcmp( cmd, "RoundEnd" ) ) {
		OS_OnRoundEnd( tr, secs, body );
	} else if ( !strcmp( cmd, "score" ) ) {
		OS_OnScore( tr, secs, body );
	} else if ( !strcmp( cmd, "WeaponStats" ) ) {
		OS_OnWeaponStats( tr, secs, body );
	} else if ( !strcmp( cmd, "WeaponStatsEnd" ) ) {
		OS_OnWeaponStatsEnd( tr, secs, body );
	}
	OS_HandleCompleted( tr );
}

/*
=============================================================================

RTCWPRO STATS FILE

=============================================================================
*/

// a round's stats file and what was found while making it
typedef struct {
	osBuf_t doc;
	char name[MAX_QPATH * 2];	// its file name
	char desc[MAX_STRING_CHARS];
	int numStats;				// players in it
	char winner[8];
	osTotals_t *totals;			// player id -> this round's numbers: for round 2
	int numTotals;
	char problems[2][160];		// reasons the round can't be sent at all
	int numProblems;
	qboolean second;			// a stopwatch second round: holds both rounds
	int unidentified;			// players without an OSP id: left out
	int shared;					// players whose OSP id another player had at the same time: left out
	int kept;					// players whose OSP stats hold rounds not seen: left out
} osBuilt_t;

static void OS_FreeBuilt( osBuilt_t *b ) {
	OB_Free( &b->doc );
	free( b->totals );
}

/*
==================
OS_PublicId

The id a player's stats go under: their OSP id. Never the cl_guid, which
iortcw makes from the CD key (USE_PBMD5): players who share a key send the
same one, and their rounds would add up under one id. qfalse: no OSP id, or
one two players had at once.
==================
*/
static qboolean OS_PublicId( const osRound_t *r, const osSlot_t *slot, char *out ) {
	if ( slot->ospId[0] && !OS_HasDup( r, slot->ospId ) ) {
		Q_strncpyz( out, slot->ospId, 33 );
		return qtrue;
	}
	return qfalse;
}

static const osTotals_t *OS_FindTotals( const osTotals_t *t, int num, const char *pid ) {
	int i;

	for ( i = 0; i < num; i++ ) {
		if ( !strcmp( t[i].pid, pid ) ) {
			return &t[i];
		}
	}
	return NULL;
}

/*
==================
OS_RoundPart

This round's share of a WeaponStats line; *kept when it can't be told.
OSP's numbers run over the rounds it counts (rounds): when the player's
line at the last round end (base) counted one round less, this round is the
difference (unless a number went down: another count). Otherwise OSP
started them anew (one round or less), or kept rounds not seen (kept), also
when the slot had a line at the last round's end under other ids (the same
connection, whose ids changed). OSP counts the rounds of spectators too but
logs no line for them: in a stopwatch second round (second), a player
without a line at the first round's end and 2 rounds was a spectator then,
and their numbers are this match's, which the second round's file holds
anyway.
==================
*/
static void OS_RoundPart( const osPart_t *part, qboolean second, osStats_t *out, qboolean *kept ) {
	if ( part->hasBase && part->rounds == part->baseRounds + 1 && !OS_WentDown( &part->st, &part->base ) ) {
		OS_StatsSub( out, &part->st, &part->base );
		*kept = qfalse;
		return;
	}
	*out = part->st;
	if ( second && !part->hasBase && !part->otherIds && part->rounds == 2 ) {
		*kept = qfalse;
		return;
	}
	*kept = part->rounds > 1;
}

static int OS_ComparePids( const void *a, const void *b ) {
	return strcmp( *(const char * const *)a, *(const char * const *)b );
}

// player entry (stats) and weapon list (wstats) of one player
static void OS_PlayerEntry( const osRound_t *r, const osTotals_t *t0, const osPlayer_t *p, const osTotals_t *prev,
	osBuf_t *stats, osBuf_t *wstats ) {
	osTotals_t t = *t0;
	const osStats_t *st;
	int64_t kills = 0, deaths = 0, headshots = 0, hits = 0, shots = 0;
	int i, k, rounds = 1;
	char *alias, *colored;
	qboolean first;

	if ( prev ) {	// round 2: both rounds
		OS_StatsAdd( &t.st, &t.st, &prev->st );
		if ( prev->killpeak > t.killpeak ) {
			t.killpeak = prev->killpeak;
		}
		for ( k = 0; k < OS_NUM_COUNTERS; k++ ) {
			t.c[k] += prev->c[k];
		}
		rounds = 2;
	}
	st = &t.st;
	for ( i = 0; i < OS_NUM_W; i++ ) {
		if ( st->has[i] && os_weapons[i] ) {
			kills += st->w[i][2];
			deaths += st->w[i][3];
			headshots += st->w[i][4];
		}
	}
	for ( i = 0; i < ARRAY_LEN( os_accuracyWeapons ); i++ ) {
		if ( st->has[os_accuracyWeapons[i]] ) {
			hits += st->w[os_accuracyWeapons[i]][0];
			shots += st->w[os_accuracyWeapons[i]][1];
		}
	}

	alias = OS_CleanName( p->name );
	colored = OS_Printable( p->name );
	OB_Str( stats, "{" );
	OB_JsonStr( stats, t.pid );
	OB_Str( stats, ": {" );
	OB_KeyStr( stats, qtrue, "alias", alias[0] ? alias : "unnamed" );
	OB_KeyStr( stats, qfalse, "alias_colored", colored );
	OB_KeyStr( stats, qfalse, "team", p->team == OS_TEAM_AXIS ? "Axis" : "Allied" );
	OB_KeyInt( stats, qfalse, "start_time", r->startS * 1000 );
	OB_KeyInt( stats, qfalse, "num_rounds", rounds );
	OB_Key( stats, qfalse, "categories" );
	OB_Str( stats, "{" );
	OB_KeyInt( stats, qtrue, "kills", kills );
	OB_KeyInt( stats, qfalse, "deaths", deaths );
	OB_KeyInt( stats, qfalse, "gibs", st->f[OS_GIBS] );
	OB_KeyInt( stats, qfalse, "suicides", t.c[OS_SUICIDES] );
	OB_KeyInt( stats, qfalse, "teamkills", t.c[OS_TEAMKILLS] );
	OB_KeyInt( stats, qfalse, "headshots", headshots );
	OB_KeyInt( stats, qfalse, "damagegiven", st->f[OS_DMG_GIVEN] );
	OB_KeyInt( stats, qfalse, "damagereceived", st->f[OS_DMG_RECEIVED] );
	OB_KeyInt( stats, qfalse, "damageteam", st->f[OS_TEAM_DMG] );
	OB_KeyInt( stats, qfalse, "hits", hits );
	OB_KeyInt( stats, qfalse, "shots", shots );
	OB_Key( stats, qfalse, "accuracy" );
	OB_Float( stats, shots ? OS_Div( 100 * hits, shots ) : 0.0 );
	OB_KeyInt( stats, qfalse, "revives", st->has[OS_W_SYRINGE] ? st->w[OS_W_SYRINGE][0] : 0 );
	OB_KeyInt( stats, qfalse, "ammogiven", st->has[OS_W_AMMO] ? st->w[OS_W_AMMO][0] : 0 );
	OB_KeyInt( stats, qfalse, "healthgiven", st->has[OS_W_HEALTH] ? st->w[OS_W_HEALTH][0] : 0 );
	OB_KeyInt( stats, qfalse, "poisoned", 0 );
	OB_KeyInt( stats, qfalse, "knifekills", st->has[OS_W_KNIFE] ? st->w[OS_W_KNIFE][2] : 0 );
	OB_KeyInt( stats, qfalse, "killpeak", t.killpeak );
	OB_Key( stats, qfalse, "efficiency" );
	// float(int(100.0 * kills / (kills + deaths))): int() cuts toward 0
	OB_Float( stats, kills + deaths ? (double)(int64_t)OS_Div( 100 * kills, kills + deaths ) : 0.0 );
	OB_KeyInt( stats, qfalse, "score", t.c[OS_SCORE] );
	OB_KeyInt( stats, qfalse, "dyn_planted", t.c[OS_DYN_PLANTED] );
	OB_KeyInt( stats, qfalse, "dyn_defused", t.c[OS_DYN_DEFUSED] );
	OB_KeyInt( stats, qfalse, "obj_captured", 0 );
	OB_KeyInt( stats, qfalse, "obj_destroyed", t.c[OS_OBJ_DESTROYED] );
	OB_KeyInt( stats, qfalse, "obj_returned", 0 );
	OB_KeyInt( stats, qfalse, "obj_taken", 0 );
	OB_Str( stats, "}}}" );
	free( alias );
	free( colored );

	OB_Str( wstats, "{" );
	OB_JsonStr( wstats, t.pid );
	OB_Str( wstats, ": [" );
	first = qtrue;
	for ( i = 0; i < OS_NUM_W; i++ ) {
		if ( !st->has[i] || !os_weapons[i] ) {
			continue;
		}
		if ( !first ) {
			OB_Str( wstats, ", " );
		}
		first = qfalse;
		OB_Str( wstats, "{" );
		OB_KeyStr( wstats, qtrue, "weapon", os_weapons[i] );
		OB_KeyInt( wstats, qfalse, "kills", st->w[i][2] );
		OB_KeyInt( wstats, qfalse, "deaths", st->w[i][3] );
		OB_KeyInt( wstats, qfalse, "headshots", st->w[i][4] );
		OB_KeyInt( wstats, qfalse, "hits", st->w[i][0] );
		OB_KeyInt( wstats, qfalse, "shots", st->w[i][1] );
		OB_Str( wstats, "}" );
	}
	OB_Str( wstats, "]}" );
}

// the mm:ss of a time limit in minutes
static void OS_TimeLimitText( double minutes, char *out, int size ) {
	volatile double v = minutes;
	double whole, frac;
	int64_t secs;

	if ( v < 0.0 ) {
		v = 0.0;
	}
	if ( v > 100000.0 ) {
		v = 100000.0;
	}
	v = v * 60.0;		// rounded to a double here, as Python's product is
	// round(): half to even
	whole = floor( v );
	frac = v - whole;
	secs = (int64_t)whole;
	if ( frac > 0.5 || ( frac == 0.5 && ( secs & 1 ) ) ) {
		secs++;
	}
	Com_sprintf( out, size, "%d:%02d", (int)( secs / 60 ), (int)( secs % 60 ) );
}

// a team's respawn time in seconds
static int64_t OS_Cycle( const osRound_t *r, int which ) {
	const char *v = r->endLimbo[which];
	const char *iv;
	int len;
	int64_t n;

	if ( v ) {
		n = OS_ToInt( v, 30000 );
	} else if ( OS_InfoGet( r->serverinfo, os_limboKeys[which], &iv, &len ) ) {
		if ( !OS_ToIntN( iv, iv + len, &n ) ) {
			n = 30000;
		}
	} else {
		n = 30000;
	}
	return OS_FloorDiv( n, 1000 );
}

/*
==================
OS_Build

The round's stats file (Builder.build).
==================
*/
static void OS_Build( osTracker_t *tr, const osRound_t *r, osBuilt_t *out ) {
	const osLastMatch_t *lm = NULL;
	char ( *ids )[33];		// per player: the id their stats go under, "" none
	osStats_t *shares;
	qboolean *hasShare, *overlapped;
	const osPlayer_t **latest;
	const char **sorted;
	char tl[32], mapname[64];
	const char *map = OS_Mapname( r ), *v;
	int i, j, k, len;
	char ( *keptIds )[33];
	int numKept = 0;
	osBuf_t stats, wstats;
	qboolean second;
	int64_t gt;
	double timelimit;

	Com_Memset( out, 0, sizeof( *out ) );
	if ( OS_Stopwatch( r ) && r->roundIdx == 1 ) {
		// for a stopwatch second round: the first round
		const osLastMatch_t *m = &tr->lastMatch;
		qboolean ok = m->set && OS_SameLower( m->map, map );

		if ( ok ) {
			qboolean hasGt = OS_Gametype( r, &gt );

			ok = m->hasGametype == hasGt && ( !hasGt || m->gametype == gt )
				&& r->startUnix - m->endUnix >= 0 && r->startUnix - m->endUnix <= OS_MATCH_GAP;
		}
		if ( ok ) {
			ok = qfalse;
			for ( i = 0; i < m->numTimeToBeat; i++ ) {
				volatile double d = r->nextTimeLimit - m->timeToBeat[i];

				if ( d < 0.001 && d > -0.001 ) {
					ok = qtrue;
				}
			}
		}
		// (the time to beat OSP set at the end of a first round tells it
		// apart from another match's on the same map, unseen)
		if ( !ok ) {
			Q_strncpyz( out->problems[out->numProblems++],
				"it is the second round of a stopwatch match whose first round was not seen", sizeof( out->problems[0] ) );
		} else if ( !m->saved ) {
			Q_strncpyz( out->problems[out->numProblems++],
				"it is the second round of a stopwatch match whose first round wasn't sent", sizeof( out->problems[0] ) );
		} else {
			lm = m;
		}
		out->second = lm != NULL;
	}

	// player_ids: each player's id; one id in two slots at the same time is
	// two players: neither is used
	ids = OS_Alloc( ( r->numPlayers + 1 ) * sizeof( *ids ) );
	for ( i = 0; i < r->numPlayers; i++ ) {
		if ( !OS_PublicId( r, r->players[i].slot, ids[i] ) ) {
			ids[i][0] = 0;
		}
	}
	// (each pair of slots once: a player who reconnects again and again
	// has a slot for each time, and a round may hold thousands)
	overlapped = OS_Alloc( ( r->numPlayers + 1 ) * sizeof( *overlapped ) );
	for ( j = 0; j < r->numPlayers; j++ ) {
		if ( !ids[j][0] ) {
			continue;
		}
		for ( k = j + 1; k < r->numPlayers; k++ ) {
			if ( !strcmp( ids[k], ids[j] ) && OS_Overlaps( r->players[j].slot, r->players[k].slot ) ) {
				overlapped[j] = overlapped[k] = qtrue;
			}
		}
	}
	for ( i = 0; i < r->numPlayers; i++ ) {
		if ( overlapped[i] && ids[i][0] ) {
			char pid[33];

			Q_strncpyz( pid, ids[i], sizeof( pid ) );
			for ( j = 0; j < r->numPlayers; j++ ) {
				if ( !strcmp( ids[j], pid ) ) {
					ids[j][0] = 0;
				}
			}
		}
	}
	free( overlapped );

	// shares: each player's share of their stats in this round. Players whose
	// OSP numbers also hold a round not seen (OSP kept them over a restarted
	// round, or stats were turned on mid-match) are left out (all their slots)
	shares = OS_Alloc( ( r->numPlayers + 1 ) * sizeof( *shares ) );
	hasShare = OS_Alloc( ( r->numPlayers + 1 ) * sizeof( *hasShare ) );
	keptIds = OS_Alloc( ( r->numPlayers + 1 ) * sizeof( *keptIds ) );
	second = OS_Stopwatch( r ) && r->roundIdx == 1 && !r->afterCut;
	for ( i = 0; i < r->numPlayers; i++ ) {
		const osPlayer_t *p = &r->players[i];
		osStats_t st, d;
		qboolean kept = qfalse, kk;

		if ( ( p->team != OS_TEAM_AXIS && p->team != OS_TEAM_ALLIES ) || !p->numParts ) {
			continue;
		}
		Com_Memset( &st, 0, sizeof( st ) );
		for ( j = 0; j < p->numParts; j++ ) {
			OS_RoundPart( &p->parts[j], second, &d, &kk );
			OS_StatsAdd( &st, &st, &d );
			kept = kept || kk;
		}
		shares[i] = st;
		hasShare[i] = qtrue;
		if ( !ids[i][0] ) {
			if ( p->slot->ospId[0] ) {
				out->shared++;
			} else {
				out->unidentified++;
			}
		} else if ( kept ) {
			for ( j = 0; j < numKept && strcmp( keptIds[j], ids[i] ); j++ ) {
			}
			if ( j == numKept ) {
				Q_strncpyz( keptIds[numKept++], ids[i], 33 );
			}
		}
	}
	for ( i = 0; i < r->numPlayers; i++ ) {
		for ( j = 0; j < numKept; j++ ) {
			if ( ids[i][0] && !strcmp( ids[i], keptIds[j] ) ) {
				ids[i][0] = 0;
				break;
			}
		}
	}
	out->kept = numKept;

	// totals: this round's numbers per player id (a player who left and came
	// back: added up), and each id's latest slot's records
	out->totals = OS_Alloc( ( r->numPlayers + 1 ) * sizeof( osTotals_t ) );
	latest = OS_Alloc( ( r->numPlayers + 1 ) * sizeof( *latest ) );
	for ( i = 0; i < r->numPlayers; i++ ) {
		const osPlayer_t *p = &r->players[i];
		osTotals_t *t = NULL;
		int64_t score = 0;

		if ( !ids[i][0] || !hasShare[i] ) {
			continue;
		}
		for ( j = 0; j < out->numTotals; j++ ) {
			if ( !strcmp( out->totals[j].pid, ids[i] ) ) {
				t = &out->totals[j];
				break;
			}
		}
		if ( !t ) {
			t = &out->totals[out->numTotals++];
			Com_Memset( t, 0, sizeof( *t ) );
			Q_strncpyz( t->pid, ids[i], sizeof( t->pid ) );
		}
		OS_StatsAdd( &t->st, &t->st, &shares[i] );
		for ( k = 0; k < OS_NUM_EVENT_COUNTERS; k++ ) {
			t->c[k] += p->c[k];
		}
		for ( k = 0; k < r->numScores; k++ ) {
			if ( r->scores[k].slot == p->slot ) {
				score = r->scores[k].score;
			}
		}
		t->c[OS_SCORE] += score;
		if ( p->killpeak > t->killpeak ) {
			t->killpeak = p->killpeak;
		}
		j = t - out->totals;
		if ( !latest[j] || p->slot->since >= latest[j]->slot->since ) {
			latest[j] = p;
		}
	}

	// stats and wstats, by player id; stats then by team (Allied, Axis)
	sorted = OS_Alloc( ( out->numTotals + 1 ) * sizeof( *sorted ) );
	for ( i = 0; i < out->numTotals; i++ ) {
		sorted[i] = out->totals[i].pid;
	}
	qsort( sorted, out->numTotals, sizeof( *sorted ), OS_ComparePids );
	Com_Memset( &stats, 0, sizeof( stats ) );
	Com_Memset( &wstats, 0, sizeof( wstats ) );
	{
		osBuf_t entries[2], w;
		int count[2] = { 0, 0 };

		Com_Memset( entries, 0, sizeof( entries ) );
		Com_Memset( &w, 0, sizeof( w ) );
		for ( i = 0; i < out->numTotals; i++ ) {
			const osTotals_t *t = OS_FindTotals( out->totals, out->numTotals, sorted[i] );
			const osPlayer_t *p = latest[t - out->totals];
			const osTotals_t *prev = lm ? OS_FindTotals( lm->players, lm->numPlayers, t->pid ) : NULL;
			int team = p->team == OS_TEAM_AXIS ? 1 : 0;		// "Allied" sorts first
			osBuf_t e;

			Com_Memset( &e, 0, sizeof( e ) );
			if ( count[team]++ ) {
				OB_Str( &entries[team], ", " );
			}
			if ( i ) {
				OB_Str( &w, ", " );
			}
			OS_PlayerEntry( r, t, p, prev, &e, &w );
			OB_Str( &entries[team], e.s );
			OB_Free( &e );
		}
		OB_Str( &stats, "[" );
		if ( count[0] ) {
			OB_Str( &stats, entries[0].s );
		}
		if ( count[0] && count[1] ) {
			OB_Str( &stats, ", " );
		}
		if ( count[1] ) {
			OB_Str( &stats, entries[1].s );
		}
		OB_Str( &stats, "]" );
		OB_Str( &wstats, "[" );
		if ( w.s ) {
			OB_Str( &wstats, w.s );
		}
		OB_Str( &wstats, "]" );
		OB_Free( &entries[0] );
		OB_Free( &entries[1] );
		OB_Free( &w );
		out->numStats = count[0] + count[1];
	}

	// the file
	OB_Str( &out->doc, "{" );
	OB_Key( &out->doc, qtrue, "serverinfo" );
	OB_Str( &out->doc, "{" );
	{
		char *host = OS_InfoDup( r->serverinfo, "sv_hostname" );
		char *clean = OS_CleanName( host ? host : "" );
		char *gv = OS_InfoDup( r->serverinfo, "gameversion" );

		OB_KeyStr( &out->doc, qtrue, "serverName", tr->s.serverName[0] ? tr->s.serverName : clean[0] ? clean : "OSP server" );
		OB_KeyStr( &out->doc, qfalse, "serverIP", tr->s.serverIp );
		OB_KeyStr( &out->doc, qfalse, "gameVersion", gv ? gv : "OSP" );
		OB_KeyStr( &out->doc, qfalse, "jsonGameStatVersion", OS_JSON_VERSION );
		OB_KeyStr( &out->doc, qfalse, "g_customConfig", "" );
		if ( OS_Gametype( r, &gt ) ) {
			OB_KeyIntStr( &out->doc, qfalse, "g_gametype", gt );
		} else {
			OB_KeyStr( &out->doc, qfalse, "g_gametype", "" );
		}
		OB_KeyIntStr( &out->doc, qfalse, "unixtime", r->startUnix );
		if ( tr->s.country[0] ) {
			OB_KeyStr( &out->doc, qfalse, "serverCountry", tr->s.country );
		}
		free( host );
		free( clean );
		free( gv );
	}
	OB_Str( &out->doc, "}" );

	// gamelog: the round's start, its events between players with an id, its end
	OB_Key( &out->doc, qfalse, "gamelog" );
	OB_Str( &out->doc, "[{" );
	OB_KeyIntStr( &out->doc, qtrue, "unixtime", r->startUnix );
	OB_KeyStr( &out->doc, qfalse, "group", "server" );
	OB_KeyStr( &out->doc, qfalse, "label", "round_start" );
	OB_Str( &out->doc, "}" );
	for ( i = 0; i < r->numEvents; i++ ) {
		const osEvent_t *e = &r->events[i];
		const char *agent = NULL, *other = NULL;

		for ( j = 0; j < r->numPlayers; j++ ) {
			if ( !ids[j][0] ) {
				continue;
			}
			if ( r->players[j].slot == e->agent ) {
				agent = ids[j];
			}
			if ( e->other && r->players[j].slot == e->other ) {
				other = ids[j];
			}
		}
		if ( !agent || ( e->other && !other ) ) {
			continue;	// a player left out
		}
		OB_Str( &out->doc, ", {" );
		OB_KeyIntStr( &out->doc, qtrue, "unixtime", OS_UnixAt( r, e->secs ) );
		OB_KeyStr( &out->doc, qfalse, "group", "player" );
		OB_KeyStr( &out->doc, qfalse, "label", e->label );
		OB_KeyStr( &out->doc, qfalse, "agent", agent );
		if ( other ) {
			OB_KeyStr( &out->doc, qfalse, "other", other );
		}
		if ( e->weapon ) {
			OB_KeyStr( &out->doc, qfalse, "weapon", e->weapon );
		}
		OB_Str( &out->doc, "}" );
	}
	OB_Str( &out->doc, ", {" );
	OB_KeyIntStr( &out->doc, qtrue, "unixtime", r->endUnix );
	OB_KeyStr( &out->doc, qfalse, "group", "server" );
	OB_KeyStr( &out->doc, qfalse, "label", "round_end" );
	OB_Str( &out->doc, "}]" );

	// gameinfo. The time limit and the respawn times at the round's end
	// (RoundEnd): InitGame is logged before the map's script sets this
	// level's, so they may still be the last level's
	timelimit = r->hasEndTimelimit ? r->endTimelimit : OS_InfoFloat( r->serverinfo, "timelimit", 0.0 );
	if ( r->roundIdx == 1 && r->nextTimeLimit > 0 ) {
		timelimit = r->nextTimeLimit;
	}
	OS_TimeLimitText( timelimit, tl, sizeof( tl ) );
	Q_strncpyz( out->winner, r->winner == 0 ? "Axis" : r->winner == 1 ? "Allied" : "", sizeof( out->winner ) );
	OB_Key( &out->doc, qfalse, "gameinfo" );
	OB_Str( &out->doc, "{" );
	OB_KeyIntStr( &out->doc, qtrue, "match_id", lm ? lm->matchId : r->startUnix );
	OB_KeyStr( &out->doc, qfalse, "round", out->second ? "2" : "1" );
	OB_KeyIntStr( &out->doc, qfalse, "round_start", r->startUnix );
	OB_KeyIntStr( &out->doc, qfalse, "round_end", r->endUnix );
	OB_Key( &out->doc, qfalse, "map" );
	if ( OS_InfoGet( r->serverinfo, "mapname", &v, &len ) ) {
		OB_JsonStrN( &out->doc, v, len );
	} else {
		OB_JsonStr( &out->doc, "" );
	}
	OB_KeyStr( &out->doc, qfalse, "time_limit", tl );
	OB_KeyIntStr( &out->doc, qfalse, "allies_cycle", OS_Cycle( r, 1 ) );
	OB_KeyIntStr( &out->doc, qfalse, "axis_cycle", OS_Cycle( r, 0 ) );
	OB_KeyStr( &out->doc, qfalse, "winner", out->winner );
	OB_Str( &out->doc, "}" );

	OB_Key( &out->doc, qfalse, "stats" );
	OB_Str( &out->doc, stats.s );
	OB_Key( &out->doc, qfalse, "wstats" );
	OB_Str( &out->doc, wstats.s );
	OB_Str( &out->doc, "}" );
	OB_Free( &stats );
	OB_Free( &wstats );

	// its name: gameStats_match_<match>_round_<1|2>_<map>.json, the map's
	// characters other than [A-Za-z0-9_.-] as _, at most 40
	for ( i = 0; map[i] && i < 40; i++ ) {
		char c = map[i];

		mapname[i] = ( ( c >= 'A' && c <= 'Z' ) || ( c >= 'a' && c <= 'z' ) || OS_IsDigit( c ) || c == '_' || c == '.' || c == '-' ) ? c : '_';
	}
	mapname[i] = 0;
	{
		char n[24];

		Com_sprintf( out->name, sizeof( out->name ), "gameStats_match_%s_round_%s_%s.json",
			OS_I64( lm ? lm->matchId : r->startUnix, n ), out->second ? "2" : "1", mapname );
	}

	// describe_round
	if ( OS_Stopwatch( r ) && r->roundIdx == 1 && !out->second ) {
		Com_sprintf( out->desc, sizeof( out->desc ), "%s stopwatch round 2 (started %s)",
			map[0] ? map : "?", OS_TimeText( r->startUnix, "%Y-%m-%d %H:%M" ) );
	} else {
		char n[24];

		Com_sprintf( out->desc, sizeof( out->desc ), "%s round %s of match %s",
			map, out->second ? "2" : "1", OS_I64( lm ? lm->matchId : r->startUnix, n ) );
	}

	free( ids );
	free( shares );
	free( hasShare );
	free( keptIds );
	free( latest );
	free( sorted );
}

// reasons not to send a round (filter_reasons), added to the build's problems
static void OS_FilterReasons( const osTracker_t *tr, const osRound_t *r, const osBuilt_t *b, osBuf_t *out ) {
	int64_t gt, secs;
	int i;
	char n[24];

	for ( i = 0; i < b->numProblems; i++ ) {
		if ( out->len ) {
			OB_Str( out, "; " );
		}
		OB_Str( out, b->problems[i] );
	}
	if ( OS_Gametype( r, &gt ) ) {
		for ( i = 0; i < tr->s.numGametypes && tr->s.gametypes[i] != gt; i++ ) {
		}
		if ( i == tr->s.numGametypes ) {
			if ( out->len ) {
				OB_Str( out, "; " );
			}
			OB_Str( out, va( "game type %s is not in sv_ospStatsGametypes", OS_I64( gt, n ) ) );
		}
	}
	// the server's own count (ms): the clock may have been set during the round
	secs = r->roundtime > 0 ? r->roundtime / 1000 : r->endUnix - r->startUnix;
	if ( secs < tr->s.minRoundSecs ) {
		if ( out->len ) {
			OB_Str( out, "; " );
		}
		OB_Str( out, va( "the round lasted %s s (sv_ospStatsMinRoundSecs %d)", OS_I64( secs, n ), tr->s.minRoundSecs ) );
	}
	if ( b->numStats < tr->s.minPlayers ) {
		if ( out->len ) {
			OB_Str( out, "; " );
		}
		OB_Str( out, va( "%d players with a player id (sv_ospStatsMinPlayers %d)", b->numStats, tr->s.minPlayers ) );
	}
}

/*
=============================================================================

FILES

=============================================================================
*/

static qboolean OS_FileExists( const char *path ) {
	struct stat st;

	return stat( path, &st ) == 0;
}

// makes path's folders (path itself is a folder)
static qboolean OS_MakeDirs( const char *path ) {
	char buf[MAX_OSPATH];
	char *p;

	Q_strncpyz( buf, path, sizeof( buf ) );
	for ( p = buf + 1; *p; p++ ) {
		if ( *p == '/' || *p == '\\' ) {
			char c = *p;

			*p = 0;
#ifdef _WIN32
			if ( !( p == buf + 2 && buf[1] == ':' ) )
#endif
			{
				Sys_Mkdir( buf );
			}
			*p = c;
		}
	}
	Sys_Mkdir( buf );
	return OS_FileExists( buf );
}

static const char *OS_Path( const char *dir, const char *sub, const char *name ) {
	static char buf[4][MAX_OSPATH];
	static int which;

	which = ( which + 1 ) & 3;
	if ( sub && name ) {
		Com_sprintf( buf[which], sizeof( buf[which] ), "%s%c%s%c%s", dir, PATH_SEP, sub, PATH_SEP, name );
	} else {
		Com_sprintf( buf[which], sizeof( buf[which] ), "%s%c%s", dir, PATH_SEP, sub ? sub : name );
	}
	return buf[which];
}

#ifdef _WIN32
// errno for a MoveFileEx that failed (it sets none; OS_WriteFile's callers test and print errno)
static int OS_MoveErrno( void ) {
	DWORD e = GetLastError();

	if ( e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS ) {
		return EEXIST;
	}
	return e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION ? EACCES : EIO;
}
#endif

/*
==================
OS_WriteFile

Writes data to a file of this process's own next to path (path.<pid>.tmp:
servers may share the data folder), then puts it in path's place: with
replace, over a file there; without, only if there is none (errno EEXIST
if there is). With sync, flushed to the disk first (a stats file).
state.json is written without: it is written after each file sent, and
the server frame must not wait on the disk for it. A crash may then leave
it damaged, and it is moved aside when it is next read (the waits it held
are learnt again from the site's answers). On a failure, errno says why
(on Windows too, where the moves set none).
==================
*/
static qboolean OS_WriteFile( const char *path, const char *data, int len, qboolean sync, qboolean replace ) {
	char tmp[MAX_OSPATH];
	FILE *f;
	qboolean ok;

	// the process's own (two servers may share the data folder); a path too
	// long for it would be cut, down to the path itself
	if ( strlen( path ) + 16 >= sizeof( tmp ) ) {
		errno = ENAMETOOLONG;
		return qfalse;
	}
#ifdef _WIN32
	Com_sprintf( tmp, sizeof( tmp ), "%s.%lu.tmp", path, (unsigned long)GetCurrentProcessId() );
#else
	Com_sprintf( tmp, sizeof( tmp ), "%s.%ld.tmp", path, (long)getpid() );
#endif
	f = Sys_FOpen( tmp, "wb" );
	if ( !f ) {
		return qfalse;
	}
	ok = fwrite( data, 1, len, f ) == (size_t)len;
	ok = fflush( f ) == 0 && ok;
	if ( sync ) {
#ifdef _WIN32
		ok = _commit( _fileno( f ) ) == 0 && ok;
#else
		ok = fsync( fileno( f ) ) == 0 && ok;
#endif
	}
	ok = fclose( f ) == 0 && ok;
	if ( ok && !replace ) {
		// put in place only if no file of that name is there (another
		// server's may have come between)
#ifdef _WIN32
		if ( !MoveFileExA( tmp, path, sync ? MOVEFILE_WRITE_THROUGH : 0 ) ) {
			int e = OS_MoveErrno();

			remove( tmp );
			errno = e;
			return qfalse;
		}
		return qtrue;
#else
		if ( link( tmp, path ) == 0 ) {
			remove( tmp );
			return qtrue;
		}
		if ( errno == EEXIST || OS_FileExists( path ) ) {
			remove( tmp );
			errno = EEXIST;
			return qfalse;
		}
		// (a file system without hard links: as close as rename gets)
#endif
	}
#ifdef _WIN32
	if ( ok && !MoveFileExA( tmp, path, MOVEFILE_REPLACE_EXISTING | ( sync ? MOVEFILE_WRITE_THROUGH : 0 ) ) ) {
		errno = OS_MoveErrno();
		ok = qfalse;
	}
#else
	ok = ok && rename( tmp, path ) == 0;
#endif
	if ( !ok ) {
		int e = errno;

		remove( tmp );
		errno = e;
	}
	return ok;
}

// writes path whole, over what is there
static qboolean OS_WriteAtomic( const char *path, const char *data, int len, qboolean sync ) {
	return OS_WriteFile( path, data, len, sync, qtrue );
}

static char *OS_ReadFile( const char *path, int *len );

// whether the file at path holds data (len bytes)
static qboolean OS_SameFile( const char *path, const char *data, int len ) {
	int flen;
	char *text = OS_ReadFile( path, &flen );
	qboolean same;

	if ( !text ) {
		return qfalse;
	}
	same = flen == len && !memcmp( text, data, len );
	free( text );
	return same;
}

/*
==================
OS_Deliver

Says what becomes of a round, and saves it in the outbox: whether it is
there.
==================
*/
#define OS_NAMES	9	// the names a round may be saved under: NAME.json, NAME.2.json ... NAME.9.json

static qboolean OS_Deliver( osTracker_t *tr, const osRound_t *r, const osBuilt_t *b ) {
	osBuf_t reasons;
	const char *outbox, *path;
	char name[sizeof( b->name ) + 8];
	int n, look;

	if ( b->unidentified ) {
		OS_Say( tr, "%s: %d player(s) without a player id left out", b->desc, b->unidentified );
	}
	if ( b->shared ) {
		OS_Say( tr, "%s: %d player(s) left out: another player had their player id at the same time", b->desc, b->shared );
	}
	if ( b->kept ) {
		OS_Say( tr, "%s: %d player(s) left out: their OSP stats also hold a round not seen "
			"(a round that was restarted, or stats were turned on during the match)", b->desc, b->kept );
	}
	Com_Memset( &reasons, 0, sizeof( reasons ) );
	OS_FilterReasons( tr, r, b, &reasons );
	if ( reasons.len ) {
		OS_Say( tr, "%s not sent: %s", b->desc, reasons.s );
		OB_Free( &reasons );
		return qfalse;
	}
	outbox = OS_Path( tr->dir, "outbox", NULL );
	if ( !OS_MakeDirs( outbox ) ) {
		OS_Say( tr, "%s: could not be saved in %s (%s); not sent", b->desc, outbox, strerror( errno ) );
		return qfalse;
	}
	// A file of that name in the outbox, or sent already: the same round
	// when it holds the same, and otherwise another (a server that shares
	// the data folder can end a round of a match that began in the same
	// second on the same map), which goes under the next free name
	for ( n = 1; n <= OS_NAMES; n++ ) {
		if ( n == 1 ) {
			Q_strncpyz( name, b->name, sizeof( name ) );
		} else {
			Com_sprintf( name, sizeof( name ), "%.*s.%d.json", (int)( strlen( b->name ) - strlen( ".json" ) ),
				b->name, n );
		}
		// (looked at again when another server's file of that name came
		// between, just now: it may hold this round)
		for ( look = 0; look < 4; look++ ) {
			if ( OS_SameFile( OS_Path( tr->dir, "outbox", name ), b->doc.s, b->doc.len )
					|| OS_SameFile( OS_Path( tr->dir, "sent", name ), b->doc.s, b->doc.len ) ) {
				OS_Say( tr, "%s: already saved as %s; not saved again", b->desc, name );
				return qtrue;
			}
			if ( OS_FileExists( OS_Path( tr->dir, "outbox", name ) )
					|| OS_FileExists( OS_Path( tr->dir, "sent", name ) ) ) {
				break;
			}
			path = OS_Path( tr->dir, "outbox", name );
			if ( OS_WriteFile( path, b->doc.s, b->doc.len, qtrue, qfalse ) ) {
				OS_Say( tr, "%s: %d players, saved as %s%s", b->desc, b->numStats, name,
					n > 1 ? " (another round holds its usual name)" : "" );
				return qtrue;
			}
			if ( errno != EEXIST ) {
				OS_Say( tr, "%s: could not be saved as %s (%s); not sent", b->desc, path, strerror( errno ) );
				return qfalse;
			}
		}
	}
	OS_Say( tr, "%s: could not be saved: %s and %d more names are taken by other rounds; not sent", b->desc,
		b->name, OS_NAMES - 1 );
	return qfalse;
}

/*
==================
OS_HandleCompleted

Hands out the rounds the last line finished (App.handle_round).
==================
*/
static void OS_HandleCompleted( osTracker_t *tr ) {
	int i;

	for ( i = 0; i < tr->numCompleted; i++ ) {
		osRound_t *r = tr->completed[i];
		osBuilt_t b;

		tr->rounds++;
		if ( !r->passedOver ) {
			OS_Build( tr, r, &b );
			OS_Handled( tr, r, b.totals, b.numTotals, OS_Deliver( tr, r, &b ) );
			OS_FreeBuilt( &b );
		}
		OS_FreeRound( r );
	}
	tr->numCompleted = 0;
}

/*
=============================================================================

READING JSON

state.json and the stats files (their match id), read as Python's json
module reads them: what it refuses is refused here too.

=============================================================================
*/

#define OJ_MAX_DEPTH	100
#define OS_MAX_JSON		( 64 * 1024 * 1024 )	// a larger state.json or stats file is not read

typedef enum { OJ_NULL, OJ_BOOL, OJ_NUM, OJ_STR, OJ_ARR, OJ_OBJ } ojType_t;

typedef struct ojValue_s {
	ojType_t type;
	qboolean b;					// an OJ_BOOL's value
	qboolean isInt;				// an OJ_NUM written as a whole number (a Python int)
	int64_t i;					// ... its value, up to 64 bits
	double d;					// an OJ_NUM's value (NaN and Infinity too, as Python reads them)
	char *s;					// an OJ_STR's value (UTF-8; a \u0000 ends it here)
	char **keys;				// an OJ_OBJ's names, as written (a name may come twice)
	struct ojValue_s *items;	// an OJ_ARR's items, an OJ_OBJ's values
	int num, cap;
} ojValue_t;

typedef struct {
	const char *p, *end;
} ojIn_t;

static void OJ_Free( ojValue_t *v ) {
	int i;

	for ( i = 0; i < v->num; i++ ) {
		OJ_Free( &v->items[i] );
		if ( v->keys ) {
			free( v->keys[i] );
		}
	}
	free( v->items );
	free( v->keys );
	free( v->s );
	Com_Memset( v, 0, sizeof( *v ) );
}

static void OJ_Add( ojValue_t *v, char *key, const ojValue_t *item ) {
	if ( v->num >= v->cap ) {
		v->cap = v->cap ? v->cap * 2 : 8;
		v->items = OS_Realloc( v->items, v->cap * sizeof( *v->items ) );
		if ( v->type == OJ_OBJ ) {
			v->keys = OS_Realloc( v->keys, v->cap * sizeof( *v->keys ) );
		}
	}
	if ( v->type == OJ_OBJ ) {
		v->keys[v->num] = key;
	}
	v->items[v->num++] = *item;
}

static void OJ_Space( ojIn_t *in ) {
	while ( in->p < in->end && ( *in->p == ' ' || *in->p == '\t' || *in->p == '\n' || *in->p == '\r' ) ) {
		in->p++;
	}
}

static qboolean OJ_Word( ojIn_t *in, const char *word ) {
	int n = strlen( word );

	if ( in->end - in->p < n || memcmp( in->p, word, n ) ) {
		return qfalse;
	}
	in->p += n;
	return qtrue;
}

static int OJ_Hex4( const char *p ) {
	int i, v = 0;

	for ( i = 0; i < 4; i++ ) {
		v <<= 4;
		if ( p[i] >= '0' && p[i] <= '9' ) {
			v |= p[i] - '0';
		} else if ( p[i] >= 'a' && p[i] <= 'f' ) {
			v |= p[i] - 'a' + 10;
		} else if ( p[i] >= 'A' && p[i] <= 'F' ) {
			v |= p[i] - 'A' + 10;
		} else {
			return -1;
		}
	}
	return v;
}

static void OJ_Utf8( osBuf_t *b, unsigned u ) {
	char e[4];
	int n;

	if ( u < 0x80 ) {
		e[0] = u;
		n = 1;
	} else if ( u < 0x800 ) {
		e[0] = 0xc0 | ( u >> 6 );
		e[1] = 0x80 | ( u & 0x3f );
		n = 2;
	} else if ( u < 0x10000 ) {
		e[0] = 0xe0 | ( u >> 12 );
		e[1] = 0x80 | ( ( u >> 6 ) & 0x3f );
		e[2] = 0x80 | ( u & 0x3f );
		n = 3;
	} else {
		e[0] = 0xf0 | ( u >> 18 );
		e[1] = 0x80 | ( ( u >> 12 ) & 0x3f );
		e[2] = 0x80 | ( ( u >> 6 ) & 0x3f );
		e[3] = 0x80 | ( u & 0x3f );
		n = 4;
	}
	OB_Add( b, e, n );
}

// a string, in->p at its opening quote
static qboolean OJ_String( ojIn_t *in, char **out ) {
	osBuf_t b;

	Com_Memset( &b, 0, sizeof( b ) );
	OB_Add( &b, "", 0 );
	for ( in->p++; in->p < in->end; ) {
		char c = *in->p++;
		int u, lo;

		if ( c == '"' ) {
			*out = b.s;
			return qtrue;
		}
		if ( (unsigned char)c < 0x20 ) {
			break;		// no control characters in a string (json's strict mode)
		}
		if ( c != '\\' ) {
			OB_Add( &b, &c, 1 );
			continue;
		}
		if ( in->p >= in->end ) {
			break;
		}
		c = *in->p++;
		switch ( c ) {
		case '"':
		case '\\':
		case '/':
			OB_Add( &b, &c, 1 );
			continue;
		case 'b':
			OB_Add( &b, "\b", 1 );
			continue;
		case 'f':
			OB_Add( &b, "\f", 1 );
			continue;
		case 'n':
			OB_Add( &b, "\n", 1 );
			continue;
		case 'r':
			OB_Add( &b, "\r", 1 );
			continue;
		case 't':
			OB_Add( &b, "\t", 1 );
			continue;
		case 'u':
			if ( in->end - in->p < 4 || ( u = OJ_Hex4( in->p ) ) < 0 ) {
				break;
			}
			in->p += 4;
			// a surrogate pair is one character
			if ( u >= 0xd800 && u < 0xdc00 && in->end - in->p >= 6 && in->p[0] == '\\' && in->p[1] == 'u'
				&& ( lo = OJ_Hex4( in->p + 2 ) ) >= 0xdc00 && lo < 0xe000 ) {
				u = 0x10000 + ( ( u - 0xd800 ) << 10 ) + ( lo - 0xdc00 );
				in->p += 6;
			}
			OJ_Utf8( &b, u );
			continue;
		}
		break;		// an escape json doesn't know
	}
	OB_Free( &b );
	return qfalse;
}

// a number: -?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][-+]?[0-9]+)?, an int without
// the last two parts
static qboolean OJ_Number( ojIn_t *in, ojValue_t *v ) {
	const char *p = in->p;
	qboolean whole = qtrue;
	char *text;

	if ( p < in->end && *p == '-' ) {
		p++;
	}
	if ( p < in->end && *p == '0' ) {
		p++;
	} else if ( p < in->end && *p >= '1' && *p <= '9' ) {
		while ( p < in->end && OS_IsDigit( *p ) ) {
			p++;
		}
	} else {
		return qfalse;
	}
	if ( in->end - p >= 2 && *p == '.' && OS_IsDigit( p[1] ) ) {
		for ( p += 2; p < in->end && OS_IsDigit( *p ); p++ ) {
		}
		whole = qfalse;
	}
	if ( p < in->end && ( *p == 'e' || *p == 'E' ) ) {
		const char *q = p + 1;

		if ( q < in->end && ( *q == '+' || *q == '-' ) ) {
			q++;
		}
		if ( q < in->end && OS_IsDigit( *q ) ) {
			for ( p = q; p < in->end && OS_IsDigit( *p ); p++ ) {
			}
			whole = qfalse;
		}
	}
	text = OS_StrNDup( in->p, p - in->p );
	v->type = OJ_NUM;
	v->isInt = whole;
	v->d = OS_StrToD( text, NULL );
	if ( whole ) {
		OS_ToIntN( text, text + strlen( text ), &v->i );
	}
	free( text );
	in->p = p;
	return qtrue;
}

static qboolean OJ_Value( ojIn_t *in, ojValue_t *v, int depth );

// an object or an array, in->p at its opening bracket
static qboolean OJ_Container( ojIn_t *in, ojValue_t *v, int depth ) {
	char close = *in->p == '{' ? '}' : ']';

	v->type = close == '}' ? OJ_OBJ : OJ_ARR;
	in->p++;
	OJ_Space( in );
	if ( in->p < in->end && *in->p == close ) {
		in->p++;
		return qtrue;
	}
	for ( ;; ) {
		ojValue_t item;
		char *key = NULL;

		Com_Memset( &item, 0, sizeof( item ) );
		if ( v->type == OJ_OBJ ) {
			OJ_Space( in );
			if ( in->p >= in->end || *in->p != '"' || !OJ_String( in, &key ) ) {
				return qfalse;
			}
			OJ_Space( in );
			if ( in->p >= in->end || *in->p != ':' ) {
				free( key );
				return qfalse;
			}
			in->p++;
		}
		if ( !OJ_Value( in, &item, depth + 1 ) ) {
			free( key );
			OJ_Free( &item );
			return qfalse;
		}
		OJ_Add( v, key, &item );
		OJ_Space( in );
		if ( in->p < in->end && *in->p == ',' ) {
			in->p++;
			continue;
		}
		if ( in->p < in->end && *in->p == close ) {
			in->p++;
			return qtrue;
		}
		return qfalse;
	}
}

static qboolean OJ_Value( ojIn_t *in, ojValue_t *v, int depth ) {
	if ( depth > OJ_MAX_DEPTH ) {
		return qfalse;
	}
	OJ_Space( in );
	if ( in->p >= in->end ) {
		return qfalse;
	}
	if ( *in->p == '{' || *in->p == '[' ) {
		return OJ_Container( in, v, depth );
	}
	if ( *in->p == '"' ) {
		v->type = OJ_STR;
		return OJ_String( in, &v->s );
	}
	if ( OJ_Word( in, "null" ) ) {
		v->type = OJ_NULL;
	} else if ( OJ_Word( in, "true" ) ) {
		v->type = OJ_BOOL;
		v->b = qtrue;
	} else if ( OJ_Word( in, "false" ) ) {
		v->type = OJ_BOOL;
	} else if ( OJ_Word( in, "NaN" ) ) {
		v->type = OJ_NUM;
		v->d = NAN;
	} else if ( OJ_Word( in, "Infinity" ) ) {
		v->type = OJ_NUM;
		v->d = INFINITY;
	} else if ( OJ_Word( in, "-Infinity" ) ) {
		v->type = OJ_NUM;
		v->d = -INFINITY;
	} else {
		return OJ_Number( in, v );
	}
	return qtrue;
}

// text's JSON (len bytes), as json.loads reads it; qfalse when it isn't JSON
static qboolean OJ_Parse( const char *text, int len, ojValue_t *out ) {
	ojIn_t in;

	Com_Memset( out, 0, sizeof( *out ) );
	in.p = text;
	in.end = text + len;
	if ( !OJ_Value( &in, out, 0 ) ) {
		OJ_Free( out );
		return qfalse;
	}
	OJ_Space( &in );
	if ( in.p != in.end ) {
		OJ_Free( out );
		return qfalse;
	}
	return qtrue;
}

// an object's member: the last of that name, as in a Python dict
static const ojValue_t *OJ_Get( const ojValue_t *obj, const char *key ) {
	int i;

	if ( obj->type != OJ_OBJ ) {
		return NULL;
	}
	for ( i = obj->num - 1; i >= 0; i-- ) {
		if ( !strcmp( obj->keys[i], key ) ) {
			return &obj->items[i];
		}
	}
	return NULL;
}

/*
=============================================================================

THE DATA FOLDER

outbox/ (stats files waiting to be sent; one that can't be is set aside
there as .rejected, .bad or .unknown), sent/ (sent files, kept for
sv_ospStatsKeepSentDays days), state.json and ospstats.lock: ospstats.py's
data_dir, files and formats, so a server can take over an ospstats.py's data
folder, outbox and all (its links.json is not read: players' stats go under
their OSP id, never a cl_guid).

One server sends from a data folder: the one that holds its ospstats.lock;
it also keeps sent/. Another server using the
same folder (two servers run by one user share the default one) saves its
rounds in the outbox and leaves them to that one, and takes the lock over
at a map start once it is free. ospstats.py takes the same lock, so an
ospstats.py still running on the folder keeps it, and sends the rounds.

=============================================================================
*/

#ifndef S_ISDIR
#define S_ISDIR( m ) ( ( ( m ) & S_IFMT ) == S_IFDIR )
#endif

#ifdef _WIN32
static HANDLE os_lock = INVALID_HANDLE_VALUE;
#else
static int os_lock = -1;
#endif
static qboolean os_owner;		// this server holds the data folder's lock

// a whole file, NUL-terminated (*len without the NUL), or NULL
static char *OS_ReadFile( const char *path, int *len ) {
	FILE *f = Sys_FOpen( path, "rb" );
	long size;
	char *buf;

	if ( !f ) {
		return NULL;
	}
	if ( fseek( f, 0, SEEK_END ) || ( size = ftell( f ) ) < 0 || size > OS_MAX_JSON || fseek( f, 0, SEEK_SET ) ) {
		fclose( f );
		return NULL;
	}
	buf = OS_Alloc( size + 1 );
	if ( fread( buf, 1, size, f ) != (size_t)size ) {
		free( buf );
		fclose( f );
		return NULL;
	}
	fclose( f );
	buf[size] = 0;
	*len = size;
	return buf;
}

// puts from in to's place (replacing a file there)
static qboolean OS_Rename( const char *from, const char *to ) {
#ifdef _WIN32
	return MoveFileExA( from, to, MOVEFILE_REPLACE_EXISTING ) != 0;
#else
	return rename( from, to ) == 0;
#endif
}

static int OS_CompareNames( const void *a, const void *b ) {
	return strcmp( *(char * const *)a, *(char * const *)b );
}

// the names in a folder, sorted (os.listdir, sorted)
static char **OS_ListDir( const char *dir, int *num ) {
	char **names = NULL;
	int cap = 0;
#ifdef _WIN32
	WIN32_FIND_DATAA fd;
	HANDLE h;

	*num = 0;
	h = FindFirstFileA( OS_Path( dir, "*", NULL ), &fd );
	if ( h != INVALID_HANDLE_VALUE ) {
		do {
			if ( strcmp( fd.cFileName, "." ) && strcmp( fd.cFileName, ".." ) ) {
				OS_GROW( names, *num, cap );
				names[( *num )++] = OS_StrDup( fd.cFileName );
			}
		} while ( FindNextFileA( h, &fd ) );
		FindClose( h );
	}
#else
	DIR *d = opendir( dir );
	struct dirent *e;

	*num = 0;
	if ( d ) {
		while ( ( e = readdir( d ) ) != NULL ) {
			if ( strcmp( e->d_name, "." ) && strcmp( e->d_name, ".." ) ) {
				OS_GROW( names, *num, cap );
				names[( *num )++] = OS_StrDup( e->d_name );
			}
		}
		closedir( d );
	}
#endif
	if ( *num ) {
		qsort( names, *num, sizeof( *names ), OS_CompareNames );
	}
	return names;
}

static void OS_FreeNames( char **names, int num ) {
	int i;

	for ( i = 0; i < num; i++ ) {
		free( names[i] );
	}
	free( names );
}

/*
==================
OS_TakeLock

Takes dir's ospstats.lock, as ospstats.py's DirLock does (so the two keep
each other out): 1 when this server holds it, 0 when another does, -1 when
it can't be opened (why in err).
==================
*/
static int OS_TakeLock( const char *dir, char *err, int errSize ) {
	const char *path = OS_Path( dir, "ospstats.lock", NULL );
#ifdef _WIN32
	OVERLAPPED ov;
	HANDLE h;

	if ( os_lock != INVALID_HANDLE_VALUE ) {
		return 1;
	}
	h = CreateFileA( path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, NULL );
	if ( h == INVALID_HANDLE_VALUE ) {
		Com_sprintf( err, errSize, "Windows error %lu", GetLastError() );
		return -1;
	}
	Com_Memset( &ov, 0, sizeof( ov ) );
	if ( !LockFileEx( h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov ) ) {
		CloseHandle( h );
		return 0;
	}
	os_lock = h;
#else
	int fd;

	if ( os_lock >= 0 ) {
		return 1;
	}
	fd = open( path, O_RDWR | O_CREAT | O_APPEND, 0666 );
	if ( fd < 0 ) {
		Q_strncpyz( err, strerror( errno ), errSize );
		return -1;
	}
	if ( flock( fd, LOCK_EX | LOCK_NB ) ) {
		close( fd );
		return 0;
	}
	fcntl( fd, F_SETFD, FD_CLOEXEC );
	os_lock = fd;
#endif
	return 1;
}

static void OS_DropLock( void ) {
#ifdef _WIN32
	if ( os_lock != INVALID_HANDLE_VALUE ) {
		CloseHandle( os_lock );
		os_lock = INVALID_HANDLE_VALUE;
	}
#else
	if ( os_lock >= 0 ) {
		close( os_lock );
		os_lock = -1;
	}
#endif
	os_owner = qfalse;
}

// a file that can't be read as it should is moved aside (path.damaged), so
// nothing in it is lost and a new one can be written
static void OS_SetAsideDamaged( const char *path, const char *why ) {
	char aside[MAX_OSPATH];

	Com_sprintf( aside, sizeof( aside ), "%s.damaged", path );
	if ( OS_Rename( path, aside ) ) {
		Com_Printf( S_COLOR_YELLOW "ospstats: %s is damaged; moved aside as %s (%s)\n", path, aside, why );
	} else {
		Com_Printf( S_COLOR_YELLOW "ospstats: %s is damaged, and cannot be moved aside (%s)\n", path, why );
	}
}

/*
==================
OS_CleanSent

Removes what was moved to sent/ more than sv_ospStatsKeepSentDays days ago
(0 keeps it all), as ospstats' clean_sent.
==================
*/
static void OS_CleanSent( const char *dir, int days ) {
	char sent[MAX_OSPATH];
	char **names;
	int num, i;
	time_t limit;

	if ( !days ) {
		return;
	}
	Q_strncpyz( sent, OS_Path( dir, "sent", NULL ), sizeof( sent ) );
	limit = time( NULL ) - (time_t)days * 86400;
	names = OS_ListDir( sent, &num );
	for ( i = 0; i < num; i++ ) {
		const char *path = OS_Path( sent, names[i], NULL );
		struct stat st;

		if ( stat( path, &st ) == 0 && !S_ISDIR( st.st_mode ) && st.st_mtime < limit ) {
			remove( path );
		}
	}
	OS_FreeNames( names, num );
}

/*
=============================================================================

SETTINGS AND THE LIVE SERVER

=============================================================================
*/

static osTracker_t os_live;
static qboolean os_liveOn;			// os_live follows the game's log
static fileHandle_t os_logHandle;	// the game's g_log file, 0 none
static char os_line[OS_MAX_LINE];	// a line the game is writing
static int os_lineLen;
static qboolean os_lineTooLong;
// fixed at the first map start (OS_FixPaths)
static qboolean os_fixed;
static char os_dir[MAX_OSPATH];					// the data folder
static char os_url[MAX_CVAR_VALUE_STRING];		// where rounds are sent
static char os_urlHost[MAX_CVAR_VALUE_STRING];	// its host
static int os_urlPort;							// and port
static char os_urlWhy[128];						// what is wrong with it ("" nothing)
static char os_keyFile[MAX_OSPATH];				// the API key's file
static char os_fixedCvars[3][MAX_CVAR_VALUE_STRING];	// their cvars then
static qboolean os_dirMade;

// a whole number from min to max, as ospstats' number()
static qboolean OS_Number( const cvar_t *cv, int min, int max, int *out ) {
	const char *s = cv->string;
	int64_t v;
	int i;

	for ( i = 0; s[i]; i++ ) {
		if ( !OS_IsDigit( s[i] ) ) {
			break;
		}
	}
	if ( !i || i > 9 || s[i] || !OS_ToIntN( s, s + i, &v ) || v < min || v > max ) {
		// the value isn't shown, as in ospstats
		Com_Printf( "ospstats: %s must be a whole number from %d to %d\n", cv->name, min, max );
		return qfalse;
	}
	*out = (int)v;
	return qtrue;
}

/*
==================
OS_ReadSettings

The settings rounds are built and filtered with, from the cvars; qfalse
(with what is wrong printed) when one is not right.
==================
*/
static qboolean OS_ReadSettings( osSettings_t *s ) {
	const char *p, *e;
	cvar_t *fixed[3];
	int i;

	// the data folder, the site's address and the key's file, set with
	// seta, are kept in the config the server writes when it quits, and are
	// used again at every start, whoever set them (rcon, say): the key could
	// then be sent elsewhere at the next start
	fixed[0] = sv_ospStatsDir;
	fixed[1] = sv_ospStatsUrl;
	fixed[2] = sv_ospStatsKeyFile;
	for ( i = 0; i < ARRAY_LEN( fixed ); i++ ) {
		if ( fixed[i]->flags & CVAR_ARCHIVE ) {
			const char *game = Cvar_VariableString( "fs_game" );

			Com_Printf( S_COLOR_YELLOW "ospstats: %s was set with seta, so the server keeps it in %s and would use "
				"it at every start, whoever set it. Set it with set in the server's config, and take its seta line "
				"out of that file while the server is stopped\n", fixed[i]->name,
				FS_BuildOSPath( Cvar_VariableString( "fs_homepath" ), game[0] ? game : BASEGAME, Q3CONFIG_CFG ) );
			return qfalse;
		}
	}

	Com_Memset( s, 0, sizeof( *s ) );
	Q_strncpyz( s->serverName, sv_ospStatsServerName->string, sizeof( s->serverName ) );
	Q_strncpyz( s->serverIp, sv_ospStatsServerIp->string, sizeof( s->serverIp ) );
	p = sv_ospStatsCountry->string;
	if ( p[0] ) {
		if ( strlen( p ) != 2 || !isalpha( (unsigned char)p[0] ) || !isalpha( (unsigned char)p[1] ) ) {
			Com_Printf( "ospstats: sv_ospStatsCountry must be a two-letter country code\n" );
			return qfalse;
		}
		s->country[0] = toupper( (unsigned char)p[0] );
		s->country[1] = toupper( (unsigned char)p[1] );
	}
	// game types: numbers between commas or spaces
	for ( p = sv_ospStatsGametypes->string; *p; p = e ) {
		while ( *p == ',' || OS_IsSpace( *p ) ) {
			p++;
		}
		for ( e = p; *e && *e != ',' && !OS_IsSpace( *e ); e++ ) {
		}
		if ( e == p ) {
			break;
		}
		if ( s->numGametypes == ARRAY_LEN( s->gametypes ) || !OS_ToIntN( p, e, &s->gametypes[s->numGametypes] ) ) {
			Com_Printf( "ospstats: sv_ospStatsGametypes must be numbers, e.g. 5,6,7\n" );
			return qfalse;
		}
		for ( i = 0; i < s->numGametypes && s->gametypes[i] != s->gametypes[s->numGametypes]; i++ ) {
		}
		if ( i == s->numGametypes ) {
			s->numGametypes++;
		}
	}
	p = sv_ospStatsSend->string;
	if ( !Q_stricmp( p, "1" ) || !Q_stricmp( p, "yes" ) || !Q_stricmp( p, "true" ) || !Q_stricmp( p, "on" ) ) {
		s->send = qtrue;
	} else if ( Q_stricmp( p, "0" ) && Q_stricmp( p, "no" ) && Q_stricmp( p, "false" ) && Q_stricmp( p, "off" ) ) {
		Com_Printf( "ospstats: sv_ospStatsSend must be 1 or 0\n" );
		return qfalse;
	}
	return OS_Number( sv_ospStatsMinPlayers, 0, 64, &s->minPlayers )
		&& OS_Number( sv_ospStatsMinRoundSecs, 0, 86400, &s->minRoundSecs )
		&& OS_Number( sv_ospStatsTimeout, 1, 600, &s->timeout )
		&& OS_Number( sv_ospStatsRetryMinutes, 1, 1440, &s->retryMinutes )
		&& OS_Number( sv_ospStatsKeepSentDays, 0, 3650, &s->keepSentDays );
}

/*
==================
OS_PathForms

The two forms of a path that are compared with a folder's (each with
each): [0] the path resolved (Linux: every link followed; Windows: only
an 8.3 short name, OSPSTA~1, made long, where the path is there), [1] the
path as written, made full, with "." and ".." taken out but links kept: a
file reached through a link inside a game folder is in it, by the second.
have[] says which could be made. (A link into a game folder made
elsewhere, on another spelling of the path, can't all be seen: this
finds the usual ways a file ends up in one.)
==================
*/
static void OS_PathForms( const char *path, char forms[2][MAX_OSPATH], qboolean have[2] ) {
#ifdef _WIN32
	DWORD n;

	have[0] = have[1] = _fullpath( forms[1], path, MAX_OSPATH ) != NULL;
	if ( have[1] ) {
		n = GetLongPathNameA( forms[1], forms[0], MAX_OSPATH );
		if ( n == 0 || n >= MAX_OSPATH ) {
			Q_strncpyz( forms[0], forms[1], MAX_OSPATH );
		}
	}
#else
	char in[MAX_OSPATH * 2], *out = forms[1];
	const char *p, *e;
	int len = 0;

	have[0] = realpath( path, forms[0] ) != NULL;
	have[1] = qfalse;
	if ( path[0] == '/' ) {
		Q_strncpyz( in, path, sizeof( in ) );
	} else if ( !getcwd( in, sizeof( in ) ) || strlen( in ) + 1 + strlen( path ) >= sizeof( in ) ) {
		return;
	} else {
		Q_strcat( in, sizeof( in ), "/" );
		Q_strcat( in, sizeof( in ), path );
	}
	for ( p = in; *p; p = e ) {
		while ( *p == '/' ) {
			p++;
		}
		for ( e = p; *e && *e != '/'; e++ ) {
		}
		if ( e - p == 0 || ( e - p == 1 && p[0] == '.' ) ) {
			continue;
		}
		if ( e - p == 2 && p[0] == '.' && p[1] == '.' ) {
			while ( len > 0 && out[--len] != '/' ) {
			}
			continue;
		}
		if ( len + 1 + ( e - p ) >= MAX_OSPATH ) {
			return;
		}
		out[len++] = '/';
		memcpy( out + len, p, e - p );
		len += e - p;
	}
	if ( !len ) {
		out[len++] = '/';
	}
	out[len] = 0;
	have[1] = qtrue;
#endif
}

/*
==================
OS_InFolders

Whether path is in one of the game folders games[] under one of the
folders the game reads (which gets that game folder's path).
==================
*/
static qboolean OS_InFolders( const char *path, const char **games, int numGames, char *which, int size ) {
	static const char *bases[] = { "fs_basepath", "fs_homepath", "fs_steampath", "fs_gogpath", "fs_apppath" };
	char forms[2][MAX_OSPATH], folder[MAX_OSPATH], folderForms[2][MAX_OSPATH];
	qboolean have[2], folderHave[2];
	int i, j, k, len;

	OS_PathForms( path, forms, have );
	if ( !have[0] && !have[1] ) {
		return qfalse;
	}
	for ( i = 0; i < ARRAY_LEN( bases ); i++ ) {
		const char *base = Cvar_VariableString( bases[i] );

		if ( !base[0] ) {
			continue;
		}
		for ( j = 0; j < numGames; j++ ) {
			if ( !games[j][0] ) {
				continue;
			}
			Com_sprintf( folder, sizeof( folder ), "%s%c%s", base, PATH_SEP, games[j] );
			OS_PathForms( folder, folderForms, folderHave );
			for ( k = 0; k < 4; k++ ) {
				const char *p = forms[k / 2], *f = folderForms[k % 2];

				if ( !have[k / 2] || !folderHave[k % 2] ) {
					continue;
				}
				len = strlen( f );
#ifdef _WIN32
				if ( !Q_stricmpn( p, f, len ) && ( p[len] == 0 || p[len] == '\\' || p[len] == '/' ) ) {
#else
				if ( !strncmp( p, f, len ) && ( p[len] == 0 || p[len] == '/' ) ) {
#endif
					Q_strncpyz( which, f, size );
					return qtrue;
				}
			}
		}
	}
	return qfalse;
}

/*
==================
OS_InGameFolder

Whether path is in a game folder the game reads now, or osp: the
console's exec (rcon's too) can read a file there, and a web server that
hands out that folder, or a copy of it, would hand out what is in path.
==================
*/
static qboolean OS_InGameFolder( const char *path, char *which, int size ) {
	const char *games[4];

	games[0] = BASEGAME;
	games[1] = "osp";
	games[2] = Cvar_VariableString( "fs_basegame" );
	games[3] = Cvar_VariableString( "fs_game" );
	return OS_InFolders( path, games, ARRAY_LEN( games ), which, size );
}

/*
==================
OS_CheckUrl

ospstats' check_api_url: an https address with a host (http only to this
machine: the key is sent with it). host and port get its host and port
(the scheme's when it gives none), why what is wrong.
==================
*/
static qboolean OS_CheckUrl( const char *url, char *host, int hostSize, int *port, char *why, int whySize ) {
	const char *p, *end, *h, *hEnd;
	qboolean https;
	int i;

	host[0] = why[0] = 0;
	for ( i = 0; url[i]; i++ ) {
		if ( (unsigned char)url[i] <= ' ' || (unsigned char)url[i] >= 0x7f ) {
			Q_strncpyz( why, "is not a valid address", whySize );
			return qfalse;
		}
	}
	if ( !Q_stricmp( url, "https:" ) || !Q_stricmp( url, "http:" ) ) {
		// set without quotes: the console reads the rest, from "//", as a comment
		Q_strncpyz( why, "is cut short at \"//\": put the address in quotes", whySize );
		return qfalse;
	}
	if ( !Q_stricmpn( url, "https://", 8 ) ) {
		https = qtrue;
		p = url + 8;
		*port = 443;
	} else if ( !Q_stricmpn( url, "http://", 7 ) ) {
		https = qfalse;
		p = url + 7;
		*port = 80;
	} else {
		Q_strncpyz( why, "must be an https:// address", whySize );
		return qfalse;
	}
	for ( end = p; *end && *end != '/' && *end != '?' && *end != '#'; end++ ) {
		if ( *end == '@' ) {
			Q_strncpyz( why, "must not hold a user name or password", whySize );
			return qfalse;
		}
	}
	// the host: a name, an IPv4 address or [an IPv6 address]; then :port
	h = p;
	if ( *p == '[' ) {
		for ( hEnd = p; hEnd < end && *hEnd != ']'; hEnd++ ) {
		}
		if ( hEnd == end ) {
			Q_strncpyz( why, "is not a valid address", whySize );
			return qfalse;
		}
		h = p + 1;
		p = hEnd + 1;
	} else {
		for ( hEnd = p; hEnd < end && *hEnd != ':'; hEnd++ ) {
		}
		p = hEnd;
	}
	if ( p < end ) {
		int n = 0;

		if ( *p != ':' ) {
			Q_strncpyz( why, "is not a valid address", whySize );
			return qfalse;
		}
		// (":" with no number: the scheme's port, as libcurl takes it)
		if ( p + 1 < end ) {
			for ( p++; p < end; p++ ) {
				if ( !OS_IsDigit( *p ) || ( n = n * 10 + *p - '0' ) > 65535 ) {
					Q_strncpyz( why, "is not a valid address", whySize );
					return qfalse;
				}
			}
			*port = n;
		}
	}
	if ( hEnd == h ) {
		Q_strncpyz( why, "must be an https:// address", whySize );
		return qfalse;
	}
	Q_strncpyz( host, h, hEnd - h + 1 < hostSize ? hEnd - h + 1 : hostSize );
	if ( !https && Q_stricmp( host, "127.0.0.1" ) && Q_stricmp( host, "localhost" ) && Q_stricmp( host, "::1" ) ) {
		Q_strncpyz( why, "must use https:// (the API key is sent with it)", whySize );
		return qfalse;
	}
	return qtrue;
}

/*
==================
OS_FixPaths

The data folder (sv_ospStatsDir, in fs_homepath unless it is a full path),
the stats site's address (sv_ospStatsUrl) and the API key's file
(sv_ospStatsKeyFile, in the data folder unless it is a full path) are
fixed at the first map start, or at an ospstats command before it; a
later change takes effect when the server starts again. So rcon can't
send the key, or another file, to another address.
==================
*/
static qboolean OS_FullPath( const char *p ) {
	return p[0] == '/' || p[0] == '\\' || ( p[0] && p[1] == ':' );
}

// the data folder and the key's file the cvars name now (by name: a config
// may run game_restart before the server registers them)
static void OS_ResolvePaths( char *dir, int dirSize, char *keyFile, int keyFileSize ) {
	const char *d, *k;

	d = Cvar_VariableString( "sv_ospStatsDir" );
	d = d[0] ? d : "ospstats";
	if ( OS_FullPath( d ) ) {
		Q_strncpyz( dir, d, dirSize );
	} else {
		Com_sprintf( dir, dirSize, "%s%c%s", Cvar_VariableString( "fs_homepath" ), PATH_SEP, d );
	}
	k = Cvar_VariableString( "sv_ospStatsKeyFile" );
	k = k[0] ? k : "api_key.txt";
	if ( OS_FullPath( k ) ) {
		Q_strncpyz( keyFile, k, keyFileSize );
	} else {
		Q_strncpyz( keyFile, OS_Path( dir, k, NULL ), keyFileSize );
	}
}

static void OS_FixPaths( void ) {
	cvar_t *cvars[3];
	int i;

	cvars[0] = sv_ospStatsDir;
	cvars[1] = sv_ospStatsUrl;
	cvars[2] = sv_ospStatsKeyFile;
	if ( os_fixed ) {
		for ( i = 0; i < 3; i++ ) {
			if ( cvars[i]->modified ) {
				cvars[i]->modified = qfalse;
				if ( strcmp( cvars[i]->string, os_fixedCvars[i] ) ) {
					Com_Printf( "ospstats: a new %s takes effect when the server starts again\n", cvars[i]->name );
				}
			}
		}
		return;
	}
	os_fixed = qtrue;
	for ( i = 0; i < 3; i++ ) {
		Q_strncpyz( os_fixedCvars[i], cvars[i]->string, sizeof( os_fixedCvars[i] ) );
		cvars[i]->modified = qfalse;
	}
	OS_ResolvePaths( os_dir, sizeof( os_dir ), os_keyFile, sizeof( os_keyFile ) );
	Q_strncpyz( os_url, sv_ospStatsUrl->string[0] ? sv_ospStatsUrl->string : OS_DEFAULT_URL, sizeof( os_url ) );
	OS_CheckUrl( os_url, os_urlHost, sizeof( os_urlHost ), &os_urlPort, os_urlWhy, sizeof( os_urlWhy ) );
}

/*
==================
SV_OspStatsRefusesGame

Whether game_restart to game is refused, said in the console: when that
game folder holds the API key file or the data folder, the console's exec
(rcon's too) could read the key from it.
==================
*/
qboolean SV_OspStatsRefusesGame( const char *game ) {
	char dir[MAX_OSPATH], keyFile[MAX_OSPATH], which[MAX_OSPATH];

	if ( !game[0] ) {
		game = BASEGAME;
	}
	if ( FS_InvalidGameDir( game ) ) {
		return qfalse;
	}
#ifdef _WIN32
	// with a ':' the name reaches a folder through a stream name
	// (osp::$INDEX_ALLOCATION), and which one can't be told
	if ( strchr( game, ':' ) ) {
		Com_Printf( "game_restart %s: a game folder's name has no ':': not done\n", game );
		return qtrue;
	}
#endif
	if ( os_fixed ) {
		Q_strncpyz( dir, os_dir, sizeof( dir ) );
		Q_strncpyz( keyFile, os_keyFile, sizeof( keyFile ) );
	} else {
		OS_ResolvePaths( dir, sizeof( dir ), keyFile, sizeof( keyFile ) );
	}
	if ( OS_InFolders( keyFile, &game, 1, which, sizeof( which ) )
			|| OS_InFolders( dir, &game, 1, which, sizeof( which ) ) ) {
		Com_Printf( "game_restart %s: the game folder %s holds the stats uploader's data folder or API key "
			"file, which the console could then read: not done\n", game, which );
		return qtrue;
	}
	return qfalse;
}

// the data folder, made when it is first used
static const char *OS_DataDir( void ) {
	char game[MAX_OSPATH];

	OS_FixPaths();
	if ( os_dirMade ) {
		return os_dir;
	}
	os_dirMade = qtrue;
	if ( !OS_MakeDirs( os_dir ) ) {
		Com_Printf( S_COLOR_YELLOW "ospstats: cannot make the data folder %s (%s)\n", os_dir, strerror( errno ) );
	} else if ( OS_InGameFolder( os_dir, game, sizeof( game ) ) ) {
		Com_Printf( S_COLOR_YELLOW "ospstats: the data folder %s is inside the game folder %s: a web server that "
			"hands out that folder, or a copy of it, would hand out what is in it, the API key file too when it "
			"is kept there. Move it (sv_ospStatsDir).\n", os_dir, game );
	}
	return os_dir;
}

/*
=============================================================================

SENDING

ospstats' Outbox: the server that holds the data folder's lock sends what
is in outbox/ to the stats site (sv_ospStatsUrl), a file a second at most,
with the API key from its file. What the site answers says what becomes of
the file (moved to sent/, tried again later, or set aside) and when to send
again; those waits are kept in state.json, as ospstats keeps them.

=============================================================================
*/

#define OS_STATE_VERSION	1
#define OS_UNKNOWN_TRIES	3		// answers that aren't the site's before a file is set aside
#define OS_MAX_KEY			1024	// a longer API key is not one

typedef struct {
	char *name;
	int64_t v;
} osNamed_t;

typedef struct {
	osNamed_t *items;
	int num, cap;
} osNames_t;

static int64_t os_waitUntil;		// nothing is sent before (the site asked to wait, or was down)
static osNames_t os_nextTry;		// when to try a file again
static osNames_t os_unknown;		// how often a file got an answer that wasn't the site's
static osNames_t os_stuck;			// sent, but not moved to sent/: not sent again by this run
static qboolean os_stateChanged;
static char *os_posting;			// the file being sent
static int64_t os_postedAt;
static char os_postKey[OS_MAX_KEY + 1];	// the key it went with: never printed
static int os_nextPost;				// Sys_Milliseconds when the outbox is looked at next
static int os_keyState = 1;			// what the key file held last time (to say when it changes)
static qboolean os_toldCurl, os_toldUrl, os_toldKeyPlace;

static osNamed_t *OS_NamedFind( osNames_t *l, const char *name ) {
	int i;

	for ( i = 0; i < l->num; i++ ) {
		if ( !strcmp( l->items[i].name, name ) ) {
			return &l->items[i];
		}
	}
	return NULL;
}

static void OS_NamedSet( osNames_t *l, const char *name, int64_t v ) {
	osNamed_t *n = OS_NamedFind( l, name );

	if ( !n ) {
		OS_GROW( l->items, l->num, l->cap );
		n = &l->items[l->num++];
		n->name = OS_StrDup( name );
	}
	n->v = v;
}

static void OS_NamedDrop( osNames_t *l, const char *name ) {
	osNamed_t *n = OS_NamedFind( l, name );

	if ( n ) {
		free( n->name );
		*n = l->items[--l->num];
	}
}

static void OS_NamedClear( osNames_t *l ) {
	int i;

	for ( i = 0; i < l->num; i++ ) {
		free( l->items[i].name );
	}
	free( l->items );
	Com_Memset( l, 0, sizeof( *l ) );
}

// a file the outbox sends (*.json, as ospstats' pending())
static qboolean OS_IsJsonName( const char *name ) {
	int len = strlen( name );

	return len >= 5 && !strcmp( name + len - 5, ".json" );
}

static int64_t OS_LongestWait( void ) {
	return 60 * os_live.s.retryMinutes > 3600 ? 60 * os_live.s.retryMinutes : 3600;
}

// the outbox's files, for the state (forget the waits of files no longer there)
static qboolean OS_Pending( char **names, int num, const char *name ) {
	return bsearch( &name, names, num, sizeof( *names ), OS_CompareNames ) != NULL;
}

/*
==================
OS_ReadKey

The API key, from its file, read at each send (a new key needs no
restart): 1, 0 when there is none (no file, or nothing in it), -1 when it
holds a space or a character that isn't printable ASCII (ospstats'
API_KEY_CHARS), or is too long. Whitespace around it, and a UTF-8 BOM, are
not part of it. The key is never printed.
==================
*/
static int OS_ReadKey( char *key ) {
	char *text;
	int len, start, end, i, state = 1;

	key[0] = 0;
	text = OS_ReadFile( os_keyFile, &len );
	if ( !text ) {
		return 0;
	}
	start = len >= 3 && !memcmp( text, "\xef\xbb\xbf", 3 ) ? 3 : 0;
	for ( end = len; end > start && OS_IsSpace( text[end - 1] ); end-- ) {
	}
	while ( start < end && OS_IsSpace( text[start] ) ) {
		start++;
	}
	if ( start == end ) {
		state = 0;
	} else if ( end - start > OS_MAX_KEY ) {
		state = -1;
	}
	for ( i = start; state == 1 && i < end; i++ ) {
		if ( text[i] < 0x21 || text[i] > 0x7e ) {
			state = -1;
		}
	}
	if ( state == 1 ) {
		Com_Memcpy( key, text + start, end - start );
		key[end - start] = 0;
	}
	Com_Memset( text, 0, len );
	free( text );
	return state;
}

// text with every copy of the key put as ***, as ospstats' redact
static void OS_Redact( char *text, int size, const char *key ) {
	int klen = strlen( key );
	char *p = text;

	while ( klen && ( p = strstr( p, key ) ) != NULL ) {
		int rest = strlen( p + klen );

		if ( p - text + 3 + rest >= size ) {
			break;
		}
		memmove( p + 3, p + klen, rest + 1 );
		memcpy( p, "***", 3 );
		p += 3;
	}
}

static char *OS_Base64( const char *data, int len, int *outLen ) {
	static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	const unsigned char *p = (const unsigned char *)data;
	char *out = OS_Alloc( ( len + 2 ) / 3 * 4 + 1 ), *o = out;
	int i;

	for ( i = 0; i + 2 < len; i += 3 ) {
		*o++ = t[p[i] >> 2];
		*o++ = t[( ( p[i] & 3 ) << 4 ) | ( p[i + 1] >> 4 )];
		*o++ = t[( ( p[i + 1] & 15 ) << 2 ) | ( p[i + 2] >> 6 )];
		*o++ = t[p[i + 2] & 63];
	}
	if ( i < len ) {
		*o++ = t[p[i] >> 2];
		if ( i + 1 < len ) {
			*o++ = t[( ( p[i] & 3 ) << 4 ) | ( p[i + 1] >> 4 )];
			*o++ = t[( p[i + 1] & 15 ) << 2];
		} else {
			*o++ = t[( p[i] & 3 ) << 4];
			*o++ = '=';
		}
		*o++ = '=';
	}
	*o = 0;
	*outLen = o - out;
	return out;
}

/*
==================
OS_MatchId

A stats file's match id, as ospstats reads it to send the file:
str(int(json.loads(body.decode('ascii'))['gameinfo']['match_id'])).
qfalse (why) when it can't be read.
==================
*/
static qboolean OS_MatchId( const char *body, int len, char *out, char *why, int whySize ) {
	const ojValue_t *gi, *id;
	ojValue_t doc;
	int64_t v;
	int i;

	for ( i = 0; i < len; i++ ) {
		if ( (unsigned char)body[i] >= 0x80 ) {
			Q_strncpyz( why, "not ASCII", whySize );
			return qfalse;
		}
	}
	if ( !OJ_Parse( body, len, &doc ) ) {
		Q_strncpyz( why, "not JSON", whySize );
		return qfalse;
	}
	gi = OJ_Get( &doc, "gameinfo" );
	id = gi ? OJ_Get( gi, "match_id" ) : NULL;
	if ( !id ) {
		Q_strncpyz( why, "no gameinfo match_id", whySize );
		OJ_Free( &doc );
		return qfalse;
	}
	if ( id->type == OJ_STR ) {
		if ( !OS_ToIntN( id->s, id->s + strlen( id->s ), &v ) ) {
			id = NULL;
		}
	} else if ( id->type == OJ_NUM && id->isInt ) {
		v = id->i;
	} else if ( id->type == OJ_NUM && id->d > -9e18 && id->d < 9e18 ) {
		v = (int64_t)id->d;
	} else if ( id->type == OJ_BOOL ) {
		v = id->b;
	} else {
		id = NULL;
	}
	OJ_Free( &doc );
	if ( !id ) {
		Q_strncpyz( why, "match_id is not a number", whySize );
		return qfalse;
	}
	OS_I64( v, out );
	return qtrue;
}

/*
==================
OS_LoadState / OS_SaveState

state.json's waits (wait_until, next_try, unknown), checked as ospstats'
state_problem checks them, for the files still in the outbox and none
longer than would be set now (the clock may have been set back). A
state.json ospstats.py wrote is read the same way (what else it holds is
its own); a damaged one is moved aside, and the waits start anew.
==================
*/
static qboolean OS_IsTimeValue( const ojValue_t *v ) {
	return v->type == OJ_NUM && fabs( v->d ) < 1e15;		// (NaN too)
}

static int64_t OS_TimeOf( const ojValue_t *v ) {
	return v->isInt ? v->i : (int64_t)v->d;
}

static void OS_LoadState( void ) {
	char path[MAX_OSPATH], outbox[MAX_OSPATH];
	const ojValue_t *ver, *wait, *next, *unknown;
	const char *problem = NULL;
	char **names;
	ojValue_t st;
	char *text;
	int len, num, i;
	int64_t top;

	os_waitUntil = 0;
	OS_NamedClear( &os_nextTry );
	OS_NamedClear( &os_unknown );
	os_stateChanged = qfalse;
	Q_strncpyz( path, OS_Path( os_live.dir, "state.json", NULL ), sizeof( path ) );
	text = OS_ReadFile( path, &len );
	if ( !text ) {
		if ( OS_FileExists( path ) ) {
			Com_Printf( S_COLOR_YELLOW "ospstats: cannot read %s (%s); the waits for the stats site start anew\n",
				path, strerror( errno ) );
		}
		return;
	}
	if ( !OJ_Parse( text, len, &st ) ) {
		problem = "not JSON";
	} else if ( st.type == OJ_NULL ) {
		free( text );
		return;		// (read_state can't tell it from no file)
	} else if ( st.type != OJ_OBJ ) {
		problem = "not an object";
	}
	free( text );
	if ( !problem ) {
		ver = OJ_Get( &st, "version" );
		if ( !ver || !( ( ver->type == OJ_NUM && ver->d == OS_STATE_VERSION ) || ( ver->type == OJ_BOOL && ver->b ) ) ) {
			Com_Printf( "ospstats: %s is from another version of ospstats: not used\n", path );
			OJ_Free( &st );
			return;
		}
		next = OJ_Get( &st, "next_try" );
		wait = OJ_Get( &st, "wait_until" );
		unknown = OJ_Get( &st, "unknown" );
		if ( next && next->type != OJ_OBJ ) {
			problem = "next_try";
		}
		for ( i = 0; !problem && next && i < next->num; i++ ) {
			if ( !OS_IsTimeValue( &next->items[i] ) ) {
				problem = "next_try";
			}
		}
		if ( !problem && wait && !OS_IsTimeValue( wait ) ) {
			problem = "wait_until";
		}
		if ( !problem && unknown && unknown->type != OJ_OBJ ) {
			problem = "unknown";
		}
		for ( i = 0; !problem && unknown && i < unknown->num; i++ ) {
			if ( unknown->items[i].type != OJ_NUM || !unknown->items[i].isInt ) {
				problem = "unknown";
			}
		}
	}
	if ( problem ) {
		OJ_Free( &st );
		OS_SetAsideDamaged( path, va( "%s; the waits for the stats site start anew", problem ) );
		return;
	}
	// ospstats' Outbox.load
	top = time( NULL ) + OS_LongestWait();
	if ( wait ) {
		os_waitUntil = OS_TimeOf( wait ) < top ? OS_TimeOf( wait ) : top;
	}
	Q_strncpyz( outbox, OS_Path( os_live.dir, "outbox", NULL ), sizeof( outbox ) );
	names = OS_ListDir( outbox, &num );
	for ( i = 0; next && i < next->num; i++ ) {
		if ( OS_IsJsonName( next->keys[i] ) && OS_Pending( names, num, next->keys[i] ) ) {
			int64_t t = OS_TimeOf( &next->items[i] );

			OS_NamedSet( &os_nextTry, next->keys[i], t < top ? t : top );
		}
	}
	for ( i = 0; unknown && i < unknown->num; i++ ) {
		if ( OS_IsJsonName( unknown->keys[i] ) && OS_Pending( names, num, unknown->keys[i] ) ) {
			OS_NamedSet( &os_unknown, unknown->keys[i], unknown->items[i].i );
		}
	}
	OS_FreeNames( names, num );
	OJ_Free( &st );
}

// a name state.json can keep (one ospstats or this server reads back the same)
static qboolean OS_PlainName( const char *name ) {
	for ( ; *name; name++ ) {
		if ( (unsigned char)*name < 0x20 || (unsigned char)*name >= 0x7f || *name == '"' || *name == '\\' ) {
			return qfalse;
		}
	}
	return qtrue;
}

static void OS_SaveNames( osBuf_t *b, const osNames_t *l, char **names, int num ) {
	qboolean first = qtrue;
	int i;

	OB_Str( b, "{" );
	for ( i = 0; i < l->num; i++ ) {
		if ( OS_PlainName( l->items[i].name ) && OS_Pending( names, num, l->items[i].name ) ) {
			OB_Str( b, first ? "\"" : ", \"" );
			OB_Str( b, l->items[i].name );
			OB_Str( b, "\": " );
			OB_Int( b, l->items[i].v );
			first = qfalse;
		}
	}
	OB_Str( b, "}" );
}

static void OS_SaveState( void ) {
	char outbox[MAX_OSPATH];
	const char *path;
	char **names;
	osBuf_t b;
	int num;

	Q_strncpyz( outbox, OS_Path( os_live.dir, "outbox", NULL ), sizeof( outbox ) );
	names = OS_ListDir( outbox, &num );
	Com_Memset( &b, 0, sizeof( b ) );
	OB_Str( &b, "{\"version\": " );
	OB_Int( &b, OS_STATE_VERSION );
	OB_Str( &b, ", \"wait_until\": " );
	OB_Int( &b, os_waitUntil );
	OB_Str( &b, ", \"next_try\": " );
	OS_SaveNames( &b, &os_nextTry, names, num );
	OB_Str( &b, ", \"unknown\": " );
	OS_SaveNames( &b, &os_unknown, names, num );
	OB_Str( &b, "}" );
	OS_FreeNames( names, num );
	path = OS_Path( os_live.dir, "state.json", NULL );
	if ( OS_WriteAtomic( path, b.s, b.len, qfalse ) ) {
		os_stateChanged = qfalse;
	} else {
		Com_Printf( S_COLOR_YELLOW "ospstats: cannot write %s (%s)\n", path, strerror( errno ) );
	}
	OB_Free( &b );
}

// moves a file that can't be sent out of the way (name + suffix in the outbox)
static void OS_SetAside( const char *outbox, const char *name, const char *suffix, const char *why ) {
	char path[MAX_OSPATH], aside[MAX_OSPATH];

	Q_strncpyz( path, OS_Path( outbox, name, NULL ), sizeof( path ) );
	Com_sprintf( aside, sizeof( aside ), "%s%s", path, suffix );
	if ( OS_Rename( path, aside ) ) {
		OS_Say( NULL, "%s: %s; moved aside as %s%s", name, why, name, suffix );
	} else {
		OS_NamedSet( &os_stuck, name, 0 );
		OS_Say( NULL, "%s: %s", name, why );
	}
}

/*
==================
OS_Answered

What the site's answer to the file just posted means for it (ospstats'
post() and Outbox.answered), and when to send again.
==================
*/
static void OS_Answered( const ospAnswer_t *a ) {
	enum { OSR_OK, OSR_BUSY, OSR_DOWN, OSR_FAILED, OSR_UNKNOWN, OSR_REJECTED } result;
	char outbox[MAX_OSPATH], sent[MAX_OSPATH], text[sizeof( a->text ) + 8], msg[512];
	char *name = os_posting;
	int64_t now = time( NULL ), retry = os_live.s.retryMinutes, wait = 0;
	int i, start, end;

	os_posting = NULL;
	if ( !a->status ) {
		char err[sizeof( a->error ) + 8];

		Q_strncpyz( err, a->error, sizeof( err ) );
		OS_Redact( err, sizeof( err ), os_postKey );
		Com_sprintf( msg, sizeof( msg ), "could not reach %s (%s)", os_urlHost, err );
		result = OSR_DOWN;
	} else {
		// the answer's first 2000 bytes, whitespace around them taken off, and
		// no more than 200 of them in what is said
		for ( start = 0; start < a->textLen && OS_IsSpace( a->text[start] ); start++ ) {
		}
		for ( end = a->textLen; end > start && OS_IsSpace( a->text[end - 1] ); end-- ) {
		}
		for ( i = start; i < end && a->text[i]; i++ ) {
		}
		Q_strncpyz( text, a->text + start, i - start + 1 );
		OS_Redact( text, sizeof( text ), os_postKey );
		text[200] = 0;
		if ( a->status == 429 ) {
			wait = OS_ToInt( a->retryAfter[0] ? a->retryAfter : NULL, 60 );
			wait = wait < 30 ? 30 : wait > 3600 ? 3600 : wait;
			Q_strncpyz( msg, "the stats site asks to send less often (HTTP 429)", sizeof( msg ) );
			result = OSR_BUSY;
		} else if ( a->status == 403 ) {
			Q_strncpyz( msg, "the stats site refused the API key (HTTP 403)", sizeof( msg ) );
			result = OSR_DOWN;
		} else if ( a->status == 400 || a->status == 413 || a->status == 422 ) {
			// about this request: the other files may go
			Com_sprintf( msg, sizeof( msg ), "the stats site answered HTTP %d: %s", a->status, text );
			result = OSR_FAILED;
		} else if ( a->status < 200 || a->status >= 300 ) {
			// a redirect, a wrong address, a proxy, a server error
			Com_sprintf( msg, sizeof( msg ), "the stats site answered HTTP %d: %s", a->status, text );
			result = OSR_DOWN;
		} else if ( !Q_strncmp( text, "FAILED", 6 ) ) {
			Com_sprintf( msg, sizeof( msg ), "the stats site could not store the file: %s", text );
			result = OSR_DOWN;
		} else if ( !Q_strncmp( text, "UPLOADED intake_dlq/", 20 ) ) {
			// rtcwPro's API stores a request whose matchid header or body it can't read there
			Com_sprintf( msg, sizeof( msg ), "the stats site put the file aside as malformed: %s", text );
			result = OSR_REJECTED;
		} else if ( Q_strncmp( text, "UPLOADED ", 9 ) ) {
			// not rtcwPro's API (a proxy's login page, a wrong sv_ospStatsUrl): try again later
			Com_sprintf( msg, sizeof( msg ), "the stats site gave an answer the server doesn't know: %s", text );
			result = OSR_UNKNOWN;
		} else {
			Q_strncpyz( msg, text, sizeof( msg ) );
			result = OSR_OK;
		}
	}
	Com_Memset( os_postKey, 0, sizeof( os_postKey ) );
	os_stateChanged = qtrue;
	Q_strncpyz( outbox, OS_Path( os_live.dir, "outbox", NULL ), sizeof( outbox ) );
	Q_strncpyz( sent, OS_Path( os_live.dir, "sent", NULL ), sizeof( sent ) );
	switch ( result ) {
	case OSR_OK:
		OS_NamedDrop( &os_nextTry, name );
		OS_NamedDrop( &os_unknown, name );
		OS_MakeDirs( sent );
		if ( OS_Rename( OS_Path( outbox, name, NULL ), OS_Path( sent, name, NULL ) ) ) {
			OS_Touch( OS_Path( sent, name, NULL ) );	// sv_ospStatsKeepSentDays counts from now
			OS_Say( NULL, "sent %s: %s", name, msg );
		} else {
			OS_NamedSet( &os_stuck, name, 0 );
			OS_Say( NULL, "sent %s, but could not move it to %s (%s): move it there, or it is sent again when "
				"the server starts again", name, sent, strerror( errno ) );
		}
		break;
	case OSR_BUSY:
		os_waitUntil = now + wait;
		OS_Say( NULL, "%s not sent: %s; sending again in %d s", name, msg, (int)wait );
		break;
	case OSR_REJECTED:
		OS_NamedDrop( &os_nextTry, name );
		OS_NamedDrop( &os_unknown, name );
		OS_SetAside( outbox, name, ".rejected", msg );
		break;
	case OSR_FAILED:
		OS_NamedSet( &os_nextTry, name, os_postedAt + 60 * retry );
		OS_Say( NULL, "%s not sent: %s; trying it again in %d min", name, msg, (int)retry );
		break;
	case OSR_UNKNOWN:
		{
			osNamed_t *n = OS_NamedFind( &os_unknown, name );
			int64_t count = n ? n->v + 1 : 1;

			OS_NamedSet( &os_unknown, name, count );
			if ( count >= OS_UNKNOWN_TRIES ) {
				// if the site did store it, sending it on would store it again and again
				OS_NamedDrop( &os_nextTry, name );
				OS_NamedDrop( &os_unknown, name );
				OS_SetAside( outbox, name, ".unknown", va( "%s (%d times)", msg, OS_UNKNOWN_TRIES ) );
				break;
			}
		}
		// the site, or the way to it, as for OSR_DOWN: the other files would fare no better
		// fall through
	case OSR_DOWN:
		os_waitUntil = now + 60 * retry;
		OS_Say( NULL, "%s not sent: %s; sending again in %d min", name, msg, (int)retry );
		break;
	}
	free( name );
	OS_SaveState();
}

// says what the key file holds, when that changes
static void OS_SayKey( int state ) {
	const char *outbox = OS_Path( os_live.dir, "outbox", NULL );

	if ( state == 0 ) {
		Com_Printf( "ospstats: no API key in %s: rounds are kept in %s and not sent\n", os_keyFile, outbox );
	} else if ( state < 0 ) {
		Com_Printf( S_COLOR_YELLOW "ospstats: the API key in %s holds a space or a character that isn't printable "
			"ASCII, or is longer than %d characters; check it. Rounds are kept in %s and not sent\n",
			os_keyFile, OS_MAX_KEY, outbox );
	} else {
		Com_Printf( "ospstats: API key found in %s; sending\n", os_keyFile );
	}
}

// whether the outbox file name is due to be sent (now; no wait reaches past top)
static qboolean OS_Due( const char *name, int64_t now, int64_t top ) {
	osNamed_t *next;

	if ( !OS_IsJsonName( name ) || OS_NamedFind( &os_stuck, name ) ) {
		return qfalse;
	}
	next = OS_NamedFind( &os_nextTry, name );
	if ( next && next->v > top ) {
		next->v = top;
		os_stateChanged = qtrue;
	}
	return !next || next->v <= now;
}

// whether a file may go out: the key file is where it may be sent from and
// holds a key (in key), and libcurl is there
static qboolean OS_CanSend( char *key, const char *outbox ) {
	char game[MAX_OSPATH];
	int state;

	if ( OS_InGameFolder( os_keyFile, game, sizeof( game ) ) ) {
		if ( !os_toldKeyPlace ) {
			os_toldKeyPlace = qtrue;
			Com_Printf( S_COLOR_YELLOW "ospstats: the API key file %s is inside the game folder %s, where the "
				"console's exec (rcon's too) can read it, and a web server that hands out that folder, or a copy "
				"of it, would hand it out: the key is not sent from there. Move it (sv_ospStatsKeyFile, "
				"sv_ospStatsDir) and start the server again; rounds are kept in %s\n", os_keyFile, game, outbox );
		}
		return qfalse;
	}
	state = OS_ReadKey( key );
	if ( state != os_keyState ) {
		OS_SayKey( state );
		os_keyState = state;
	}
	if ( state != 1 ) {
		return qfalse;
	}
	if ( !SV_OspCurlLoad() ) {
		if ( !os_toldCurl ) {
			Com_Printf( S_COLOR_YELLOW "ospstats: %s; rounds are kept in %s and not sent\n", SV_OspCurlWhy(), outbox );
			os_toldCurl = qtrue;
		}
		return qfalse;
	}
	return qtrue;
}

/*
==================
OS_SendNext

Sends the next file that is due, if sending is on and the key, libcurl
and the site's address are there (ospstats' send_due, a file at a time).
The key is read only when a file is due.
==================
*/
static void OS_SendNext( void ) {
	char key[OS_MAX_KEY + 1], outbox[MAX_OSPATH], why[256], matchId[24];
	char **names, *body, *b64;
	int num, i, len, b64len;
	int64_t now, top;

	if ( !os_live.s.send ) {
		return;
	}
	Q_strncpyz( outbox, OS_Path( os_live.dir, "outbox", NULL ), sizeof( outbox ) );
	if ( os_urlWhy[0] ) {
		if ( !os_toldUrl ) {
			Com_Printf( S_COLOR_YELLOW "ospstats: sv_ospStatsUrl %s; rounds are kept in %s and not sent (a new "
				"address takes effect when the server starts again)\n", os_urlWhy, outbox );
			os_toldUrl = qtrue;
		}
		return;
	}
	// nothing is read while the sending waits (the site was down, say)
	now = time( NULL );
	top = now + OS_LongestWait();
	if ( os_waitUntil > top ) {
		os_waitUntil = top;
		os_stateChanged = qtrue;
	}
	if ( os_waitUntil > now ) {
		return;
	}
	names = OS_ListDir( outbox, &num );
	for ( i = 0; i < num && !OS_Due( names[i], now, top ); i++ ) {
	}
	key[0] = 0;
	if ( i < num && OS_CanSend( key, outbox ) ) {
		for ( ; i < num; i++ ) {
			const char *name = names[i];

			if ( !OS_Due( name, now, top ) ) {
				continue;
			}
			body = OS_ReadFile( OS_Path( outbox, name, NULL ), &len );
			if ( !body ) {
				OS_SetAside( outbox, name, ".bad", va( "unreadable (%s)", strerror( errno ) ) );
				continue;
			}
			if ( !OS_MatchId( body, len, matchId, why, sizeof( why ) ) ) {
				free( body );
				OS_SetAside( outbox, name, ".bad", va( "unreadable (%s)", why ) );
				continue;
			}
			b64 = OS_Base64( body, len, &b64len );
			free( body );
			if ( !SV_OspCurlStart( os_url, os_urlHost, os_urlPort, matchId, key, b64, b64len, os_live.s.timeout,
					why, sizeof( why ) ) ) {
				free( b64 );
				os_waitUntil = now + 60 * os_live.s.retryMinutes;
				os_stateChanged = qtrue;
				OS_Say( NULL, "%s not sent: %s; sending again in %d min", name, why, os_live.s.retryMinutes );
				break;
			}
			free( b64 );
			os_posting = OS_StrDup( name );
			os_postedAt = now;
			Q_strncpyz( os_postKey, key, sizeof( os_postKey ) );
			break;
		}
	}
	OS_FreeNames( names, num );
	Com_Memset( key, 0, sizeof( key ) );
	if ( os_stateChanged ) {
		OS_SaveState();
	}
}

// every frame, by the server that holds the lock: a file a second at most
static void OS_SendFrame( void ) {
	int ms = Sys_Milliseconds();
	ospAnswer_t a;

	if ( os_posting ) {
		if ( SV_OspCurlPoll( &a ) ) {
			OS_Answered( &a );
			os_nextPost = ms + 1000;
		}
		return;
	}
	if ( (int)( (unsigned)ms - (unsigned)os_nextPost ) < 0 ) {
		return;
	}
	os_nextPost = ms + 1000;
	OS_SendNext();
}

// the sending stops (the lock goes): a file being sent stays in the outbox
static void OS_StopSending( void ) {
	if ( os_posting ) {
		SV_OspCurlStop();
		free( os_posting );
		os_posting = NULL;
		Com_Memset( os_postKey, 0, sizeof( os_postKey ) );
	}
	if ( os_owner && os_stateChanged ) {
		OS_SaveState();
	}
	OS_NamedClear( &os_nextTry );
	OS_NamedClear( &os_unknown );
	OS_NamedClear( &os_stuck );
	os_waitUntil = 0;
	os_stateChanged = qfalse;
}

static qboolean os_toldShared;	// said that another server holds the data folder's lock
static time_t os_nextClean;		// when sent/ is cleaned next

/*
==================
OS_Own

Whether this server holds the data folder's lock, taking it when it is
free: the server that holds it sends, and keeps sent/.
==================
*/
static qboolean OS_Own( void ) {
	char err[256];
	int got;

	if ( os_owner ) {
		return qtrue;
	}
	got = OS_TakeLock( os_live.dir, err, sizeof( err ) );
	if ( got <= 0 ) {
		if ( !os_toldShared ) {
			if ( got < 0 ) {
				Com_Printf( S_COLOR_YELLOW "ospstats: cannot open %s (%s): this server saves its rounds in %s, "
					"and does not send them\n", OS_Path( os_live.dir, "ospstats.lock", NULL ), err,
					OS_Path( os_live.dir, "outbox", NULL ) );
			} else {
				Com_Printf( "ospstats: another server (or an ospstats.py) sends from the data folder %s: this server "
					"saves its rounds in its outbox, for that one to send\n", os_live.dir );
			}
			os_toldShared = qtrue;
		}
		return qfalse;
	}
	if ( os_toldShared ) {
		Com_Printf( "ospstats: the data folder %s is free now: this server sends from it\n", os_live.dir );
		os_toldShared = qfalse;
	}
	os_owner = qtrue;
	OS_LoadState();
	os_nextClean = 0;
	if ( os_live.s.send ) {
		Com_Printf( "ospstats: rounds are saved in %s and sent to %s\n", OS_Path( os_live.dir, "outbox", NULL ), os_url );
	} else {
		Com_Printf( "ospstats: rounds are saved in %s (sv_ospStatsSend 0: not sent)\n",
			OS_Path( os_live.dir, "outbox", NULL ) );
	}
	return qtrue;
}

/*
==================
SV_OspStatsFrame

Every server frame: sending, and the upkeep of the data folder, by the
server that holds its lock.
==================
*/
void SV_OspStatsFrame( void ) {
	time_t now;

	if ( !os_owner ) {
		return;
	}
	now = time( NULL );
	// once an hour (and when the clock was set back)
	if ( now >= os_nextClean || os_nextClean - now > 3600 ) {
		os_nextClean = now + 3600;
		OS_CleanSent( os_live.dir, os_live.s.keepSentDays );
	}
	OS_SendFrame();
}

// stats stop (off, or a setting is wrong): what the server knows of the
// players and rounds goes, and so does the data folder's lock
static void OS_StopLive( void ) {
	OS_StopSending();
	if ( os_liveOn ) {
		OS_FreeTracker( &os_live );
		os_liveOn = qfalse;
	}
	OS_DropLock();
}

/*
==================
SV_OspStatsGameOpen

The game opened a file (G_FS_FOPEN_FILE). When it is the g_log file opened
to write, stats follow it (sv_ospStats 1): a map start or restart.
==================
*/
void SV_OspStatsGameOpen( const char *qpath, fileHandle_t f, fsMode_t mode ) {
	osSettings_t s;

	if ( !f || ( mode != FS_WRITE && mode != FS_APPEND && mode != FS_APPEND_SYNC ) ) {
		return;
	}
	if ( Q_stricmp( qpath, Cvar_VariableString( "g_log" ) ) ) {
		return;
	}
	os_logHandle = 0;
	os_lineLen = 0;
	os_lineTooLong = qfalse;
	if ( !sv_ospStats->integer ) {
		OS_StopLive();
		return;
	}
	if ( !OS_ReadSettings( &s ) ) {
		Com_Printf( S_COLOR_YELLOW "ospstats: rounds on this map are not saved; fix the setting\n" );
		OS_StopLive();
		return;
	}
	if ( !os_liveOn ) {
		OS_InitTracker( &os_live, "ospstats", OS_DataDir(), &s );
		os_liveOn = qtrue;
		os_toldShared = qfalse;
		OS_Own();
	} else {
		os_live.s = s;
		OS_Own();		// another server may have left the folder
	}
	os_logHandle = f;
}

/*
==================
SV_OspStatsGameWrite

The game wrote to a file (G_FS_WRITE): its g_log lines go to the tracker.
==================
*/
void SV_OspStatsGameWrite( const void *data, int len, fileHandle_t f ) {
	const char *p = data;
	int i, last;

	if ( !os_logHandle || f != os_logHandle || !os_liveOn || len <= 0 ) {
		return;
	}
	// The game writes a line at a time (G_LogPrintf), so only the last line
	// break of a write ends a line: one before it came from inside a logged
	// text, such as a player's name (the engine lets a name hold one), and
	// would start a line of the player's making (a fake round end, a fake
	// kill). It is read as a space. OSP 0.9.3 cleans names in its log
	// itself; an older OSP doesn't.
	for ( last = len - 1; last >= 0 && p[last] != '\n'; last-- ) {
	}
	for ( i = 0; i < len; i++ ) {
		if ( i == last ) {
			if ( !os_lineTooLong ) {
				while ( os_lineLen && os_line[os_lineLen - 1] == '\r' ) {
					os_lineLen--;
				}
				os_line[os_lineLen] = 0;
				OS_Feed( &os_live, os_line );
			}
			os_lineLen = 0;
			os_lineTooLong = qfalse;
		} else if ( os_lineLen < OS_MAX_LINE - 1 ) {
			os_line[os_lineLen++] = p[i] == '\n' ? ' ' : p[i];
		} else {
			os_lineTooLong = qtrue;
		}
	}
}

/*
==================
SV_OspStatsGameClose

The game closed a file (G_FS_FCLOSE_FILE), or the game is gone (0).
==================
*/
void SV_OspStatsGameClose( fileHandle_t f ) {
	if ( os_logHandle && ( !f || f == os_logHandle ) ) {
		os_logHandle = 0;
		os_lineLen = 0;
		os_lineTooLong = qfalse;
	}
}

/*
==================
SV_OspStatsGameStarted

After the game's init: fixes the data folder, the stats site's address and
the key file at the first map start (OS_FixPaths), and says when stats are
on but there is no log to follow.
==================
*/
void SV_OspStatsGameStarted( void ) {
	OS_FixPaths();
	if ( sv_ospStats->integer && !os_logHandle && !Cvar_VariableString( "g_log" )[0] ) {
		Com_Printf( S_COLOR_YELLOW "ospstats: sv_ospStats is 1 but g_log is not set: set g_log (OSP's log file) "
			"for round stats\n" );
	}
}

/*
==================
SV_OspStatsReplay_f

ospstats_replay <log>: reads a finished g_log file (a path in the game's
folders, as g_log) as the server would have read it, but a line at each
line break (the file no longer shows which came inside one game write,
which the server reads as a space), and saves its rounds in the data
folder's replay/outbox, which is never sent. Changes nothing of the
server's own.
==================
*/
static void SV_OspStatsReplay_f( void ) {
	osTracker_t tr;
	osSettings_t s;
	fileHandle_t f;
	char *buf, *line;
	int len, n, lineLen = 0;
	qboolean tooLong = qfalse;

	if ( Cmd_Argc() != 2 ) {
		Com_Printf( "usage: ospstats_replay <log file, as g_log names it>\n" );
		return;
	}
	if ( !OS_ReadSettings( &s ) ) {
		return;
	}
	len = FS_FOpenFileRead( Cmd_Argv( 1 ), &f, qtrue );
	if ( !f ) {
		Com_Printf( "ospstats replay: cannot read %s\n", Cmd_Argv( 1 ) );
		return;
	}
	OS_InitTracker( &tr, "ospstats replay", OS_Path( OS_DataDir(), "replay", NULL ), &s );
	OS_Say( &tr, "reading %s (%d bytes); rounds go to %s", Cmd_Argv( 1 ), len, OS_Path( tr.dir, "outbox", NULL ) );
	buf = OS_Alloc( 65536 );
	line = OS_Alloc( OS_MAX_LINE );
	while ( ( n = FS_Read( buf, 65536, f ) ) > 0 ) {
		int i;

		for ( i = 0; i < n; i++ ) {
			if ( buf[i] == '\n' ) {
				if ( !tooLong ) {
					while ( lineLen && line[lineLen - 1] == '\r' ) {
						lineLen--;
					}
					line[lineLen] = 0;
					OS_Feed( &tr, line );
				}
				lineLen = 0;
				tooLong = qfalse;
			} else if ( lineLen < OS_MAX_LINE - 1 ) {
				line[lineLen++] = buf[i];
			} else {
				tooLong = qtrue;
			}
		}
	}
	FS_FCloseFile( f );
	OS_Say( &tr, "%d finished round(s) in the log", tr.rounds );
	free( buf );
	free( line );
	OS_FreeTracker( &tr );
}

/*
==================
SV_OspStatsCheck_f

ospstats_check: the settings (never the API key), the data folder, and
what waits in the outbox (ospstats' --check; ospstats_replay reads a log).
==================
*/
static void SV_OspStatsCheck_f( void ) {
	char key[OS_MAX_KEY + 1], outbox[MAX_OSPATH], n[24];
	osSettings_t s;
	char **names;
	int num, i, waiting = 0, aside = 0, keyState, keyLen;

	OS_FixPaths();
	Com_Printf( "sv_ospStats: %s\n", sv_ospStats->integer ? "1 (rounds are saved)" : "0 (off)" );
	Com_Printf( "data folder: %s%s\n", os_dir, os_owner ? " (this server sends from it)" :
		os_liveOn ? " (another server, or an ospstats.py, sends from it)" : "" );
	Com_Printf( "stats site: %s%s%s\n", os_url, os_urlWhy[0] ? ": it " : "", os_urlWhy );
	keyState = OS_ReadKey( key );
	keyLen = strlen( key );
	Com_Memset( key, 0, sizeof( key ) );
	Com_Printf( "API key: %s, in %s\n", keyState > 0 ? va( "set, %d characters, hidden", keyLen ) : keyState == 0 ?
		"not set" : "holds a space or a character that isn't printable ASCII, or is too long", os_keyFile );
	if ( OS_ReadSettings( &s ) ) {
		Com_Printf( "send: %s; timeout %d s; retry after %d min; sent files kept %d days%s\n", s.send ? "yes" : "no",
			s.timeout, s.retryMinutes, s.keepSentDays, s.keepSentDays ? "" : " (0: kept)" );
		Com_Printf( "server name: %s\n", s.serverName[0] ? s.serverName : "(the game's sv_hostname)" );
		Com_Printf( "server address: %s\n", s.serverIp[0] ? s.serverIp : "(not set)" );
		Com_Printf( "server country: %s\n", s.country[0] ? s.country : "(not set)" );
		Com_Printf( "game types:" );
		for ( i = 0; i < s.numGametypes; i++ ) {
			Com_Printf( "%s%s", i ? "," : " ", OS_I64( s.gametypes[i], n ) );
		}
		Com_Printf( "\nrounds saved with at least %d players, of at least %d s\n", s.minPlayers, s.minRoundSecs );
	}
	Com_Printf( "libcurl: %s\n", SV_OspCurlVersion()[0] ? SV_OspCurlVersion() : SV_OspCurlWhy()[0] ?
		SV_OspCurlWhy() : "not loaded yet (it is when a round is first sent)" );
	Q_strncpyz( outbox, OS_Path( os_dir, "outbox", NULL ), sizeof( outbox ) );
	names = OS_ListDir( outbox, &num );
	for ( i = 0; i < num; i++ ) {
		int len = strlen( names[i] );

		if ( OS_IsJsonName( names[i] ) ) {
			waiting++;
		} else if ( ( len > 9 && !strcmp( names[i] + len - 9, ".rejected" ) ) || ( len > 4 && !strcmp( names[i] + len - 4, ".bad" ) )
			|| ( len > 8 && !strcmp( names[i] + len - 8, ".unknown" ) ) ) {
			aside++;
		}
	}
	OS_FreeNames( names, num );
	Com_Printf( "%d file(s) waiting in %s%s\n", waiting, outbox, os_owner && os_waitUntil > time( NULL ) ?
		va( "; sending again after %s", OS_TimeText( os_waitUntil, "%Y-%m-%d %H:%M:%S" ) ) : "" );
	if ( os_posting ) {
		Com_Printf( "sending %s\n", os_posting );
	}
	if ( aside ) {
		Com_Printf( "%d file(s) set aside in %s (.rejected, .bad, .unknown: see the README)\n", aside, outbox );
	}
}

/*
==================
SV_InitOspStats
==================
*/
void SV_InitOspStats( void ) {
	sv_ospStats = Cvar_Get( "sv_ospStats", "0", 0 );
	sv_ospStatsDir = Cvar_Get( "sv_ospStatsDir", "ospstats", 0 );
	sv_ospStatsServerName = Cvar_Get( "sv_ospStatsServerName", "", 0 );
	sv_ospStatsServerIp = Cvar_Get( "sv_ospStatsServerIp", "", 0 );
	sv_ospStatsCountry = Cvar_Get( "sv_ospStatsCountry", "", 0 );
	sv_ospStatsGametypes = Cvar_Get( "sv_ospStatsGametypes", "5,6,7", 0 );
	sv_ospStatsMinPlayers = Cvar_Get( "sv_ospStatsMinPlayers", "6", 0 );
	sv_ospStatsMinRoundSecs = Cvar_Get( "sv_ospStatsMinRoundSecs", "60", 0 );
	sv_ospStatsKeepSentDays = Cvar_Get( "sv_ospStatsKeepSentDays", "30", 0 );
	sv_ospStatsUrl = Cvar_Get( "sv_ospStatsUrl", OS_DEFAULT_URL, 0 );
	sv_ospStatsKeyFile = Cvar_Get( "sv_ospStatsKeyFile", "api_key.txt", 0 );
	sv_ospStatsSend = Cvar_Get( "sv_ospStatsSend", "1", 0 );
	sv_ospStatsTimeout = Cvar_Get( "sv_ospStatsTimeout", "30", 0 );
	sv_ospStatsRetryMinutes = Cvar_Get( "sv_ospStatsRetryMinutes", "10", 0 );

	Cmd_AddCommand( "ospstats_replay", SV_OspStatsReplay_f );
	Cmd_AddCommand( "ospstats_check", SV_OspStatsCheck_f );
}
