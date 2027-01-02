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
#include <libavutil/motion_vector.h>
#include "lioncore.h"
static double nowms(void){ struct timespec ts; clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts); return ts.tv_sec*1000.0+ts.tv_nsec/1e6; }
typedef struct { uint8_t* data; size_t size; } Buf;
static const char* g_extra="";
static int base_encode(const uint8_t* base_yuv, int frames, int bw, int bh, const char* preset, double crf, double zone_delta, Buf** out_pkts, int* out_n, double* out_ms){
 const AVCodec* codec=avcodec_find_encoder_by_name("libx264");
 if(!codec){fprintf(stderr,"no libx264\n");return -1;}
 AVCodecContext* cc=avcodec_alloc_context3(codec);
 cc->width=bw; cc->height=bh; cc->pix_fmt=AV_PIX_FMT_YUV420P; cc->time_base=(AVRational){1,50}; cc->framerate=(AVRational){50,1};
 cc->thread_count=1; cc->thread_type=0; cc->gop_size=250; cc->max_b_frames=3;
 char buf[128]; snprintf(buf,sizeof(buf),"%.2f",crf);
 int r=av_opt_set(cc->priv_data,"preset",preset,0); if(r) fprintf(stderr,"preset opt %d\n",r);
 r=av_opt_set(cc->priv_data,"tune","psnr",0); if(r) fprintf(stderr,"tune opt %d\n",r);
 r=av_opt_set(cc->priv_data,"crf",buf,0); if(r) fprintf(stderr,"crf opt %d\n",r);
 char xp[768]; snprintf(xp,sizeof(xp),"scenecut=0:repeat-headers=1:threads=1:bframes=0:rc-lookahead=0:sync-lookahead=0:mbtree=0:subme=4:me=dia:merange=8");
 if(zone_delta!=0.0){ char z[128]; snprintf(z,sizeof(z),":zones=0,0,crf=%.2f",crf+zone_delta); strncat(xp,z,sizeof(xp)-strlen(xp)-1); }
 if(g_extra[0]){ strncat(xp,":",sizeof(xp)-strlen(xp)-1); strncat(xp,g_extra,sizeof(xp)-strlen(xp)-1); }
 r=av_opt_set(cc->priv_data,"x264-params",xp,0); if(r) fprintf(stderr,"xparams opt %d\n",r);
 r=avcodec_open2(cc,codec,NULL); if(r){fprintf(stderr,"open enc err %d\n",r);return -1;}
 size_t bsz=(size_t)bw*bh, bcsz=(size_t)(bw/2)*(bh/2), bfsz=bsz+2*bcsz;
 AVFrame* fr=av_frame_alloc(); fr->format=AV_PIX_FMT_YUV420P; fr->width=bw; fr->height=bh; av_frame_get_buffer(fr,32);
 int cap=frames*8+16; Buf* pkts=calloc(cap,sizeof(Buf)); int np=0;
 double t0=nowms();
 for(int f=0;f<frames;f++){
  av_frame_make_writable(fr);
  const uint8_t* src=base_yuv+(size_t)f*bfsz;
  for(int y=0;y<bh;y++) memcpy(fr->data[0]+y*fr->linesize[0], src+y*bw, bw);
  for(int p=1;p<2;p++){ const uint8_t* sp=src+bsz+(p-1)*bcsz; for(int y=0;y<bh/2;y++) memcpy(fr->data[p]+y*fr->linesize[p], sp+y*(bw/2), bw/2); }
  const uint8_t* sp=src+bsz+bcsz; for(int y=0;y<bh/2;y++) memcpy(fr->data[2]+y*fr->linesize[2], sp+y*(bw/2), bw/2);
  fr->pts=f;
  r=avcodec_send_frame(cc,fr); if(r){fprintf(stderr,"send frame %d err %d\n",f,r);return -1;}
  AVPacket* pkt=av_packet_alloc();
  while(avcodec_receive_packet(cc,pkt)==0){
   pkts[np].data=malloc(pkt->size); memcpy(pkts[np].data,pkt->data,pkt->size); pkts[np].size=pkt->size; np++;
   av_packet_unref(pkt);
   if(np>=cap){cap*=2; pkts=realloc(pkts,cap*sizeof(Buf));}
  }
  av_packet_free(&pkt);
 }
 r=avcodec_send_frame(cc,NULL);
 AVPacket* pkt=av_packet_alloc();
 while(avcodec_receive_packet(cc,pkt)==0){ pkts[np].data=malloc(pkt->size); memcpy(pkts[np].data,pkt->data,pkt->size); pkts[np].size=pkt->size; np++; av_packet_unref(pkt); }
 av_packet_free(&pkt);
 double t1=nowms();
 fprintf(stderr,"base encode internal %.3f ms/f, packets %d, extradata %d\n",(t1-t0)/frames,np,cc->extradata_size);
 *out_pkts=pkts; *out_n=np; *out_ms=(t1-t0)/frames;
 av_frame_free(&fr); avcodec_free_context(&cc);
 return 0;
}
static void extract_mvs(AVFrame* fr, uint8_t* grid, uint16_t* bestdist, int gw, int gh){
 memset(grid,0,(size_t)gw*gh*4); for(int i=0;i<gw*gh;i++) bestdist[i]=0xFFFF;
 AVFrameSideData* sd=av_frame_get_side_data(fr,AV_FRAME_DATA_MOTION_VECTORS);
 if(!sd) return;
 int nmv=sd->size/sizeof(AVMotionVector); AVMotionVector* mv=(AVMotionVector*)sd->data;
 for(int k=0;k<nmv;k++){
  if(mv[k].source>=0) continue;
  int hw=mv[k].w/2; if(hw<4) hw=4;
  int hh=mv[k].h/2; if(hh<4) hh=4;
  int gx0=(mv[k].dst_x-hw)/8-1, gx1=(mv[k].dst_x+hw)/8+1;
  int gy0=(mv[k].dst_y-hh)/8-1, gy1=(mv[k].dst_y+hh)/8+1;
  if(gx0<0) gx0=0; if(gy0<0) gy0=0; if(gx1>=gw) gx1=gw-1; if(gy1>=gh) gy1=gh-1;
  for(int gy=gy0;gy<=gy1;gy++) for(int gx=gx0;gx<=gx1;gx++){
   int cx=gx*8+4, cy=gy*8+4;
   int dx=cx-mv[k].dst_x, dy=cy-mv[k].dst_y;
   if(dx>=-hw && dx<=hw && dy>=-hh && dy<=hh){
    int d=dx*dx+dy*dy; int idx=gy*gw+gx;
    if(d < bestdist[idx]){
     bestdist[idx]=(uint16_t)d;
     int16_t mx=(int16_t)mv[k].motion_x, my=(int16_t)mv[k].motion_y;
     grid[idx*4]=(uint8_t)(mx&255); grid[idx*4+1]=(uint8_t)((mx>>8)&255);
     grid[idx*4+2]=(uint8_t)(my&255); grid[idx*4+3]=(uint8_t)((my>>8)&255);
    }
   }
  }
 }
}
static int base_decode(Buf* pkts, int np, int frames, int bw, int bh, uint8_t** recon_out, uint8_t** mv_out, double* ms, double* bytes_out){
 const AVCodec* codec=avcodec_find_decoder(AV_CODEC_ID_H264);
 AVCodecContext* dd=avcodec_alloc_context3(codec);
 dd->thread_count=1; dd->thread_type=0; dd->width=bw; dd->height=bh; dd->flags2 |= AV_CODEC_FLAG2_FAST | AV_CODEC_FLAG2_EXPORT_MVS;
 if(avcodec_open2(dd,codec,NULL)){fprintf(stderr,"open dec err\n");return -1;}
 size_t bsz=(size_t)bw*bh, bcsz=(size_t)(bw/2)*(bh/2), bfsz=bsz+2*bcsz;
 uint8_t* out=calloc((size_t)frames*bfsz,1); double total_bytes=0;
 int gw=(bw+7)/8, gh=(bh+7)/8; size_t gsz=(size_t)gw*gh*4;
 uint8_t* mvbuf=calloc((size_t)frames*gsz,1); uint16_t* bestdist=malloc((size_t)gw*gh*sizeof(uint16_t));
 int got=0; AVFrame* fr=av_frame_alloc(); AVPacket* pkt=av_packet_alloc();
 double t0=nowms();
 for(int i=0;i<np;i++){
  pkt->data=pkts[i].data; pkt->size=pkts[i].size; total_bytes+=pkts[i].size;
  if(avcodec_send_packet(dd,pkt)<0) continue;
  while(avcodec_receive_frame(dd,fr)==0){
   if(got<frames){
    uint8_t* dst=out+(size_t)got*bfsz;
    for(int y=0;y<bh;y++) memcpy(dst+y*bw, fr->data[0]+y*fr->linesize[0], bw);
    for(int p=1;p<2;p++) for(int y=0;y<bh/2;y++) memcpy(dst+bsz+(p-1)*bcsz+y*(bw/2), fr->data[p]+y*fr->linesize[p], bw/2);
    for(int y=0;y<bh/2;y++) memcpy(dst+bsz+bcsz+y*(bw/2), fr->data[2]+y*fr->linesize[2], bw/2);

    extract_mvs(fr, mvbuf+(size_t)got*gsz, bestdist, gw, gh);
   got++;
   }
   av_frame_unref(fr);
  }
 }
 avcodec_send_packet(dd,NULL);
 while(avcodec_receive_frame(dd,fr)==0){
  if(got<frames){
   uint8_t* dst=out+(size_t)got*bfsz;
   for(int y=0;y<bh;y++) memcpy(dst+y*bw, fr->data[0]+y*fr->linesize[0], bw);
   for(int p=1;p<2;p++) for(int y=0;y<bh/2;y++) memcpy(dst+bsz+(p-1)*bcsz+y*(bw/2), fr->data[p]+y*fr->linesize[p], bw/2);
   for(int y=0;y<bh/2;y++) memcpy(dst+bsz+bcsz+y*(bw/2), fr->data[2]+y*fr->linesize[2], bw/2);

    extract_mvs(fr, mvbuf+(size_t)got*gsz, bestdist, gw, gh);
   got++;
  }
  av_frame_unref(fr);
 }
 double t1=nowms();
 *ms=(t1-t0)/frames; *recon_out=out; *mv_out=mvbuf; free(bestdist); if(bytes_out)*bytes_out=total_bytes;
 fprintf(stderr,"base decode internal %.3f ms/f, got %d\n",*ms,got);
 av_packet_free(&pkt); av_frame_free(&fr); avcodec_free_context(&dd);
 return got==frames?0:-1;
}
int main(int argc,char**argv){
 if(argc>12) g_extra=argv[12];
 if(argc<8){fprintf(stderr,"usage: %s src.yuv base_src.yuv frames W H qshift lambda mode_cost2 preset crf zone_delta [extra_x264_params] (base: zero-latency veryfast+subme4; negative mode_cost2 enables experimental screen mode)\n",argv[0]);return 1;}
 const char* srcp=argv[1]; const char* basep=argv[2]; int frames=atoi(argv[3]); int W=atoi(argv[4]),H=atoi(argv[5]);
 int qshift=atoi(argv[6]); long long lambda=atoll(argv[7]); int mc2=atoi(argv[8]);
 const char* preset=argv[9]; double crf=atof(argv[10]); double zd=atof(argv[11]);
 int bw=W/2,bh=H/2;
 size_t ysz=(size_t)W*H, csz=(size_t)(W/2)*(H/2), fsz=ysz+2*csz;
 size_t bysz=(size_t)bw*bh, bcsz=(size_t)(bw/2)*(bh/2), bfsz=bysz+2*bcsz;
 uint8_t* src=malloc((size_t)frames*fsz); FILE*fs=fopen(srcp,"rb"); if(!fs||fread(src,1,(size_t)frames*fsz,fs)!=(size_t)frames*fsz){fprintf(stderr,"src read fail\n");return 1;} fclose(fs);
 uint8_t* bsrc=malloc((size_t)frames*bfsz); FILE*fb=fopen(basep,"rb"); if(!fb||fread(bsrc,1,(size_t)frames*bfsz,fb)!=(size_t)frames*bfsz){fprintf(stderr,"base read fail\n");return 1;} fclose(fb);
 Buf* pkts=NULL; int np=0; double base_enc_ms=0; av_log_set_level(AV_LOG_ERROR); if(base_encode(bsrc,frames,bw,bh,preset,crf,zd,&pkts,&np,&base_enc_ms))return 1;
 uint8_t* brec=NULL; uint8_t* bmv=NULL; double base_dec_ms=0, base_bytes=0;
 if(base_decode(pkts,np,frames,bw,bh,&brec,&bmv,&base_dec_ms,&base_bytes))return 1;
 int gw=(bw+7)/8, gh=(bh+7)/8; size_t gsz=(size_t)gw*gh*4;
 // enhancement encode
 size_t psz=ysz*2, pcz=csz*2;
 uint8_t *epy0=calloc(psz,1),*epu0=calloc(pcz,1),*epv0=calloc(pcz,1);
 uint8_t *epy1=calloc(psz,1),*epu1=calloc(pcz,1),*epv1=calloc(pcz,1);
 uint8_t *dpy0=calloc(psz,1),*dpu0=calloc(pcz,1),*dpv0=calloc(pcz,1);
 uint8_t *dpy1=calloc(psz,1),*dpu1=calloc(pcz,1),*dpv1=calloc(pcz,1);
 uint8_t *epy=epy0,*epu=epu0,*epv=epv0,*ecpy=epy1,*ecpu=epu1,*ecpv=epv1;
 uint8_t *dpy=dpy0,*dpu=dpu0,*dpv=dpv0,*dcpy=dpy1,*dcpu=dpu1,*dcpv=dpv1;
 size_t dylen=(size_t)(W/8)*(H/8)*4+16, dclen=(size_t)(W/4)*(H/4)*4+16;
 uint8_t *edy0=calloc(dylen,1),*edu0=calloc(dclen,1),*edv0=calloc(dclen,1);
 uint8_t *edy1=calloc(dylen,1),*edu1=calloc(dclen,1),*edv1=calloc(dclen,1);
 uint8_t *ddy0=calloc(dylen,1),*ddu0=calloc(dclen,1),*ddv0=calloc(dclen,1);
 uint8_t *ddy1=calloc(dylen,1),*ddu1=calloc(dclen,1),*ddv1=calloc(dclen,1);
 uint8_t *edy=edy0,*edu=edu0,*edv=edv0,*ecdy=edy1,*ecdu=edu1,*ecdv=edv1;
 uint8_t *ddy=ddy0,*ddu=ddu0,*ddv=ddv0,*dcdy=ddy1,*dcdu=ddu1,*dcdv=ddv1;
 uint8_t *pred=malloc(ysz*2),*tmp=malloc(bysz*2);
 size_t bcap=4*1024*1024; uint8_t* bs=malloc(bcap);
 size_t* bs_sizes=calloc(frames,sizeof(size_t));
 uint8_t** bs_frames=calloc(frames,sizeof(uint8_t*));
 double enc_ms=0,dec_ms=0; double tiny=0;
 for(int f=0;f<frames;f++){
  const uint8_t* s=src+(size_t)f*fsz; const uint8_t* b=brec+(size_t)f*bfsz;
  double t0=nowms();
  long long n=lc_lcevc_encode_frame(s,ysz,W, s+ysz,csz,W/2, s+ysz+csz,csz,W/2,
    b,bysz,bw, b+bysz,bcsz,bw/2, b+bysz+bcsz,bcsz,bw/2,
    epy,psz,W*2, epu,pcz,W, epv,pcz,W,
    ecpy,psz,W*2, ecpu,pcz,W, ecpv,pcz,W,
    edy,dylen, edu,dclen, edv,dclen,
    pred,ysz*2, tmp,bysz*2, bs,bcap, W,H,(uint32_t)qshift,(int64_t)lambda,(int64_t)mc2, f>0, bmv?bmv+(size_t)f*gsz:(const uint8_t*)"", bmv?gsz:0);
  double t1=nowms(); enc_ms+=t1-t0;
  if(n<0){fprintf(stderr,"enh encode fail f%d n%lld\n",f,n);return 1;}
  bs_sizes[f]=n; bs_frames[f]=malloc(n); memcpy(bs_frames[f],bs,n);
  uint8_t* t;
  t=epy;epy=ecpy;ecpy=t; t=epu;epu=ecpu;ecpu=t; t=epv;epv=ecpv;ecpv=t;
  t=edy;edy=ecdy;ecdy=t; t=edu;edu=ecdu;ecdu=t; t=edv;edv=ecdv;ecdv=t;
 }
 uint8_t* out=malloc(fsz);
 double ty=0,tot=0,enh_bytes=0,tu=0,tv=0; double su=0,sv=0;
 for(int f=0;f<frames;f++){
  const uint8_t* s=src+(size_t)f*fsz; const uint8_t* b=brec+(size_t)f*bfsz;
  double t0=nowms();
  int r=lc_lcevc_decode_frame(b,bysz,bw, b+bysz,bcsz,bw/2, b+bysz+bcsz,bcsz,bw/2,
    dpy,psz,W*2, dpu,pcz,W, dpv,pcz,W,
    dcpy,psz,W*2, dcpu,pcz,W, dcpv,pcz,W,
    ddy,dylen, ddu,dclen, ddv,dclen,
    out,ysz,W, out+ysz,csz,W/2, out+ysz+csz,csz,W/2,
    bs_frames[f],bs_sizes[f], W,H, bmv?bmv+(size_t)f*gsz:(const uint8_t*)"", bmv?gsz:0);
  double t1=nowms(); dec_ms+=t1-t0;
  if(r){fprintf(stderr,"enh decode fail %d f%d\n",r,f);return 1;}
  float* pf=(float*)out; (void)pf;
  for(size_t i=0;i<ysz;i++){ double d=(double)out[i]-s[i]; ty+=d*d; tot+=d*d; }
  for(size_t i=ysz;i<ysz+csz;i++){ double d=(double)out[i]-s[i]; tu+=d*d; tot+=d*d; }
  for(size_t i=ysz+csz;i<fsz;i++){ double d=(double)out[i]-s[i]; tv+=d*d; tot+=d*d; }
  enh_bytes+=bs_sizes[f];
  uint8_t* t;
  t=dpy;dpy=dcpy;dcpy=t; t=dpu;dpu=dcpu;dcpu=t; t=dpv;dpv=dcpv;dcpv=t;
  t=ddy;ddy=dcdy;dcdy=t; t=ddu;ddu=dcdu;dcdu=t; t=ddv;ddv=dcdv;dcdv=t;
 }
 if(memcmp(epy,dpy,psz)||memcmp(epu,dpu,pcz)||memcmp(epv,dpv,pcz)) fprintf(stderr,"WARN final prev mismatch\n");
 double ypsnr=10*log10(255.0*255.0/(ty/((double)frames*ysz)));
 double yuvpsnr=10*log10(255.0*255.0/(tot/((double)frames*fsz)));
 double upsnr=10*log10(255.0*255.0/(tu/((double)frames*csz)));
 double vpsnr=10*log10(255.0*255.0/(tv/((double)frames*csz)));
 double dur=(double)frames/50.0;
 double base_mbps=base_bytes*8/dur/1e6;
 double enh_mbps=enh_bytes*8/dur/1e6;
 printf("base=%s crf%.2f zd%.1f | base_enc=%.2fms base_dec=%.2fms enh_enc=%.2fms enh_dec=%.2fms | total_enc=%.2fms total_dec=%.2fms | base=%.3fM enh=%.3fM tot=%.3fM Y=%.3f YUV=%.3f\n",
  preset,crf,zd,base_enc_ms,base_dec_ms,enc_ms/frames,dec_ms/frames,base_enc_ms+base_dec_ms+enc_ms/frames,base_dec_ms+dec_ms/frames,base_mbps,enh_mbps,base_mbps+enh_mbps,ypsnr,yuvpsnr);
 printf("  U=%.3f V=%.3f\n",upsnr,vpsnr);
 return 0;
}
