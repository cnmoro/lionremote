// Fair single-threaded zero-latency 1080p H.264-only baseline (libx264 via libavcodec).
// One pass, no B-frames/lookahead, same source and 10-frame clip as bench_fast.
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <libavcodec/avcodec.h>
#include <libavutil/opt.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
static double nowms(void){struct timespec ts;clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts);return ts.tv_sec*1000.0+ts.tv_nsec/1e6;}
typedef struct { uint8_t* data; size_t size; } Buf;
static int encode(const uint8_t* src, int frames, int W, int H, const char* preset, const char* tune,
                  double crf, double zd, const char* extra, Buf** pkts_out, int* np_out, double* ms_out){
 const AVCodec* codec=avcodec_find_encoder_by_name("libx264"); if(!codec){fprintf(stderr,"no libx264\n");return -1;}
 AVCodecContext* cc=avcodec_alloc_context3(codec);
 cc->width=W; cc->height=H; cc->pix_fmt=AV_PIX_FMT_YUV420P; cc->time_base=(AVRational){1,50}; cc->framerate=(AVRational){50,1};
 cc->thread_count=1; cc->thread_type=0; cc->gop_size=250; cc->max_b_frames=0;
 char buf[64]; snprintf(buf,sizeof(buf),"%.2f",crf);
 if(av_opt_set(cc->priv_data,"preset",preset,0)) fprintf(stderr,"preset opt failed\n");
 if(av_opt_set(cc->priv_data,"tune",tune,0)) fprintf(stderr,"tune opt failed\n");
 av_opt_set(cc->priv_data,"crf",buf,0);
 av_opt_set_int(cc->priv_data,"forced-idr",1,0);
 char xp[512];
 if(strcmp(tune,"zerolatency")==0)
  snprintf(xp,sizeof(xp),"scenecut=0:repeat-headers=1:bframes=0:ref=1:slices=4");
 else
  snprintf(xp,sizeof(xp),"scenecut=0:repeat-headers=1:threads=1:bframes=0:rc-lookahead=0:sync-lookahead=0:mbtree=0");
 if(zd!=0.0){ char z[128]; snprintf(z,sizeof(z),":zones=0,0,crf=%.2f",crf+zd); strncat(xp,z,sizeof(xp)-strlen(xp)-1); }
 if(extra && extra[0]){ strncat(xp,":",sizeof(xp)-strlen(xp)-1); strncat(xp,extra,sizeof(xp)-strlen(xp)-1); }
 if(av_opt_set(cc->priv_data,"x264-params",xp,0)) fprintf(stderr,"x264-params opt failed\n");
 if(avcodec_open2(cc,codec,NULL)){fprintf(stderr,"open encoder failed\n");return -1;}
 size_t ysz=(size_t)W*H, csz=ysz/4, fsz=ysz+2*csz;
 AVFrame* fr=av_frame_alloc(); fr->format=AV_PIX_FMT_YUV420P; fr->width=W; fr->height=H; av_frame_get_buffer(fr,32);
 int cap=frames*4+16; Buf* pkts=calloc(cap,sizeof(Buf)); int np=0;
 double t0=nowms();
 for(int f=0;f<frames;f++){
  av_frame_make_writable(fr);
  const uint8_t* s=src+(size_t)f*fsz;
  for(int y=0;y<H;y++) memcpy(fr->data[0]+y*fr->linesize[0], s+y*W, W);
  for(int y=0;y<H/2;y++) memcpy(fr->data[1]+y*fr->linesize[1], s+ysz+y*(W/2), W/2);
  for(int y=0;y<H/2;y++) memcpy(fr->data[2]+y*fr->linesize[2], s+ysz+csz+y*(W/2), W/2);
  fr->pts=f;
  if(avcodec_send_frame(cc,fr)){fprintf(stderr,"send failed\n");return -1;}
  AVPacket* p=av_packet_alloc();
  while(avcodec_receive_packet(cc,p)==0){
   pkts[np].data=malloc(p->size); memcpy(pkts[np].data,p->data,p->size); pkts[np].size=p->size; np++;
   if(np>=cap){cap*=2; pkts=realloc(pkts,cap*sizeof(Buf));} av_packet_unref(p);
  }
  av_packet_free(&p);
 }
 avcodec_send_frame(cc,NULL);
 AVPacket* p=av_packet_alloc();
 while(avcodec_receive_packet(cc,p)==0){ pkts[np].data=malloc(p->size); memcpy(pkts[np].data,p->data,p->size); pkts[np].size=p->size; np++; av_packet_unref(p); }
 av_packet_free(&p);
 double t1=nowms();
 *pkts_out=pkts; *np_out=np; *ms_out=(t1-t0)/frames;
 av_frame_free(&fr); avcodec_free_context(&cc);
 return 0;
}
static int decode_psnr(Buf* pkts, int np, const uint8_t* src, int frames, int W, int H, double* ms, double* py, double* pu, double* pv, double* pb){
 const AVCodec* codec=avcodec_find_decoder(AV_CODEC_ID_H264);
 AVCodecContext* dd=avcodec_alloc_context3(codec); dd->width=W; dd->height=H; dd->thread_count=1; dd->thread_type=0;
 if(avcodec_open2(dd,codec,NULL)){fprintf(stderr,"open decoder failed\n");return -1;}
 size_t ysz=(size_t)W*H, csz=ysz/4, fsz=ysz+2*csz;
 uint8_t* out=malloc((size_t)frames*fsz);
 AVFrame* fr=av_frame_alloc(); AVPacket* p=av_packet_alloc(); int got=0; double bytes=0;
 double t0=nowms();
 for(int i=0;i<np;i++){
  p->data=pkts[i].data; p->size=pkts[i].size; bytes+=pkts[i].size;
  if(avcodec_send_packet(dd,p)<0) continue;
  while(avcodec_receive_frame(dd,fr)==0){
   if(got<frames){
    uint8_t* d=out+(size_t)got*fsz;
    for(int y=0;y<H;y++) memcpy(d+y*W, fr->data[0]+y*fr->linesize[0], W);
    for(int y=0;y<H/2;y++) memcpy(d+ysz+y*(W/2), fr->data[1]+y*fr->linesize[1], W/2);
    for(int y=0;y<H/2;y++) memcpy(d+ysz+csz+y*(W/2), fr->data[2]+y*fr->linesize[2], W/2);
    got++;
   }
   av_frame_unref(fr);
  }
 }
 avcodec_send_packet(dd,NULL);
 while(avcodec_receive_frame(dd,fr)==0){
  if(got<frames){
   uint8_t* d=out+(size_t)got*fsz;
   for(int y=0;y<H;y++) memcpy(d+y*W, fr->data[0]+y*fr->linesize[0], W);
   for(int y=0;y<H/2;y++) memcpy(d+ysz+y*(W/2), fr->data[1]+y*fr->linesize[1], W/2);
   for(int y=0;y<H/2;y++) memcpy(d+ysz+csz+y*(W/2), fr->data[2]+y*fr->linesize[2], W/2);
   got++;
  }
  av_frame_unref(fr);
 }
 double t1=nowms();
 double sy=0,su=0,sv=0;
 for(int f=0;f<frames;f++){
  const uint8_t* a=out+(size_t)f*fsz; const uint8_t* b=src+(size_t)f*fsz;
  for(size_t i=0;i<ysz;i++){double d=(double)a[i]-b[i]; sy+=d*d;}
  for(size_t i=0;i<csz;i++){double d=(double)a[ysz+i]-b[ysz+i]; su+=d*d;}
  for(size_t i=0;i<csz;i++){double d=(double)a[ysz+csz+i]-b[ysz+csz+i]; sv+=d*d;}
 }
 double st=sy+su+sv;
 *ms=(t1-t0)/frames; *py=10*log10(255.0*255.0/(sy/((double)frames*ysz)));
 *pu=10*log10(255.0*255.0/(su/((double)frames*csz)));
 *pv=10*log10(255.0*255.0/(sv/((double)frames*csz)));
 *pb=10*log10(255.0*255.0/(st/((double)frames*fsz)));
 free(out); av_packet_free(&p); av_frame_free(&fr); avcodec_free_context(&dd);
 return got==frames?0:-1;
}

