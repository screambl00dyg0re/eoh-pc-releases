/* SPDX-License-Identifier: GPL-2.0-or-later */
/* libScePngDec, libScePngEnc, libSceJpegDec, libSceJpegEnc over FFmpeg.
 * In Eyes of Heaven they are reached through the SDK texture tool (encdec.cpp): PNG and JPEG
 * pictures turned into RGBA textures, and textures written back as PNG or JPEG. Layouts are the
 * SDK's (as shadPS4 has them for PNG and the JPEG encoder; the JPEG decoder's from the game's call,
 * FUN_00e35e50). A handle is the memory the game gives Create, marked with a tag. */
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>

#define PNG_DEC_INVALID_ADDR ((int32_t)0x80690001)
#define PNG_DEC_INVALID_SIZE ((int32_t)0x80690002)
#define PNG_DEC_INVALID_PARAM ((int32_t)0x80690003)
#define PNG_DEC_INVALID_HANDLE ((int32_t)0x80690004)
#define PNG_DEC_INVALID_DATA ((int32_t)0x80690010)
#define PNG_DEC_DECODE_ERROR ((int32_t)0x80690012)
#define PNG_ENC_INVALID_ADDR ((int32_t)0x80690101)
#define PNG_ENC_INVALID_SIZE ((int32_t)0x80690102)
#define PNG_ENC_INVALID_PARAM ((int32_t)0x80690103)
#define PNG_ENC_INVALID_HANDLE ((int32_t)0x80690104)
#define PNG_ENC_DATA_OVERFLOW ((int32_t)0x80690110)
#define PNG_ENC_FATAL ((int32_t)0x80690120)
/* The JPEG decoder's codes follow the PNG decoder's pattern in its own range (0x8065xxxx, where the
 * encoder's are 0x806501xx). */
#define JPEG_DEC_INVALID_ADDR ((int32_t)0x80650001)
#define JPEG_DEC_INVALID_SIZE ((int32_t)0x80650002)
#define JPEG_DEC_INVALID_PARAM ((int32_t)0x80650003)
#define JPEG_DEC_INVALID_HANDLE ((int32_t)0x80650004)
#define JPEG_DEC_INVALID_DATA ((int32_t)0x80650010)
#define JPEG_ENC_INVALID_ADDR ((int32_t)0x80650101)
#define JPEG_ENC_INVALID_SIZE ((int32_t)0x80650102)
#define JPEG_ENC_INVALID_PARAM ((int32_t)0x80650103)
#define JPEG_ENC_INVALID_HANDLE ((int32_t)0x80650104)

#define HANDLE_MEMORY 256
enum { TAG_PNG_DEC=0x50444543, TAG_PNG_ENC=0x50454e43, TAG_JPEG_DEC=0x4a444543, TAG_JPEG_ENC=0x4a454e43 };
static int32_t make_handle(void *memory, uint32_t size, uint32_t tag, void **handle) {
    if (size<HANDLE_MEMORY) return -1;
    memset(memory,0,HANDLE_MEMORY);
    memcpy(memory,&tag,4);
    *handle=memory;
    return 0;
}
static int is_handle(const void *handle, uint32_t tag) {
    uint32_t value;
    if (!handle) return 0;
    memcpy(&value,handle,4);
    return value==tag;
}
static void drop_handle(void *handle) { if (handle) memset(handle,0,4); }

/* Decodes one picture; NULL when FFmpeg cannot. */
static AVFrame *decode_picture(enum AVCodecID id, const unsigned char *data, uint32_t size) {
    const AVCodec *codec=avcodec_find_decoder(id);
    if (!codec || !data || !size) return NULL;
    AVCodecContext *context=avcodec_alloc_context3(codec);
    AVPacket *packet=av_packet_alloc();
    AVFrame *frame=av_frame_alloc();
    unsigned char *copy=av_malloc((size_t)size+AV_INPUT_BUFFER_PADDING_SIZE);
    int ok=context && packet && frame && copy && avcodec_open2(context,codec,NULL)>=0;
    if (ok) {
        memcpy(copy,data,size);
        memset(copy+size,0,AV_INPUT_BUFFER_PADDING_SIZE);
        packet->data=copy; packet->size=(int)size;
        ok=avcodec_send_packet(context,packet)>=0;
        if (ok && avcodec_receive_frame(context,frame)<0) {
            avcodec_send_packet(context,NULL);
            ok=avcodec_receive_frame(context,frame)>=0;
        }
    }
    av_free(copy);
    av_packet_free(&packet);
    avcodec_free_context(&context);
    if (!ok) av_frame_free(&frame);
    return frame;
}
/* Writes the frame as 8-bit RGBA (bgra: BGRA) of width x height at pitch bytes per row. alpha >= 0:
 * the alpha bytes become that value (the picture had no alpha of its own). */
