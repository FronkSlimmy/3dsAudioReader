#define _GNU_SOURCE
#include <3ds.h>
#include <mpg123.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <sys/stat.h>
#include "miniz.h"
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define DIR_ "sdmc:/reader/"
#define MAXF 256
#define COLS 29
#define ROWS 31
u32 __ctru_linear_heap_size = 8*1024*1024;

static char books[MAXF][256], songs[MAXF][256], pages[2048][256];
static int nbooks, nsongs, npages, page, sel, track;
static mz_zip_archive zip;
static unsigned char *img; static int iw, ih, wide, sx, sy;
static char *text; static size_t tlen; static int *starts, ntext, is_epub;
static volatile int quit, paused, skip, seek;

static char bdir[256]=DIR_, mdir[256]=DIR_; static int shuffle,resume=1,dark,rtl=1,lastsel;
static int ext(const char *n, const char *e){size_t a=strlen(n),b=strlen(e);return a>b&&!strcasecmp(n+a-b,e);}
static int cmp(const void *a,const void *b){return strcasecmp(a,b);}

static void audio(void *arg){
    mpg123_handle *m=mpg123_new(NULL,NULL);
    s16 *buf=linearAlloc(2*16384); ndspWaveBuf w[2];
    while(!quit && nsongs){
        char path[600]; long rate; int ch,enc,i=0;
        snprintf(path,sizeof path,"%s%s",mdir,songs[track]); skip=0;
        mpg123_format_none(m);
        for(int r=0;r<3;r++){long rr[]={48000,44100,32000};mpg123_format(m,rr[r],MPG123_MONO|MPG123_STEREO,MPG123_ENC_SIGNED_16);}
        if(mpg123_open(m,path)==MPG123_OK && mpg123_getformat(m,&rate,&ch,&enc)==MPG123_OK){
            ndspChnReset(0); ndspChnSetRate(0,rate);
            ndspChnSetFormat(0,ch==2?NDSP_FORMAT_STEREO_PCM16:NDSP_FORMAT_MONO_PCM16);
            ndspChnSetPaused(0,paused); seek=0;
            memset(w,0,sizeof w); w[0].status=w[1].status=NDSP_WBUF_DONE;
            while(!quit&&!skip){
                if(seek){off_t to=mpg123_tell(m)+(off_t)seek*rate;seek=0;mpg123_seek(m,to<0?0:to,SEEK_SET);ndspChnWaveBufClear(0);w[0].status=w[1].status=NDSP_WBUF_DONE;i=0;}
                if(w[i].status!=NDSP_WBUF_DONE&&w[i].status!=NDSP_WBUF_FREE){svcSleepThread(5000000);continue;}
                size_t done=0; s16 *d=buf+i*8192;
                int e=mpg123_read(m,(void*)d,16384,&done);
                if(done){w[i].data_vaddr=d;w[i].nsamples=done/(2*ch);DSP_FlushDataCache(d,done);ndspChnWaveBufAdd(0,&w[i]);i^=1;}
                if(e!=MPG123_OK&&e!=MPG123_NEW_FORMAT)break;
            }
            while(!quit&&!skip&&ndspChnIsPlaying(0))svcSleepThread(10000000);
            mpg123_close(m);
        } else svcSleepThread(200000000);
        ndspChnWaveBufClear(0); if(skip<0)track=(track+nsongs-1)%nsongs;else track=shuffle&&nsongs>1?(track+1+rand()%(nsongs-1))%nsongs:(track+1)%nsongs;
    }
    linearFree(buf); mpg123_delete(m);
}

