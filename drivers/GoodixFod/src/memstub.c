typedef __SIZE_TYPE__ size_t;
void *memcpy(void *dst, const void *src, size_t n) { unsigned char *d=(unsigned char*)dst; const unsigned char *s=(const unsigned char*)src; while(n--) *d++=*s++; return dst; }
void *memset(void *dst, int c, size_t n) { unsigned char *d=(unsigned char*)dst; while(n--) *d++=(unsigned char)c; return dst; }
int memcmp(const void *a, const void *b, size_t n) { const unsigned char *x=(const unsigned char*)a,*y=(const unsigned char*)b; while(n--){ if(*x!=*y) return (int)*x-(int)*y; x++; y++; } return 0; }
