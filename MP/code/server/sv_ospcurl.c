/*
===========================================================================
iortcwOSP: the HTTP requests of the stats uploader (sv_ospstats.c), with libcurl

One POST at a time, through libcurl's multi interface, moved on from the
server frame: the server never waits on the network. The site's name is
looked up first in a thread of the uploader's own, which is left to end
on its own when the request is given up (libcurl's own lookup thread is
waited for when a request is dropped during the lookup, at a timeout or
a map change: with a dead DNS server that stops the server for as long
as the lookup takes), and libcurl is given the addresses found. The
rest does not block. The request is the one ospstats.py makes: HTTP/1.1,
the headers it sends, no proxy, no redirect followed, the certificate
checked for https.

Linux loads the system's libcurl when it is first needed (libcurl.so.4,
as the client does for downloads), so the server needs no new library to
start, and works without one (rounds are then kept, not sent). Windows
links the libcurl.a the client links (Schannel: Windows' own TLS and
certificates).
===========================================================================
*/

#include "server.h"

#ifdef _WIN32
#ifndef CURL_STATICLIB
#define CURL_STATICLIB
#endif
#else
#include <dlfcn.h>
#include <signal.h>
#endif
#include "../curl-7.60.0/include/curl/curl.h"
#ifdef _WIN32
#include <process.h>		// (winsock2.h and ws2tcpip.h come with curl.h)
#else
#include <pthread.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#endif

#ifdef _WIN32
#define OC( f ) f
#else
// the library's functions, by names of their own (the client has its qcurl_*)
static CURLcode (*oc_curl_global_init)( long flags );
static curl_version_info_data *(*oc_curl_version_info)( CURLversion age );
static CURL *(*oc_curl_easy_init)( void );
static CURLcode (*oc_curl_easy_setopt)( CURL *curl, CURLoption option, ... );
static void (*oc_curl_easy_cleanup)( CURL *curl );
static CURLcode (*oc_curl_easy_getinfo)( CURL *curl, CURLINFO info, ... );
static const char *(*oc_curl_easy_strerror)( CURLcode code );
static CURLM *(*oc_curl_multi_init)( void );
static CURLMcode (*oc_curl_multi_add_handle)( CURLM *multi, CURL *curl );
static CURLMcode (*oc_curl_multi_remove_handle)( CURLM *multi, CURL *curl );
static CURLMcode (*oc_curl_multi_perform)( CURLM *multi, int *running );
static CURLMsg *(*oc_curl_multi_info_read)( CURLM *multi, int *left );
static struct curl_slist *(*oc_curl_slist_append)( struct curl_slist *list, const char *s );
static void (*oc_curl_slist_free_all)( struct curl_slist *list );

#define OC_FN( f ) { #f, (void **)&oc_##f }
static const struct {
	const char *name;
	void **fn;
} oc_fns[] = {
	OC_FN( curl_global_init ), OC_FN( curl_version_info ), OC_FN( curl_easy_init ), OC_FN( curl_easy_setopt ),
	OC_FN( curl_easy_cleanup ), OC_FN( curl_easy_getinfo ), OC_FN( curl_easy_strerror ), OC_FN( curl_multi_init ),
	OC_FN( curl_multi_add_handle ), OC_FN( curl_multi_remove_handle ), OC_FN( curl_multi_perform ),
	OC_FN( curl_multi_info_read ), OC_FN( curl_slist_append ), OC_FN( curl_slist_free_all )
};
static const char *oc_libs[] = { "libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so" };
#define OC( f ) oc_##f
#endif

#define OC_KEEP		2000		// bytes of the answer kept (ospstats reads as much)

static qboolean oc_loaded;
static char oc_why[256];		// why libcurl can't be used, once it was tried
static char oc_version[128];
static CURLM *oc_multi;
static CURL *oc_easy;			// the POST under way
static qboolean oc_added;		// oc_easy is in oc_multi (not while its host is looked up)
static struct curl_slist *oc_headers;
static struct curl_slist *oc_resolve;	// the addresses looked up, for CURLOPT_RESOLVE
static char oc_error[CURL_ERROR_SIZE];
static ospAnswer_t oc_answer;

