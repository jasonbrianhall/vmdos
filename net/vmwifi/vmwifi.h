/* VMWIFI's view of the kernel's wireless calls (INT 2Fh AX=5677h,
   src/module.cpp): the same bytes as src/vmd.h's records. */
#ifndef VMWIFI_H
#define VMWIFI_H

#pragma pack(__push, 1)

/* BL=0: one a wireless card, 32 bytes */
struct wcard {
  unsigned char number;           /* its index: VMNIC's number - 1 */
  unsigned char in_use;           /* DOS's card */
  unsigned char state;            /* WS_* */
  unsigned char link;
  unsigned char mac[6];
  char name[20];
  unsigned char spare[2];
};

/* BL=2: a network a scan saw, 48 bytes (struct vmd_wifi_net) */
struct wnet {
  char ssid[33];
  unsigned char bssid[6];
  unsigned char channel;
  signed char signal;
  unsigned char sigtype, sigmax;
  unsigned char security;         /* SEC_* */
  unsigned char pad[4];
};

/* BL=4: how the card's doing, 96 bytes (struct vmd_wifi_status) */
struct wstatus {
  unsigned char state;
  unsigned char security;
  unsigned char channel;
  signed char signal;
  unsigned char sigtype, sigmax;
  unsigned char bssid[6];
  char ssid[33];
  unsigned char pad1;
  short error;
  char error_text[48];
};

/* BL=3: what to join, 97 bytes */
struct wjoin {
  char ssid[33];
  char key[64];
};

#pragma pack(__pop)

enum { SEC_OPEN, SEC_WEP, SEC_WPA, SEC_WPA2, SEC_ENTERPRISE };
enum { SIG_NONE, SIG_DBM, SIG_DB, SIG_REL };
enum { WS_OFF, WS_SEARCHING, WS_JOINING, WS_JOINED, WS_FAILED };

#endif
