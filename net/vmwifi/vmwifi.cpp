/* VMWIFI: wireless networks for vmdos's wireless cards, whatever their
   driver (VMMOD LOAD loads it), through the kernel's wireless calls
   (INT 2Fh AX=5677h, src/module.cpp: struct vmd_wifi_ops in src/vmd.h).

     VMWIFI                    pick a network from a list, type its passphrase
     VMWIFI name [passphrase]  join that network (quote a name with spaces)
     VMWIFI /L                 the networks in range
     VMWIFI /S                 how the wireless cards are doing
     VMWIFI /D                 leave the network (radio off)
   with
     /C:n                      the card (VMNIC's number) when there are more
     /NODHCP                   after joining, don't run DHCP

   After joining, DOS's networking moves to that card (as VMNIC n does) and,
   with the packet driver loaded, DHCP gets an address.
   Exit code: 0 done (joined), 1 failed, 2 no wireless card / not vmdos. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <dos.h>
#include <conio.h>
#include <process.h>
#include "vmapi.h"
#include "vmwifi.h"

#define MAXNETS 40

static struct wcard cards[8];
static int ncards;
static struct wcard *card;              /* the one we work with */
static struct wnet nets[MAXNETS];
static int nnets;
static int no_dhcp;

static const char *const sec_name[] = { "open", "WEP", "WPA", "WPA2", "802.1X" };
static const char *const state_name[] = { "off", "searching", "joining", "joined", "failed" };

/* ------------------------------------------------------------ the kernel */

static int call( unsigned bl, unsigned cl, unsigned cx, unsigned dx,
                 void __far *in, void __far *out, unsigned *ax ) {
  union REGS r;
  struct SREGS sr;
  segread( &sr );
  r.x.ax = 0x5677;
  r.x.bx = bl;
  r.x.cx = cx | cl;
  r.x.dx = dx;
  r.x.si = FP_OFF( in ); sr.ds = in ? FP_SEG( in ) : sr.ds;
  r.x.di = FP_OFF( out ); sr.es = out ? FP_SEG( out ) : sr.es;
  vmapi( &r, &sr );
  if ( ax ) *ax = r.x.ax;
  return r.x.bx == 0x564D;
}

static unsigned long ticks( void ) {         /* BIOS ticks: 18.2 a second */
  return *(unsigned long __far *)MK_FP( 0x40, 0x6C );
}

static void wait_ticks( unsigned n ) {
  unsigned long t = ticks();
  while ( ticks() - t < n ) ;
}

static int load_cards( void ) {
  unsigned ax;
  if ( !call( 0, 0, sizeof cards, 0, 0, cards, &ax ) ) return -1;
  ncards = ax < 8 ? ax : 8;
  return ncards;
}

static int get_status( struct wstatus *s ) {
  unsigned ax;
  memset( s, 0, sizeof *s );
  call( 4, card->number, 0, 0, 0, s, &ax );
  return ax;
}

/* scan, waiting for it (time passes out here, not in the kernel); 0 ok */
static int scan( void (*progress)( int ) ) {
  unsigned ax;
  unsigned long t0 = ticks();
  call( 1, card->number, 0, 0, 0, 0, &ax );
  if ( ax ) return -1;
  for ( ;; ) {
    wait_ticks( 4 );
    call( 2, card->number, 0, MAXNETS, 0, nets, &ax );
    if ( ax != 0xFFFF ) break;
    if ( progress ) progress( (int)( ( ticks() - t0 ) / 9 ) );
    if ( ticks() - t0 > 18 * 25 ) return -1;
  }
  nnets = ax;
  return 0;
}

/* strongest first */
static int bars( const struct wnet *n ) {
  int s = n->signal, b;
  if ( n->sigtype == SIG_DBM ) b = s >= -55 ? 4 : s >= -65 ? 3 : s >= -75 ? 2 : s >= -85 ? 1 : 0;
  else if ( n->sigmax ) b = s * 4 / n->sigmax + ( s > 0 );
  else b = s > 30 ? 4 : s > 20 ? 3 : s > 10 ? 2 : 1;
  return b < 0 ? 0 : b > 4 ? 4 : b;
}
static int by_signal( const void *a, const void *b ) {
  return ( (const struct wnet *)b )->signal - ( (const struct wnet *)a )->signal;
}

