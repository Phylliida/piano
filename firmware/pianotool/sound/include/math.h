/* What synth/ uses of <math.h>, for the WebAssembly build: there is no C
 * library there, and Rust's own answers these (lib.rs). */
#ifndef SOUND_MATH_H
#define SOUND_MATH_H

double sin(double);
double pow(double, double);
double log2(double);
double exp2(double);
double floor(double);
double fabs(double);
float floorf(float);
float expf(float);
float exp2f(float);
float sqrtf(float);
float fabsf(float);
float fmaxf(float, float);
float ldexpf(float, int);
long lrintf(float);

#endif
