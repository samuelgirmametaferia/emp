#include <stdio.h>
#include <stdlib.h>
int main(){size_t n=500;double*a=calloc(n*n,8),*b=calloc(n*n,8),*c=calloc(n*n,8);for(size_t i=0;i<n*n;i++){a[i]=i%7;b[i]=i%5;}for(size_t i=0;i<n;i++)for(size_t j=0;j<n;j++){double s=0;for(size_t k=0;k<n;k++)s+=a[i*n+k]*b[k*n+j];c[i*n+j]=s;}printf("%.1f\n",c[n*n-1]);}
