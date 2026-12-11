/*
   NTPDATE: set the DOS clock from an NTP server, over IPv4 or IPv6 (vmdos).

     NTPDATE [-q] [-utc] [-4 | -6] [-t secs] [server ...]

   An SNTP (RFC 4330) client: it asks each server in turn and takes the
   first good answer. The servers are the ones given, else NTPSERVER from
   the config file (MTCPCFG; several separated by spaces or commas), else
   NIST's (time.nist.gov, ...), then pool.ntp.org.

   The DOS clock is local time: TZ (e.g. SET TZ=EST5EDT,M3.2.0,M11.1.0)
   says how far that is from UTC. Without TZ, or with -utc, the clock is
   set to UTC. The PC's real-time clock (INT 1Ah) is set too, so the time
   holds after a reboot.
*/

#include <dos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>          // struct tm

#include "vmnet.h"
#include "timer.h"


#define NTP_PORT     123
#define NTP_LEN      48
#define MAX_SERVERS  8

static const char * const defaultServers[] = {
  "time.nist.gov", "time-a-g.nist.gov", "time-b-g.nist.gov", "2.pool.ntp.org", NULL
};

static void __interrupt __far ctrlBreakHandler( ) { Net::breakFlag = 1; }

static bool     queryOnly = false;
static bool     useUtc = false;
static uint8_t  family = 0;
static uint16_t timeoutSecs = 3;

static uint16_t localPort;
static uint8_t  req[ NTP_LEN ];
static uint8_t  rep[ NTP_LEN ];
static volatile bool got;
static clockTicks_t  gotTicks;
static NetAddr  want;


static void usage( void ) {
  puts( "NTPDATE: set the clock from an NTP server (IPv4 or IPv6)\n\n"
        "  NTPDATE [-q] [-utc] [-4 | -6] [-t secs] [server ...]\n\n"
        "  -q       query only: show the server's time and the offset, set nothing\n"
        "  -utc     set the clock to UTC (the default when TZ isn't set)\n"
        "  -4 / -6  IPv4 / IPv6 only\n"
        "  -t secs  how long to wait for each answer (default 3)\n\n"
        "The servers are tried in turn: the ones given, else NTPSERVER in MTCPCFG,\n"
        "else time.nist.gov, time-a-g.nist.gov, time-b-g.nist.gov, 2.pool.ntp.org.\n"
        "Local time comes from TZ, e.g. SET TZ=EST5EDT,M3.2.0,M11.1.0" );
  exit( 1 );
}


static uint32_t get32( const uint8_t *p ) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

// NTP seconds (since 1900, era 0 until 2036, then era 1) to time_t (1970).
static uint32_t ntpToUnix( uint32_t s ) {
  return (s & 0x80000000ul) ? s - 2208988800ul : s + 2085978496ul;
}

static uint16_t fracToMs( uint32_t f ) {
  uint16_t ms = (uint16_t)( ((f >> 16) * 1000ul) >> 16 );
  return ms > 999 ? 999 : ms;
}


static void ntpHandler( const NetAddr *src, uint16_t srcPort, uint16_t dstPort, uint8_t *data, uint16_t len ) {
  if ( got || srcPort != NTP_PORT || len < NTP_LEN ) return;
  if ( src->family != want.family || memcmp( src->a, want.a, want.family == 4 ? 4 : 16 ) ) return;
  uint8_t mode = data[0] & 7;
  if ( mode != 4 && mode != 5 ) return;
  if ( memcmp( data + 24, req + 40, 8 ) ) return;      // originate = our transmit (the nonce)
  gotTicks = TIMER_GET_CURRENT( );
  memcpy( rep, data, NTP_LEN );
  got = true;
}


// ---------------------------------------------------------------------------
// Time zones: POSIX TZ, std offset [dst [offset] [,start[/time],end[/time]]]
// with Mm.w.d, Jn or n rules (EST5EDT,M3.2.0,M11.1.0). A dst name without
// rules gets today's US rules. Done here: Open Watcom's own takes old ones.