/*
=============================================================================

LOOKING UP THE SITE'S NAME

In a thread that is never waited for: the request reads what it found once
it is done, and when the request is given up first, the thread ends on its
own later, and the last of the two frees the lookup.

=============================================================================
*/

typedef struct {
	char host[256];
	char addrs[512];		// what was found, for CURLOPT_RESOLVE: "1.2.3.4,[2001:db8::1]"
	int refs;				// the thread's and the request's
	qboolean done;
#ifdef _WIN32
	CRITICAL_SECTION lock;
#else
	pthread_mutex_t lock;
#endif
} ocLookup_t;

static ocLookup_t *oc_lookup;	// the lookup oc_easy waits for
static char oc_host[256];
static int oc_port;
static unsigned oc_versionNum;	// the libcurl loaded, as 0xXXYYZZ
static int oc_started;			// Sys_Milliseconds at the start of the request
static int oc_timeout;			// its timeout, in ms

static void OC_Lock( ocLookup_t *l ) {
#ifdef _WIN32
	EnterCriticalSection( &l->lock );
#else
	pthread_mutex_lock( &l->lock );
#endif
}

static void OC_Unlock( ocLookup_t *l ) {
#ifdef _WIN32
	LeaveCriticalSection( &l->lock );
#else
	pthread_mutex_unlock( &l->lock );
#endif
}

static void OC_Release( ocLookup_t *l ) {
	int refs;

	OC_Lock( l );
	refs = --l->refs;
	OC_Unlock( l );
	if ( !refs ) {
#ifdef _WIN32
		DeleteCriticalSection( &l->lock );
#else
		pthread_mutex_destroy( &l->lock );
#endif
		free( l );
	}
}

static void OC_LookUp( ocLookup_t *l ) {
	struct addrinfo hints, *res, *ai;
	char addrs[sizeof( l->addrs )], one[80];
	int pass, len = 0;

	addrs[0] = 0;
	Com_Memset( &hints, 0, sizeof( hints ) );
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	if ( getaddrinfo( l->host, NULL, &hints, &res ) == 0 ) {
		// IPv4 first; IPv6 in brackets, as CURLOPT_RESOLVE takes them
		for ( pass = 0; pass < 2; pass++ ) {
			for ( ai = res; ai; ai = ai->ai_next ) {
				int n;

				if ( ai->ai_family != ( pass ? AF_INET6 : AF_INET )
						|| getnameinfo( ai->ai_addr, ai->ai_addrlen, one, sizeof( one ), NULL, 0, NI_NUMERICHOST )
						|| strchr( one, '%' ) ) {	// (a link-local address with its interface)
					continue;
				}
				// (no Com_sprintf: it prints when it cuts, and this is not the main thread)
				n = strlen( one );
				if ( len + ( len ? 1 : 0 ) + ( pass ? 2 : 0 ) + n >= sizeof( addrs ) ) {
					continue;
				}
				if ( len ) {
					addrs[len++] = ',';
				}
				if ( pass ) {
					addrs[len++] = '[';
				}
				memcpy( addrs + len, one, n );
				len += n;
				if ( pass ) {
					addrs[len++] = ']';
				}
				addrs[len] = 0;
			}
		}
		freeaddrinfo( res );
	}
	OC_Lock( l );
	Q_strncpyz( l->addrs, addrs, sizeof( l->addrs ) );
	l->done = qtrue;
	OC_Unlock( l );
	OC_Release( l );
}

#ifdef _WIN32
static unsigned __stdcall OC_LookUpThread( void *l ) {
	OC_LookUp( l );
	return 0;
}
#else
static void *OC_LookUpThread( void *l ) {
	OC_LookUp( l );
	return NULL;
}
#endif

