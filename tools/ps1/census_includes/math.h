/* P02 census stub: the gameplay code must not call libm on the PS1 (no FPU); declarations only. */
#ifndef CENSUS_MATH_H
#define CENSUS_MATH_H
double sin(double); double cos(double); double sqrt(double); double fabs(double);
float sinf(float); float cosf(float); float sqrtf(float); float fabsf(float);
double pow(double, double); double atan2(double, double); double floor(double);
#endif
