from PIL import Image, ImageDraw, ImageFont
import os
W,H=1920,1080
font_paths={
 'ui':'/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf',
 'uib':'/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf',
 'mono':'/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf',
 'monob':'/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf',
}
fonts={}
for k,p in font_paths.items():
 if os.path.exists(p): fonts[k]={s:ImageFont.truetype(p,s) for s in [13,14,15,16,17,18,20,22,24,28,34]}
# background UI palette (dark editor)
BG=(24,28,38); BAR=(33,38,52); SIDE=(29,34,47); EDIT=(17,20,29); PANEL=(26,31,43)
LBG=(38,44,60); EDGE=(57,66,88); TXT=(206,214,232); MUTE=(116,127,150)
ACC=(74,159,255); GRN=(90,204,145); YEL=(238,197,100); PUR=(190,130,255); RED=(245,110,120); CY=(80,200,225); ORG=(245,155,90)
lines=[
 'def decode_frame(base, bitstream, frame_idx):',
 '# temporal + sparse residual enhancement',
 '    pred = upscale(base, kernel="cubic_pa")',
 '    if temporal and frame_idx > 0:',
 '        pred += mc_predict(prev_residual, mvs)',
 '    residual = entropy_decode(bitstream, pred)',
 '    recon = clamp(pred + residual, 0, 255)',
 '    return recon',
 '',
 'class Viewer(Window):',
 '    def on_frame(self, yuv, pts):',
 '        self.present(yuv, pts, sync=True)',
 '        self.stats.update(fps=50, ms=4.3)',
]
colors=[PUR,GRN,YEL,RED,CY,ACC,ORG,PUR,GRN,TXT,YEL,TXT]
# build static base image with dynamic parts later
def make_frame(t):
 im=Image.new('RGB',(W,H),BG); d=ImageDraw.Draw(im)
 # top menu bar
 d.rectangle([0,0,W,56],fill=BAR)
 d.rectangle([0,55,W,56],fill=EDGE)
 d.rounded_rectangle([18,12,46,44],radius=7,fill=ACC)
 d.text((58,15),"LionRemote Studio",font=fonts['uib'][22],fill=TXT)
 for i,m in enumerate(["File","Edit","View","Run","Help"]):
  d.text((330+i*92,17),m,font=fonts['ui'][18],fill=MUTE if i!=2 else TXT)
 d.rounded_rectangle([W-116,12,W-18,44],radius=8,fill=ACC)
 d.text((W-102,18),"Live 50",font=fonts['uib'][16],fill=(255,255,255))
 # sidebar
 d.rectangle([0,56,330,H-34],fill=SIDE); d.line([330,56,330,H-34],fill=EDGE)
 d.text((18,74),"EXPLORER",font=fonts['uib'][14],fill=MUTE)
 tree=["src","  core","    lcevc.blood","    color.blood","    motion.blood","  viewer","    window.blood","    present.blood","  benchmarks","README.md","package.blood"]
 for i,item in enumerate(tree):
  y=104+i*30
  if i==2: d.rectangle([0,y-3,330,y+25],fill=LBG); d.rectangle([0,y-3,3,y+25],fill=ACC)
  col=TXT if i==2 else (MUTE if item.startswith('  ') else TXT)
  d.text((20, y), item, font=fonts['mono'][16], fill=col)
 # editor panel
 ex0,ey0,ex1,ey1=330,56,W-430,H-34
 d.rectangle([ex0,ey0,ex1,ey1],fill=EDIT)
 # tab bar
 d.rectangle([ex0,56,ex1,92],fill=BAR); d.rectangle([ex0,92,ex1,93],fill=EDGE)
 d.rectangle([ex0,56,ex0+210,92],fill=EDIT)
 d.text((ex0+18,62),"lcevc_fast.blood",font=fonts['mono'][16],fill=TXT)
 d.ellipse([ex0+190,67,ex0+202,79],fill=YEL)
 scroll=(t*7)%180
 line_h=28
 for i,code in enumerate(lines):
  y=106+i*line_h-scroll+40
  if y< 98 or y> H-50: continue
  d.text((ex0+16,y+4),f"{i+1:3d}",font=fonts['mono'][14],fill=(74,84,105))
  if False: pass
  else:
   # simple token coloring
   toks=code.split(' ')
   x=ex0+62
   for j,tok in enumerate(toks):
    c=TXT
    if tok in ['def','class','return','if','self']: c=PUR
    elif tok.startswith('#'): c=(98,114,130)
    elif '"' in tok: c=ORG
    elif '(' in tok or ')' in tok: c=YEL
    elif any(ch.isdigit() for ch in tok): c=ORG
    d.text((x,y),tok,font=fonts['mono'][18],fill=c)
    x+=d.textlength(tok+" ",font=fonts['mono'][18])
 # active cursor
 cy=(106+((t*2)%len(lines))*line_h-scroll+40)
 if 100<cy<H-55:
  cx=ex0+62+14*18+3
  if (t//2)%2==0: d.rectangle([cx,cy,cx+2,cy+22],fill=ACC)
 # selection highlight
 sy=106+4*line_h-scroll+40
 if 100<sy<H-55: d.rectangle([ex0+50,sy-2,ex0+620,sy+line_h-4],fill=(38,64,108))
 # right panel chat
 rx0=W-430
 d.rectangle([rx0,56,W,H-34],fill=PANEL); d.line([rx0,56,rx0,H-34],fill=EDGE)
 d.text((rx0+20,74),"TEAM CHAT",font=fonts['uib'][14],fill=MUTE)
 msgs=[("Ana",ACC,"Decoder is at 2.6 ms/frame on 1080p"),("Leo",GRN,"UI text looks crisp at 4 Mbps"),("You",PUR,"Pushing luma RDO + sparse residual"),("Ana",ACC,"Chromium color bars need chroma check")]
 for i,(who,col,msg) in enumerate(msgs):
  y=110+i*180
  d.ellipse([rx0+20,y,rx0+58,y+38],fill=col)
  d.text((rx0+72,y-2),who,font=fonts['uib'][17],fill=TXT)
  d.rounded_rectangle([rx0+70,y+24,W-20,y+92],radius=12,fill=(38,45,62))
  # wrap msg into 2 lines
  d.text((rx0+84,y+36),msg[:30],font=fonts['ui'][16],fill=TXT)
  d.text((rx0+84,y+60),msg[30:],font=fonts['ui'][16],fill=TXT)
 # typing input box
 typed="recon = decode_frame(base, bs, idx)"
 nshow=min(len(typed), 5+t*2)
 d.rounded_rectangle([rx0+18,H-120,W-18,H-52],radius=12,fill=(37,44,60),outline=EDGE,width=2)
 d.text((rx0+34,H-100),typed[:nshow],font=fonts['mono'][17],fill=TXT)
 if (t//2)%2==0:
  tw=d.textlength(typed[:nshow],font=fonts['mono'][17])
  d.rectangle([rx0+34+tw+2,H-102,rx0+36+tw+2,H-78],fill=ACC)
 # bottom status bar
 d.rectangle([0,H-34,W,H],fill=ACC); d.rectangle([0,H-34,W,H-33],fill=EDGE)
 d.text((18,H-27),"main*  Blood  ·  experimental_tests",font=fonts['ui'][15],fill=(245,248,255))
 d.text((W-360,H-27),"1080p50  ·  AV2/LCEVC-style",font=fonts['ui'][15],fill=(245,248,255))
 # floating toast
 tx=W-700+t*12
 d.rounded_rectangle([tx,110,tx+330,178],radius=14,fill=(48,58,84),outline=ACC,width=2)
 d.ellipse([tx+18,130,tx+38,150],fill=GRN)
 d.text((tx+52,124),"Enhancement decoded · 2.8 ms",font=fonts['ui'][17],fill=TXT)
 d.text((tx+52,148),"quality 35.4 dB · 11.2 Mbps",font=fonts['ui'][14],fill=MUTE)
 # moving cursor pointer
 px=1100+int(120*t/9); py=640+int(80*t/9)
 d.polygon([(px,py),(px+4,py+28),(px+12,py+18),(px+22,py+20)],fill=(250,250,250),outline=(20,20,20))
 return im
os.makedirs('/tmp/ui',exist_ok=True)
for t in range(10):
 im=make_frame(t)
 im.save(f'/tmp/ui/f{t:02d}.png')
 im.tobytes()
 with open('/tmp/ui/ui_rgb10.rgb','ab') as f: f.write(im.tobytes())
