#ifndef MANIOS_NS_MATH_H
#define MANIOS_NS_MATH_H

#define M_PI    3.14159265358979323846
#define M_PI_2  1.57079632679489661923
#define M_LN2   0.69314718055994530942
#define HUGE_VAL (__builtin_huge_val())
#define INFINITY (__builtin_inff())
#define NAN      (__builtin_nanf(""))

double fabs(double x);
float  fabsf(float x);
double floor(double x);
float  floorf(float x);
double ceil(double x);
float  ceilf(float x);
double round(double x);
float  roundf(float x);
double trunc(double x);
double fmod(double x, double y);
double sqrt(double x);
float  sqrtf(float x);
double pow(double x, double y);
double exp(double x);
double log(double x);
double sin(double x);
double cos(double x);
double tan(double x);
double atan(double x);
double atan2(double y, double x);
double ldexp(double x, int e);
double frexp(double x, int *e);

int ns_isnan(double x);
int ns_isinf(double x);
int ns_isfinite(double x);
#define isnan(x)    ns_isnan((double)(x))
#define isinf(x)    ns_isinf((double)(x))
#define isfinite(x) ns_isfinite((double)(x))

#endif