// starts looking host up (NULL when no thread could be started)
static ocLookup_t *OC_StartLookUp( const char *host ) {
	ocLookup_t *l = calloc( 1, sizeof( *l ) );
	qboolean started;

	if ( !l ) {
		return NULL;
	}
	Q_strncpyz( l->host, host, sizeof( l->host ) );
	l->refs = 2;
#ifdef _WIN32
	{
		HANDLE h;

		InitializeCriticalSection( &l->lock );
		h = (HANDLE)_beginthreadex( NULL, 0, OC_LookUpThread, l, 0, NULL );
		started = h != 0;
		if ( started ) {
			CloseHandle( h );
		} else {
			DeleteCriticalSection( &l->lock );
		}
	}
#else
	{
		pthread_t t;
		pthread_attr_t attr;
		sigset_t all, old;

		pthread_mutex_init( &l->lock, NULL );
		pthread_attr_init( &attr );
		pthread_attr_setdetachstate( &attr, PTHREAD_CREATE_DETACHED );
		// the thread takes no signals: the server's handlers are for its own
		sigfillset( &all );
		pthread_sigmask( SIG_SETMASK, &all, &old );
		started = pthread_create( &t, &attr, OC_LookUpThread, l ) == 0;
		pthread_sigmask( SIG_SETMASK, &old, NULL );
		pthread_attr_destroy( &attr );
		if ( !started ) {
			pthread_mutex_destroy( &l->lock );
		}
	}
#endif
	if ( !started ) {
		free( l );
		return NULL;
	}
	return l;
}

// whether host is an address, which needs no lookup
static qboolean OC_Numeric( const char *host ) {
	struct addrinfo hints, *res;

	Com_Memset( &hints, 0, sizeof( hints ) );
	hints.ai_family = AF_UNSPEC;
	hints.ai_flags = AI_NUMERICHOST;
	if ( getaddrinfo( host, NULL, &hints, &res ) ) {
		return qfalse;
	}
	freeaddrinfo( res );
	return qtrue;
}

/*
==================
SV_OspCurlLoad

Makes libcurl ready, the first time: whether it can be used (if not, why
in SV_OspCurlWhy).
==================
*/
qboolean SV_OspCurlLoad( void ) {
	curl_version_info_data *info;

	if ( oc_loaded ) {
		return qtrue;
	}
	if ( oc_why[0] ) {
		return qfalse;
	}
#ifndef _WIN32
	{
		void *lib = NULL;
		int i;

		for ( i = 0; i < ARRAY_LEN( oc_libs ) && !lib; i++ ) {
			lib = dlopen( oc_libs[i], RTLD_NOW );
		}
		if ( !lib ) {
			Com_sprintf( oc_why, sizeof( oc_why ), "%s cannot be loaded: install libcurl (the 32-bit one, "
				"e.g. libcurl4:i386)", oc_libs[0] );
			return qfalse;
		}
		for ( i = 0; i < ARRAY_LEN( oc_fns ); i++ ) {
			*oc_fns[i].fn = dlsym( lib, oc_fns[i].name );
			if ( !*oc_fns[i].fn ) {
				Com_sprintf( oc_why, sizeof( oc_why ), "the libcurl found has no %s", oc_fns[i].name );
				dlclose( lib );
				return qfalse;
			}
		}
	}
	// The requests run with CURLOPT_NOSIGNAL (libcurl must not use signals
	// in a game server), and libcurl then doesn't keep SIGPIPE away itself:
	// a TLS library that writes to a connection the site has closed (OpenSSL
	// under some libcurl versions) would raise it, and its default action
	// ends the server. Ignored, so the write fails and the request with it.
	{
		struct sigaction sa;

		if ( sigaction( SIGPIPE, NULL, &sa ) == 0 && sa.sa_handler == SIG_DFL ) {
			signal( SIGPIPE, SIG_IGN );
		}
	}
#endif
	if ( OC( curl_global_init )( CURL_GLOBAL_DEFAULT ) != CURLE_OK ) {
		Q_strncpyz( oc_why, "libcurl could not start", sizeof( oc_why ) );
		return qfalse;
	}
	info = OC( curl_version_info )( CURLVERSION_NOW );
	oc_versionNum = info->version_num;
	Com_sprintf( oc_version, sizeof( oc_version ), "libcurl %s%s%s", info->version,
		info->ssl_version ? ", " : " (no TLS: https can't be used)", info->ssl_version ? info->ssl_version : "" );
	oc_multi = OC( curl_multi_init )();
	if ( !oc_multi ) {
		Q_strncpyz( oc_why, "libcurl could not start", sizeof( oc_why ) );
		return qfalse;
	}
	oc_loaded = qtrue;
	return qtrue;
}