struct TzRule { char kind; uint8_t m, w, d; uint16_t n; int32_t time; };

static char    tzStd[12] = "UTC", tzDst[12] = "";
static int32_t tzStdOff = 0, tzDstOff = 0;           // seconds west of UTC
static bool    tzHasDst = false;
static TzRule  tzStart = { 'M', 3, 2, 0, 0, 7200 }, tzEnd = { 'M', 11, 1, 0, 0, 7200 };


// Days since 1970-01-01 (H. Hinnant's days_from_civil).
static int32_t daysFromCivil( int32_t y, int m, int d ) {
  y -= m <= 2;
  int32_t era = (y >= 0 ? y : y - 399) / 400;
  int32_t yoe = y - era * 400;
  int32_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  int32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

static void civilFromSecs( uint32_t secs, struct tm *t ) {
  int32_t z = (int32_t)(secs / 86400ul) + 719468;
  uint32_t r = secs % 86400ul;
  int32_t era = z / 146097;
  int32_t doe = z - era * 146097;
  int32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  int32_t mp = (5 * doy + 2) / 153;
  memset( t, 0, sizeof(*t) );
  t->tm_mday = (int)(doy - (153 * mp + 2) / 5 + 1);
  t->tm_mon  = (int)(mp < 10 ? mp + 2 : mp - 10);
  t->tm_year = (int)(yoe + era * 400 + (t->tm_mon < 2) - 1900);
  t->tm_hour = (int)(r / 3600); t->tm_min = (int)(r / 60 % 60); t->tm_sec = (int)(r % 60);
}

static uint32_t secsFromCivil( const struct tm *t ) {
  return (uint32_t)daysFromCivil( t->tm_year + 1900, t->tm_mon + 1, t->tm_mday ) * 86400ul +
         t->tm_hour * 3600ul + t->tm_min * 60ul + t->tm_sec;
}

static bool isLeap( int32_t y ) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }


