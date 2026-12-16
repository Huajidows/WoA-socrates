#include <stdio.h>
#include <stdlib.h>
#include "../src/radio_mdt.h"

int main(int argc, char **argv)
{
    static uint8_t mdt[65537];
    RadioPlan plan;
    if (argc!=4) return 2;
    FILE *file=fopen(argv[1],"rb");
    if (!file) return 2;
    size_t len=fread(mdt,1,sizeof(mdt),file);
    int failed=ferror(file);
    fclose(file);
    if (failed || len==sizeof(mdt) ||
        !radio_plan(mdt,len,strtoul(argv[2],NULL,0),strtoul(argv[3],NULL,0),&plan)) return 1;
    printf("%u %u %u %u\n",plan.header_bytes,plan.hash_index,plan.extent,plan.relocatable);
    for (uint32_t i=0; i<plan.count; ++i) {
        RadioSegment *s=&plan.segments[i];
        printf("%u %u %u %u\n",s->index,s->offset,s->file_bytes,s->mem_bytes);
    }
    return 0;
}