// why libcurl can't be used ("" when it can, or wasn't tried)
const char *SV_OspCurlWhy( void ) {
	return oc_why;
}

// libcurl's version and TLS library ("" before it is loaded)
const char *SV_OspCurlVersion( void ) {
	return oc_loaded ? oc_version : "";
}

qboolean SV_OspCurlBusy( void ) {
	return oc_easy != NULL;
}

static size_t SV_OspCurlBody( char *data, size_t size, size_t n, void *unused ) {
	size_t len = size * n, room = OC_KEEP - oc_answer.textLen;

	if ( room > 0 ) {
		size_t take = len < room ? len : room;

		Com_Memcpy( oc_answer.text + oc_answer.textLen, data, take );
		oc_answer.textLen += take;
		oc_answer.text[oc_answer.textLen] = 0;
	}
	return len;
}

static size_t SV_OspCurlHeader( char *data, size_t size, size_t n, void *unused ) {
	size_t len = size * n;
	char line[256];

	if ( len >= 5 && !Q_strncmp( data, "HTTP/", 5 ) ) {
		oc_answer.retryAfter[0] = 0;		// a new answer (after a 1xx one)
	} else if ( len > 12 && len < sizeof( line ) && !Q_stricmpn( data, "Retry-After:", 12 ) ) {
		char *v, *e;

		Com_Memcpy( line, data, len );
		line[len] = 0;
		for ( v = line + 12; *v == ' ' || *v == '\t'; v++ ) {
		}
		for ( e = v + strlen( v ); e > v && ( e[-1] == '\r' || e[-1] == '\n' || e[-1] == ' ' || e[-1] == '\t' ); e-- ) {
		}
		*e = 0;
		Q_strncpyz( oc_answer.retryAfter, v, sizeof( oc_answer.retryAfter ) );
	}
	return len;
}

static void SV_OspCurlEnd( void ) {
	if ( oc_lookup ) {
		OC_Release( oc_lookup );		// a lookup under way ends on its own
		oc_lookup = NULL;
	}
	if ( oc_easy ) {
		if ( oc_added ) {
			OC( curl_multi_remove_handle )( oc_multi, oc_easy );
			oc_added = qfalse;
		}
		OC( curl_easy_cleanup )( oc_easy );
		oc_easy = NULL;
	}
	if ( oc_headers ) {
		OC( curl_slist_free_all )( oc_headers );
		oc_headers = NULL;
	}
	if ( oc_resolve ) {
		OC( curl_slist_free_all )( oc_resolve );
		oc_resolve = NULL;
	}
}

// the request, its host looked up (or needing none), goes to libcurl
static qboolean SV_OspCurlQueue( void ) {
	if ( OC( curl_multi_add_handle )( oc_multi, oc_easy ) != CURLM_OK ) {
		return qfalse;
	}
	oc_added = qtrue;
	return qtrue;
}

// the request ends without an answer, why in error
static void SV_OspCurlFail( ospAnswer_t *a, const char *error ) {
	Q_strncpyz( oc_answer.error, error, sizeof( oc_answer.error ) );
	SV_OspCurlEnd();
	*a = oc_answer;
}

// list with s added (unchanged, and *ok qfalse, when it can't be)
static struct curl_slist *SV_OspCurlAdd( struct curl_slist *list, const char *s, qboolean *ok ) {
	struct curl_slist *longer;

	if ( !*ok ) {
		return list;
	}
	longer = OC( curl_slist_append )( list, s );
	if ( !longer ) {
		*ok = qfalse;
		return list;
	}
	return longer;
}