static int join( const char *ssid, const char *key ) {
  struct wjoin j;
  unsigned ax;
  memset( &j, 0, sizeof j );
  strncpy( j.ssid, ssid, 32 );
  strncpy( j.key, key, 63 );
  call( 3, card->number, 0, 0, &j, 0, &ax );
  memset( &j, 0, sizeof j );
  return ax;
}

/* DOS's networking onto this card (VMNIC n) */
static void use_card( void ) {
  union REGS r;
  struct SREGS sr;
  if ( card->in_use ) return;
  segread( &sr );
  r.x.ax = 0x564E; r.x.bx = 7; r.x.cx = card->number;
  vmapi( &r, &sr );
  card->in_use = 1;
}

/* the packet driver on INT 60h..80h: VMPKT's or any ("PKT DRVR" at +3) */
static int packet_driver( void ) {
  int v;
  for ( v = 0x60; v <= 0x80; v++ ) {
    char __far *p = (char __far *)*(void __far * __far *)MK_FP( 0, v * 4 );
    if ( p && _fmemcmp( p + 3, "PKT DRVR", 8 ) == 0 ) return v;
  }
  return 0;
}

static int run_dhcp( void ) {
  if ( no_dhcp ) return 0;
  if ( !packet_driver() ) {
    printf( "No packet driver loaded: STARTNET starts DOS's networking (and DHCP).\n" );
    return 0;
  }
  printf( "Getting an address (DHCP)...\n" );
  fflush( stdout );
  return spawnlp( P_WAIT, "DHCP", "DHCP", "-timeout", "5", "-retries", "2", NULL );
}

/* ------------------------------------------------------------ the command line */

static void print_status( void ) {
  int i;
  for ( i = 0; i < ncards; i++ ) {
    struct wcard *c = &cards[i];
    struct wstatus s;
    struct wcard *was = card;
    card = c;
    get_status( &s );
    card = was;
    printf( "%d  %-20s %s%s", c->number + 1, c->name, state_name[s.state < 5 ? s.state : 0],
            c->in_use ? "" : "" );
    if ( s.state == WS_JOINED )
      printf( " \"%s\" (%s, channel %d)", s.ssid, sec_name[s.security < 5 ? s.security : 0], s.channel );
    else if ( s.ssid[0] )
      printf( " \"%s\"", s.ssid );
    if ( s.state == WS_FAILED ) printf( ": %s", s.error_text );
    printf( "%s\n", c->in_use ? "  (DOS's card)" : "" );
  }
}

static void dots( int n ) { static int shown; for ( ; shown < n; shown++ ) putchar( '.' ); fflush( stdout ); }

static int cmd_list( void ) {
  int i;
  printf( "Scanning" );
  fflush( stdout );
  if ( scan( dots ) ) { printf( "\nThe scan didn't finish.\n" ); return 1; }
  printf( "\n" );
  if ( !nnets ) { printf( "No networks found.\n" ); return 0; }
  qsort( nets, nnets, sizeof nets[0], by_signal );
  printf( "%-32s %-6s %3s %s\n", "Network", "Signal", "Ch", "Security" );
  for ( i = 0; i < nnets; i++ ) {
    static const char *const b[] = { "     ", "*    ", "**   ", "***  ", "**** " };
    printf( "%-32s %-6s %3d %s\n", nets[i].ssid[0] ? nets[i].ssid : "(hidden)",
            b[bars( &nets[i] )], nets[i].channel, sec_name[nets[i].security < 5 ? nets[i].security : 0] );
  }
  return 0;
}

/* wait until it's joined or failed (or about 30 s); 0: joined */
static int wait_joined( void (*show)( const struct wstatus * ) ) {
  struct wstatus s;
  unsigned long t0 = ticks(), failed_at = 0;
  for ( ;; ) {
    get_status( &s );
    if ( show ) show( &s );
    if ( s.state == WS_JOINED ) return 0;
    if ( s.state == WS_FAILED ) {
      if ( !failed_at ) failed_at = ticks();
      if ( ticks() - failed_at > 18 * 3 ) return 1;   /* (it retries: give it a moment) */
    } else failed_at = 0;
    if ( ticks() - t0 > 18 * 30 ) return 1;
    if ( kbhit() && getch() == 27 ) return 1;
    wait_ticks( 4 );
  }
}

static void show_line( const struct wstatus *s ) {
  static int last = -1;
  if ( s->state != last ) {
    last = s->state;
    if ( s->state == WS_FAILED ) printf( "  failed: %s\n", s->error_text );
    else printf( "  %s\n", state_name[s->state < 5 ? s->state : 0] );
  }
}

