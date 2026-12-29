/* SETUPCPY.EXE: what an installer's copying does to the disk (Windows Setup): hundreds of files made, written in
   uneven pieces, dated, renamed, put over old ones, deleted; then all are read back.
   SETUPCPY [rounds]. Build: wcl -q -ml -ox -bcl=dos -fe=SETUPCPY.EXE setupcpy.c */
#include <dos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <direct.h>
#include <io.h>
#include <fcntl.h>
static unsigned char buf[16384]; static int bad;
static unsigned long seed;
static unsigned rnd(void){ seed=seed*1103515245UL+12345; return (unsigned)(seed>>16)&0x7fff; }
static unsigned long size_of(int f,int g){ seed=f*7919UL+g*104729UL+1; rnd(); return f%17==0?200000UL+rnd()*8UL:f%5==0?rnd()*3UL:rnd(); }
static void fill(unsigned n,unsigned long at,int f,int g){ unsigned i; for(i=0;i<n;i++) buf[i]=(unsigned char)((at+i)*31+((at+i)>>8)*7+f+g*13); }
static void name(char*s,int f){ sprintf(s,"%s\\F%05d.%s",f&1?"SCPY\\SYSTEM":"SCPY",f,f%3?"DLL":"EXE"); }
static int make(char*n,int f,int g){ int h; unsigned w,k; unsigned long at=0,sz=size_of(f,g); unsigned long s2;
  if(_dos_creat(n,_A_NORMAL,&h)){ printf("can't make %s (%d)\n",n,errno); bad++; return 1; }
  s2=seed;
  while(at<sz){ seed=s2; k=1+rnd()%16000; if(rnd()%4==0) k=4096; s2=seed; if(k>sz-at) k=(unsigned)(sz-at);
    fill(k,at,f,g); if(_dos_write(h,buf,k,&w)||w!=k){ printf("write %s at %lu: %u of %u\n",n,at,w,k); bad++; break; } at+=k; }
  _dos_setftime(h,0x1c6b,0x1860); _dos_close(h); return 0; }
static void check(char*n,int f,int g){ int h; unsigned r,i; unsigned long at=0,sz=size_of(f,g); static unsigned char b2[16384];
  if(_dos_open(n,0,&h)){ printf("no %s\n",n); bad++; return; }
  for(;;){ if(_dos_read(h,b2,16384,&r)||!r) break; fill(r,at,f,g); if(memcmp(b2,buf,r)){ for(i=0;b2[i]==buf[i];i++); printf("%s differs at %lu\n",n,at+i); bad++; break; } at+=r; }
  if(at!=sz&&!r){ printf("%s is %lu, not %lu\n",n,at,sz); bad++; } _dos_close(h); }
int main(int c,char**v){ int R=c>1?atoi(v[1]):2,g,f,N=350; char a[60],b[60]; union REGS r; unsigned long t,far *tk=(unsigned long far*)MK_FP(0x40,0x6c);
  setbuf(stdout,NULL); mkdir("SCPY"); mkdir("SCPY\\SYSTEM");
  for(g=0;g<R;g++){ printf("round %d: ",g+1); t=*tk;
    for(f=0;f<N;f++){ name(a,f); if(f%10==0) printf("%d%% ",(int)(f*100L/N));
      if(f%4==0){ strcpy(b,f&1?"SCPY\\SYSTEM\\~TMP.$$$":"SCPY\\~TMP.$$$"); make(b,f,g); remove(a); if(rename(b,a)){ printf("rename %s\n",a); bad++; } }
      else make(a,f,g);
      if(f%25==0){ r.h.ah=0x36; r.h.dl=0; intdos(&r,&r); r.h.ah=0x0d; intdos(&r,&r); } }
    printf("\nwritten in %lu s, ",(*tk-t)*10/182); t=*tk; for(f=0;f<N;f++){ name(a,f); check(a,f,g); } printf("read back in %lu s\n",(*tk-t)*10/182); }
  printf(bad?"SETUPCPY: %d BAD\n":"SETUPCPY ALL OK\n",bad); return bad!=0; }