/*
==================
SV_OspCurlStart

Starts a POST of body (len bytes) to url (whose host and port these are),
with ospstats' headers: whether it started (why not in err). The key goes
in the x-api-key header only.
==================
*/
qboolean SV_OspCurlStart( const char *url, const char *host, int port, const char *matchId, const char *key,
	const char *body, int len, int timeout, char *err, int errSize ) {
	static const char *fixed[] = {
		"Content-Type: text/plain",
		"Expect:",			// no "Expect: 100-continue": the body goes with the request, as ospstats sends it
		"Accept:"			// nor curl's "Accept: */*"
	};
	char header[1100];
	struct curl_slist *list;
	qboolean ok = qtrue;
	CURL *e;
	int i;

	if ( !oc_loaded || oc_easy ) {
		Q_strncpyz( err, oc_easy ? "a request is under way" : "libcurl is not loaded", errSize );
		return qfalse;
	}
	e = OC( curl_easy_init )();
	if ( !e ) {
		Q_strncpyz( err, "libcurl could not make a request", errSize );
		return qfalse;
	}
	// header names exactly as rtcwPro's API reads them (it looks up "matchid" as written)
	Com_sprintf( header, sizeof( header ), "matchid: %s", matchId );
	list = SV_OspCurlAdd( NULL, header, &ok );
	Com_sprintf( header, sizeof( header ), "x-api-key: %s", key );
	list = SV_OspCurlAdd( list, header, &ok );
	Com_Memset( header, 0, sizeof( header ) );
	for ( i = 0; i < ARRAY_LEN( fixed ); i++ ) {
		list = SV_OspCurlAdd( list, fixed[i], &ok );
	}
	if ( !ok ) {
		if ( list ) {
			OC( curl_slist_free_all )( list );
		}
		OC( curl_easy_cleanup )( e );
		Q_strncpyz( err, "out of memory", errSize );
		return qfalse;
	}

	Com_Memset( &oc_answer, 0, sizeof( oc_answer ) );
	oc_error[0] = 0;
	OC( curl_easy_setopt )( e, CURLOPT_URL, url );
	OC( curl_easy_setopt )( e, CURLOPT_PROTOCOLS, (long)( CURLPROTO_HTTP | CURLPROTO_HTTPS ) );
	OC( curl_easy_setopt )( e, CURLOPT_REDIR_PROTOCOLS, (long)( CURLPROTO_HTTP | CURLPROTO_HTTPS ) );
	OC( curl_easy_setopt )( e, CURLOPT_FOLLOWLOCATION, 0L );
	OC( curl_easy_setopt )( e, CURLOPT_PROXY, "" );		// no proxy, whatever the environment says
	OC( curl_easy_setopt )( e, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1 );
	OC( curl_easy_setopt )( e, CURLOPT_SSL_VERIFYPEER, 1L );
	OC( curl_easy_setopt )( e, CURLOPT_SSL_VERIFYHOST, 2L );
	OC( curl_easy_setopt )( e, CURLOPT_NOSIGNAL, 1L );
	OC( curl_easy_setopt )( e, CURLOPT_FORBID_REUSE, 1L );	// a connection per file, as ospstats
	OC( curl_easy_setopt )( e, CURLOPT_TIMEOUT, (long)timeout );
	OC( curl_easy_setopt )( e, CURLOPT_HTTPHEADER, list );
	OC( curl_easy_setopt )( e, CURLOPT_POSTFIELDSIZE, (long)len );
	OC( curl_easy_setopt )( e, CURLOPT_COPYPOSTFIELDS, body );
	OC( curl_easy_setopt )( e, CURLOPT_WRITEFUNCTION, SV_OspCurlBody );
	OC( curl_easy_setopt )( e, CURLOPT_HEADERFUNCTION, SV_OspCurlHeader );
	OC( curl_easy_setopt )( e, CURLOPT_ERRORBUFFER, oc_error );
	oc_easy = e;
	oc_headers = list;
	oc_started = Sys_Milliseconds();
	oc_timeout = timeout * 1000;

	// a name is looked up first (an address, or a lookup that can't be
	// started, is left to libcurl)
	Q_strncpyz( oc_host, host, sizeof( oc_host ) );
	oc_port = port;
	if ( !OC_Numeric( oc_host ) ) {
		oc_lookup = OC_StartLookUp( oc_host );
		if ( oc_lookup ) {
			return qtrue;
		}
	}
	if ( !SV_OspCurlQueue() ) {
		SV_OspCurlEnd();
		Q_strncpyz( err, "libcurl could not start the request", errSize );
		return qfalse;
	}
	return qtrue;
}

