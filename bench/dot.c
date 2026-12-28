#include <stdio.h>
#include <stdlib.h>
__attribute__((noinline)) static double dot(const double*a,const double*b,size_t n){double s=0;for(size_t i=0;i<n;i++)s+=a[i]*b[i];return s;}
int main(){size_t n=100000;double*a=malloc(n*8),*b=malloc(n*8),t=0;for(size_t i=0;i<n;i++)a[i]=1.5,b[i]=2;for(int r=0;r<3000;r++){a[r]=2;t+=dot(a,b,n);}printf("%.1f\n",t);}
