"""Compare the prepared header sampler to the real original sampler."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[2]
s=(root/'port/src/port_ppu.c').read_text(encoding='utf8')
def function(name):
 a=s.rfind('\n',0,s.index(name+'('))+1;b=s.index('{',a);i=b+1;depth=1
 while depth:depth+=(s[i]=='{')-(s[i]=='}');i+=1
 return s[a:i]
a=s.index('typedef struct HeaderSamplerPiece');b=s.index('static int HeaderSamplerInit',a)
types=s[a:b]
program=r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
typedef struct ObjTiles {struct ObjTiles *self;int allocated,index;} ObjTiles;
typedef struct ObjPalette {struct ObjPalette *self;int index;} ObjPalette;
static const int sObjSize[3][4][2]={{{8,8},{16,16},{32,32},{64,64}},{{16,8},{32,8},{32,16},{64,32}},{{8,16},{8,32},{16,32},{32,64}}};
static uint16_t display=0x1000;
#define IO16(x) (display)
static int ObjColor(uint16_t a0,uint16_t a2,int x,int y,int w,int map){
 unsigned v=(a0*13u+a2*31u+x*7u+y*11u+w*19u+map*23u);return (v%7==0)?-1:(int)(v&32767);
}
''' + function('MenuSpriteColor') + types + function('HeaderSamplerInit') + function('HeaderSamplerColor') + r'''
enum { HEADER_SEARCH_WIDTH = 96 };
''' + function('HeaderSamplerRow') + function('HeaderSamplerPick') + r'''
static int ReferencePick(const HeaderSampler* sampler) {
 int pick=0,best=1<<30;
 for(int x=0;x<96;x+=2) {
  int opaque=0,changes=0;
  for(int col=x;col<x+2;col++) {
   int prev=-3;
   for(int y=sampler->top;y<sampler->bottom && y<32;y++) {
    int color=HeaderSamplerColor(sampler,y,col);
    opaque+=color>=0;
    changes+=y>sampler->top && color!=prev;
    prev=color;
   }
  }
  int score=changes-64*opaque;
  if(opaque && score<best) { best=score;pick=x; }
 }
 return pick;
}

int main(void){
 clock_t reference=0,candidate=0;
 uint32_t seed=0x21ab43;uint16_t frame[385];ObjTiles t={0};ObjPalette p={0};t.self=&t;p.self=&p;
 for(int sample=0;sample<2500;sample++){
  seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;int n=seed%7;frame[0]=n;
  for(int i=0;i<n;i++){
   seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;frame[1+3*i]=(seed&255)|((seed>>8&3)<<14)|((seed>>10&1)<<13);
   seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;frame[2+3*i]=(seed&511)|((seed>>9&3)<<14)|((seed>>11&3)<<12);
   seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;frame[3+3*i]=seed&0xf3ff;
  }
  t.index=(seed>>8)&1023;t.allocated=seed&1;p.index=(seed>>16)&15;display=(seed&2)?0x1040:0x1000;
  int top=32767,bottom=-32767;HeaderSampler sampler;
  int old=MenuSpriteColor(frame,&t,&p,0,0,&top,&bottom);
  if(!HeaderSamplerInit(&sampler,frame,&t,&p)||old==-2||sampler.top!=top||sampler.bottom!=bottom)return 1;
  for(int y=-16;y<32;y++) {
   int16_t row[96];
   HeaderSamplerRow(&sampler,y,row);
   for(int x=0;x<96;x++){
    old=MenuSpriteColor(frame,&t,&p,y,x,0,0);
    if(old!=HeaderSamplerColor(&sampler,y,x)||old!=row[x]){fprintf(stderr,"sample %d x %d y %d\n",sample,x,y);return 2;}
   }
  }
  clock_t start=clock();
  const int ref=ReferencePick(&sampler);
  reference+=clock()-start;
  start=clock();
  const int got=HeaderSamplerPick(&sampler);
  candidate+=clock()-start;
  if(ref!=got)return 4;
 }
 t.self=0;HeaderSampler sampler;if(HeaderSamplerInit(&sampler,frame,&t,&p))return 3;
 printf("PASS: 11.5 million exact positions, 2500 matching bands. Sampling: %.2f ms -> %.2f ms\n",
        1000.*reference/CLOCKS_PER_SEC,1000.*candidate/CLOCKS_PER_SEC);
 return 0;
}
'''
base=next(p for p in root.parents if (p/'toolchain').is_dir());cc=next((base/'toolchain').glob('llvm-mingw-*/bin/x86_64-w64-mingw32-clang.exe'))
with tempfile.TemporaryDirectory(prefix='menu-header-sampler-') as d:
 p=Path(d);(p/'test.c').write_text(program);subprocess.run([str(cc),'-O2','-std=gnu11',str(p/'test.c'),'-o',str(p/'test.exe')],check=True);subprocess.run([str(p/'test.exe')],check=True)