/*
==================
SV_OspCurlPoll

Moves the POST under way on: qtrue when it is over, with the answer (or
why there was none) in a.
==================
*/
qboolean SV_OspCurlPoll( ospAnswer_t *a ) {
	CURLMsg *m;
	int running, left;

	if ( !oc_easy ) {
		return qfalse;
	}
	if ( oc_lookup ) {
		char addrs[sizeof( oc_lookup->addrs )], entry[sizeof( oc_host ) + sizeof( addrs ) + 16];
		int spent = Sys_Milliseconds() - oc_started;
		qboolean done, ok = qtrue;

		OC_Lock( oc_lookup );
		done = oc_lookup->done;
		Q_strncpyz( addrs, oc_lookup->addrs, sizeof( addrs ) );
		OC_Unlock( oc_lookup );
		if ( !done ) {
			if ( spent >= oc_timeout ) {
				SV_OspCurlFail( a, va( "Resolving timed out after %d milliseconds", spent ) );
				return qtrue;
			}
			return qfalse;
		}
		OC_Release( oc_lookup );
		oc_lookup = NULL;
		if ( !addrs[0] ) {
			SV_OspCurlFail( a, va( "Could not resolve host: %s", oc_host ) );
			return qtrue;
		}
		// libcurl before 7.59 takes one address (an entry of more, not at
		// all), and before 7.57 without brackets
		if ( oc_versionNum < 0x073b00 ) {
			char *comma = strchr( addrs, ',' );

			if ( comma ) {
				*comma = 0;
			}
			if ( addrs[0] == '[' && oc_versionNum < 0x073900 ) {
				size_t n = strlen( addrs );

				memmove( addrs, addrs + 1, n - 2 );
				addrs[n - 2] = 0;
			}
		}
		// libcurl takes these, not its own lookup: an older entry for the
		// host is dropped first (one given this way never expires)
		Com_sprintf( entry, sizeof( entry ), "-%s:%d", oc_host, oc_port );
		oc_resolve = SV_OspCurlAdd( NULL, entry, &ok );
		Com_sprintf( entry, sizeof( entry ), "%s:%d:%s", oc_host, oc_port, addrs );
		oc_resolve = SV_OspCurlAdd( oc_resolve, entry, &ok );
		if ( !ok ) {
			SV_OspCurlFail( a, "out of memory" );
			return qtrue;
		}
		OC( curl_easy_setopt )( oc_easy, CURLOPT_RESOLVE, oc_resolve );
		// what is left of the time, for the rest
		OC( curl_easy_setopt )( oc_easy, CURLOPT_TIMEOUT_MS, (long)( oc_timeout - spent > 1000 ? oc_timeout - spent : 1000 ) );
		if ( !SV_OspCurlQueue() ) {
			SV_OspCurlFail( a, "libcurl could not start the request" );
			return qtrue;
		}
	}
	OC( curl_multi_perform )( oc_multi, &running );
	while ( ( m = OC( curl_multi_info_read )( oc_multi, &left ) ) != NULL ) {
		if ( m->msg != CURLMSG_DONE || m->easy_handle != oc_easy ) {
			continue;
		}
		if ( m->data.result == CURLE_OK ) {
			long status = 0;

			OC( curl_easy_getinfo )( oc_easy, CURLINFO_RESPONSE_CODE, &status );
			oc_answer.status = (int)status;
			if ( !oc_answer.status ) {
				// no status line (an HTTP/0.9 answer, which the libcurl Windows links takes)
				Q_strncpyz( oc_answer.error, "not an HTTP answer", sizeof( oc_answer.error ) );
			}
		} else {
			Q_strncpyz( oc_answer.error, oc_error[0] ? oc_error : OC( curl_easy_strerror )( m->data.result ),
				sizeof( oc_answer.error ) );
		}
		SV_OspCurlEnd();
		*a = oc_answer;
		return qtrue;
	}
	return qfalse;
}

// drops the POST under way, if any (its answer will not be known)
void SV_OspCurlStop( void ) {
	SV_OspCurlEnd();
}