static int cmd_join( const char *ssid, const char *key ) {
  struct wstatus s;
  int e;
  if ( key[0] && ( strlen( key ) < 8 || strlen( key ) > 63 ) ) {
    printf( "A WPA passphrase has 8 to 63 characters.\n" );
    return 1;
  }
  e = join( ssid, key );
  if ( e ) { printf( "The card can't join that (error %d).\n", e ); return 1; }
  printf( "Joining \"%s\"...\n", ssid );
  if ( wait_joined( show_line ) ) {
    get_status( &s );
    if ( s.state == WS_FAILED ) printf( "Not joined: %s%s\n", s.error_text, strchr( s.error_text, '?' ) ? "" : "." );
    else if ( s.state == WS_JOINING ) printf( "Not joined: the access point didn't finish joining us%s.\n",
                                              key[0] ? " (wrong passphrase?)" : "" );
    else printf( "Not joined: the network wasn't found.\n" );
    printf( "(It keeps trying: VMWIFI /S shows how it goes, VMWIFI /D stops it.)\n" );
    return 1;
  }
  get_status( &s );
  printf( "Joined \"%s\" (%s, channel %d).\n", s.ssid, sec_name[s.security < 5 ? s.security : 0], s.channel );
  if ( !card->in_use ) { use_card(); printf( "DOS's networking is on card %d now.\n", card->number + 1 ); }
  run_dhcp();
  return 0;
}

/* ------------------------------------------------------------ the picker (text mode, direct to the screen) */

static unsigned short __far *vram;
static int cols = 80, rows = 25;
static unsigned short saved[80 * 50];
static int saved_cur;

#define A_NORMAL 0x17                   /* white on blue */
#define A_TITLE  0x70                   /* black on grey */
#define A_SEL    0x2F                   /* white on green */
#define A_DIM    0x13
#define A_BOX    0x1B
#define A_ERR    0x1E                   /* yellow on blue */
#define A_INPUT  0x0F

static void put( int x, int y, const char *s, int attr, int width ) {
  unsigned short __far *p = vram + y * cols + x;
  int i;
  for ( i = 0; i < width && x + i < cols; i++ ) p[i] = ( attr << 8 ) | (unsigned char)( *s ? *s++ : ' ' );
}
static void fill( int x, int y, int w, int h, int attr ) {
  int i;
  for ( i = 0; i < h; i++ ) put( x, y + i, "", attr, w );
}
static void cursor( int x, int y ) {
  union REGS r;
  r.h.ah = 2; r.h.bh = 0; r.h.dh = y; r.h.dl = x;
  int86( 0x10, &r, &r );
}
static void cursor_shape( int on ) {
  union REGS r;
  r.h.ah = 1; r.x.cx = on ? 0x0607 : 0x2000;
  int86( 0x10, &r, &r );
}
static int key( void ) {                 /* ASCII, or 0x100 + scan code */
  union REGS r;
  r.h.ah = 0;
  int86( 0x16, &r, &r );
  return r.h.al ? r.h.al : 0x100 + r.h.ah;
}
#define K_UP    0x148
#define K_DOWN  0x150
#define K_PGUP  0x149
#define K_PGDN  0x151
#define K_HOME  0x147
#define K_END   0x14F
#define K_F2    0x13C

static void box( int x, int y, int w, int h, int attr, const char *title ) {
  char line[82];
  int i;
  memset( line, 0xCD, w ); line[0] = (char)0xC9; line[w - 1] = (char)0xBB; line[w] = 0;
  put( x, y, line, attr, w );
  memset( line, ' ', w ); line[0] = line[w - 1] = (char)0xBA;
  for ( i = 1; i < h - 1; i++ ) put( x, y + i, line, attr, w );
  memset( line, 0xCD, w ); line[0] = (char)0xC8; line[w - 1] = (char)0xBC;
  put( x, y + h - 1, line, attr, w );
  if ( title ) {
    char t[80];
    sprintf( t, " %s ", title );
    put( x + 2, y, t, attr, strlen( t ) );
  }
}