/* strips tags, keeps paragraph breaks, maps non-ASCII punctuation */
static void add_html(const char *h,size_t n){
    text=realloc(text,tlen+n+2);
    const char *b=strstr(h,"<body"),*e=h+n;
    for(const char *s=b?b:h;s<e;s++){
        char c=*s;
        if(c=='<'){if(!strncmp(s,"</p",3)||!strncmp(s,"<br",3)||!strncmp(s,"</h",3)||!strncmp(s,"</div",5))text[tlen++]='\n';
            while(s<e&&*s!='>')s++;
            continue;}
        if(c=='&'){const char *q=memchr(s,';',e-s<10?e-s:10);if(q){
            c=!strncmp(s,"&amp;",5)?'&':!strncmp(s,"&lt;",4)?'<':!strncmp(s,"&gt;",4)?'>':!strncmp(s,"&quot;",6)?'"':' ';s=q;}}
        else if((u8)c>=0x80){
            if((u8)c==0xE2&&(u8)s[1]==0x80){u8 t=s[2];c=(t==0x98||t==0x99)?'\'':(t==0x9C||t==0x9D)?'"':'-';s+=2;}
            else{c='?';while(((u8)s[1]&0xC0)==0x80)s++;}}
        if(isspace((u8)c)){if(!tlen||text[tlen-1]==' '||text[tlen-1]=='\n')continue;c=' ';}
        text[tlen++]=c;
    }
}

static void paginate(void){
    int cap=64,pos=0;starts=malloc(cap*sizeof(int));ntext=0;
    while(pos<tlen){
        if(ntext+2>=cap)starts=realloc(starts,(cap*=2)*sizeof(int));
        starts[ntext++]=pos;
        for(int row=0;row<ROWS&&pos<tlen;row++){
            int i=0,br=-1;
            while(pos+i<tlen&&i<COLS&&text[pos+i]!='\n'){if(text[pos+i]==' ')br=i;i++;}
            if(pos+i<tlen&&text[pos+i]=='\n'){pos+=i+1;continue;}
            if(i==COLS&&br>0){text[pos+br]='\n';pos+=br+1;}else pos+=i;
        }
    }
    starts[ntext]=tlen;
}


static u8 *fb; static int fh;
#include "fonts.h"
/* background, text, accent */
static const struct{const char *name;u32 bg,fg,ac;}T[]={
 {"Terminal",0x000000,0xFFFFFF,0xE62828},{"Paper",0xEBEBEB,0x141414,0xB03030},{"Night",0x000000,0xC8C8C8,0x5A78B4},
 {"Sakura",0xFDEBF0,0x5A2D42,0xE0709A},{"Matcha",0xE6EDD5,0x2F4228,0x7A9B48},{"Midnight Ocean",0x0B1D33,0xCDE7F5,0x35C4C0},
 {"Sunset",0x2B1638,0xFFE3C2,0xFF7B54},{"Parchment",0xF2E3C2,0x3E2A14,0x9C6B30},{"Lavender",0xECE6FA,0x33285C,0x8A6FD1}};
#define NT 9
static const char *fname[]={"Terminal","Clean","Heavy","Typewriter"};
static int font_id;
static void target(gfxScreen_t s){fb=gfxGetFramebuffer(s,GFX_LEFT,NULL,NULL);fh=s==GFX_TOP?400:320;}
static void put(int x,int y,int r,int g,int b){if(x<0||y<0||x>=240||y>=fh)return;u8 *p=fb+(y*240+x)*3;p[0]=b;p[1]=g;p[2]=r;}
static void rgb(int x,int y,u32 c){put(x,y,c>>16,(c>>8)&255,c&255);}
static void fill(int v){u32 c=T[dark].bg;for(int i=0;i<240*fh;i++){fb[i*3]=c;fb[i*3+1]=c>>8;fb[i*3+2]=c>>16;}}
static void str(int x,int y,const char *s,int n,int v){
    const u8 *term=(const u8*)consoleGetDefault()->font.gfx;
    u32 c=v==180?T[dark].ac:T[dark].fg;
    for(;*s&&*s!='\n'&&n--;s++,x+=8){
        u8 ch=*s; if(ch<32||ch>126)ch='?';
        const u8 *g=font_id?fonts[font_id-1][ch-32]:term+(u8)*s*8;
        for(int j=0;j<(font_id?10:8);j++)for(int i=0;i<8;i++)if(g[j]&(0x80>>i))rgb(x+i,y+j,c);
    }
}
static void box(int x,int y,int w,int h){
    for(int t=0;t<2;t++){for(int i=0;i<w;i++){rgb(x+i,y+t,T[dark].ac);rgb(x+i,y+h-1-t,T[dark].ac);}
    for(int i=0;i<h;i++){rgb(x+t,y+i,T[dark].ac);rgb(x+w-1-t,y+i,T[dark].ac);}}
}
static void show(void){gfxFlushBuffers();gfxSwapBuffers();gspWaitForVBlank();}
static void message(const char *m){target(GFX_TOP);fill(0);str(8,190,m,28,255);target(GFX_BOTTOM);fill(0);show();}
/* draws src scaled by k (16.16 step), offset by ox,oy */
static void blit(const u8 *s,int w,int h,float k,int ox,int oy,int dx,int dy){
    int dw=w*k,dhh=h*k,st=65536/k;
    for(int y=0;y<fh&&y+oy<dhh;y++){const u8 *row=s+(((y+oy)*st)>>16)*w*3;
        for(int x=0;x<240&&x+ox<dw;x++){const u8 *p=row+(((x+ox)*st)>>16)*3;put(x+dx,y+dy,p[0],p[1],p[2]);}}
}

