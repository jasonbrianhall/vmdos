/* SCAN.EXE: walks every drive as an installer looking for a program does (Windows Setup), with plain DOS calls, and
   prints the code page and country DOS reports. Build: wcl -q -ml -k30000 -bcl=dos -fe=SCAN.EXE scan.c */
#include <dos.h>
#include <stdio.h>
#include <string.h>
#include <direct.h>
#include <i86.h>
static unsigned long files, dirs; static int maxd; static char p[300];
static unsigned long far *tk=(unsigned long far*)MK_FP(0x40,0x6c);
static int walk(int len,int d){
  struct find_t f; unsigned r; unsigned long n=0;
  if(d>maxd) maxd=d;
  if(d>40||len>200){ printf("  TOO DEEP: %.150s\n",p); return 1; }
  strcpy(p+len,"*.*");
  r=_dos_findfirst(p,_A_SUBDIR|_A_HIDDEN|_A_SYSTEM|_A_RDONLY,&f);
  while(!r){
    if(++n>70000){ p[len]=0; printf("  ENDLESS: %s (last %s)\n",p,f.name); return 1; }
    if(f.attrib&_A_SUBDIR){ if(f.name[0]!='.'){ int l=strlen(f.name); dirs++; memcpy(p+len,f.name,l); p[len+l]='\\'; p[len+l+1]=0; if(walk(len+l+1,d+1)) return 1; } }
    else files++;
    r=_dos_findnext(&f);
  }
  _dos_findclose(&f); return 0; }
static int cwalk(int d){
  struct find_t f; unsigned r,k; unsigned long n=0; char nm[14]; char cd0[80],cd1[80];
  if(d>maxd) maxd=d;
  if(d>30){ getcwd(cd0,80); printf("  CD TOO DEEP: %s\n",cd0); return 1; }
  r=_dos_findfirst("*.*",_A_SUBDIR|_A_HIDDEN|_A_SYSTEM|_A_RDONLY,&f);
  while(!r){
    if(++n>70000){ printf("  CD ENDLESS\n"); return 1; }
    if((f.attrib&_A_SUBDIR)&&f.name[0]!='.'){ strcpy(nm,f.name); getcwd(cd0,80);
      if(!chdir(nm)){ dirs++; if(cwalk(d+1)) return 1; if(chdir("..")){ printf("  CD .. FAILS in %s\\%s\n",cd0,nm); return 1; }
        getcwd(cd1,80); if(strcmp(cd0,cd1)){ printf("  CD .. from %s\\%s is %s\n",cd0,nm,cd1); return 1; } }
      else printf("  CD %s FAILS in %s\n",nm,cd0); }
    else if(!(f.attrib&_A_SUBDIR)) files++;
    r=_dos_findnext(&f); }
  return 0; }
int main(void){ unsigned od,nd,xx; int d; union REGS r; struct SREGS s; unsigned long t;
 setbuf(stdout,NULL);
 r.x.ax=0x6601; r.x.bx=r.x.dx=9; intdos(&r,&r); printf("CP active %u system %u; ",r.x.bx,r.x.dx);
 { static char b[64]; segread(&s); r.x.ax=0x3800; r.x.dx=FP_OFF(b); s.ds=FP_SEG(b); r.x.bx=9; intdosx(&r,&r,&s); printf("country %u; ",r.x.bx);
   r.x.ax=0x3831; r.x.dx=FP_OFF(b); s.ds=FP_SEG(b); intdosx(&r,&r,&s); printf("49: %s date %d; ",r.x.cflag?"no":"yes",b[0]);
   r.x.ax=0x3801; r.x.dx=FP_OFF(b); s.ds=FP_SEG(b); intdosx(&r,&r,&s); printf("1: %s date %d; ",r.x.cflag?"no":"yes",b[0]);
   segread(&s); s.es=FP_SEG(b); r.x.ax=0x6501; r.x.bx=r.x.dx=0xffff; r.x.cx=41; r.x.di=FP_OFF(b); intdosx(&r,&r,&s); printf("65: country %u cp %u; ",*(int*)(b+3),*(int*)(b+5));
   r.x.ax=0x6602; r.x.bx=437; r.x.dx=437; intdos(&r,&r); printf("set 437: %s\n",r.x.cflag?"no":"ok"); }
 for(d=1;d<=26;d++){ 
  r.x.ax=0x4409; r.h.bl=d; intdos(&r,&r); if(r.x.cflag) continue;
  printf("%c: remote %04x ",'@'+d,r.x.dx);
  r.x.ax=0x4408; r.h.bl=d; intdos(&r,&r); printf("remov %d/%d ",r.x.ax,r.x.cflag);
  t=*tk; r.h.ah=0x36; r.h.dl=d; intdos(&r,&r); printf("(%lu ticks) ",*tk-t); printf("space %u %u %u %u ",r.x.ax,r.x.bx,r.x.cx,r.x.dx);
  r.h.ah=0x1c; r.h.dl=d; segread(&s); intdosx(&r,&r,&s); printf("1C %02x ",r.h.al);
  segread(&s); r.h.ah=0x32; r.h.dl=d; intdosx(&r,&r,&s); printf("DPB %02x ",r.h.al);
  files=dirs=0; maxd=0; t=*tk; sprintf(p,"%c:\\",'@'+d); walk(3,0);
  printf("files %lu dirs %lu depth %d, %lu ticks\n",files,dirs,maxd,*tk-t);
  _dos_getdrive(&od); _dos_setdrive(d,&nd); _dos_getdrive(&xx); if(xx!=d){ printf("  can't select\n"); continue; }
  files=dirs=0; maxd=0; chdir("\\"); cwalk(0); chdir("\\"); printf("   by CD: files %lu dirs %lu depth %d; last drive %u\n",files,dirs,maxd,nd); _dos_setdrive(od,&nd); }
 printf("SCAN DONE\n"); return 0; }