static const char *tzName( const char *p, char *out ) {
  int n = 0;
  if ( *p == '<' ) {
    for ( p++; *p && *p != '>'; p++ ) if ( n < 11 ) out[n++] = *p;
    if ( *p == '>' ) p++;
  } else {
    for ( ; (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z'); p++ ) if ( n < 11 ) out[n++] = *p;
  }
  out[n] = 0;
  return n ? p : NULL;
}

// [+-]h[h][:mm[:ss]]
static const char *tzOffset( const char *p, int32_t *out ) {
  int32_t sign = 1, v[3] = { 0, 0, 0 };
  if ( *p == '+' || *p == '-' ) { if ( *p == '-' ) sign = -1; p++; }
  if ( *p < '0' || *p > '9' ) return NULL;
  for ( int i=0; i < 3; i++ ) {
    while ( *p >= '0' && *p <= '9' ) v[i] = v[i] * 10 + (*p++ - '0');
    if ( *p != ':' || i == 2 ) break;
    p++;
  }
  *out = sign * (v[0] * 3600l + v[1] * 60l + v[2]);
  return p;
}

static const char *tzNum( const char *p, uint16_t *out ) {
  if ( *p < '0' || *p > '9' ) return NULL;
  *out = 0;
  while ( *p >= '0' && *p <= '9' ) *out = *out * 10 + (*p++ - '0');
  return p;
}

static const char *tzRule( const char *p, TzRule *r ) {
  uint16_t a, b, c;
  if ( *p == 'M' ) {
    if ( !(p = tzNum( p + 1, &a )) || *p++ != '.' || !(p = tzNum( p, &b )) || *p++ != '.' || !(p = tzNum( p, &c )) ) return NULL;
    if ( a < 1 || a > 12 || b < 1 || b > 5 || c > 6 ) return NULL;
    r->kind = 'M'; r->m = (uint8_t)a; r->w = (uint8_t)b; r->d = (uint8_t)c;
  } else if ( *p == 'J' ) {
    if ( !(p = tzNum( p + 1, &a )) || a < 1 || a > 365 ) return NULL;
    r->kind = 'J'; r->n = a;
  } else {
    if ( !(p = tzNum( p, &a )) || a > 365 ) return NULL;
    r->kind = 'D'; r->n = a;
  }
  r->time = 7200;
  if ( *p == '/' && !(p = tzOffset( p + 1, &r->time )) ) return NULL;
  return p;
}

static bool tzParse( const char *p ) {
  if ( !(p = tzName( p, tzStd )) || !(p = tzOffset( p, &tzStdOff )) ) return false;
  if ( !*p ) return true;
  if ( !(p = tzName( p, tzDst )) ) return false;
  tzHasDst = true;
  tzDstOff = tzStdOff - 3600;
  if ( *p && *p != ',' && !(p = tzOffset( p, &tzDstOff )) ) return false;
  if ( !*p ) return true;
  if ( *p++ != ',' || !(p = tzRule( p, &tzStart )) || *p++ != ',' || !(p = tzRule( p, &tzEnd )) ) return false;
  return *p == 0;
}


// When a rule takes effect in year y, as UTC; off: the offset in force before.
static uint32_t tzWhen( const TzRule *r, int32_t y, int32_t off ) {
  int32_t day;
  if ( r->kind == 'M' ) {
    int32_t first = daysFromCivil( y, r->m, 1 );
    int dow = (int)((first + 4) % 7);                 // 1970-01-01 was a Thursday
    int mdays = daysFromCivil( r->m == 12 ? y + 1 : y, r->m == 12 ? 1 : r->m + 1, 1 ) - first;
    int d = (r->d - dow + 7) % 7 + (r->w - 1) * 7;
    while ( d >= mdays ) d -= 7;
    day = first + d;
  } else if ( r->kind == 'J' ) {
    day = daysFromCivil( y, 1, 1 ) + r->n - 1 + (isLeap( y ) && r->n >= 60 ? 1 : 0);
  } else {
    day = daysFromCivil( y, 1, 1 ) + r->n;
  }
  return (uint32_t)day * 86400ul + (uint32_t)(r->time + off);
}

static bool tzIsDst( uint32_t utc ) {
  if ( !tzHasDst ) return false;
  struct tm t;
  civilFromSecs( utc - (uint32_t)tzStdOff, &t );
  int32_t y = t.tm_year + 1900;
  uint32_t s = tzWhen( &tzStart, y, tzStdOff ), e = tzWhen( &tzEnd, y, tzDstOff );
  if ( s < e ) return utc >= s && utc < e;
  return !(utc >= e && utc < s);                       // southern hemisphere
}

// UTC to local time; returns true in daylight time.
static bool toLocal( uint32_t utc, struct tm *t ) {
  bool dst = tzIsDst( utc );
  civilFromSecs( utc - (uint32_t)(dst ? tzDstOff : tzStdOff), t );
  return dst;
}

// Local time to UTC.
static uint32_t fromLocal( const struct tm *t ) {
  uint32_t local = secsFromCivil( t );
  uint32_t utc = local + (uint32_t)tzStdOff;
  if ( tzIsDst( local + (uint32_t)tzDstOff ) ) utc = local + (uint32_t)tzDstOff;
  return utc;
}


// ---------------------------------------------------------------------------

static void dosNow( struct tm *t, uint16_t *ms ) {
  struct dosdate_t d;
  struct dostime_t tm;
  _dos_getdate( &d );
  _dos_gettime( &tm );
  struct dosdate_t d2;
  _dos_getdate( &d2 );
  if ( d2.day != d.day ) { d = d2; _dos_gettime( &tm ); }   // midnight between the two
  memset( t, 0, sizeof(*t) );
  t->tm_year = d.year - 1900; t->tm_mon = d.month - 1; t->tm_mday = d.day;
  t->tm_hour = tm.hour; t->tm_min = tm.minute; t->tm_sec = tm.second;
  *ms = tm.hsecond * 10;
}


static uint8_t bcd( int v ) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

static void setRtc( const struct tm *t ) {
  union REGS r;
  r.h.ah = 0x03;
  r.h.ch = bcd( t->tm_hour ); r.h.cl = bcd( t->tm_min ); r.h.dh = bcd( t->tm_sec );
  r.h.dl = 0;
  int86( 0x1a, &r, &r );
  int y = t->tm_year + 1900;
  r.h.ah = 0x05;
  r.h.ch = bcd( y / 100 ); r.h.cl = bcd( y % 100 );
  r.h.dh = bcd( t->tm_mon + 1 ); r.h.dl = bcd( t->tm_mday );
  int86( 0x1a, &r, &r );
}


// Asks one address. 0 done, 1 no (good) answer: try the next.
static int ask( const char *name, const NetAddr *server ) {
  char abuf[50];
  Addr::format( server, abuf );

  for ( int attempt = 0; attempt < 2 && !Net::breakFlag; attempt++ ) {
    memset( req, 0, sizeof(req) );
    req[0] = (0 << 6) | (4 << 3) | 3;                    // no leap warning, version 4, client
    for ( int i=40; i < 48; i++ ) req[i] = (uint8_t)rand( );   // transmit: a nonce (RFC 4330)
    want = *server;
    got = false;

    clockTicks_t sent = TIMER_GET_CURRENT( );
    if ( Net::sendUdpWait( server, localPort, NTP_PORT, req, NTP_LEN, 2000 ) ) {
      printf( "%s (%s): can't send (no route)\n", name, abuf );
      return 1;
    }
    sent = TIMER_GET_CURRENT( );
    while ( !got && !Net::breakFlag &&
            Timer_diff( sent, TIMER_GET_CURRENT( ) ) < TIMER_MS_TO_TICKS( timeoutSecs * 1000ul ) ) {
      Net::poll( );
    }
    if ( !got ) continue;

    uint8_t li = rep[0] >> 6, stratum = rep[1];
    if ( stratum == 0 ) {
      char kiss[5]; memcpy( kiss, rep + 12, 4 ); kiss[4] = 0;
      printf( "%s (%s): refused (kiss code %s)\n", name, abuf, kiss );
      return 1;
    }
    uint32_t t2s = get32( rep + 32 ), t2f = get32( rep + 36 );
    uint32_t t3s = get32( rep + 40 ), t3f = get32( rep + 44 );
    if ( li == 3 || stratum > 15 || t3s == 0 ) {
      printf( "%s (%s): server isn't synchronized\n", name, abuf );
      return 1;
    }

    // Delay: the round trip less the time the server held the request.
    int32_t held = (int32_t)(t3s - t2s) * 1000 + (int32_t)fracToMs( t3f ) - (int32_t)fracToMs( t2f );
    int32_t delay = (int32_t)Timer_diff( sent, gotTicks ) * TIMER_TICK_LEN - held;
    if ( delay < 0 ) delay = 0;

    // The time now: the server's transmit time, half the delay, and the
    // time since its answer came.
    uint32_t secs = ntpToUnix( t3s );
    uint32_t ms = fracToMs( t3f ) + delay / 2 + Timer_diff( gotTicks, TIMER_GET_CURRENT( ) ) * TIMER_TICK_LEN;
    secs += ms / 1000; ms %= 1000;

    // The offset from the DOS clock (local time, per TZ).
    struct tm cur; uint16_t curMs;
    dosNow( &cur, &curMs );
    int32_t offS = (int32_t)(secs - fromLocal( &cur ));
    long long offMs = (long long)offS * 1000 + (long)ms - (long)curMs;

    struct tm now;
    bool dst = toLocal( secs, &now );

    if ( !queryOnly ) {
      struct dosdate_t d;
      struct dostime_t t;
      d.year = now.tm_year + 1900; d.month = now.tm_mon + 1; d.day = now.tm_mday;
      t.hour = now.tm_hour; t.minute = now.tm_min; t.second = now.tm_sec;
      t.hsecond = (uint8_t)(ms / 10);
      if ( _dos_setdate( &d ) || _dos_settime( &t ) ) {
        printf( "DOS refused the date or time\n" );
        return 0;
      }
      setRtc( &now );
    }

    long long aoff = offMs < 0 ? -offMs : offMs;
    printf( "%s (%s): stratum %u, offset %c%lu.%03u s, delay %ld.%03ld s\n",
            name, abuf, stratum, offMs < 0 ? '-' : '+', (unsigned long)(aoff / 1000), (unsigned)(aoff % 1000),
            delay / 1000, delay % 1000 );
    printf( "%s %04d-%02d-%02d %02d:%02d:%02d %s\n", queryOnly ? "Server time:" : "Clock set to",
            now.tm_year + 1900, now.tm_mon + 1, now.tm_mday, now.tm_hour, now.tm_min, now.tm_sec,
            dst ? tzDst : tzStd );
    return 0;
  }
  if ( !Net::breakFlag ) printf( "%s (%s): no answer\n", name, abuf );
  return 1;
}


int main( int argc, char *argv[] ) {
  const char *names[ MAX_SERVERS ];
  int nnames = 0;

  for ( int i=1; i < argc; i++ ) {
    const char *a = argv[i];
    if ( a[0] == '-' || a[0] == '/' ) {
      const char *o = a + 1;
      if ( stricmp( o, "q" ) == 0 ) queryOnly = true;
      else if ( stricmp( o, "utc" ) == 0 || stricmp( o, "u" ) == 0 ) useUtc = true;
      else if ( strcmp( o, "4" ) == 0 ) family = 4;
      else if ( strcmp( o, "6" ) == 0 ) family = 6;
      else if ( stricmp( o, "t" ) == 0 && i + 1 < argc ) {
        timeoutSecs = (uint16_t)atoi( argv[++i] );
        if ( timeoutSecs < 1 || timeoutSecs > 60 ) usage( );
      }
      else usage( );
    }
    else if ( nnames < MAX_SERVERS ) names[ nnames++ ] = a;
  }

  const char *tz = getenv( "TZ" );
  if ( tz && *tz && !useUtc && !tzParse( tz ) ) {
    fprintf( stderr, "TZ=%s: not understood (e.g. EST5EDT,M3.2.0,M11.1.0)\n", tz );
    return 1;
  }
  if ( !tz || !*tz || useUtc ) {
    strcpy( tzStd, "UTC" ); tzStdOff = 0; tzHasDst = false;
  }

  if ( Net::start( ctrlBreakHandler ) ) return 1;
  Resolv::loadConfig( );

  static char cfgServers[ CFG_VAL_LEN ];
  if ( nnames == 0 && Cfg::get( "NTPSERVER", cfgServers, sizeof(cfgServers) ) ) {
    for ( char *s = strtok( cfgServers, " ,\t" ); s && nnames < MAX_SERVERS; s = strtok( NULL, " ,\t" ) )
      names[ nnames++ ] = s;
  }
  if ( nnames == 0 ) {
    for ( int i=0; defaultServers[i]; i++ ) names[ nnames++ ] = defaultServers[i];
  }

  srand( (unsigned)TIMER_GET_CURRENT( ) );
  localPort = 1024 + (uint16_t)(rand( ) % 30000);
  if ( Net::listen( localPort, ntpHandler ) ) {
    fprintf( stderr, "Can't listen on UDP port %u\n", localPort );
    Net::stop( );
    return 1;
  }

  int rc = 2;
  for ( int i=0; i < nnames && rc && !Net::breakFlag; i++ ) {
    NetAddr server;
    if ( Resolv::resolve( names[i], family, false, &server ) ) {
      if ( !Net::breakFlag ) printf( "%s: can't find it\n", names[i] );
      continue;
    }
    if ( ask( names[i], &server ) == 0 ) rc = 0;
  }
  if ( Net::breakFlag ) puts( "Aborted" );
  else if ( rc ) puts( "No server answered: the clock wasn't set" );

  Net::unlisten( localPort );
  Net::stop( );
  return rc;
}