#define NA 9
static const char *act[NA]={"Next page","Previous page","Comic zoom","Play/pause","Next track","Previous track","Forward 15s","Back 15s","Library"};
static u32 key[NA]={KEY_A,KEY_B,KEY_Y,KEY_X,KEY_TOUCH,0,KEY_R,KEY_L,KEY_SELECT};
static const u32 btn[]={KEY_A,KEY_B,KEY_X,KEY_Y,KEY_L,KEY_R,KEY_SELECT,KEY_TOUCH};
static const char *bname(u32 k){const char *n[]={"A","B","X","Y","L","R","SELECT","Touch"};for(int i=0;i<8;i++)if(btn[i]==k)return n[i];return "none";}
/* console is held turned clockwise: translate D-pad/Circle Pad to what the reader sees */
static u32 rot(u32 k){
    u32 o=k&~(KEY_UP|KEY_DOWN|KEY_LEFT|KEY_RIGHT);
    if(k&KEY_LEFT)o|=KEY_DUP;
    if(k&KEY_RIGHT)o|=KEY_DDOWN;
    if(k&KEY_UP)o|=KEY_DRIGHT;
    if(k&KEY_DOWN)o|=KEY_DLEFT;
    return o;
}
static u32 wait_key(void){u32 k=0;while(aptMainLoop()&&!k){hidScanInput();k=rot(hidKeysDown());gspWaitForVBlank();}return k;}
static void keyfile(int write){
    FILE *f=fopen(DIR_"keys.txt",write?"w":"r");if(!f)return;
    for(int i=0;i<NA;i++){unsigned v=key[i];if(write)fprintf(f,"%u\n",v);else if(fscanf(f,"%u",&v)==1)key[i]=v;}
    fclose(f);
}
static void remap(void){
    int at=0;
    while(aptMainLoop()){
        target(GFX_TOP);fill(0);str(8,8,"Button mapping",28,255);
        for(int i=0;i<NA;i++){str(8,36+i*20,i==at?">":" ",1,255);str(20,36+i*20,act[i],15,255);str(172,36+i*20,bname(key[i]),8,255);}
        target(GFX_BOTTOM);fill(0);str(8,20,"A change  X clear  B back",28,255);str(8,40,"Y restore defaults",28,255);show();
        u32 k=wait_key();
        if(k&KEY_B)break;
        if(k&KEY_UP&&at>0)at--;
        if(k&KEY_DOWN&&at<NA-1)at++;
        if(k&KEY_X)key[at]=0;
        if(k&KEY_Y){u32 d[NA]={KEY_A,KEY_B,KEY_Y,KEY_X,KEY_TOUCH,0,KEY_R,KEY_L,KEY_SELECT};memcpy(key,d,sizeof d);}
        if(k&KEY_A){
            target(GFX_BOTTOM);fill(0);str(8,20,"Press the new button",28,255);str(8,40,"START cancels",28,255);show();
            u32 n=wait_key();
            for(int b=0;b<8;b++)if(n&btn[b]){
                for(int i=0;i<NA;i++)if(key[i]==btn[b])key[i]=key[at]; /* swap */
                key[at]=btn[b];break;
            }
        }
    }
    keyfile(1);
}
static void controls(void){
    target(GFX_TOP);fill(0);str(8,8,"Your buttons",28,255);
    for(int i=0;i<NA;i++){str(8,28+i*14,act[i],15,255);str(172,28+i*14,bname(key[i]),8,255);}
    const char *t[]={"COMICS (CBZ)","D-pad/Circle: scroll page","Zoomed top, full page below","","BOOKS (EPUB)","Two pages; left one first","Page buttons turn both","","LIBRARY","D-pad: choose  A: open","B: back to book","","START: settings","Audio buttons work anywhere"};
    for(int i=0;i<14;i++)str(8,166+i*14,t[i],28,255);
    target(GFX_BOTTOM);fill(0);str(8,20,"B back",28,255);show();
    while(aptMainLoop()&&!(wait_key()&(KEY_B|KEY_START)));
}
static const float Z[]={1,1.5f,2,3};
static void draw(void){
    int total=is_epub?ntext:npages; char info[64];
    snprintf(info,sizeof info,"%d/%d%s",total?page+1:0,total,paused?" paused":"");
    if(is_epub){
        int bg=dark?0:235,fg=dark?200:20;
        for(int side=0;side<2;side++){ /* bottom is the left page */
            target(side?GFX_TOP:GFX_BOTTOM);fill(bg);
            if(dark)for(int y=2;y<318;y++){rgb(1,y,T[dark].ac);rgb(238,y,T[dark].ac);}
            if(page+side>=ntext)continue;
            const char *t=text+starts[page+side],*end=text+starts[page+side+1];
            for(int row=0;t<end&&row<ROWS;row++){
                int n=0;while(t+n<end&&n<COLS&&t[n]!='\n')n++;
                str(4,4+row*10,t,n,fg);t+=n;if(t<end&&*t=='\n')t++;
            }
        }
        target(GFX_TOP);str(8,346,info,28,fg);if(nsongs)str(8,362,songs[track],28,fg);
    } else {
        target(GFX_TOP);fill(0);
        float k=240.f/iw*Z[wide];
        if(img){
            int mx=iw*k-240,my=ih*k-400;
            if(sx>mx)sx=mx;
            if(sx<0)sx=0;
            if(sy>my)sy=my;
            if(sy<0)sy=0;
            blit(img,iw,ih,k,sx,sy,0,0);
        } else str(8,190,"Cannot show this page",28,255);
        target(GFX_BOTTOM);fill(0);
        if(img){
            float f=240.f/iw;if(304.f/ih<f)f=304.f/ih;
            int px=(240-(int)(iw*f))/2;
            blit(img,iw,ih,f,0,0,px,0);
            float r=f/k;int bw=240*r,bh=400*r;
            if(bw>iw*f)bw=iw*f;
            if(bh>ih*f)bh=ih*f;
            box(px+sx*r,sy*r,bw,bh);
        }
        str(8,308,info,28,255);
    }
    show();
}