static int convert_picture(const AVFrame *frame, unsigned char *out, uint32_t width, uint32_t height,
                           uint32_t pitch, int bgra, int alpha) {
    struct SwsContext *sws=sws_getContext(frame->width,frame->height,(enum AVPixelFormat)frame->format,
                                          (int)width,(int)height,bgra ? AV_PIX_FMT_BGRA : AV_PIX_FMT_RGBA,
                                          SWS_BICUBIC,NULL,NULL,NULL);
    if (!sws) return 0;
    uint8_t *planes[4]={out,NULL,NULL,NULL};
    int strides[4]={(int)pitch,0,0,0};
    const int rows=sws_scale(sws,(const uint8_t *const *)frame->data,frame->linesize,0,frame->height,planes,strides);
    sws_freeContext(sws);
    if (rows!=(int)height) return 0;
    if (alpha>=0)
        for (uint32_t y=0;y<height;++y)
            for (uint32_t x=0;x<width;++x) out[(size_t)y*pitch+x*4+3]=(unsigned char)alpha;
    return 1;
}
/* Encodes width x height pixels (RGBA, BGRA or 8-bit grey) to PNG or JPEG; the packet or NULL. */
static AVPacket *encode_picture(enum AVCodecID id, enum AVPixelFormat target, int quality,
                                const unsigned char *image, uint32_t width, uint32_t height,
                                uint32_t pitch, enum AVPixelFormat source) {
    const AVCodec *codec=avcodec_find_encoder(id);
    if (!codec || !width || !height) return NULL;
    AVCodecContext *context=avcodec_alloc_context3(codec);
    AVFrame *frame=av_frame_alloc();
    AVPacket *packet=av_packet_alloc();
    struct SwsContext *sws=NULL;
    int ok=context && frame && packet;
    if (ok) {
        context->width=(int)width; context->height=(int)height;
        context->pix_fmt=target;
        context->time_base=(AVRational){1,25};
        context->color_range=AVCOL_RANGE_JPEG;
        if (quality>0) { context->flags|=AV_CODEC_FLAG_QSCALE; context->global_quality=FF_QP2LAMBDA*quality; }
        ok=avcodec_open2(context,codec,NULL)>=0;
    }
    if (ok) {
        frame->format=target; frame->width=(int)width; frame->height=(int)height;
        ok=av_frame_get_buffer(frame,0)>=0;
    }
    if (ok) {
        sws=sws_getContext((int)width,(int)height,source,(int)width,(int)height,target,SWS_BICUBIC,NULL,NULL,NULL);
        const uint8_t *planes[4]={image,NULL,NULL,NULL};
        int strides[4]={(int)pitch,0,0,0};
        ok=sws && sws_scale(sws,planes,strides,0,(int)height,frame->data,frame->linesize)==(int)height;
    }
    if (ok) ok=avcodec_send_frame(context,frame)>=0 && avcodec_send_frame(context,NULL)>=0 &&
               avcodec_receive_packet(context,packet)>=0;
    sws_freeContext(sws);
    av_frame_free(&frame);
    avcodec_free_context(&context);
    if (!ok) av_packet_free(&packet);
    return packet;
}

