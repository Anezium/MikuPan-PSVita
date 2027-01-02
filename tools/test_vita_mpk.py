"""Walk actual actor sub-object code against the original MPK lookup."""
from pathlib import Path
import tempfile
import subprocess
import os
import shlex
from test_vita_photo_fade import function

root = Path(__file__).resolve().parents[1]
motion = root / 'src/graphics/motion'
work = (motion/'mdlwork.cpp').read_text(encoding='utf-8')
header = (motion/'motion.h').read_text(encoding='utf-8')
original = function((motion/'motion.cpp').read_text(encoding='utf-8'), 'GetFileInPak')
source = """
#include <cassert>
#include <cstring>
#include <cstdio>
#include <initializer_list>
using u_int=unsigned;
using u_char=unsigned char;
using HeaderSection=unsigned;
using SgCOORDUNIT=unsigned;
using sceVu0FVECTOR=float[4];
static unsigned seen, mask, pack[512];
static unsigned calls;
#define __vita__ 1
#define MIKUPAN_SKIP_MPK_CURSOR 32768
#define MikuPan_VitaFinderSkipMask mask
void *MikuPan_GetHostAddress(unsigned) {return nullptr;}
void MikuPan_PerfRecordDrawGirlSubObj(unsigned){}
void MikuPan_PerfRecordDrawGirlSubObjItem(int){}
void GetVF2Register(float*){}
void SetVF2Register(float*){}
void ManmdlSetAlpha(void*,u_char){}
void ManTexflush(){}
struct MikuPan_DrawSourceState{int kind, detail0, detail1;};
void MikuPan_DrawSourceGetCurrent(MikuPan_DrawSourceState *s){*s={};}
int MikuPan_DrawSourcePush(int,int,int){return 0;}
void MikuPan_DrawSourcePop(int){}
""" + original + """
void SortUnitRefCoordKind(HeaderSection *obj, SgCOORDUNIT *, int){
    assert(obj==GetFileInPak(pack,++seen));
}
void *counted(void *p,int i){++calls;return GetFileInPak(p,i);}
#define GetFileInPak counted
"""
if 'struct MpkCursor' in header:
    start=header.index('struct MpkCursor')
    source+=header[start:header.index('\n};',start)+3]
prep = function((root/'src/graphics/graph3d/gra3d.cpp').read_text(encoding='utf-8'), 'Gra3dEnemyPrepWeightedSkin')
assert "calloc" not in prep and "malloc" not in prep
source+="""
struct ANI_CTRL { unsigned *mpk_p; };
void MikuPan_SgPrepAsyncEnemyWeightedSkin(unsigned *m,SgCOORDUNIT *,int) {
    assert(m==GetFileInPak(pack,++seen));
}
""" + prep
source+='\n'+function(work,'DrawGirlSubObj')+'\n'+function(work,'DrawEneSubObj')+"""
int main(){
    for (unsigned n : {0,1,2,31,32,33,40}) for (mask=0;mask<=32768;mask+=32768) {
        pack[0]=n;
        unsigned at=4;
        for(unsigned j=0;j<n;++j) {
            unsigned size=4*(j%5);
            pack[at]=size;
            if(size) pack[at+4]=j%2;
            at+=4+size/4;
        }
        ANI_CTRL ani{pack};
        seen=0;
        Gra3dEnemyPrepWeightedSkin(&ani,nullptr,nullptr,1);
        assert(seen==(n?n-1:0));
        for(bool girl : {false,true}){
            calls=seen=0;
            if(girl) DrawGirlSubObj(pack,77); else DrawEneSubObj(pack,77,99);
            assert(seen==(n?n-1:0));
            assert(calls==(mask?seen:0));
        }
    }
    puts("MPK n=0/1/2/31/32/33/40, zero-length and repeated payloads, both paths OK");
}
"""
with tempfile.TemporaryDirectory() as tmp:
    path=Path(tmp)/'cursor.cpp'
    path.write_text(source,encoding='utf-8')
    exe=path.with_suffix('')
    subprocess.run(shlex.split(os.getenv("CXX","c++")) + ["-std=c++20","-O2","-no-pie",
        "-fsanitize=address,undefined","-fno-sanitize-recover=all",path,"-o",exe],check=True)
    subprocess.run([exe],check=True)
