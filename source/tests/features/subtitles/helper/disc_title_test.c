/* ISO 9660 and UDF volume-label parsing: ASCII, Joliet UTF-16BE, UDF CS0,
 * padding, malformed descriptors and bounded output. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "features/subtitles/helper/disc_title.h"

int main(void){
 unsigned char sector[2048];char out[64];const char iso_id[]="MOVIE.1";
 static const char bd_xml[]=
  "<?xml version=\"1.0\"?><di:discinfo xmlns:di=\"urn:test\">"
  "<!-- <di:name>wrong title</di:name> -->"
  "<di:name type=\"primary\">  Film &amp; More &#xE5;  </di:name></di:discinfo>";
 memset(sector,0,sizeof sector);
 sector[0]=1;memcpy(sector+1,"CD001",5);sector[6]=1;
 memset(sector+40,' ',32);memcpy(sector+40,iso_id,sizeof iso_id-1);
 strcpy(out,"untouched");
 assert(!ub_iso_volume_label(sector,out,sizeof out));
 assert(!strcmp(out,iso_id));
 sector[40]=0xff;
 assert(!ub_iso_volume_label(sector,out,sizeof out));
 assert(out[0]=='?'&&out[1]=='O');

 memset(sector,0,sizeof sector);
 sector[0]=2;memcpy(sector+1,"CD001",5);sector[6]=1;
 sector[40]=0;sector[41]='M';sector[42]=0;sector[43]=0xf6;
 sector[44]=0;sector[45]='v';sector[46]=0;sector[47]='i';
 sector[48]=0;sector[49]='e';sector[50]=0;sector[51]=' ';
 assert(!ub_iso_volume_label(sector,out,sizeof out));
 assert(!strcmp(out,"M\xc3\xb6vie"));

 memset(sector,0,sizeof sector);
 sector[0]=6;sector[84]=8;memcpy(sector+85," STAR WARS ",11);sector[211]=12;
 assert(!ub_udf_volume_label(sector,out,sizeof out));
 assert(!strcmp(out,"STAR WARS"));

 memset(sector,0,sizeof sector);
 sector[0]=6;sector[84]=8;sector[85]='M';sector[86]=0xf6;sector[87]='v';sector[211]=4;
 assert(!ub_udf_volume_label(sector,out,sizeof out));
 assert(!strcmp(out,"M\xc3\xb6v"));

 memset(sector,0,sizeof sector);
 sector[0]=6;sector[84]=16;sector[211]=15;
 sector[85]=0;sector[86]='M';sector[87]=0;sector[88]=0xf6;
 sector[89]=0;sector[90]='v';sector[91]=0;sector[92]='i';sector[93]=0;sector[94]='e';
 sector[95]=0;sector[96]=' ';sector[97]=0;sector[98]='2';
 assert(!ub_udf_volume_label(sector,out,sizeof out));
 assert(!strcmp(out,"M\xc3\xb6vie 2"));

 memset(sector,0,sizeof sector);sector[0]=6;sector[84]=8;sector[211]=128;
 strcpy(out,"untouched");
 assert(ub_udf_volume_label(sector,out,sizeof out)<0);
 assert(!strcmp(out,"untouched"));
 sector[84]=16;sector[211]=2;
 assert(ub_udf_volume_label(sector,out,sizeof out)<0);

 memset(sector,0,sizeof sector);
 assert(ub_iso_volume_label(sector,out,sizeof out)<0);
 assert(!strcmp(out,"untouched"));
 memset(sector,0,sizeof sector);
 sector[0]=1;memcpy(sector+1,"CD001",5);sector[6]=1;
 memset(sector+40,' ',32);sector[40]='A';
 assert(ub_iso_volume_label(sector,out,1)<0);
 assert(!strcmp(out,"untouched"));

 memset(sector,0,sizeof sector);
 sector[0]=1;memcpy(sector+1,"CD001",5);sector[6]=1;
 memset(sector+40,' ',32);memcpy(sector+40,"ABCDE",5);
 assert(!ub_iso_volume_label(sector,out,4));
 assert(!strcmp(out,"ABC"));

 assert(!ub_bd_metadata_title(bd_xml,sizeof bd_xml-1,out,sizeof out));
 assert(!strcmp(out,"Film & More \xc3\xa5"));
 strcpy(out,"untouched");
 assert(ub_bd_metadata_title("<di:name>Unknown &entity;</di:name>",35,out,sizeof out)<0);
 assert(!strcmp(out,"untouched"));
 assert(ub_bd_metadata_title("<di:name>Film</di:name>",23,out,4)<0);
 assert(!strcmp(out,"untouched"));

 {
  char root[]="/tmp/ub820-disc-title-XXXXXX",bdmv[128],meta[160],dl[192],eng[224],fra[224];
  FILE *f;
  assert(mkdtemp(root));
  snprintf(bdmv,sizeof bdmv,"%s/BDMV",root);
  snprintf(meta,sizeof meta,"%s/META",bdmv);
  snprintf(dl,sizeof dl,"%s/DL",meta);
  snprintf(eng,sizeof eng,"%s/bdmt_eng.xml",dl);
  snprintf(fra,sizeof fra,"%s/bdmt_fra.xml",dl);
  assert(!mkdir(bdmv,0700)&&!mkdir(meta,0700)&&!mkdir(dl,0700));
  f=fopen(fra,"w");assert(f);assert(fputs("<di:name>French title</di:name>",f)>=0);assert(!fclose(f));
  f=fopen(eng,"w");assert(f);assert(fputs("<di:name>English title</di:name>",f)>=0);assert(!fclose(f));
  assert(!ub_disc_title(root,out,sizeof out));
  assert(!strcmp(out,"English title"));
  assert(!unlink(eng)&&!unlink(fra)&&!rmdir(dl)&&!rmdir(meta)&&!rmdir(bdmv)&&!rmdir(root));
 }
 return 0;
}
