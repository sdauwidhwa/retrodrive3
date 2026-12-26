/* Included before every file of this directory. These are musl 1.2.5's math sources with only
   their <features.h>, <endian.h> and "fp_arch.h" includes removed. The names get a musl_ prefix
   after the platform's <math.h> is read, so the platform's math library never stands in for them. */
#ifndef RETRODRIVE_MUSL_H
#define RETRODRIVE_MUSL_H

#define _USE_MATH_DEFINES
#include <math.h>

#ifndef __BYTE_ORDER
#define __LITTLE_ENDIAN 1234
#define __BIG_ENDIAN    4321
#define __BYTE_ORDER    __LITTLE_ENDIAN
#endif
#define hidden

#define sin               musl_sin
#define cos               musl_cos
#define asin              musl_asin
#define acos              musl_acos
#define atan              musl_atan
#define atan2             musl_atan2
#define exp               musl_exp
#define log               musl_log
#define sinf              musl_sinf
#define cosf              musl_cosf
#define asinf             musl_asinf
#define acosf             musl_acosf
#define atanf             musl_atanf
#define atan2f            musl_atan2f
#define expf              musl_expf
#define logf              musl_logf
#define __sin             musl___sin
#define __cos             musl___cos
#define __sindf           musl___sindf
#define __cosdf           musl___cosdf
#define __rem_pio2        musl___rem_pio2
#define __rem_pio2f       musl___rem_pio2f
#define __rem_pio2_large  musl___rem_pio2_large
#define __math_oflow      musl___math_oflow
#define __math_uflow      musl___math_uflow
#define __math_xflow      musl___math_xflow
#define __math_divzero    musl___math_divzero
#define __math_invalid    musl___math_invalid
#define __math_oflowf     musl___math_oflowf
#define __math_uflowf     musl___math_uflowf
#define __math_xflowf     musl___math_xflowf
#define __math_divzerof   musl___math_divzerof
#define __math_invalidf   musl___math_invalidf
#define __tan             musl___tan
#define __tandf           musl___tandf
#define __expo2           musl___expo2
#define __expo2f          musl___expo2f
#define __sinl            musl___sinl
#define __cosl            musl___cosl
#define __tanl            musl___tanl
#define __rem_pio2l       musl___rem_pio2l
#define __polevll         musl___polevll
#define __p1evll          musl___p1evll
#define __lgamma_r        musl___lgamma_r
#define __lgammaf_r       musl___lgammaf_r
#define __math_invalidl   musl___math_invalidl
#define __signgam         musl___signgam
#define __exp_data        musl___exp_data
#define __exp2f_data      musl___exp2f_data
#define __log_data        musl___log_data
#define __logf_data       musl___logf_data

double sin(double);
double cos(double);
double asin(double);
double acos(double);
double atan(double);
double atan2(double, double);
double exp(double);
double log(double);
float  sinf(float);
float  cosf(float);
float  asinf(float);
float  acosf(float);
float  atanf(float);
float  atan2f(float, float);
float  expf(float);
float  logf(float);

#endif