/* ---- PNG decoder ---- */
typedef struct { uint32_t width, height; uint16_t color_space, bit_depth; uint32_t flags; } PngInfo;
static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3]; }
/* IHDR and whether a tRNS chunk comes before the pixels; 0 when it is no PNG. */
static int png_header(const unsigned char *data, uint32_t size, PngInfo *info) {
    static const unsigned char signature[8]={0x89,'P','N','G','\r','\n',0x1a,'\n'};
    if (!data || size<33 || memcmp(data,signature,8) || memcmp(data+12,"IHDR",4)) return 0;
    static const uint16_t spaces[7]={2,0,3,4,18,0,19}; /* by PNG colour type: grey, RGB, palette, grey+alpha, RGBA */
    const unsigned type=data[25];
    if (type>6 || !spaces[type]) return 0;
    memset(info,0,sizeof(*info));
    info->width=be32(data+16); info->height=be32(data+20);
    info->bit_depth=data[24]; info->color_space=spaces[type];
    if (data[28]==1) info->flags|=1;                     /* Adam7 */
    for (uint64_t at=8; at+8<=size;) {
        const uint32_t length=be32(data+at);
        if (!memcmp(data+at+4,"IDAT",4)) break;
        if (!memcmp(data+at+4,"tRNS",4)) { info->flags|=2; break; }
        at+=12+(uint64_t)length;
    }
    return 1;
}
typedef struct { const unsigned char *png; uint32_t size, reserved; } PngParseParam;
static ABI int32_t png_dec_parse_header(const PngParseParam *param, PngInfo *info) {
    if (!param || !info) return PNG_DEC_INVALID_PARAM;
    if (!param->png) return PNG_DEC_INVALID_ADDR;
    return png_header(param->png,param->size,info) ? 0 : PNG_DEC_INVALID_DATA;
}
typedef struct { uint32_t this_size, attribute, max_width; } PngDecCreateParam;
static ABI int32_t png_dec_query_memory(const PngDecCreateParam *param) {
    if (!param || param->attribute>1) return PNG_DEC_INVALID_PARAM;
    if (param->max_width-1>1000000) return PNG_DEC_INVALID_SIZE;
    return HANDLE_MEMORY;
}
static ABI int32_t png_dec_create(const PngDecCreateParam *param, void *memory, uint32_t size, void **handle) {
    if (!param || param->attribute>1 || !handle) return PNG_DEC_INVALID_PARAM;
    if (!memory) return PNG_DEC_INVALID_ADDR;
    if (param->max_width-1>1000000) return PNG_DEC_INVALID_SIZE;
    return make_handle(memory,size,TAG_PNG_DEC,handle) ? PNG_DEC_INVALID_SIZE : 0;
}
typedef struct {
    const unsigned char *png; unsigned char *image;
    uint32_t png_size, image_size;
    uint16_t pixel_format, alpha; uint32_t pitch;
} PngDecodeParam;
static ABI int32_t png_dec_decode(void *handle, const PngDecodeParam *param, PngInfo *info) {
    if (!is_handle(handle,TAG_PNG_DEC)) return PNG_DEC_INVALID_HANDLE;
    if (!param) return PNG_DEC_INVALID_PARAM;
    if (!param->png || !param->image) return PNG_DEC_INVALID_ADDR;
    PngInfo header;
    if (!png_header(param->png,param->png_size,&header)) return PNG_DEC_INVALID_DATA;
    if (info) *info=header;
    const uint32_t pitch=param->pitch ? param->pitch : header.width*4;
    if (pitch<header.width*4 || (uint64_t)pitch*(header.height-1)+header.width*4>param->image_size) return PNG_DEC_INVALID_SIZE;
    AVFrame *frame=decode_picture(AV_CODEC_ID_PNG,param->png,param->png_size);
    if (!frame) return PNG_DEC_DECODE_ERROR;
    /* Grey, RGB and palette pictures without tRNS get alpha_value; the others keep their alpha. */
    const int filler=header.color_space!=18 && header.color_space!=19 && !(header.flags&2);
    const int ok=convert_picture(frame,param->image,header.width,header.height,pitch,param->pixel_format==1,
                                 filler ? param->alpha : -1);
    av_frame_free(&frame);
    if (!ok) return PNG_DEC_DECODE_ERROR;
    return header.width>32767 || header.height>32767 ? 0 : (int32_t)(header.width<<16|header.height);
}
static ABI int32_t png_dec_delete(void *handle) {
    if (!is_handle(handle,TAG_PNG_DEC)) return PNG_DEC_INVALID_HANDLE;
    drop_handle(handle); return 0;
}

