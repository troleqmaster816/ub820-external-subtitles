/* Hook trampolines executed on ARMv7 Thumb (qemu-arm, job hook_codegen_arm).
 *
 * argv[1] is the case file hook_codegen_test.py --arm-cases writes, one command per line:
 *   N <X calls> <O calls>                first line: the number of calls of each kind the file holds
 *   R <addr> <size>                      map read/write/execute memory at exactly addr
 *   W <addr> <hex bytes>                 write code or data there (the instruction cache follows)
 *   X <name> <entry> <nzcv> <r0> <r1> <r2> <r0 expected>
 *                                        call entry with r0..r2 and the APSR flags nzcv (bits 31..28)
 *                                        set right before the call; its r0 must be the expected one
 *   O <name> <entry> <r0> <r0 expected> <w0> .. <w4>
 *                                        call entry with r0 and r1 = a 5-word buffer filled with
 *                                        0xa5a5a5a5; r0 and the buffer afterwards must be as given
 * A call that runs bytes it must not (the udf the case writes over the hook's own prefix) ends the
 * process with SIGILL: no output line "passed", a failed job. A line with anything after its fields, a
 * read error, or call counts other than the N line's fail the run. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

uint32_t hk_call(uint32_t entry,uint32_t nzcv,const uint32_t regs[3]);
__asm__(".syntax unified\n.thumb\n.global hk_call\n.type hk_call,%function\n.thumb_func\n"
        "hk_call:\n"
        " push {r4, r5, r6, lr}\n"
        " mov r4, r0\n"
        " mov r5, r1\n"
        " ldr r0, [r2]\n"
        " ldr r1, [r2, #4]\n"
        " ldr r2, [r2, #8]\n"
        " msr APSR_nzcvq, r5\n"
        " blx r4\n"
        " pop {r4, r5, r6, pc}\n");

/* only blanks after a record's fields */
static int rest_blank(const char *s){while(*s==' '||*s=='\t'||*s=='\r'||*s=='\n')s++;return !*s;}
static int hex_bytes(const char *s,unsigned char *out,size_t cap,size_t *n){
 size_t len=strlen(s);
 if(len%2||len/2>cap)return -1;
 for(size_t i=0;i<len/2;i++){unsigned v;if(sscanf(s+2*i,"%2x",&v)!=1)return -1;out[i]=(unsigned char)v;}
 *n=len/2;return 0;
}

int main(int argc,char **argv){
 if(argc!=2){fprintf(stderr,"usage: %s CASES\n",argv[0]);return 2;}
 FILE *f=fopen(argv[1],"r");
 if(!f){perror(argv[1]);return 2;}
 static char line[1<<16],hex[1<<16];static unsigned char bytes[1<<15];
 unsigned regions=0,writes=0,calls=0,failed=0,lineno=0,xcalls=0,ocalls=0;unsigned long want_x=0,want_o=0;
 while(fgets(line,sizeof line,f)){
  lineno++;
  char name[128];unsigned long a,b,c,d,e,g,h,w[5];int used=0;
  if(lineno==1){
   if(sscanf(line,"N %lu %lu%n",&want_x,&want_o,&used)!=2||!rest_blank(line+used)){fprintf(stderr,"line 1: no N line\n");return 1;}
  }else if(line[0]=='R'&&sscanf(line,"R %lx %lx%n",&a,&b,&used)==2&&rest_blank(line+used)){
   void *p=mmap((void *)a,b,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
   if(p!=(void *)a){fprintf(stderr,"line %u: mmap at %#lx gave %p\n",lineno,a,p);return 1;}
   regions++;
  }else if(line[0]=='W'&&sscanf(line,"W %lx %s%n",&a,hex,&used)==2&&rest_blank(line+used)){
   size_t n;
   if(hex_bytes(hex,bytes,sizeof bytes,&n)){fprintf(stderr,"line %u: bad bytes\n",lineno);return 1;}
   memcpy((void *)a,bytes,n);__builtin___clear_cache((char *)a,(char *)a+n);writes++;
  }else if(line[0]=='X'&&sscanf(line,"X %127s %lx %lx %lx %lx %lx %lx%n",name,&a,&b,&c,&d,&e,&g,&used)==7&&rest_blank(line+used)){
   uint32_t regs[3]={(uint32_t)c,(uint32_t)d,(uint32_t)e},r0=hk_call((uint32_t)a,(uint32_t)b,regs);
   calls++;xcalls++;
   if(r0!=(uint32_t)g){failed++;printf("FAIL %s: r0 %#x, expected %#lx\n",name,r0,g);}
  }else if(line[0]=='O'&&sscanf(line,"O %127s %lx %lx %lx %lx %lx %lx %lx %lx%n",name,&a,&b,&h,&w[0],&w[1],&w[2],&w[3],&w[4],&used)==9&&rest_blank(line+used)){
   uint32_t out[5];
   for(int i=0;i<5;i++)out[i]=0xa5a5a5a5u;
   uint32_t regs[3]={(uint32_t)b,(uint32_t)(uintptr_t)out,0},r0=hk_call((uint32_t)a,0,regs);
   calls++;ocalls++;
   int bad=r0!=(uint32_t)h;
   for(int i=0;i<5;i++)bad|=out[i]!=(uint32_t)w[i];
   if(bad){failed++;printf("FAIL %s: r0 %#x out %#x %#x %#x %#x %#x\n",name,r0,out[0],out[1],out[2],out[3],out[4]);}
  }else if(line[0]!='\n'){fprintf(stderr,"line %u: not understood\n",lineno);return 1;}
 }
 if(ferror(f)){perror(argv[1]);return 1;}
 fclose(f);
 if(xcalls!=want_x||ocalls!=want_o){printf("hook_trampoline_arm FAILED: %u X and %u O calls, the N line says %lu and %lu\n",xcalls,ocalls,want_x,want_o);return 1;}
 if(!calls||failed){printf("hook_trampoline_arm FAILED: %u of %u calls\n",failed,calls);return 1;}
 printf("hook_trampoline_arm passed: %u calls through relocated prefixes (%u regions, %u writes)\n",calls,regions,writes);
 return 0;
}
