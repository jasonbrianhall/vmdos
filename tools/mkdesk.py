#!/usr/bin/env python3
"""Build dos/desk/art.h: the desktop's palette, fonts and icons. Only needed to
regenerate the checked-in header (Pillow, Liberation Sans: SIL OFL).
Usage: tools/mkdesk.py > dos/desk/art.h   (tools/mkdesk.py sheet.png: a picture of the icons)"""
import sys
from PIL import Image, ImageDraw, ImageFont
F = "/usr/share/fonts/truetype/liberation/LiberationSans-%s.ttf"

# ---- palette: 0-15 the interface's, 16-31 and 32-47 title bars, 48-197 a 5x6x5 cube, 198-229 the desktop's shades
ui = [(0,0,0),(255,255,255),(192,192,192),(128,128,128),(64,64,64),(223,223,223),(0,0,128),(16,132,208),
      (0,128,128),(255,255,225),(200,0,0),(255,220,0),(0,140,0),(0,0,255),(181,181,181),(232,232,232)]
mix = lambda a,b,i,n: tuple(a[k] + (b[k]-a[k])*i//(n-1) for k in range(3))
pal = ui + [mix((0,0,128),(16,132,208),i,16) for i in range(16)] + [mix((112,112,112),(184,184,184),i,16) for i in range(16)]
pal += [(r*255//4, g*255//5, b*255//4) for r in range(5) for g in range(6) for b in range(5)]
pal += [(0,128,128)]*32 + [(0,0,0)]*(256-len(pal)-32)

# ---- icons, 32x32
K=(0,0,0); W=(255,255,255); G=(192,192,192); D=(128,128,128); Y=(255,204,51); O=(191,102,0); N=(0,0,128); B=(0,102,255); R=(204,0,0); C=(0,204,255); L=(0,153,63); P=(191,102,255); S=(255,204,191)
icons = {}
def icon(f):
    im = Image.new("RGBA",(32,32),(0,0,0,0)); f(ImageDraw.Draw(im)); icons[f.__name__] = im; return f
def poly(d,p,fill,o=K): d.polygon(p,fill=fill,outline=o)
def box(d,p,fill,o=K): d.rectangle(p,fill=fill,outline=o)
def ell(d,p,fill,o=K): d.ellipse(p,fill=fill,outline=o)
@icon
def FOLDER(d):
    poly(d,[(2,7),(4,5),(12,5),(14,8),(28,8),(28,26),(2,26)],Y); d.line([(3,10),(27,10)],fill=W); d.line([(27,11),(27,25)],fill=O); d.line([(3,25),(27,25)],fill=O)
@icon
def PROGRAM(d):
    box(d,(3,5,28,26),W); box(d,(3,5,28,10),N); box(d,(23,7,26,8),G,G); box(d,(6,13,14,19),C); box(d,(17,13,25,14),D,D); box(d,(17,17,25,18),D,D); box(d,(6,22,25,23),D,D)
@icon
def PROMPT(d):
    box(d,(2,5,29,26),G); box(d,(4,10,27,24),K); d.line([(4,7),(20,7)],fill=N); d.line([(4,8),(20,8)],fill=N)
    d.line([(7,13),(10,16),(7,19)],fill=W); d.line([(8,13),(11,16),(8,19)],fill=W); d.line([(13,20),(18,20)],fill=W); d.line([(13,21),(18,21)],fill=W)
@icon
def TEXT(d):
    poly(d,[(6,2),(20,2),(26,8),(26,29),(6,29)],W); poly(d,[(20,2),(20,8),(26,8)],G)
    for y in (11,14,17,20,23): d.line([(9,y),(23 if y!=23 else 17,y)],fill=B)
@icon
def GAMES(d):
    ell(d,(2,9,15,26),D); ell(d,(16,9,29,26),D); box(d,(8,9,23,20),D,D); d.line([(8,9),(23,9)],fill=K); d.line([(9,20),(22,20)],fill=K); d.line([(8,10),(23,10)],fill=G)
    box(d,(8,12,9,17),W,W); box(d,(6,14,11,15),W,W); ell(d,(20,11,22,13),R,R); ell(d,(24,13,26,15),Y,Y); ell(d,(20,15,22,17),L,L); d.line([(16,9),(16,5),(21,3)],fill=K)
@icon
def DRIVE(d):
    poly(d,[(6,11),(25,11),(29,17),(2,17)],(230,230,230)); box(d,(2,17,29,25),G); d.line([(5,20),(18,20)],fill=K); d.line([(5,21),(18,21)],fill=W); box(d,(23,20,26,21),(0,255,0),(0,255,0))
@icon
def CD(d):
    ell(d,(2,2,29,29),(223,223,223)); d.pieslice((4,4,27,27),200,240,fill=C); d.pieslice((4,4,27,27),20,60,fill=P); d.pieslice((4,4,27,27),240,265,fill=Y); d.pieslice((4,4,27,27),60,85,fill=S); ell(d,(11,11,20,20),W); ell(d,(14,14,17,17),D)
@icon
def SETTINGS(d):
    import math
    for a in range(0,360,45):
        x,y=16+12*math.cos(math.radians(a)),16+12*math.sin(math.radians(a)); box(d,(x-3,y-3,x+2,y+2),G)
    ell(d,(5,5,26,26),G); d.arc((7,7,24,24),150,300,fill=W); ell(d,(11,11,20,20),D); ell(d,(13,13,18,18),B)
@icon
def COMPUTER(d):
    box(d,(5,3,26,20),G); box(d,(8,6,23,17),(0,128,128)); d.line([(9,7),(14,7)],fill=C); box(d,(12,21,19,22),D); box(d,(2,23,29,29),G); d.line([(4,26),(14,26)],fill=D); box(d,(22,25,26,26),(0,255,0),(0,255,0))
@icon
def POWER(d):
    ell(d,(3,3,28,28),R); d.arc((9,9,22,22),300,240,fill=W,width=2); box(d,(15,7,16,15),W,W)
@icon
def FILE(d):
    poly(d,[(6,2),(20,2),(26,8),(26,29),(6,29)],W); poly(d,[(20,2),(20,8),(26,8)],G)
@icon
def SWORD(d):
    poly(d,[(26,2),(29,2),(29,5),(14,20),(11,17)],(223,223,223)); d.line([(27,4),(13,18)],fill=W); d.line([(8,16),(15,23)],fill=O,width=3); d.line([(10,21),(4,27)],fill=(128,51,0),width=3); ell(d,(2,26,6,30),Y)
@icon
def ROCKET(d):
    poly(d,[(16,1),(21,8),(21,21),(11,21),(11,8)],W); poly(d,[(16,1),(20,7),(12,7)],R); ell(d,(13,10,18,15),C); poly(d,[(11,15),(6,23),(11,21)],R); poly(d,[(21,15),(26,23),(21,21)],R); poly(d,[(13,22),(19,22),(16,30)],Y,O)
@icon
def CAR(d):
    poly(d,[(2,19),(6,17),(10,11),(20,11),(25,17),(30,19),(30,24),(2,24)],R); poly(d,[(9,16),(12,13),(15,13),(15,16)],C); poly(d,[(17,13),(20,13),(23,16),(17,16)],C)
    for x in (5,21): ell(d,(x,20,x+7,27),K); ell(d,(x+2,22,x+5,25),G)
@icon
def CASTLE(d):
    box(d,(8,12,23,28),G); 
    for x in (3,21): box(d,(x,9,x+7,28),(223,223,223)); [box(d,(x+k,6,x+k+1,9),G) for k in (0,3,6)]
    [box(d,(k,10,k+1,12),G) for k in (12,16,19)]; box(d,(13,20,18,28),(128,51,0)); box(d,(6,14,7,17),K); box(d,(24,14,25,17),K); d.line([(16,2),(16,10)],fill=K); poly(d,[(16,2),(22,4),(16,6)],R)
@icon
def FLAG(d):
    d.line([(7,3),(7,29)],fill=K,width=2); poly(d,[(8,4),(16,6),(26,4),(26,16),(16,18),(8,16)],B); poly(d,[(15,8),(17,8),(18,12),(16,14),(14,12)],Y); box(d,(3,28,12,29),L)
@icon
def SKULL(d):
    ell(d,(4,2,27,23),W); box(d,(10,19,21,28),W); box(d,(11,18,20,22),W,W); ell(d,(8,10,13,16),K); ell(d,(18,10,23,16),K); poly(d,[(15,17),(16,17),(17,19),(14,19)],K); [d.line([(x,23),(x,28)],fill=K) for x in (13,16,18)]
@icon
def DICE(d):
    poly(d,[(16,2),(28,8),(16,14),(4,8)],W); poly(d,[(4,8),(16,14),(16,29),(4,22)],(223,223,223)); poly(d,[(28,8),(16,14),(16,29),(28,22)],D); ell(d,(14,6,17,9),R); [ell(d,(x,y,x+2,y+3),K) for x,y in ((6,13),(12,22),(9,17))]; [ell(d,(x,y,x+2,y+3),K) for x,y in ((19,16),(24,19))]
@icon
def GEM(d):
    poly(d,[(9,5),(22,5),(29,13),(16,28),(2,13)],C); poly(d,[(9,5),(11,13),(2,13)],W); poly(d,[(22,5),(20,13),(29,13)],B); poly(d,[(11,13),(20,13),(16,28)],(127,255,255)); d.line([(9,5),(11,13),(16,5),(20,13),(22,5)],fill=K)
@icon
def PLANE(d):
    poly(d,[(15,2),(17,2),(18,11),(30,19),(30,22),(18,18),(18,25),(22,28),(22,30),(10,30),(10,28),(14,25),(14,18),(2,22),(2,19),(14,11)],(223,223,223)); d.line([(16,4),(16,26)],fill=B)
@icon
def BALL(d):
    ell(d,(3,3,28,28),W); poly(d,[(16,10),(21,14),(19,20),(13,20),(11,14)],K); [d.line(l,fill=K) for l in ([(16,10),(16,3)],[(21,14),(28,12)],[(19,20),(23,26)],[(13,20),(9,26)],[(11,14),(4,12)])]
@icon
def WIZARD(d):
    poly(d,[(17,1),(26,20),(6,20)],P); poly(d,[(2,20),(29,20),(25,24),(7,24)],(127,51,191)); [poly(d,[(x,y-2),(x+2,y),(x,y+2),(x-2,y)],Y,Y) for x,y in ((15,14),(20,17),(17,8))]; poly(d,[(9,25),(22,25),(16,31)],W)
@icon
def RUN(d):
    box(d,(3,5,28,26),W); box(d,(3,5,28,10),N); poly(d,[(11,13),(22,18),(11,23)],L)
@icon
def HELP(d):
    ell(d,(3,2,28,24),(255,255,225)); poly(d,[(9,21),(7,29),(16,23)],(255,255,225),(255,255,225)); d.line([(9,22),(7,29),(16,23)],fill=K); f=ImageFont.truetype(F%"Bold",19); d.fontmode="1"; d.text((10,3),"?",font=f,fill=B)
@icon
def GLOBE(d):
    ell(d,(3,3,28,28),B); poly(d,[(8,8),(14,6),(17,10),(12,14),(12,19),(8,16)],L,L); poly(d,[(19,14),(25,13),(25,19),(20,24),(18,19)],L,L); d.arc((3,3,28,28),0,360,fill=K); d.arc((6,5,25,26),190,260,fill=W)
@icon
def EDIT(d):
    poly(d,[(4,4),(18,4),(23,9),(23,29),(4,29)],W); [d.line([(7,y),(19,y)],fill=B) for y in (12,15,18,21)]; poly(d,[(26,5),(30,9),(18,22),(13,24),(14,18)],Y); poly(d,[(13,24),(14,21),(16,23)],K); d.line([(25,7),(28,10)],fill=R,width=2)
@icon
def BASIC(d):
    box(d,(3,3,28,28),N); f=ImageFont.truetype(F%"Bold",11); d.fontmode="1"; d.text((6,5),"10",font=f,fill=W); d.text((6,15),"GO",font=f,fill=Y)
@icon
def MINE(d):
    [d.line(l,fill=K,width=2) for l in ([(16,2),(16,29)],[(2,16),(29,16)],[(6,6),(26,26)],[(26,6),(6,26)])]; ell(d,(7,7,24,24),(64,64,64)); ell(d,(11,10,15,14),W,W)
@icon
def LOGO(d):                                        # vmdos's desktop: a monitor and a prompt
    box(d,(1,3,30,24),(64,64,64)); box(d,(4,6,27,21),(0,51,127)); d.line([(8,9),(12,13),(8,17)],fill=C,width=2); d.line([(15,18),(22,18)],fill=Y,width=2); box(d,(10,25,21,28),D)
@icon
def SPEAKER(d):
    poly(d,[(3,12),(9,12),(17,4),(17,27),(9,20),(3,20)],Y); [d.arc((14-k,16-k,18+k,16+k),300,60,fill=K,width=2) for k in (6,10)]
@icon
def WARN(d):
    poly(d,[(16,2),(30,28),(2,28)],Y); box(d,(15,10,17,20),K); box(d,(15,23,17,25),K)

cube = {48+i: pal[48+i] for i in range(150)}; cube.update({i: ui[i] for i in range(16) if i!=8})
def near(c): return min(cube, key=lambda i: sum((a-b)**2 for a,b in zip(cube[i],c)))
def quant(im):
    cache={}; o=[]
    for r,g,b,a in im.get_flattened_data() if hasattr(im,"get_flattened_data") else im.getdata():
        o.append(255 if a<128 else cache.setdefault((r,g,b), near((r,g,b))))
    return o
def small(im):
    p=im.convert("RGBa").resize((16,16),Image.BOX).convert("RGBA"); return p

def font(face,size):
    f=ImageFont.truetype(F%face,size); w=[]; rows=[]; asc=size
    for c in range(32,256):                         # code page 437
        ch=bytes([c]).decode('cp437') if c!=127 else ' '; a=max(1,round(f.getlength(ch))); im=Image.new("1",(24,16),0); d=ImageDraw.Draw(im); d.fontmode="1"; d.text((1,asc),ch,font=f,fill=1,anchor="ls")
        px=im.load(); bb=im.getbbox(); w.append(max(a, bb[2]-1 if bb else 0))
        rows.append([sum(px[x+1,y]<<(15-x) for x in range(16)) for y in range(14)])
    return w,rows

if len(sys.argv)>1:
    n=len(icons); sh=Image.new("RGB",(8*80,((n+7)//8)*50),(0,128,128))
    for i,(k,im) in enumerate(icons.items()): sh.paste(im,(i%8*80+4,i//8*50+4),im); s=small(im); sh.paste(s,(i%8*80+44,i//8*50+12),s)
    sh.resize((sh.width*2,sh.height*2),0).save(sys.argv[1]); sys.exit()
out=["/* Generated by tools/mkdesk.py: palette, fonts (Liberation Sans, SIL OFL), icons. */"]
arr=lambda v: ",".join(map(str,v))
out.append("static const unsigned char art_pal[768]={%s};"%arr(c for p in pal for c in p))
for n,face in (("reg","Regular"),("bold","Bold")):
    w,rows=font(face,11)
    out.append("static const unsigned char %s_w[224]={%s};"%(n,arr(w))); out.append("static const unsigned short %s_g[224][14]={%s};"%(n,",".join("{%s}"%arr(r) for r in rows)))
out.append("enum {%s,NICONS};"%",".join("I_"+k for k in icons))
for n,fn in (("icon32",lambda i:i),("icon16",small)):
    out.append("static const unsigned char %s[][%d]={\n%s};"%(n,1024 if n=="icon32" else 256,",\n".join("{%s}"%arr(quant(fn(i))) for i in icons.values())))
print("\n".join(out))