static void save(void){
    if(!(is_epub?ntext:npages))return;
    char p[600];snprintf(p,sizeof p,DIR_".data/%s.pos",books[lastsel]);
    FILE *f=fopen(p,"w");if(f){fprintf(f,"%d",page);fclose(f);}
    f=fopen(DIR_".data/last","w");if(f){fputs(books[lastsel],f);fclose(f);}
}
static void start_view(void){sy=0;sx=rtl?100000:0;}
static void load_page(void){
    if(is_epub||!npages)return;
    stbi_image_free(img);img=NULL;start_view();
    size_t n;void *d=mz_zip_reader_extract_file_to_heap(&zip,pages[page],&n,0);
    int c;if(d){img=stbi_load_from_memory(d,n,&iw,&ih,&c,3);mz_free(d);}
}
static void close_book(void){
    mz_zip_reader_end(&zip);memset(&zip,0,sizeof zip);
    stbi_image_free(img);img=NULL;free(text);text=NULL;free(starts);starts=NULL;tlen=0;npages=ntext=is_epub=0;
}
static int isimg(const char *n){return ext(n,".jpg")||ext(n,".jpeg")||ext(n,".png");}
static int open_book(void){
    char path[600];snprintf(path,sizeof path,"%s%s",bdir,books[sel]);
    close_book();message("Opening...");
    is_epub=ext(path,".epub");lastsel=sel;
    if(!mz_zip_reader_init_file(&zip,path,0))return 0;
    for(unsigned i=0;i<mz_zip_reader_get_num_files(&zip);i++){
        char n[256];mz_zip_reader_get_filename(&zip,i,n,sizeof n);
        if(is_epub){
            if(ext(n,".html")||ext(n,".xhtml")||ext(n,".htm")){size_t len;char *h=mz_zip_reader_extract_to_heap(&zip,i,&len,0);
                if(h){h=realloc(h,len+4);memset(h+len,0,4);add_html(h,len);free(h);}}
        } else if(isimg(n)&&npages<2048)strcpy(pages[npages++],n);
    }
    if(is_epub&&tlen)paginate();
    qsort(pages,npages,256,cmp);
    int total=is_epub?ntext:npages,at=0;
    if(!total){is_epub=0;return 0;}
    char p[600];snprintf(p,sizeof p,DIR_".data/%s.pos",books[sel]);
    FILE *f=fopen(p,"r");if(f){if(fscanf(f,"%d",&at)!=1)at=0;fclose(f);}
    page=at>=0&&at<total?at:0;if(is_epub)page&=~1;load_page();save();return 1;
}