static void screen_open( void ) {
  unsigned char mode = *(unsigned char __far *)MK_FP( 0x40, 0x49 );
  union REGS r;
  cols = *(unsigned short __far *)MK_FP( 0x40, 0x4A );
  rows = *(unsigned char __far *)MK_FP( 0x40, 0x84 ) + 1;
  if ( cols > 80 ) cols = 80;
  if ( rows < 25 || rows > 50 ) rows = 25;
  vram = (unsigned short __far *)MK_FP( mode == 7 ? 0xB000 : 0xB800, 0 );
  _fmemcpy( saved, vram, cols * rows * 2 );
  r.h.ah = 3; r.h.bh = 0; int86( 0x10, &r, &r );
  saved_cur = r.x.dx;
  cursor_shape( 0 );
}
static void screen_close( void ) {
  _fmemcpy( vram, saved, cols * rows * 2 );
  cursor( saved_cur & 0xFF, saved_cur >> 8 );
  cursor_shape( 1 );
}

static void title_bar( void ) {
  struct wstatus s;
  char t[90], st[70];
  get_status( &s );
  if ( s.state == WS_JOINED ) sprintf( st, "joined \"%s\"", s.ssid );
  else if ( s.state == WS_OFF ) strcpy( st, "not joined" );
  else sprintf( st, "%s \"%s\"", state_name[s.state < 5 ? s.state : 0], s.ssid );
  sprintf( t, " VMWIFI  %s (card %d)", card->name, card->number + 1 );
  put( 0, 0, t, A_TITLE, cols );
  put( cols - strlen( st ) - 1, 0, st, A_TITLE, strlen( st ) );
}

static void help_bar( const char *s ) { put( 0, rows - 1, s, A_TITLE, cols ); }

static void message( const char *s, int attr ) {
  fill( 1, rows - 3, cols - 2, 1, A_NORMAL );
  put( 2, rows - 3, s, attr, cols - 4 );
}

/* a line of input in a box: 0 Esc, 1 entered */
static int ask( const char *title, const char *prompt, char *buf, int max, int secret ) {
  int w = 60, x = ( cols - w ) / 2, y = rows / 2 - 3, len = strlen( buf ), show = 0, k, i;
  char field[64];
  box( x, y, w, 6, A_BOX, title );
  put( x + 2, y + 1, prompt, A_NORMAL, w - 4 );
  put( x + 2, y + 4, secret ? "Enter: OK   Esc: cancel   F2: show/hide" : "Enter: OK   Esc: cancel", A_DIM, w - 4 );
  cursor_shape( 1 );
  for ( ;; ) {
    int off = len > w - 6 ? len - ( w - 6 ) : 0;
    for ( i = 0; i < w - 5; i++ ) field[i] = off + i < len ? ( secret && !show ? '*' : buf[off + i] ) : ' ';
    field[w - 5] = 0;
    put( x + 2, y + 2, field, A_INPUT, w - 4 );
    cursor( x + 2 + len - off, y + 2 );
    k = key();
    if ( k == 27 ) { cursor_shape( 0 ); return 0; }
    if ( k == 13 ) { cursor_shape( 0 ); return 1; }
    if ( k == K_F2 && secret ) show = !show;
    else if ( k == 8 && len ) buf[--len] = 0;
    else if ( k >= 32 && k < 127 && len < max ) { buf[len++] = (char)k; buf[len] = 0; }
  }
}

static void draw_list( int sel, int top, int lines ) {
  static const char *const b[] = { "\xFA\xFA\xFA\xFA", "\xFE\xFA\xFA\xFA", "\xFE\xFE\xFA\xFA", "\xFE\xFE\xFE\xFA", "\xFE\xFE\xFE\xFE" };
  int i;
  char l[100];
  put( 3, 3, "Network                           Signal  Ch  Security", A_BOX, cols - 6 );
  for ( i = 0; i < lines; i++ ) {
    int n = top + i, y = 4 + i;
    if ( n < nnets ) {
      struct wnet *w = &nets[n];
      sprintf( l, " %-32.32s  %s   %3d  %s%s", w->ssid[0] ? w->ssid : "(hidden)", b[bars( w )], w->channel,
               sec_name[w->security < 5 ? w->security : 0], w->security == SEC_ENTERPRISE ? " (not supported)" : "" );
    } else if ( n == nnets ) strcpy( l, " Other network (type its name)..." );
    else l[0] = 0;
    put( 2, y, l, n == sel ? A_SEL : A_NORMAL, cols - 4 );
  }
}

static void scanning_note( int n ) {
  char t[60];
  sprintf( t, "Scanning%.*s", n > 20 ? 20 : n, "...................." );
  message( t, A_NORMAL );
}

