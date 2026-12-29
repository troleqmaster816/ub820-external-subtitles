"""Known samples through Xiph's reference encoder and decoder."""
import os, random, subprocess, sys
from pathlib import Path
from samples import sample
base=Path(sys.argv[1])
# Twelve seconds of a wide stream with a seek point each second.
subprocess.run(['flac','-sf','--force-raw-format','--endian=little','--sign=signed','--channels=8',
                '--sample-rate=96000','--bps=24','--input-size='+str(12*96000*24),'--seekpoint=1s','-o',str(base)+'8.flac','-'],
               input=(b'\x00\x01\x10'*8*480+b'\0'*(24*9120))*120,check=True)
for bits in (16,24):
    stem=str(base)+str(bits)
    data=random.Random(bits).randbytes((6*48000+127)*2*(bits//8))
    flac=stem+'.flac'
    subprocess.run(['flac','-sf','--force-raw-format','--endian=little','--sign=signed',
                    '--channels=2','--sample-rate=48000',f'--bps={bits}','--seekpoint=1s' if bits==16 else '--no-seektable','-o',flac,'-'],
                   input=data,check=True)
    ref=subprocess.check_output(['flac','-dsc','--force-raw-format','--endian=little','--sign=signed',flac])
    assert ref==data
    if bits==16:
        dst=bytearray(len(data)*3//2)
        dst[1::3]=ref[::2]
        dst[2::3]=ref[1::2]
        ref=dst
    Path(stem+'.pcm').write_bytes(ref)
wanted=lambda case: not os.environ.get('UB820_TEST_CASE') or case in os.environ['UB820_TEST_CASE'].split(',')
if any(wanted(c) for c in ('track_choice','token_listed','tracks_reported','recall_lists_tracks','choice_teardown','native_after_tracks')):
    subprocess.run(['mkvmerge','-q','-o',str(base)+'6.flac','--language','0:eng',str(base)+'16.flac',
                    '--language','0:pol','--track-name','0:Polski',str(base)+'24.flac'],check=True)
if wanted('token_single') or wanted('named_single') or wanted('list_renewed'):
    subprocess.run(['mkvmerge','-q','-o',str(base)+'1.flac',str(base)+'16.flac'],check=True)
# Long raw streams from real encoders (stream copy, no timestamps in ADTS,
# LOAS and MP2) and MP3, all under the 3 MiB stick.
if wanted('plays_to_the_end') or wanted('seek_index') or wanted('one_second_a_turn') or wanted('index_split_head') or wanted('slow_progress') or wanted('raw_reader'):
    noise=['ffmpeg','-v','error','-y','-f','lavfi','-i','anoisesrc=d=100:c=pink:r=48000:a=0.1:seed=5','-ac','2']
    kinds=[('aac',['-c:a','aac','-aac_pns','0','-b:a','64k','-f','adts']),
                      ('loas',['-c:a','aac','-aac_pns','0','-b:a','64k','-f','latm']),
                      ('mp2',['-ar','44100','-c:a','mp2','-b:a','192k','-f','mp2']),
                      ('mp3',['-ar','44100','-c:a','libmp3lame','-b:a','64k','-f','mp3']),
                      ('vbr.mp3',['-ar','44100','-c:a','libmp3lame','-q:a','6','-id3v2_version','0','-f','mp3']),
                      ('low.mp3',['-ac','1','-ar','22050','-c:a','libmp3lame','-b:a','32k','-write_xing','0','-id3v2_version','0','-f','mp3']),
                      ('ogg',['-c:a','libvorbis','-b:a','96k'])]
    runs=[subprocess.Popen(noise+args+[str(base)+'idx.'+name]) for name,args in kinds]
    assert not any([r.wait() for r in runs])
    for name,args in kinds:
        out=Path(str(base)+'idx.'+name)
        if name=='aac':
            # An ID3v2 tag before the first frame, as taggers write it. Its
            # body holds three chained ADTS headers (as cover art might), so
            # only the tag's own size finds the first real frame.
            raw=out.read_bytes()
            body=bytes(100)+bytes.fromhex('fff15080 00fffc'.replace(' ',''))*3+bytes(893)
            out.write_bytes(bytes.fromhex('49443303000000000776')+body+raw)
            # The stream cut 37 bytes in: no frame and no tag at byte 0.
            Path(str(base)+'idx.junk.aac').write_bytes(raw[37:])
        if name=='vbr.mp3':   # cover art past the probed head
            out.write_bytes(bytes.fromhex('49443303000000061a40')+bytes(6*16384+26*128+64)+out.read_bytes())
        if name=='loas':
            # A recording that starts between two StreamMuxConfigs: its
            # first frames cannot be decoded (useSameStreamMux set).
            data=out.read_bytes()
            at=0
            for _ in range(5): at+=3+((data[at+1]&31)<<8|data[at+2])
            assert data[at]==0x56 and data[at+3]&128
            Path(str(base)+'idx.cut.loas').write_bytes(data[at:])
    pcm=os.environ.get('UB820_PCM_CORPUS')
    if pcm:
        Path(str(base)+'he.aac').write_bytes(sample(pcm,'sbr-5.1.aac').read_bytes()[:2500000])
        # Real FAAC output cut 37 bytes in.
        Path(str(base)+'faac.junk.aac').write_bytes(sample(pcm,'faac.aac').read_bytes()[37:])
# Whole access units of real encoder output from
# UB820_AUDIO_CORPUS, cut to fit the 3 MiB stick. The first AU starts a
# chain of valid syncs, so a capture that begins mid-frame is skipped.
def aus(data):
    def size(at):
        if data[at:at+2]==b'\x0b\x77':
            code=data[at+4]&63
            return 4*[32,40,48,56,64,80,96,112,128,160,192,224,256,320,384,448,512,576,640][code>>1] if code<38 and data[at+4]>>6==0 else 0
        if data[at:at+4]!=b'\x7f\xfe\x80\x01': return 0
        n=((int.from_bytes(data[at+4:at+8],'big')>>4)&16383)+1
        e=at+n
        if data[e:e+4]==b'\x64\x58\x20\x25': n+=(((data[e+6]&31)<<11)|data[e+7]<<3|data[e+8]>>5)+1
        return n
    at=0
    while not (size(at) and size(at+size(at)) and size(at+size(at)+size(at+size(at)))): at+=1
    out=[]
    while at<len(data)-16 and size(at) and at+size(at)<=len(data):
        out.append(at); at+=size(at)
    return out+[at]
corpus=os.environ.get('UB820_AUDIO_CORPUS')
if corpus and any(wanted(c) for c in ('recall_auto_pcm','cuts_play_pcm','auto_not_asked','real_ac3','real_dts','pcm_lead','raw_pcm_seek','raw_damage_then_jump','raw_junk_head_pcm','scan_real_child','keep_real_child','keep_real_ends')):
    # The MA file starts with eight silent seconds: take its middle.
    for name,src,skip in [('real.50.ac3','ac3-5.0.ac3',0),('real.50dvb.ac3','ac3-5.0-dvb.ac3',0),
                          ('real.21.ac3','ac3-2.1.ac3',0),('real.31.ac3','ac3-3.1.ac3',0),
                          ('real.ma61.dts','dts-ma-6.1.dts',25<<20),('real.hra61.dts','dts-hra-6.1.dts',0)]:
        with open(sample(corpus,src),'rb') as f:
            f.seek(skip)
            data=f.read(4<<20)
        offs=aus(data)
        end=max(o for o in offs if o-offs[0]<=2900000)
        Path(str(base)+name).write_bytes(data[offs[0]:end])
        if skip==0 and offs[0]:
            # The same file as recorded, from byte 0 (a cut first frame).
            Path(str(base)+name.replace('.ac3','raw.ac3')).write_bytes(data[:end])
        if name=='real.hra61.dts':
            # The same DTS cut one byte into its first frame, as the DD+ copy below.
            Path(str(base)+'real.hra61cut.dts').write_bytes(data[offs[0]+1:end])
    # Raw DD+ 7.1 (pairs of 620 + 488 bytes) cut one byte into its first pair.
    ddp=sample(corpus,'ddp-7.1.eac3').read_bytes()
    Path(str(base)+'real.71cut.eac3').write_bytes(ddp[1:2600*1108])
    # The DVD AC-3 in Matroska: mkvmerge laces its frames into blocks.
    subprocess.run(['mkvmerge','-q','-o',str(base)+'real.50.mka',str(base)+'real.50.ac3'],check=True)
    # Repeat short decoder vectors to give the demuxer a complete probe: MA at 192 kHz, HRA at 96 kHz.
    for name in ('xll_51_16_192_768_0','x96_xch_61_24_96_3840'):
        Path(str(base)+'real.'+name+'.dts').write_bytes(sample(corpus,name+'.dts').read_bytes()*32)
# Cinema tracks in Matroska: real MKVs as published, and mkvmerge remuxes of
# real elementary streams (never an FFmpeg encode or remux). The reference
# for each is its elementary stream: the source, or mkvextract's output.
if corpus and any(wanted(c) for c in ('resume_crash','resume_anth','resume_stereo','resume_spheres','tempo_movie','real_thd','thd_join','thd_resume','real_dtsx','real_ddp','coded_cue','named_coded',
                                 'raw_pcm_seek','raw_switch_both_ways','auto_outputs','auto_not_asked','cuts_play_pcm',
                                 'again_real','original_break_keeps_pcm','original_before_break')):
    S=lambda name: sample(corpus,name)
    def link(name,src):
        out=Path(str(base)+name)
        if out.is_symlink() or out.exists(): out.unlink()
        out.symlink_to(Path(src).resolve())
    def mux(name,*args): subprocess.run(['mkvmerge','-q','-o',str(base)+name,*map(str,args)],check=True)
    def extract(name,src): subprocess.run(['mkvextract',str(src),'tracks','1:'+str(base)+name],check=True,stdout=subprocess.DEVNULL)
    anth=S('truehd-atmos.mkv')
    if any(wanted(c) for c in ('real_thd','thd_join','original_before_break','thd_resume','resume_anth')): extract('anth.thd',anth)
    crash=S('truehd-5.1-96k.thd')
    if any(wanted(c) for c in ('tempo_movie','real_thd','thd_resume','resume_anth')): link('anth.mkv',anth)
    if any(wanted(c) for c in ('real_thd','thd_resume','resume_crash')): link('crash.thd',crash)
    if any(wanted(c) for c in ('real_thd','named_coded','auto_outputs')): mux('crash.mka',crash)
    # The same stream 1 ms late: its majors sit off the EP grid's 16-AU phase.
    if wanted('thd_resume') or wanted('resume_crash'):
        mux('crash1.mka','--sync','0:1',crash)
    # Raw files share the TrueHD silence, with cold entries at 48 and 96 kHz.
    if any(wanted(c) for c in ('thd_resume','resume_stereo','raw_pcm_seek','raw_switch_both_ways','auto_outputs','again_real')):
        link('thd20.thd',S('truehd-2.0.thd'))
    if any(wanted(c) for c in ('thd_resume','resume_spheres','raw_pcm_seek')):
        link('spheres.thd',S('truehd-7.1-96k.thd'))
    if wanted('raw_pcm_seek'):
        link('movement.dts',S('dts-x.dts'))
        for name in ('ddp71.eac3','joc.ec3'):
            link(name,S('ddp-7.1.eac3' if name[0]=='d' else 'ddp-atmos.ec3'))
    if wanted('thd_join') or wanted('original_before_break'):
        # 0:00-0:20 and 1:00-1:20 of the same encode, appended (a seamless-branching rip).
        mux('join.mka','--split','parts:00:00:00-00:00:20,+00:01:00-00:01:20',str(base)+'anth.thd')
    if any(wanted(c) for c in ('real_dtsx','named_coded','auto_not_asked')):
        mov=S('dts-x.dts')
        mux('movement.mka',mov); link('movement.dts',mov)
    if wanted('coded_cue'):
        # A video with an E-AC-3 track (its cues end with it, ~90 s) and a real E-AC-3 7.1 appended four times:
        # a cinema track that runs on long past the last video cue.
        e=S('ddp-7.1.eac3')
        mux('latecue.mkv','-A',S('ddp-7.1.mkv'),e,'+',e,'+',e,'+',e)
    if any(wanted(c) for c in ('real_ddp','named_coded','auto_outputs','cuts_play_pcm','again_real')):
        ddp=S('ddp-7.1.eac3')
        mux('ddp71.mka',ddp)
    if any(wanted(c) for c in ('auto_outputs','again_real','original_break_keeps_pcm')): link('joc.ec3',S('ddp-atmos.ec3'))
    if wanted('auto_not_asked'): link('check.mkv',S('ddp-7.1.mkv'))
    if wanted('real_ddp'):
        check=S('ddp-7.1.mkv')
        link('check.mkv',check); extract('check.eac3',check)
        link('ddp71.eac3',ddp)
        # 0:00-0:30, then 0:40-1:10 appended 10 s late: a hole in the timestamps.
        mux('gap.a.mka','--split','parts:00:00:00-00:00:30',ddp)
        mux('gap.b.mka','--split','parts:00:00:40-00:01:10',ddp)
        mux('gap.mka',str(base)+'gap.a.mka','+','--sync','0:10000',str(base)+'gap.b.mka')
        joc=S('ddp-atmos.ec3')
        mux('joc.mka','--sync','0:1500',joc); link('joc.ec3',joc)
# Keep the damaged tails intact to distinguish lost sync from a partial last frame.
# In ac3-2.1.ac3 frame 4204 fails its CRC and sync is lost after it.
# Both DVD/DVB captures end mid-frame.
# The cold seek cases below compare short video cue coverage (90.7 s of 660 s) with cues throughout.
if corpus and (wanted('damage_end') or wanted('past_end')):
    for name,src in (('tnd.ac3','ac3-2.1.ac3'),('pulldown.ac3','ac3-5.0.ac3'),
                     ('btg.ac3','ac3-5.0-dvb.ac3')):
        out=Path(str(base)+name)
        if out.is_symlink() or out.exists(): out.unlink()
        out.symlink_to(sample(corpus,src).resolve())
if wanted('read_ahead'):
    # A high-bitrate film's video (18 Mb/s of noise) interleaved with a FLAC tone by mkvmerge: the demuxer skips
    # the video between audio blocks. The video is filler: only its bytes matter.
    t=str(base)+'ia.'
    subprocess.run(['ffmpeg','-v','error','-y','-f','lavfi','-i','nullsrc=s=640x360:r=24:d=10,geq=random(1)*255:128:128',
                    '-c:v','mpeg4','-b:v','18M','-maxrate','18M','-bufsize','18M',t+'v.mkv'],check=True)
    subprocess.run(['ffmpeg','-v','error','-y','-f','lavfi','-i','sine=frequency=440:duration=10:sample_rate=48000','-ac','2',
                    '-c:a','flac',t+'a.flac'],check=True)
    subprocess.run(['mkvmerge','-q','-o',str(base)+'interleaved.mkv',t+'v.mkv',t+'a.flac'],check=True)
if wanted('joined'):
    for ch in (1,2,6):
        subprocess.run(['ffmpeg','-v','error','-y','-f','lavfi','-i','sine=sample_rate=48000:d=5',
                         '-ac',str(ch),'-b:a','192k' if ch<6 else '448k',str(base)+f'part{ch}.ac3'],check=True)
    # A short gap, two 3 s holes (the last before EOF), two lone times 5 ms off, or a clock that is 1 % fast.
    for name,offset in [('gaps','gte(N,45)*10530+(gte(N,90)+gte(N,156))*270000'),('lone','eq(N,45)*450-eq(N,90)*450'),('fast','TS*(-0.01)')]:
        subprocess.run(['ffmpeg','-v','error','-y','-i',str(base)+'part2.ac3','-c','copy','-bsf:a',
                        f"setts=ts='TS+{offset}'",str(base)+name+'.mka'],check=True)
    # 200 seconds at 512 samples per slot exceeds the whole reserve.
    subprocess.run(['ffmpeg','-v','error','-y','-f','lavfi','-i','sine=sample_rate=48000','-ac','6','-frames:a','240',
                    '-c:a','dca','-strict','-2','-b:a','768k','-bsf:a',"setts=ts='TS+gte(N,120)*200/TB'",str(base)+'minutes.mka'],check=True)
    # The block of eight laces that begins with frame 72 says a time 9 s late, or 1.5 s early.
    for name,late in (('spike',9000),('overlap',-1500)):
        path=Path(str(base)+name+'.mka')
        subprocess.run(['mkvmerge','-q','--timestamp-scale','1000000','-o',str(path),str(base)+'part2.ac3'],check=True)
        at=int(subprocess.run(['ffprobe','-v','error','-show_entries','packet=pos','-of','csv=p=0',str(path)],check=True,
                              capture_output=True,text=True).stdout.split()[72].strip(','))
        data=bytearray(path.read_bytes())
        if data[at]!=0x81: raise SystemExit('no block where frame 72 is')
        data[at+1:at+3]=(int.from_bytes(data[at+1:at+3],'big')+late).to_bytes(2,'big')
        path.write_bytes(data)
    for pair in ('21','62'):
        raw=str(base)+pair+'.ac3'
        Path(raw).write_bytes(b''.join(Path(str(base)+f'part{ch}.ac3').read_bytes() for ch in pair))
        subprocess.run(['ffmpeg','-v','error','-y','-i',raw,'-c','copy',str(base)+pair+'.mka'],check=True)
if wanted('joined') or wanted('raw_manual_pcm') or wanted('container_unqualified_pcm'):
    subprocess.run(['ffmpeg','-v','error','-y','-f','lavfi','-i','sine=frequency=440:duration=12:sample_rate=44100','-ac','2',
                    '-c:a','ac3',str(base)+'rate44.ac3'],check=True)
    if wanted('joined'):
        Path(str(base)+'ratejoin.ac3').write_bytes(Path(str(base)+'rate44.ac3').read_bytes()+Path(str(base)+'part1.ac3').read_bytes())
    subprocess.run(['mkvmerge','-q','-o',str(base)+'rate44.mka',str(base)+'rate44.ac3'],check=True)
cin=os.environ.get('UB820_CIN_CORPUS')
if cin and wanted('cold_chase'):
    for name in ('multi.mkv','long.mkv'):
        out=Path(str(base)+name)
        if out.is_symlink() or out.exists(): out.unlink()
        out.symlink_to(sample(cin,name).resolve())