/* ---- PNG encoder ---- */
typedef struct { uint32_t this_size, attribute, max_width, max_filters; } PngEncCreateParam;
static ABI int32_t png_enc_query_memory(const PngEncCreateParam *param) {
    if (!param) return PNG_ENC_INVALID_ADDR;
    if (param->attribute || param->max_filters>5) return PNG_ENC_INVALID_PARAM;
    if (param->max_width-1>1000000) return PNG_ENC_INVALID_SIZE;
    return HANDLE_MEMORY;
}
static ABI int32_t png_enc_create(const PngEncCreateParam *param, void *memory, uint32_t size, void **handle) {
    if (!param || !memory || !handle) return PNG_ENC_INVALID_ADDR;
    if (param->attribute || param->max_filters>5) return PNG_ENC_INVALID_PARAM;
    return make_handle(memory,size,TAG_PNG_ENC,handle) ? PNG_ENC_INVALID_SIZE : 0;
}
typedef struct {
    const unsigned char *image; unsigned char *png;
    uint32_t image_size, png_size, width, height, pitch;
    uint16_t pixel_format, color_space, bit_depth, clut_number, filter_type, compression_level;
} PngEncodeParam;
typedef struct { uint32_t data_size, processed_height; } EncodeOutput;
static ABI int32_t png_enc_encode(void *handle, const PngEncodeParam *param, EncodeOutput *output) {
    if (!is_handle(handle,TAG_PNG_ENC)) return PNG_ENC_INVALID_HANDLE;
    if (!param) return PNG_ENC_INVALID_PARAM;
    if (!param->image || !param->png) return PNG_ENC_INVALID_ADDR;
    /* RGB (3) or RGBA (19), 8 bits: what the game asks for (RGBA). */
    if (param->bit_depth!=8 || (param->color_space!=3 && param->color_space!=19) || param->pixel_format>1)
        return PNG_ENC_INVALID_PARAM;
    const uint32_t pitch=param->pitch ? param->pitch : param->width*4;
    if (!param->width || !param->height || (uint64_t)pitch*(param->height-1)+param->width*4>param->image_size) return PNG_ENC_INVALID_SIZE;
    AVPacket *packet=encode_picture(AV_CODEC_ID_PNG,param->color_space==19 ? AV_PIX_FMT_RGBA : AV_PIX_FMT_RGB24,0,
                                    param->image,param->width,param->height,pitch,
                                    param->pixel_format==1 ? AV_PIX_FMT_BGRA : AV_PIX_FMT_RGBA);
    if (!packet) return PNG_ENC_FATAL;
    const uint32_t size=(uint32_t)packet->size;
    const int fits=size<=param->png_size;
    if (fits) memcpy(param->png,packet->data,size);
    av_packet_free(&packet);
    if (output) { output->data_size=fits ? size : 0; output->processed_height=fits ? param->height : 0; }
    return fits ? (int32_t)size : PNG_ENC_DATA_OVERFLOW;
}
static ABI int32_t png_enc_delete(void *handle) {
    if (!is_handle(handle,TAG_PNG_ENC)) return PNG_ENC_INVALID_HANDLE;
    drop_handle(handle); return 0;
}

/* ---- JPEG decoder ----
 * ParseParam: jpeg, size, u16 decode mode, u16 down scale (1, 2, 4, 8). ImageInfo (32 bytes as the
 * game uses it): width, height, then what it reads back: 0x14 the work memory it allocates for
 * Decode, 0x18 and 0x1c the two values it copies into CreateParam. DecodeParam: jpeg, image, work,
 * jpeg size, image size, work size, u16 decode mode, u16 down scale, u16 pixel format, u16 alpha,
 * u32 pitch. */