static int picker( void ) {
  int sel = 0, top = 0, lines, k, rc = 1;
  char msg[120] = "";

  screen_open();
rescan:
  fill( 0, 0, cols, rows, A_NORMAL );
  title_bar();
  box( 1, 2, cols - 2, rows - 5, A_BOX, "Networks in range" );
  help_bar( " \x18\x19 choose   Enter join   R scan again   D disconnect   Esc quit" );
  lines = rows - 8;
  if ( scan( scanning_note ) ) strcpy( msg, "The scan didn't finish: R tries again." );
  else {
    qsort( nets, nnets, sizeof nets[0], by_signal );
    strcpy( msg, nnets ? "" : "No networks found: R scans again, or join one by name below." );
  }
  sel = top = 0;
  for ( ;; ) {
    draw_list( sel, top, lines );
    message( msg, A_ERR );
    title_bar();
    k = key();
    msg[0] = 0;
    if ( k == 27 ) break;
    if ( k == K_UP && sel > 0 ) sel--;
    else if ( k == K_DOWN && sel < nnets ) sel++;
    else if ( k == K_PGUP ) sel = sel > lines ? sel - lines : 0;
    else if ( k == K_PGDN ) sel = sel + lines < nnets ? sel + lines : nnets;
    else if ( k == K_HOME ) sel = 0;
    else if ( k == K_END ) sel = nnets;
    else if ( k == 'r' || k == 'R' ) goto rescan;
    else if ( k == 'd' || k == 'D' ) {
      unsigned ax;
      call( 5, card->number, 0, 0, 0, 0, &ax );
      strcpy( msg, "Disconnected (radio off)." );
    } else if ( k == 13 ) {
      char ssid[33] = "", pass[64] = "", t[80];
      int sec = SEC_WPA2;
      struct wstatus s;
      if ( sel < nnets ) {
        strcpy( ssid, nets[sel].ssid );
        sec = nets[sel].security;
        if ( !ssid[0] && !ask( "Hidden network", "Its name:", ssid, 32, 0 ) ) goto redraw;
      } else {
        if ( !ask( "Other network", "Its name (as the router has it, case and all):", ssid, 32, 0 ) || !ssid[0] ) goto redraw;
        sec = -1;                       /* (unknown: ask, blank for open) */
      }
      if ( sec == SEC_ENTERPRISE ) { strcpy( msg, "WPA-Enterprise (802.1X) networks aren't supported." ); goto redraw; }
      if ( sec == SEC_WEP ) { strcpy( msg, "WEP networks aren't supported." ); goto redraw; }
      if ( sec != SEC_OPEN ) {
        sprintf( t, "Passphrase for \"%s\"%s:", ssid, sec < 0 ? " (blank: open network)" : "" );
        for ( ;; ) {
          if ( !ask( "Passphrase", t, pass, 63, 1 ) ) goto redraw;
          if ( ( !pass[0] && sec < 0 ) || ( strlen( pass ) >= 8 && strlen( pass ) <= 63 ) ) break;
          strcpy( t, "A WPA passphrase has 8 to 63 characters. Again:" );
        }
      }
      if ( join( ssid, pass ) ) { strcpy( msg, "The card can't join that." ); memset( pass, 0, sizeof pass ); goto redraw; }
      memset( pass, 0, sizeof pass );
      fill( 0, 0, cols, rows, A_NORMAL );
      box( ( cols - 60 ) / 2, rows / 2 - 3, 60, 6, A_BOX, "Joining" );
      sprintf( t, "\"%s\"", ssid );
      put( ( cols - 60 ) / 2 + 2, rows / 2 - 2, t, A_NORMAL, 56 );
      put( ( cols - 60 ) / 2 + 2, rows / 2 + 1, "Esc: stop waiting", A_DIM, 56 );
      {
        unsigned long t0 = ticks(), failed_at = 0;
        for ( ;; ) {
          get_status( &s );
          title_bar();
          if ( s.state == WS_FAILED ) sprintf( t, "failed: %s", s.error_text );
          else sprintf( t, "%s%.*s", state_name[s.state < 5 ? s.state : 0], (int)( ( ticks() - t0 ) / 9 % 4 ), "..." );
          put( ( cols - 60 ) / 2 + 2, rows / 2 - 1, t, s.state == WS_FAILED ? A_ERR : A_NORMAL, 56 );
          if ( s.state == WS_JOINED ) break;
          if ( s.state == WS_FAILED ) { if ( !failed_at ) failed_at = ticks(); if ( ticks() - failed_at > 18 * 3 ) break; }
          else failed_at = 0;
          if ( ticks() - t0 > 18 * 30 ) break;
          if ( kbhit() && getch() == 27 ) break;
          wait_ticks( 4 );
        }
      }
      if ( s.state == WS_JOINED ) {
        screen_close();
        printf( "Joined \"%s\" (%s, channel %d).\n", s.ssid, sec_name[s.security < 5 ? s.security : 0], s.channel );
        if ( !card->in_use ) { use_card(); printf( "DOS's networking is on card %d now.\n", card->number + 1 ); }
        run_dhcp();
        return 0;
      }
      if ( s.state == WS_FAILED ) sprintf( msg, "Not joined: %s%s", s.error_text, strchr( s.error_text, '?' ) ? "" : "." );
      else sprintf( msg, "Not joined yet (%s): it keeps trying; VMWIFI /S shows how it goes.", state_name[s.state < 5 ? s.state : 0] );
redraw:
      fill( 0, 0, cols, rows, A_NORMAL );
      title_bar();
      box( 1, 2, cols - 2, rows - 5, A_BOX, "Networks in range" );
      help_bar( " \x18\x19 choose   Enter join   R scan again   D disconnect   Esc quit" );
    }
    if ( sel < top ) top = sel;
    if ( sel >= top + lines ) top = sel - lines + 1;
  }
  screen_close();
  return rc;
}