#define TW 100
#define TH 146
static u8 thumb[TW*TH*3];
/* cached cover; returns 0 if the book has none */
static int cover(int b){
    char c[600],path[600];snprintf(c,sizeof c,DIR_".data/%s.cov",books[b]);
    FILE *f=fopen(c,"rb");if(f){int ok=fread(thumb,1,sizeof thumb,f)==sizeof thumb;fclose(f);if(ok)return 1;}
    snprintf(path,sizeof path,"%s%s",bdir,books[b]);
    mz_zip_archive z;memset(&z,0,sizeof z);
    if(!mz_zip_reader_init_file(&z,path,0))return 0;
    char best[256]="",n[256];int epub=ext(path,".epub"),found=0;
    for(unsigned i=0;i<mz_zip_reader_get_num_files(&z);i++){
        mz_zip_reader_get_filename(&z,i,n,sizeof n);
        if(!isimg(n))continue;
        int isc=epub&&strcasestr(n,"cover");
        if(!best[0]||(isc&&!found)||(isc==found&&strcasecmp(n,best)<0)){strcpy(best,n);found=isc;}
    }
    size_t len;void *d=best[0]?mz_zip_reader_extract_file_to_heap(&z,best,&len,0):NULL;
    mz_zip_reader_end(&z);
    int w,h,ch;u8 *s=d?stbi_load_from_memory(d,len,&w,&h,&ch,3):NULL;mz_free(d);
    if(!s)return 0;
    for(int y=0;y<TH;y++)for(int x=0;x<TW;x++)memcpy(thumb+(y*TW+x)*3,s+((y*h/TH)*w+x*w/TW)*3,3);
    stbi_image_free(s);
    f=fopen(c,"wb");if(f){fwrite(thumb,1,sizeof thumb,f);fclose(f);}
    return 1;
}
static void scan(const char *dir,char (*list)[256],int *n,const char *a,const char *b){
    *n=0;DIR *d=opendir(dir);struct dirent *e;
    while(d&&(e=readdir(d)))if(e->d_name[0]!='.'&&(ext(e->d_name,a)||(b&&ext(e->d_name,b)))&&*n<MAXF)snprintf(list[(*n)++],256,"%s",e->d_name);
    if(d)closedir(d);
    qsort(list,*n,256,cmp);
}
static void library_draw(void){
    target(GFX_TOP);fill(30);
    for(int i=0,b=sel/4*4;i<4&&b<nbooks;i++,b++){
        int x=14+(i%2)*112,y=20+(i/2)*180,has=cover(b);
        target(GFX_TOP);
        if(has)for(int j=0;j<TH;j++)for(int k=0;k<TW;k++){u8 *p=thumb+(j*TW+k)*3;put(x+k,y+j,p[0],p[1],p[2]);}
        else {for(int l=0;l<8&&l*12<(int)strlen(books[b]);l++)str(x+2,y+20+l*10,books[b]+l*12,12,255);}
        if(b==sel)box(x-4,y-4,TW+8,TH+8);
    }
    target(GFX_BOTTOM);fill(0);
    if(nbooks){for(int l=0;l<4&&l*28<(int)strlen(books[sel]);l++)str(8,20+l*12,books[sel]+l*28,28,255);}
    else str(8,20,"No books found",28,255);
    str(8,270,"D-pad move  A open",28,180);str(8,285,"B back  START settings",28,180);
    show();
}