typedef struct { const unsigned char *jpeg; uint32_t size; uint16_t mode, down_scale; } JpegParseParam;
typedef struct {
    uint32_t width, height;
    uint16_t color_space, image_format, sampling, reserved;
    uint32_t output_width, work_size, create_a, create_b;
} JpegInfo;
#define JPEG_WORK 256
static int jpeg_scale(uint16_t value) { return value==2 || value==4 || value==8 ? value : 1; }
/* Size, colours and sampling from the frame header (SOF0-SOF3, SOF5-7, SOF9-11, SOF13-15). */
static int jpeg_header(const unsigned char *data, uint32_t size, uint16_t down_scale, JpegInfo *info) {
    if (!data || size<4 || data[0]!=0xFF || data[1]!=0xD8) return 0;
    for (uint32_t at=2; at+4<=size;) {
        if (data[at]!=0xFF) return 0;
        const unsigned marker=data[at+1];
        if (marker==0xFF) { ++at; continue; }
        if (marker==0xD8 || marker==0x01 || (marker>=0xD0 && marker<=0xD7)) { at+=2; continue; }
        const uint32_t length=(uint32_t)data[at+2]<<8|data[at+3];
        if (marker>=0xC0 && marker<=0xCF && marker!=0xC4 && marker!=0xC8 && marker!=0xCC) {
            if (at+4+length-2>size || length<8) return 0;
            const unsigned char *f=data+at+4;
            const int scale=jpeg_scale(down_scale);
            memset(info,0,sizeof(*info));
            info->height=(uint32_t)f[1]<<8|f[2];
            info->width=(uint32_t)f[3]<<8|f[4];
            const unsigned components=f[5];
            info->color_space=components==1 ? 2 : 1;             /* grey, YCbCr */
            if (components>=3 && length>=8+3*3) {
                const unsigned h=f[7]>>4, v=f[7]&15;               /* the first component's factors */
                info->sampling=h==2 && v==2 ? 2 : h==2 ? 1 : 0;   /* 4:2:0, 4:2:2, full */
            }
            info->output_width=(info->width+(uint32_t)scale-1)/(uint32_t)scale;
            info->work_size=JPEG_WORK;
            info->create_a=0; info->create_b=info->output_width;
            return info->width && info->height;
        }
        at+=2+length;
    }
    return 0;
}
static ABI int32_t jpeg_dec_parse_header(const JpegParseParam *param, JpegInfo *info) {
    if (!param || !info) return JPEG_DEC_INVALID_PARAM;
    if (!param->jpeg) return JPEG_DEC_INVALID_ADDR;
    return jpeg_header(param->jpeg,param->size,param->down_scale,info) ? 0 : JPEG_DEC_INVALID_DATA;
}
typedef struct { uint32_t this_size, a, b; } JpegDecCreateParam;
static ABI int32_t jpeg_dec_query_memory(const JpegDecCreateParam *param) {
    return param ? HANDLE_MEMORY : JPEG_DEC_INVALID_PARAM;
}
static ABI int32_t jpeg_dec_create(const JpegDecCreateParam *param, void *memory, uint32_t size, void **handle) {
    if (!param || !handle) return JPEG_DEC_INVALID_PARAM;
    if (!memory) return JPEG_DEC_INVALID_ADDR;
    return make_handle(memory,size,TAG_JPEG_DEC,handle) ? JPEG_DEC_INVALID_SIZE : 0;
}
typedef struct {
    const unsigned char *jpeg; unsigned char *image; void *work;
    uint32_t jpeg_size, image_size, work_size;
    uint16_t mode, down_scale, pixel_format, alpha; uint32_t pitch;
} JpegDecodeParam;
static ABI int32_t jpeg_dec_decode(void *handle, const JpegDecodeParam *param, JpegInfo *info) {
    if (!is_handle(handle,TAG_JPEG_DEC)) return JPEG_DEC_INVALID_HANDLE;
    if (!param) return JPEG_DEC_INVALID_PARAM;
    if (!param->jpeg || !param->image) return JPEG_DEC_INVALID_ADDR;
    JpegInfo header;
    if (!jpeg_header(param->jpeg,param->jpeg_size,param->down_scale,&header)) return JPEG_DEC_INVALID_DATA;
    if (info) *info=header;
    const int scale=jpeg_scale(param->down_scale);
    const uint32_t width=header.output_width, height=(header.height+(uint32_t)scale-1)/(uint32_t)scale;
    const uint32_t pitch=param->pitch ? param->pitch : width*4;
    if (pitch<width*4 || (uint64_t)pitch*(height-1)+width*4>param->image_size) return JPEG_DEC_INVALID_SIZE;
    AVFrame *frame=decode_picture(AV_CODEC_ID_MJPEG,param->jpeg,param->jpeg_size);
    if (!frame) return JPEG_DEC_INVALID_DATA;
    const int ok=convert_picture(frame,param->image,width,height,pitch,param->pixel_format==1,param->alpha);
    av_frame_free(&frame);
    return ok ? 0 : JPEG_DEC_INVALID_DATA;
}
static ABI int32_t jpeg_dec_delete(void *handle) {
    if (!is_handle(handle,TAG_JPEG_DEC)) return JPEG_DEC_INVALID_HANDLE;
    drop_handle(handle); return 0;
}