/* ------------------------------------------------------------ */

static void usage( void ) {
  printf( "VMWIFI: wireless networks for vmdos's wireless cards.\n\n"
          "  VMWIFI                    pick a network, type its passphrase\n"
          "  VMWIFI name [passphrase]  join that network (quote names with spaces)\n"
          "  VMWIFI /L                 the networks in range\n"
          "  VMWIFI /S                 how the wireless cards are doing\n"
          "  VMWIFI /D                 leave the network (radio off)\n"
          "  /C:n  the card (VMNIC's number)    /NODHCP  no DHCP after joining\n\n"
          "A wireless card's driver comes first: VMMOD LOAD ATH9K (C:\\LIB\\MODULES).\n" );
}

int main( int argc, char **argv ) {
  const char *pos[2] = { 0, 0 };
  int npos = 0, i, want = -1;
  char mode = 0;

  for ( i = 1; i < argc; i++ ) {
    char *a = argv[i];
    if ( a[0] == '/' || ( a[0] == '-' && a[1] && !a[2] ) ) {
      char c = (char)toupper( a[1] );
      if ( c == '?' || c == 'H' ) { usage(); return 0; }
      if ( c == 'C' && ( a[2] == ':' || a[2] == '=' ) ) want = atoi( a + 3 ) - 1;
      else if ( stricmp( a + 1, "NODHCP" ) == 0 ) no_dhcp = 1;
      else if ( c == 'L' || c == 'S' || c == 'D' ) mode = c;
      else { printf( "VMWIFI: what's %s? (VMWIFI /? for help)\n", a ); return 1; }
    } else if ( npos < 2 ) pos[npos++] = a;
  }

  if ( load_cards() < 0 ) { printf( "VMWIFI: not running under vmdos.\n" ); return 2; }
  if ( !ncards ) {
    printf( "No wireless card: load its driver first, e.g. VMMOD LOAD ATH9K\n"
            "(VMMOD lists what's loaded; LSPCI what's in the machine).\n" );
    return 2;
  }
  card = &cards[0];
  for ( i = 0; i < ncards; i++ ) if ( cards[i].in_use ) card = &cards[i];
  if ( want >= 0 ) {
    card = 0;
    for ( i = 0; i < ncards; i++ ) if ( cards[i].number == want ) card = &cards[i];
    if ( !card ) { printf( "Card %d isn't a wireless card (VMWIFI /S lists them).\n", want + 1 ); return 2; }
  }

  if ( mode == 'S' ) { print_status(); return 0; }
  if ( mode == 'L' ) return cmd_list();
  if ( mode == 'D' ) {
    unsigned ax;
    call( 5, card->number, 0, 0, 0, 0, &ax );
    printf( ax ? "The card couldn't disconnect.\n" : "Disconnected (radio off).\n" );
    return ax ? 1 : 0;
  }
  if ( npos ) return cmd_join( pos[0], npos > 1 ? pos[1] : "" );
  return picker();
}
