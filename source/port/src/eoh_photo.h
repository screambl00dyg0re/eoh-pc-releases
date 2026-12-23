/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Photo Mode's free camera (Eyes of Heaven): where it is, how the controls move it, and how it is written into a copy
 * of the game's camera object. Only arithmetic, so tests/test_eoh_photo.c runs it without the game; the hooks are in
 * probe.c (eoh_photo_install).
 *
 * The camera object, as FUN_00a5f4f0 and FUN_00a5eea0 read it: +0x28 bit 0 a flat (2D) camera, +0x2c the field of view
 * in degrees, +0x30 the view matrix (16 floats), +0x70 the eye, +0x7c the point looked at, +0x88 and +0x94 two
 * directions (up and sideways). The world's third axis is height (character +0x80: x, y, height). */
#ifndef EOH_PHOTO_H
#define EOH_PHOTO_H
#include <math.h>
#include <string.h>

enum { EOH_PHOTO_CAMERA_BYTES=0xa0, EOH_PHOTO_FLAT=0x28, EOH_PHOTO_FOV=0x2c, EOH_PHOTO_VIEW=0x30, EOH_PHOTO_EYE=0x70,
       EOH_PHOTO_TARGET=0x7c, EOH_PHOTO_UP=0x88, EOH_PHOTO_SIDE=0x94 };
typedef struct { float right[3], up[3], ahead[3]; } EohPhotoAxes;
typedef struct {
    float at[3];                 /* the eye, in the world */
    float yaw, pitch, roll, fov; /* radians; fov in degrees */
    float side;                  /* 1, or -1 when the game's sideways axis points the other way */
    int turned;                  /* the matrix is stored the other way round */
} EohPhotoPose;
/* What the player asks for, each -1..1 except mouse (radians) and wheel (notches). */
typedef struct {
    float move[3];               /* sideways, ahead, up */
    float look[2], zoom, roll;   /* right, up; in; clockwise */
    float mouse[2], wheel;
    int fast, slow;
} EohPhotoInput;
typedef struct { float move[3], look[2], zoom, roll; } EohPhotoSpeed; /* the motion now: it starts and stops softly */

static inline float eoh_photo_dot(const float *a, const float *b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; }
static inline void eoh_photo_cross(const float *a, const float *b, float *r) {
    r[0]=a[1]*b[2]-a[2]*b[1]; r[1]=a[2]*b[0]-a[0]*b[2]; r[2]=a[0]*b[1]-a[1]*b[0];
}
/* The camera's axes and place out of a view matrix. 0 when it is not one (not finite, not square and unit length). */
static inline int eoh_photo_read(const float *m, EohPhotoAxes *a, float at[3], int *turned) {
    for (int i=0;i<16;++i) if (!isfinite(m[i])) return 0;
    const int plain=fabsf(m[3])+fabsf(m[7])+fabsf(m[11])<1e-4f, other=fabsf(m[12])+fabsf(m[13])+fabsf(m[14])<1e-4f;
    if ((!plain && !other) || fabsf(m[15]-1)>1e-4f) return 0;
    *turned=!plain;
    float moved[3];
    for (int i=0;i<3;++i) {
        a->right[i]=plain ? m[i*4] : m[i];
        a->up[i]=plain ? m[i*4+1] : m[4+i];
        a->ahead[i]=-(plain ? m[i*4+2] : m[8+i]);
        moved[i]=plain ? m[12+i] : m[i*4+3];
    }
    if (fabsf(eoh_photo_dot(a->right,a->right)-1)>0.01f || fabsf(eoh_photo_dot(a->up,a->up)-1)>0.01f ||
        fabsf(eoh_photo_dot(a->ahead,a->ahead)-1)>0.01f || fabsf(eoh_photo_dot(a->right,a->up))>0.01f ||
        fabsf(eoh_photo_dot(a->right,a->ahead))>0.01f || fabsf(eoh_photo_dot(a->up,a->ahead))>0.01f) return 0;
    for (int i=0;i<3;++i) at[i]=-(a->right[i]*moved[0]+a->up[i]*moved[1]-a->ahead[i]*moved[2]);
    return 1;
}
static inline void eoh_photo_axes(const EohPhotoPose *p, EohPhotoAxes *a) {
    const float cy=cosf(p->yaw), sy=sinf(p->yaw), cp=cosf(p->pitch), sp=sinf(p->pitch), cr=cosf(p->roll), sr=sinf(p->roll);
    const float level[3]={sy,-cy,0};
    float above[3];
    a->ahead[0]=cy*cp; a->ahead[1]=sy*cp; a->ahead[2]=sp;
    eoh_photo_cross(level,a->ahead,above);
    for (int i=0;i<3;++i) {
        a->right[i]=p->side*(cr*level[i]+sr*above[i]);
        a->up[i]=cr*above[i]-sr*level[i];
    }
}
static inline int eoh_photo_from_view(const float *m, float fov, EohPhotoPose *p) {
    EohPhotoAxes a;
    if (!isfinite(fov) || fov<1 || fov>170 || !eoh_photo_read(m,&a,p->at,&p->turned)) return 0;
    const float up=a.ahead[2]>1 ? 1 : a.ahead[2]<-1 ? -1 : a.ahead[2];
    p->pitch=asinf(up);
    /* straight up or down: the picture's top tells where it faces */
    p->yaw=fabsf(up)<0.9999f ? atan2f(a.ahead[1],a.ahead[0]) : atan2f(-up*a.up[1],-up*a.up[0]);
    float c[3];
    eoh_photo_cross(a.right,a.ahead,c);
    p->side=eoh_photo_dot(c,a.up)<0 ? -1.0f : 1.0f;
    const float level[3]={sinf(p->yaw),-cosf(p->yaw),0};
    float above[3];
    eoh_photo_cross(level,a.ahead,above);
    p->roll=atan2f(p->side*eoh_photo_dot(a.right,above),p->side*eoh_photo_dot(a.right,level));
    p->fov=fov;
    return 1;
}
static inline void eoh_photo_to_view(const EohPhotoPose *p, float *m) {
    EohPhotoAxes a;
    eoh_photo_axes(p,&a);
    const float *axis[3]={a.right,a.up,a.ahead};
    memset(m,0,16*sizeof(float));
    m[15]=1;
    for (int k=0;k<3;++k) {
        const float sign=k==2 ? -1.0f : 1.0f;
        for (int i=0;i<3;++i) m[p->turned ? k*4+i : i*4+k]=sign*axis[k][i];
        m[p->turned ? k*4+3 : 12+k]=-sign*eoh_photo_dot(axis[k],p->at);
    }
}
/* Puts the free camera into `camera`, a copy of the game's camera object: the point looked at and the two directions
 * turn with it, so everything the game works out from them fits. 0: the copy is not a camera we understand. */