/* ---- JPEG encoder ---- */
typedef struct { uint32_t size, attribute; } JpegEncCreateParam;
static ABI int32_t jpeg_enc_query_memory(const JpegEncCreateParam *param) {
    if (!param) return JPEG_ENC_INVALID_ADDR;
    if (param->size!=sizeof(*param) || param->attribute) return JPEG_ENC_INVALID_PARAM;
    return HANDLE_MEMORY;
}
static ABI int32_t jpeg_enc_create(const JpegEncCreateParam *param, void *memory, uint32_t size, void **handle) {
    if (!param || !memory || !handle) return JPEG_ENC_INVALID_ADDR;
    if (param->size!=sizeof(*param) || param->attribute) return JPEG_ENC_INVALID_PARAM;
    return make_handle(memory,size,TAG_JPEG_ENC,handle) ? JPEG_ENC_INVALID_SIZE : 0;
}
typedef struct {
    const unsigned char *image; unsigned char *jpeg;
    uint32_t image_size, jpeg_size, width, height, pitch;
    uint16_t pixel_format, mode, color_space; uint8_t sampling, ratio; int32_t restart_interval;
} JpegEncodeParam;
static ABI int32_t jpeg_enc_encode(void *handle, const JpegEncodeParam *param, EncodeOutput *output) {
    if (!is_handle(handle,TAG_JPEG_ENC)) return JPEG_ENC_INVALID_HANDLE;
    if (!param) return JPEG_ENC_INVALID_PARAM;
    if (!param->image || !param->jpeg) return JPEG_ENC_INVALID_ADDR;
    enum AVPixelFormat source;
    uint32_t bytes;
    switch (param->pixel_format) {
    case 0: source=AV_PIX_FMT_RGBA; bytes=4; break;
    case 1: source=AV_PIX_FMT_BGRA; bytes=4; break;
    case 10: source=AV_PIX_FMT_YUYV422; bytes=2; break;
    case 11: source=AV_PIX_FMT_GRAY8; bytes=1; break;
    default: return JPEG_ENC_INVALID_PARAM;
    }
    if (param->sampling>2 || (param->color_space!=1 && param->color_space!=2)) return JPEG_ENC_INVALID_PARAM;
    const uint32_t pitch=param->pitch ? param->pitch : param->width*bytes;
    if (!param->width || !param->height || (uint64_t)pitch*(param->height-1)+param->width*bytes>param->image_size) return JPEG_ENC_INVALID_SIZE;
    const enum AVPixelFormat target=param->color_space==2 ? AV_PIX_FMT_GRAY8 :
        param->sampling==2 ? AV_PIX_FMT_YUVJ420P : param->sampling==1 ? AV_PIX_FMT_YUVJ422P : AV_PIX_FMT_YUVJ444P;
    /* Compression ratio 1 (best) to 255 as FFmpeg's scale 2 to 31; 0: a high quality default. */
    const int quality=param->ratio ? 2+(param->ratio-1)*29/254 : 3;
    AVPacket *packet=encode_picture(AV_CODEC_ID_MJPEG,target,quality,param->image,param->width,param->height,pitch,source);
    if (!packet) return JPEG_ENC_INVALID_PARAM;
    const uint32_t size=(uint32_t)packet->size;
    const int fits=size<=param->jpeg_size;
    if (fits) memcpy(param->jpeg,packet->data,size);
    av_packet_free(&packet);
    if (!fits) return JPEG_ENC_INVALID_SIZE;
    if (output) { output->data_size=size; output->processed_height=param->height; }
    return 0;
}
static ABI int32_t jpeg_enc_delete(void *handle) {
    if (!is_handle(handle,TAG_JPEG_ENC)) return JPEG_ENC_INVALID_HANDLE;
    drop_handle(handle); return 0;
}

static const RuntimeExport exports[]={
    {"scePngDecParseHeader",png_dec_parse_header}, {"scePngDecQueryMemorySize",png_dec_query_memory},
    {"scePngDecCreate",png_dec_create}, {"scePngDecDecode",png_dec_decode}, {"scePngDecDelete",png_dec_delete},
    {"scePngEncQueryMemorySize",png_enc_query_memory}, {"scePngEncCreate",png_enc_create},
    {"scePngEncEncode",png_enc_encode}, {"scePngEncDelete",png_enc_delete},
    {"sceJpegDecParseHeader",jpeg_dec_parse_header}, {"sceJpegDecQueryMemorySize",jpeg_dec_query_memory},
    {"sceJpegDecCreate",jpeg_dec_create}, {"sceJpegDecDecode",jpeg_dec_decode}, {"sceJpegDecDelete",jpeg_dec_delete},
    {"sceJpegEncQueryMemorySize",jpeg_enc_query_memory}, {"sceJpegEncCreate",jpeg_enc_create},
    {"sceJpegEncEncode",jpeg_enc_encode}, {"sceJpegEncDelete",jpeg_enc_delete},
};
uintptr_t runtime_image_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
