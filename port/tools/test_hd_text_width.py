"""A panel's plate and underline must hold the HD letters, which are wider than the pixel font."""
from pathlib import Path
import subprocess, tempfile

ROOT = Path(__file__).resolve().parents[2]
source = (ROOT/'port/src/port_ui.c').read_text(encoding='utf-8')

def function(signature):
    start=source.index(signature); end=source.index('{',start)+1; depth=1
    while depth:
        depth+=(source[end]=='{')-(source[end]=='}');end+=1
    return source[start:end]+'\n'

unit=r'''#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#define SDL_max(a,b) ((a)>(b)?(a):(b))
#define SDL_ceilf ceilf
#define UI_ICON 0x2000000
typedef struct SDL_Renderer SDL_Renderer;
static uint32_t canvas, other, *sFb, *sHdUiFrame;
static SDL_Renderer* sHdUiRenderer;
static float sHdUiScale, hdPixels;
static int NextChar(const char** s){return (unsigned char)*(*s)++;}
static int GlyphWidth(int c){(void)c;return 6;}
float PortHdTextUiAdvance(SDL_Renderer* r,int c,float s){(void)r;(void)c;return hdPixels*s;}
int PortHdTextUiInk(SDL_Renderer* r,int c,float s,int* l){(void)r;(void)c;*l=0;return (int)((hdPixels-1)*s);}
'''
unit+=function('static float CodeAdvance(')+function('static int HdLetters(')+function('static int StretchWidth(')+function('static int TextWidth(')+function('int PortUiTextWidth(')
unit+=r'''
int main(void){
 const char* t="OPCIONES";
 sFb=&canvas;hdPixels=7;
 assert(TextWidth(t)==48);                 /* no HD canvas: the pixel font's */
 sHdUiFrame=&canvas;assert(TextWidth(t)==48); /* nothing drawn yet */
 sHdUiRenderer=(SDL_Renderer*)1;
 for(sHdUiScale=2;sHdUiScale<=8;sHdUiScale*=2){
  assert(TextWidth(t)==56);                /* wider HD letters */
  hdPixels=5;assert(TextWidth(t)==48);hdPixels=7; /* never narrower than the box */
  assert(PortUiTextWidth(t)==48);
 }
 sHdUiScale=2;sFb=&other;assert(TextWidth(t)==48); /* another layer keeps its own */
 puts("PASS HD text width: wider letters widen the plate, pixel layers unchanged");
 return 0;
}'''
with tempfile.TemporaryDirectory() as d:
    path=Path(d);(path/'w.c').write_text(unit,encoding='utf-8')
    cc=ROOT.parent/'toolchain/llvm-mingw-20261006-ucrt-x86_64/bin/clang.exe'
    subprocess.run([str(cc),str(path/'w.c'),'-o',str(path/'w.exe')],check=True)
    subprocess.run([str(path/'w.exe')],check=True)
