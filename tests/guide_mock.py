# Mirrors draw_guide()'s coordinates to check the layout (fonts differ from the Vita's).
from PIL import Image, ImageDraw, ImageFont
W,H=960,544
im=Image.new('RGB',(W,H),(12,20,44)); d=ImageDraw.Draw(im)
try: F=lambda s: ImageFont.truetype('/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf',s)
except: F=lambda s: ImageFont.load_default()
f16,f18,f20=F(15),F(17),F(19)
HEADER=(22,42,96); COLBG=(150,182,220); COLTX=(16,26,52); SEL=(255,236,140); Y=(255,204,0); TX=(236,238,245); DIM=(150,158,182); RED=(235,60,60)
cols=[(30,56,118),(24,112,62),(92,42,132),(20,98,112),(124,38,48),(70,70,140)]
def t(x,y,s,c,f=f16): d.text((x,y-f.size),s,fill=c,font=f)
pw,ph=360,203; px=W-pw
d.rectangle([0,0,px-3,204],fill=HEADER); d.rectangle([px,0,W,ph],fill=(60,60,60)); t(px+120,110,"(live video)",TX,f18)
t(16,28,"SLAMVISION LISTINGS",Y); t(px-90,28,"2:52p",TX); d.rectangle([12,38,px-14,39],fill=(60,90,160))
t(16,70,"Shadow WX & Winger vs. Ryuji Yamakawa...",Y,f20); t(px-120,70,"25 YR-1999",TX,f18)
t(16,100,"3:30-4:02p",TX); d.rectangle([28+92,82,28+92+74,106],fill=RED); t(34+92,100,"ON NOW",TX,F(13))
t(16,132,"Nov 8, 1999",TX); t(16,162,"Wrestling in 1999",DIM); t(16,190,"eras",DIM,F(13))
d.rectangle([0,206,W,240],fill=HEADER); t(16,230,"Today",TX)
GX=152; GW=W-GX-2
for k,s in enumerate(["3:30p","4:00p","4:30p"]):
    x=GX+k*(GW//3); d.rectangle([x,212,x+1,234],fill=(90,120,190)); t(x+12,230,s,TX)
d.rectangle([W-18,216,W-6,230],fill=TX)
rows=[("24 YR-1998",[(0,40,"Austin vs. Rock..."),(40,95,"Nitro 6/22")]),("25 YR-1999",[(-5,32,"Shadow WX & Winger vs..."),(32,52,"Muta vs. Nita"),(52,95,"Kobashi vs. Awesome")]),
      ("26 NJPW",[(-20,15,"G1"),(15,70,"Wrestle Kingdom..."),(70,95,"BOSJ")]),("27 WCW",[(0,95,"Clash of the Champions")]),("28 WWF",[(-10,25,"Raw"),(25,60,"Heat"),(60,95,"Superstars")]),("29 AJPW",[(5,50,"Carnival"),(50,95,"Giant Baba Memorial")])]
for i,(lab,sl) in enumerate(rows):
    y=242+i*46; d.rectangle([0,y,149,y+43],fill=Y if i==1 else COLBG); t(10,y+29,lab,COLTX)
    for j,(a,b,title) in enumerate(sl):
        a=max(a,0); b=min(b,90); x0=GX+int(a/90*GW); x1=GX+int(b/90*GW); sel=(i==1 and j==0)
        d.rectangle([x0,y,x1-3,y+43],fill=SEL if sel else cols[(i*2)%6]); t(x0+8,y+29,title[:max(0,(x1-x0-16)//9)],COLTX if sel else TX)
nx=GX+int(22/90*GW); d.rectangle([nx,242,nx+1,242+6*46],fill=RED)
t(16,H-8,"D-PAD: move   L/R: page   X: watch channel   O / SELECT: close   (yellow = channel you're on)",DIM,F(12))
im.save('/tmp/guide_mock.png')