/* folder picker: A enter, B up, Y choose, X cancel */
static void pick(char *out){
    static char dirs[MAXF][256];char cur[256]="sdmc:/";int at=0;
    while(aptMainLoop()){
        int n=0;DIR *d=opendir(cur);struct dirent *e;
        while(d&&(e=readdir(d)))if(e->d_type==DT_DIR&&e->d_name[0]!='.'&&n<MAXF)snprintf(dirs[n++],256,"%s",e->d_name);
        if(d)closedir(d);
        qsort(dirs,n,256,cmp);
        if(at>=n)at=n?n-1:0;
        target(GFX_TOP);fill(0);str(8,8,cur,28,255);
        for(int i=at/30*30,r=0;i<n&&r<30;i++,r++){str(8,32+r*11,i==at?">":" ",1,255);str(20,32+r*11,dirs[i],27,255);}
        target(GFX_BOTTOM);fill(0);str(8,20,"A open folder  B up",28,255);str(8,35,"Y use this one X cancel",28,255);show();
        u32 k=wait_key();
        if(k&KEY_X)return;
        if(k&KEY_Y){strcpy(out,cur);return;}
        if(k&KEY_UP&&at>0)at--;
        if(k&KEY_DOWN)at++;
        if(k&KEY_A&&n&&strlen(cur)+strlen(dirs[at])<254){strcat(cur,dirs[at]);strcat(cur,"/");at=0;}
        if(k&KEY_B&&strlen(cur)>6){cur[strlen(cur)-1]=0;strrchr(cur,'/')[1]=0;at=0;}
    }
}
static void config(int write){
    FILE *f=fopen(DIR_"settings.txt",write?"w":"r");if(!f)return;
    if(write)fprintf(f,"%s\n%s\n%d %d %d %d %d %d\n",bdir,mdir,shuffle,resume,dark,rtl,wide,font_id);
    else if(fscanf(f,"%255[^\n]\n%255[^\n]\n%d %d %d %d %d %d",bdir,mdir,&shuffle,&resume,&dark,&rtl,&wide,&font_id)<2){strcpy(bdir,DIR_);strcpy(mdir,DIR_);}
    wide&=3;font_id&=3;dark=(unsigned)dark%NT;fclose(f);
}
static Thread th;static int dsp;
static void music(int on){
    if(th){quit=1;threadJoin(th,U64_MAX);threadFree(th);th=NULL;}
    quit=0;if(!on)return;
    scan(mdir,songs,&nsongs,".mp3",NULL);track=0;paused=0;
    s32 prio=0x30;svcGetThreadPriority(&prio,CUR_THREAD_HANDLE);
    if(dsp&&nsongs)th=threadCreate(audio,NULL,32*1024,prio-1,-2,false);
}
/* returns 1 to exit the app */
static int settings(void){
    int at=0;const char *yn[]={"off","on"};
    while(aptMainLoop()){
        char l[11][40];
        snprintf(l[0],40,"Books folder");snprintf(l[1],40,"Audio folder");
        snprintf(l[2],40,"Shuffle: %s",yn[!!shuffle]);snprintf(l[3],40,"Resume on start: %s",yn[!!resume]);
        snprintf(l[4],40,"Theme: %s",T[dark].name);snprintf(l[5],40,"Manga (right to left): %s",yn[!!rtl]);
        snprintf(l[6],40,"Comic zoom: %d%%",(int)(Z[wide]*100));snprintf(l[7],40,"Button mapping");snprintf(l[8],40,"Controls help");snprintf(l[9],40,"Font: %s",fname[font_id]);snprintf(l[10],40,"Exit app");
        target(GFX_TOP);fill(0);str(8,8,"Settings",28,255);
        for(int i=0;i<11;i++){str(8,40+i*20,i==at?">":" ",1,255);str(20,40+i*20,l[i],27,255);}
        str(8,250,"Books:",28,180);str(8,262,bdir,28,255);str(8,282,"Audio:",28,180);str(8,294,mdir,28,255);
        target(GFX_BOTTOM);fill(0);str(8,20,"A change   B back",28,255);show();
        u32 k=wait_key();
        if(k&(KEY_B|KEY_START))break;
        if(k&KEY_UP&&at>0)at--;
        if(k&KEY_DOWN&&at<10)at++;
        if(!(k&KEY_A))continue;
        if(at==0){pick(bdir);close_book();scan(bdir,books,&nbooks,".cbz",".epub");sel=0;}
        if(at==1){pick(mdir);music(1);}
        if(at==2)shuffle=!shuffle;
        if(at==3)resume=!resume;
        if(at==4)dark=(dark+1)%NT;
        if(at==9)font_id=(font_id+1)%4;
        if(at==5)rtl=!rtl;
        if(at==6)wide=(wide+1)&3;
        if(at==7)remap();
        if(at==8)controls();
        if(at==10){config(1);return 1;}
    }
    config(1);return 0;
}