static inline int eoh_photo_apply(unsigned char *camera, const EohPhotoPose *p) {
    float m[16], from_at[3];
    EohPhotoAxes from, to;
    int turned;
    memcpy(m,camera+EOH_PHOTO_VIEW,sizeof m);
    if (!eoh_photo_read(m,&from,from_at,&turned)) return 0;
    eoh_photo_axes(p,&to);
    float eye[3], v[3];
    memcpy(eye,camera+EOH_PHOTO_EYE,sizeof eye);
    static const int places[3]={EOH_PHOTO_TARGET,EOH_PHOTO_UP,EOH_PHOTO_SIDE};
    for (int n=0;n<3;++n) {
        memcpy(v,camera+places[n],sizeof v);
        if (!n) for (int i=0;i<3;++i) v[i]-=eye[i];
        const float r=eoh_photo_dot(v,from.right), u=eoh_photo_dot(v,from.up), f=eoh_photo_dot(v,from.ahead);
        for (int i=0;i<3;++i) v[i]=r*to.right[i]+u*to.up[i]+f*to.ahead[i]+(n ? 0 : p->at[i]);
        memcpy(camera+places[n],v,sizeof v);
    }
    memcpy(camera+EOH_PHOTO_EYE,p->at,sizeof p->at);
    eoh_photo_to_view(p,m);
    memcpy(camera+EOH_PHOTO_VIEW,m,sizeof m);
    memcpy(camera+EOH_PHOTO_FOV,&p->fov,sizeof p->fov);
    return 1;
}
/* One step of `dt` seconds. A fighter is about 180 units tall. */
static inline void eoh_photo_move(EohPhotoPose *p, EohPhotoSpeed *s, const EohPhotoInput *in, float dt) {
    if (!(dt>0)) return;
    if (dt>0.1f) dt=0.1f;
    const float walk=280.0f*(in->fast ? 4.0f : in->slow ? 0.2f : 1.0f), wide=p->fov/45.0f; /* zoomed in: finer turns */
    const float turn=1.7f*(wide>1 ? 1 : wide)*(in->slow ? 0.35f : 1.0f);
    const float ease=1-expf(-dt*12), want[7]={in->move[0]*walk,in->move[1]*walk,in->move[2]*walk,in->look[0]*turn,in->look[1]*turn,
                                              in->zoom*0.9f,in->roll*0.8f};
    float *now[7]={&s->move[0],&s->move[1],&s->move[2],&s->look[0],&s->look[1],&s->zoom,&s->roll};
    for (int i=0;i<7;++i) *now[i]+=(want[i]-*now[i])*ease;
    const float fine=wide>1 ? 1 : wide;
    p->yaw-=p->side*(s->look[0]*dt+in->mouse[0]*fine);
    p->pitch+=s->look[1]*dt+in->mouse[1]*fine;
    const float most=1.55f;
    p->pitch=p->pitch>most ? most : p->pitch<-most ? -most : p->pitch;
    p->yaw=remainderf(p->yaw,6.2831853f);
    p->roll=remainderf(p->roll+p->side*s->roll*dt,6.2831853f);
    p->fov*=expf(-s->zoom*dt-in->wheel*0.06f);
    p->fov=p->fov<4 ? 4 : p->fov>110 ? 110 : p->fov;
    EohPhotoAxes a;
    eoh_photo_axes(p,&a);
    for (int i=0;i<3;++i) p->at[i]+=(a.right[i]*s->move[0]+a.ahead[i]*s->move[1]+(i==2 ? s->move[2] : 0))*dt;
}
#endif
