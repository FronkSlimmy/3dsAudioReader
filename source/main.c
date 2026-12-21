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
static volatile int quit, paused, skip;

static int ext(const char *n, const char *e){size_t a=strlen(n),b=strlen(e);return a>b&&!strcasecmp(n+a-b,e);}
static int cmp(const void *a,const void *b){return strcasecmp(a,b);}

static void audio(void *arg){
    mpg123_handle *m=mpg123_new(NULL,NULL);
    s16 *buf=linearAlloc(2*16384); ndspWaveBuf w[2];
    while(!quit && nsongs){
        char path[512]; long rate; int ch,enc,i=0;
        snprintf(path,sizeof path,DIR_"%s",songs[track]); skip=0;
        mpg123_format_none(m);
        for(int r=0;r<3;r++){long rr[]={48000,44100,32000};mpg123_format(m,rr[r],MPG123_MONO|MPG123_STEREO,MPG123_ENC_SIGNED_16);}
        if(mpg123_open(m,path)==MPG123_OK && mpg123_getformat(m,&rate,&ch,&enc)==MPG123_OK){
            ndspChnReset(0); ndspChnSetRate(0,rate);
            ndspChnSetFormat(0,ch==2?NDSP_FORMAT_STEREO_PCM16:NDSP_FORMAT_MONO_PCM16);
            memset(w,0,sizeof w); w[0].status=w[1].status=NDSP_WBUF_DONE;
            while(!quit&&!skip){
                if(w[i].status!=NDSP_WBUF_DONE&&w[i].status!=NDSP_WBUF_FREE){svcSleepThread(5000000);continue;}
                size_t done=0; s16 *d=buf+i*8192;
                int e=mpg123_read(m,(void*)d,16384,&done);
                if(done){w[i].data_vaddr=d;w[i].nsamples=done/(2*ch);DSP_FlushDataCache(d,done);ndspChnWaveBufAdd(0,&w[i]);i^=1;}
                if(e!=MPG123_OK&&e!=MPG123_NEW_FORMAT)break;
            }
            while(!quit&&!skip&&ndspChnIsPlaying(0))svcSleepThread(10000000);
            mpg123_close(m);
        } else svcSleepThread(200000000);
        ndspChnWaveBufClear(0); track=(track+1)%nsongs;
    }
    linearFree(buf); mpg123_delete(m);
}

static void put(u8 *fb,int x,int y,int r,int g,int b){u8 *p=fb+(y*240+x)*3;p[0]=b;p[1]=g;p[2]=r;}

static void draw(void){
    u8 *fb=gfxGetFramebuffer(GFX_BOTTOM,GFX_LEFT,NULL,NULL);
    memset(fb,is_epub?235:0,240*320*3);
    if(is_epub&&text){
        const u8 *font=(const u8*)consoleGetDefault()->font.gfx;
        const char *s=text+starts[page],*end=text+starts[page+1];
        for(int col=0,row=0;s<end;s++){
            if(*s=='\n'){row++;col=0;continue;}
            for(int y=0;y<8;y++)for(int x=0;x<8;x++)
                if(font[(u8)*s*8+y]&(0x80>>x))put(fb,4+col*8+x,4+row*10+y,20,20,20);
            if(++col==COLS){row++;col=0;}
        }
    } else if(img){
        float k=240.f/iw; if(!wide&&320.f/ih<k)k=320.f/ih; if(wide==2)k*=2;
        int dw=iw*k,dh=ih*k;
        if(sx>dw-240)sx=dw-240;
        if(sx<0)sx=0;
        if(sy>dh-320)sy=dh-320;
        if(sy<0)sy=0;
        for(int y=0;y<320&&y<dh;y++)for(int x=0;x<240&&x<dw;x++){
            int ix=(x+sx)/k,iy=(y+sy)/k;
            if(ix<iw&&iy<ih){u8 *p=img+(iy*iw+ix)*3;put(fb,x,y,p[0],p[1],p[2]);}
        }
    }
    gfxFlushBuffers();
}

static void status(const char *msg){
    consoleClear();
    int total=is_epub?ntext:npages;
    printf("Page %d/%d  %s\n\nMusic: %s%s\n\n",total?page+1:0,total,msg,nsongs?songs[track]:"no MP3s",paused?" (paused)":"");
    printf("A/R next  B/L back\nY fit/width/zoom  D-pad scroll\nX pause  SELECT+R next song\nSTART exit\n\nLibrary (SELECT+Up/Down, SELECT+A):\n");
    for(int i=sel>8?sel-8:0,n=0;i<nbooks&&n<12;i++,n++)printf("%c %.38s\n",i==sel?'>':' ',books[i]);
    if(!nbooks)printf("Put .cbz/.epub/.mp3 in SD:/reader\n");
}

static void save(void){FILE *f=fopen(DIR_"last.txt","w");if(f){fprintf(f,"%d\n%s\n",page,books[sel]);fclose(f);}}

