/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Photo Mode's free camera (src/eoh_photo.h). */
#include <stdio.h>
#include <stdlib.h>
#include "eoh_photo.h"
static int failures;
#define CHECK(ok, ...) do { if (!(ok)) { ++failures; printf("FAIL: " __VA_ARGS__); putchar(10); } } while (0)
static float rnd(float lo, float hi) { return lo+(hi-lo)*(float)rand()/(float)RAND_MAX; }
static float apart(const float *a, const float *b, int n) {
    float most=0;
    for (int i=0;i<n;++i) if (fabsf(a[i]-b[i])>most) most=fabsf(a[i]-b[i]);
    return most;
}
int main(void) {
    srand(7);
    for (int n=0;n<4000;++n) {
        EohPhotoPose p={{rnd(-3000,3000),rnd(-3000,3000),rnd(0,2500)},rnd(-3.1f,3.1f),rnd(-1.5f,1.5f),rnd(-3.1f,3.1f),
                        rnd(5,100),n&1 ? 1.0f : -1.0f,n>>1&1}, q;
        float m[16], back[16];
        eoh_photo_to_view(&p,m);
        /* the eye lands on the origin, a point ahead of it on -z */
        EohPhotoAxes a; eoh_photo_axes(&p,&a);
        for (int k=0;k<3;++k) {
            float at=0, ahead=0;
            for (int i=0;i<3;++i) {
                const float c=m[p.turned ? k*4+i : i*4+k];
                at+=c*p.at[i]; ahead+=c*(p.at[i]+100*a.ahead[i]);
            }
            const float t=m[p.turned ? k*4+3 : 12+k];
            CHECK(fabsf(at+t)<0.01f,"the eye is not at the origin (%g)",(double)(at+t));
            CHECK(fabsf(ahead+t-(k==2 ? -100 : 0))<0.02f,"ahead is not -z (%d: %g)",k,(double)(ahead+t));
        }
        CHECK(eoh_photo_from_view(m,p.fov,&q),"a view matrix was refused");
        eoh_photo_to_view(&q,back);
        CHECK(apart(m,back,16)<0.05f,"the view changed on the way back (%g)",(double)apart(m,back,16));
        CHECK(q.side==p.side && q.turned==p.turned,"the matrix's kind was not seen");
        /* entering changes nothing: the camera's own pose gives the same object */
        unsigned char cam[EOH_PHOTO_CAMERA_BYTES]={0}, was[EOH_PHOTO_CAMERA_BYTES];
        float target[3];
        for (int i=0;i<3;++i) target[i]=p.at[i]+400*a.ahead[i];
        memcpy(cam+EOH_PHOTO_VIEW,m,64); memcpy(cam+EOH_PHOTO_FOV,&p.fov,4); memcpy(cam+EOH_PHOTO_EYE,p.at,12);
        memcpy(cam+EOH_PHOTO_TARGET,target,12); memcpy(cam+EOH_PHOTO_UP,a.up,12); memcpy(cam+EOH_PHOTO_SIDE,a.right,12);
        memcpy(was,cam,sizeof cam);
        CHECK(eoh_photo_apply(cam,&q),"the camera was refused");
        CHECK(apart((float *)(void *)(cam+EOH_PHOTO_FOV),(float *)(void *)(was+EOH_PHOTO_FOV),29)<0.1f,"entering moves the camera (%g)",
              (double)apart((float *)(void *)(cam+EOH_PHOTO_FOV),(float *)(void *)(was+EOH_PHOTO_FOV),29));
        /* moved: the target stays 400 ahead, the directions stay the camera's */
        EohPhotoSpeed s={0};
        const EohPhotoInput in={{rnd(-1,1),rnd(-1,1),rnd(-1,1)},{rnd(-1,1),rnd(-1,1)},rnd(-1,1),rnd(-1,1),{0.01f,-0.01f},1,n%3==0,n%3==1};
        for (int k=0;k<30;++k) eoh_photo_move(&q,&s,&in,1/60.0f);
        memcpy(cam,was,sizeof cam);
        CHECK(eoh_photo_apply(cam,&q),"the moved camera was refused");
        eoh_photo_axes(&q,&a);
        for (int i=0;i<3;++i) target[i]=q.at[i]+400*a.ahead[i];
        CHECK(apart((float *)(void *)(cam+EOH_PHOTO_TARGET),target,3)<0.2f,"the target does not follow");
        CHECK(apart((float *)(void *)(cam+EOH_PHOTO_UP),a.up,3)<0.001f,"up does not follow");
        CHECK(apart((float *)(void *)(cam+EOH_PHOTO_SIDE),a.right,3)<0.001f,"sideways does not follow");
        CHECK(q.fov>=4 && q.fov<=110 && fabsf(q.pitch)<=1.56f,"out of range");
    }
    /* the controls go the way they say, for both kinds of sideways axis */
    for (int k=0;k<2;++k) {
        EohPhotoPose p={{0,0,100},0.4f,0,0,45,k ? 1.0f : -1.0f,0}; const EohPhotoPose was=p;
        EohPhotoAxes a, b; eoh_photo_axes(&p,&a);
        EohPhotoSpeed s={0};
        EohPhotoInput in={{1,0,0},{0,0},0,0,{0,0},0,0,0};
        for (int i=0;i<60;++i) eoh_photo_move(&p,&s,&in,1/60.0f);
        const float d[3]={p.at[0]-was.at[0],p.at[1]-was.at[1],p.at[2]-was.at[2]};
        CHECK(eoh_photo_dot(d,a.right)>200 && eoh_photo_dot(d,a.right)<290,"a second to the right moves %g",(double)eoh_photo_dot(d,a.right));
        p=was; memset(&s,0,sizeof s); in=(EohPhotoInput){.look={1,0.5f}};
        for (int i=0;i<20;++i) eoh_photo_move(&p,&s,&in,1/60.0f);
        eoh_photo_axes(&p,&b);
        CHECK(eoh_photo_dot(b.ahead,a.right)>0.1f && b.ahead[2]>0.05f,"looking right and up goes elsewhere");
        p=was; memset(&s,0,sizeof s); in=(EohPhotoInput){.zoom=1};
        for (int i=0;i<30;++i) eoh_photo_move(&p,&s,&in,1/60.0f);
        CHECK(p.fov<was.fov,"zoom in widens");
        p=was; memset(&s,0,sizeof s); in=(EohPhotoInput){0};
        for (int i=0;i<30;++i) eoh_photo_move(&p,&s,&in,1/60.0f);
        CHECK(!memcmp(p.at,was.at,sizeof p.at) && p.fov==was.fov,"hands off, and it moves");
    }
    float bad[16]={0};
    EohPhotoPose p;
    CHECK(!eoh_photo_from_view(bad,45,&p),"an empty matrix was taken");
    if (failures) return 1;
    puts("PASS: Photo Mode's camera (4000 poses both ways, entering changes nothing, the controls' directions)");
    return 0;
}
