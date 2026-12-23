/* SPDX-License-Identifier: GPL-2.0-or-later */
/* PNG and JPEG through the game-facing functions: encode a test picture, read its header, decode it
 * back (with a row pitch and the alpha filler) and compare. */
#include "../src/runtime_image.c"
#include <stdio.h>
#include <stdlib.h>

/* Checks that also run in release builds (CMake passes -DNDEBUG). */
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL: %s:%d: %s\n",__FILE__,__LINE__,#x); exit(1); } } while (0)

uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) { (void)table; (void)count; (void)nid; return 0; }

enum { W=37, H=21 };
static unsigned char picture[H][W][4];
static unsigned char memory[HANDLE_MEMORY];

static void fill(void) {
    for (int y=0;y<H;++y) for (int x=0;x<W;++x) {
        picture[y][x][0]=(unsigned char)(x*6); picture[y][x][1]=(unsigned char)(y*12);
        picture[y][x][2]=(unsigned char)(255-x*6); picture[y][x][3]=(unsigned char)(x*y);
    }
}
static int max_error(const unsigned char *out, uint32_t pitch, int channels) {
    int worst=0;
    for (int y=0;y<H;++y) for (int x=0;x<W;++x) for (int c=0;c<channels;++c) {
        int d=out[(size_t)y*pitch+x*4+c]-picture[y][x][c];
        if (d<0) d=-d;
        if (d>worst) worst=d;
    }
    return worst;
}

static void test_png(void) {
    void *encoder=NULL, *decoder=NULL;
    PngEncCreateParam ec={16,0,W,4};
    CHECK(png_enc_query_memory(&ec)==HANDLE_MEMORY);
    CHECK(png_enc_create(&ec,memory,sizeof(memory),&encoder)==0);
    static unsigned char png[65536];
    PngEncodeParam ep={&picture[0][0][0],png,sizeof(picture),sizeof(png),W,H,W*4,0,19,8,0,0,0};
    EncodeOutput output={0,0};
    const int32_t size=png_enc_encode(encoder,&ep,&output);
    CHECK(size>0 && (uint32_t)size==output.data_size && output.processed_height==H);
    ep.png_size=8;
    CHECK(png_enc_encode(encoder,&ep,&output)==PNG_ENC_DATA_OVERFLOW);
    CHECK(png_enc_delete(encoder)==0 && png_enc_encode(encoder,&ep,&output)==PNG_ENC_INVALID_HANDLE);

    PngParseParam pp={png,(uint32_t)size,0};
    PngInfo info;
    CHECK(png_dec_parse_header(&pp,&info)==0 && info.width==W && info.height==H && info.color_space==19 && info.bit_depth==8);
    PngDecCreateParam dc={12,0,W};
    CHECK(png_dec_create(&dc,memory,sizeof(memory),&decoder)==0);
    enum { PITCH=W*4+12 };
    static unsigned char out[H*PITCH];
    PngDecodeParam dp={png,out,(uint32_t)size,sizeof(out),0,0xff,PITCH};
    CHECK(png_dec_decode(decoder,&dp,&info)==(W<<16|H));
    CHECK(max_error(out,PITCH,4)==0);
    dp.pixel_format=1;                                   /* BGRA */
    CHECK(png_dec_decode(decoder,&dp,&info)>0 && out[0]==picture[0][0][2] && out[2]==picture[0][0][0]);
    dp.image_size=PITCH;
    CHECK(png_dec_decode(decoder,&dp,&info)==PNG_DEC_INVALID_SIZE);
    CHECK(png_dec_delete(decoder)==0);

    /* RGB without alpha: the decoder fills alpha_value. */
    CHECK(png_enc_create(&ec,memory,sizeof(memory),&encoder)==0);
    PngEncodeParam rgb={&picture[0][0][0],png,sizeof(picture),sizeof(png),W,H,W*4,0,3,8,0,0,0};
    const int32_t rgb_size=png_enc_encode(encoder,&rgb,NULL);
    CHECK(rgb_size>0);
    PngParseParam rp={png,(uint32_t)rgb_size,0};
    CHECK(png_dec_parse_header(&rp,&info)==0 && info.color_space==3);
    CHECK(png_dec_create(&dc,memory,sizeof(memory),&decoder)==0);
    PngDecodeParam rdp={png,out,(uint32_t)rgb_size,sizeof(out),0,0x80,PITCH};
    CHECK(png_dec_decode(decoder,&rdp,NULL)>0 && max_error(out,PITCH,3)==0 && out[3]==0x80 && out[PITCH+7]==0x80);
    unsigned char bad[16]={0};
    PngParseParam np={bad,sizeof(bad),0};
    CHECK(png_dec_parse_header(&np,&info)==PNG_DEC_INVALID_DATA);
    puts("PNG: encode, header, decode with pitch, BGRA, alpha filler and size checks passed");
}

static void test_jpeg(void) {
    void *encoder=NULL, *decoder=NULL;
    JpegEncCreateParam ec={8,0};
    CHECK(jpeg_enc_query_memory(&ec)==HANDLE_MEMORY);
    CHECK(jpeg_enc_create(&ec,memory,sizeof(memory),&encoder)==0);
    static unsigned char jpeg[65536];
    /* What the game passes: RGBA, normal mode, YCbCr, 4:2:0, ratio 0. Full sampling is compared. */
    JpegEncodeParam ep={&picture[0][0][0],jpeg,sizeof(picture),sizeof(jpeg),W,H,W*4,0,0,1,0,0,0};
    EncodeOutput output={0,0};
    CHECK(jpeg_enc_encode(encoder,&ep,&output)==0 && output.data_size>100 && output.processed_height==H);
    const uint32_t size=output.data_size;
    CHECK(jpeg_enc_delete(encoder)==0);

    JpegParseParam pp={jpeg,size,0,1};
    JpegInfo info;
    CHECK(jpeg_dec_parse_header(&pp,&info)==0 && info.width==W && info.height==H && info.color_space==1 && info.sampling==0);
    CHECK(info.work_size>0);
    JpegDecCreateParam dc={12,info.create_a,info.create_b};
    const int32_t need=jpeg_dec_query_memory(&dc);
    CHECK(need>0 && jpeg_dec_create(&dc,memory,(uint32_t)need,&decoder)==0);
    static unsigned char out[H*W*4], work[JPEG_WORK];
    JpegDecodeParam dp={jpeg,out,work,size,sizeof(out),sizeof(work),0,1,0,0xff,W*4};
    CHECK(jpeg_dec_decode(decoder,&dp,&info)==0);
    const int error=max_error(out,W*4,3);
    CHECK(error<40 && out[3]==0xff);
    dp.down_scale=2;
    CHECK(jpeg_dec_decode(decoder,&dp,&info)==0 && info.output_width==(W+1)/2);
    CHECK(jpeg_dec_delete(decoder)==0 && jpeg_dec_decode(decoder,&dp,&info)==JPEG_DEC_INVALID_HANDLE);
    printf("JPEG: encode, header, decode (largest colour error %d), down scale and handle checks passed\n",error);
}

int main(void) {
    fill();
    test_png();
    test_jpeg();
    return 0;
}