static void load_page(void){
    if(is_epub||!npages)return;
    stbi_image_free(img);img=NULL;sx=sy=0;
    size_t n;void *d=mz_zip_reader_extract_file_to_heap(&zip,pages[page],&n,0);
    int c;if(d){img=stbi_load_from_memory(d,n,&iw,&ih,&c,3);mz_free(d);}
    if(!img)status("Page failed (too big?)");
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

static void open_book(int at){
    char path[512];snprintf(path,sizeof path,DIR_"%s",books[sel]);
    mz_zip_reader_end(&zip);memset(&zip,0,sizeof zip);
    stbi_image_free(img);img=NULL;free(text);text=NULL;free(starts);starts=NULL;tlen=0;npages=ntext=0;
    is_epub=ext(path,".epub");
    status("Opening...");gfxFlushBuffers();
    if(!mz_zip_reader_init_file(&zip,path,0)){status("Cannot open");return;}
    for(unsigned i=0;i<mz_zip_reader_get_num_files(&zip);i++){
        char n[256];mz_zip_reader_get_filename(&zip,i,n,sizeof n);
        if(is_epub){
            if(ext(n,".html")||ext(n,".xhtml")||ext(n,".htm")){size_t len;char *h=mz_zip_reader_extract_to_heap(&zip,i,&len,0);
                if(h){h=realloc(h,len+4);memset(h+len,0,4);add_html(h,len);free(h);}}
        } else if((ext(n,".jpg")||ext(n,".jpeg")||ext(n,".png"))&&npages<2048)strcpy(pages[npages++],n);
    }
    if(is_epub&&tlen)paginate(); else is_epub=0;
    qsort(pages,npages,256,cmp);
    int total=is_epub?ntext:npages;
    page=at<total?at:0;
    status("");load_page();
}

int main(void){
    gfxInitDefault();gfxSetScreenFormat(GFX_BOTTOM,GSP_BGR8_OES);gfxSetDoubleBuffering(GFX_BOTTOM,false);
    consoleInit(GFX_TOP,NULL);
    mkdir(DIR_,0777);
    DIR *d=opendir(DIR_);struct dirent *e;
    while(d&&(e=readdir(d))){
        if(e->d_name[0]=='.')continue;
        if((ext(e->d_name,".cbz")||ext(e->d_name,".epub"))&&nbooks<MAXF)snprintf(books[nbooks++],256,"%s",e->d_name);
        else if(ext(e->d_name,".mp3")&&nsongs<MAXF)snprintf(songs[nsongs++],256,"%s",e->d_name);
    }
    if(d)closedir(d);
    qsort(books,nbooks,256,cmp);qsort(songs,nsongs,256,cmp);
    int dsp=R_SUCCEEDED(ndspInit());mpg123_init();
    Thread t=NULL;s32 prio=0x30;svcGetThreadPriority(&prio,CUR_THREAD_HANDLE);
    if(dsp&&nsongs)t=threadCreate(audio,NULL,32*1024,prio-1,-2,false);
    int last=0;char name[256]="";FILE *f=fopen(DIR_"last.txt","r");
    if(f){if(fscanf(f,"%d\n%255[^\n]",&last,name)!=2)name[0]=0;fclose(f);}
    status(dsp?"":"No sound: run DSP1");
    for(int i=0;i<nbooks;i++)if(!strcmp(books[i],name)){sel=i;open_book(last);}
    draw();
    int shown=track;
    while(aptMainLoop()){
        hidScanInput();u32 k=hidKeysDown(),h=hidKeysHeld();
        int redraw=0,info=0,total=is_epub?ntext:npages,old=page;
        if(k&KEY_START)break;
        if(h&KEY_SELECT){
            if(k&KEY_DUP&&sel>0){sel--;info=1;}
            if(k&KEY_DDOWN&&sel<nbooks-1){sel++;info=1;}
            if(k&KEY_A&&nbooks){open_book(0);save();redraw=1;}
            if(k&KEY_R)skip=1;
        } else {
            if(k&(KEY_A|KEY_R)&&page<total-1)page++;
            if(k&(KEY_B|KEY_L)&&page>0)page--;
            if(k&KEY_Y){wide=(wide+1)%3;sx=sy=0;redraw=1;}
            if(k&KEY_X){paused=!paused;ndspChnSetPaused(0,paused);info=1;}
            int dx=!!(h&KEY_RIGHT)-!!(h&KEY_LEFT),dy=!!(h&KEY_DOWN)-!!(h&KEY_UP);
            if(img&&(dx||dy)){sx+=dx*16;sy+=dy*16;redraw=1;}
        }
        if(page!=old){load_page();save();redraw=info=1;}
        if(shown!=track){shown=track;info=1;}
        if(info||redraw)status("");
        if(redraw)draw();
        gspWaitForVBlank();
    }
    quit=1;if(t){threadJoin(t,U64_MAX);threadFree(t);}
    if(dsp)ndspExit();
    mpg123_exit();gfxExit();return 0;
}