int main(void){
    gfxInitDefault();
    gfxSetScreenFormat(GFX_TOP,GSP_BGR8_OES);gfxSetScreenFormat(GFX_BOTTOM,GSP_BGR8_OES);
    mkdir(DIR_,0777);mkdir(DIR_".data",0777);
    wide=2;config(0);keyfile(0);
    scan(bdir,books,&nbooks,".cbz",".epub");
    dsp=R_SUCCEEDED(ndspInit());mpg123_init();music(1);
    int reading=0,dirty=1,shown=track;
    char name[256]="";FILE *f=fopen(DIR_".data/last","r");
    if(f){if(!fgets(name,sizeof name,f))name[0]=0;fclose(f);}
    for(int i=0;i<nbooks;i++)if(!strcmp(books[i],name)){sel=i;if(resume)reading=open_book();}
    while(aptMainLoop()){
        if(shown!=track){shown=track;if(reading&&is_epub)dirty=1;}
        if(dirty){if(reading)draw();else library_draw();dirty=0;}
        hidScanInput();u32 k=rot(hidKeysDown()),h=rot(hidKeysHeld());
        if(k&KEY_START){if(settings())break;reading=reading&&(is_epub?ntext:npages);dirty=1;continue;}
        u32 a=reading?k:k&~(KEY_A|KEY_B); /* A/B are fixed in the library */
        if(a&key[3]){paused=!paused;ndspChnSetPaused(0,paused);dirty=reading;}
        if(a&key[4])skip=1;
        if(a&key[5])skip=-1;
        if(a&key[6])seek=15;
        if(a&key[7])seek=-15;
        if(reading){
            int total=is_epub?ntext:npages,old=page,step=is_epub?2:1;
            if(k&key[8]){reading=0;dirty=1;continue;}
            if(k&key[0]&&page+step<total)page+=step;
            if(k&key[1]&&page>=step)page-=step;
            if(k&key[2]&&!is_epub){wide=(wide+1)&3;dirty=1;}
            int dx=!!(h&KEY_RIGHT)-!!(h&KEY_LEFT),dy=!!(h&KEY_DOWN)-!!(h&KEY_UP);
            if(img&&(dx||dy)){int ox=sx,oy=sy;sx+=dx*14;sy+=dy*14;draw();if(sx==ox&&sy==oy)gspWaitForVBlank();continue;}
            if(page!=old){load_page();save();dirty=1;}
        } else {
            int old=sel;
            if(k&KEY_LEFT)sel--;
            if(k&KEY_RIGHT)sel++;
            if(k&KEY_UP)sel-=2;
            if(k&KEY_DOWN)sel+=2;
            if(sel>=nbooks)sel=nbooks-1;
            if(sel<0)sel=0;
            if(sel!=old)dirty=1;
            if(k&KEY_A&&nbooks){reading=open_book();dirty=1;if(!reading){message("Cannot open book");svcSleepThread(1500000000LL);}}
            if(k&KEY_B&&(is_epub?ntext:npages)){sel=lastsel;reading=1;dirty=1;}
        }
        gspWaitForVBlank();
    }
    music(0);if(dsp)ndspExit();
    mpg123_exit();gfxExit();return 0;
}