int main(int argc,char**argv){
 if(argc<9){fprintf(stderr,"usage: %s src.yuv frames W H preset tune crf zone_delta [extra] [verbose_decode]\n",argv[0]);return 1;}
 const char* srcp=argv[1]; int frames=atoi(argv[2]), W=atoi(argv[3]), H=atoi(argv[4]);
 const char* preset=argv[5]; const char* tune=argv[6]; double crf=atof(argv[7]); double zd=atof(argv[8]);
 const char* extra=argc>9?argv[9]:"";
 size_t fsz=(size_t)W*H*3/2;
 uint8_t* src=malloc((size_t)frames*fsz); FILE* f=fopen(srcp,"rb");
 if(!f||fread(src,1,(size_t)frames*fsz,f)!=(size_t)frames*fsz){fprintf(stderr,"src read fail\n");return 1;} fclose(f);
 Buf* pkts=NULL; int np=0; double enc_ms=0,dec_ms=0;
 if(encode(src,frames,W,H,preset,tune,crf,zd,extra,&pkts,&np,&enc_ms))return 1;
 double py,pu,pv,pb; if(decode_psnr(pkts,np,src,frames,W,H,&dec_ms,&py,&pu,&pv,&pb))return 1;
 double bytes=0; for(int i=0;i<np;i++) bytes+=pkts[i].size;
 double mbps=bytes*8/((double)frames/50.0)/1e6;
 printf("H264-only %s %s crf=%.2f zd=%.1f | enc=%.3fms dec=%.3fms | %.3fM Y=%.3f U=%.3f V=%.3f YUV=%.3f\n",
   preset,tune,crf,zd,enc_ms,dec_ms,mbps,py,pu,pv,pb);
 return 0;
}
