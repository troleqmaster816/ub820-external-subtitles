"""Independent sample checks over the actual discovery and PCM records."""
import mmap, json, math, os, random, socket, struct, subprocess as sp, sys, tempfile, wave
from pathlib import Path
import numpy as np
from samples import sample
exe, target, samples = sys.argv[1:]
run=(['qemu-arm','-cpu','cortex-a9'] if target=='arm' else [])+[exe]
samples=Path(samples)
cases=set(os.environ.get('UB820_TEST_CASE','').split(','))-{''}
failfast=os.environ.get('UB820_TEST_FAILFAST')=='1'
def cli(*args, data=None):
    return sp.check_output(args,input=data)
def reference(path,rate=None,fmt='s24le'):
    opts=['-drc_scale','0','-cons_noisegen','1','-target_level','-31'] if path.suffix in ('.ec3','.ac3') else []
    return cli('ffmpeg','-v','error',*opts,'-i',path,'-map','0:a:0',*(['-ar',str(rate)] if rate else []),'-f',fmt,'-')
def xiph(data,hz,ch):
    with tempfile.TemporaryDirectory() as t:
        p=Path(t)/'fixture.flac'
        cli('flac','-s','-o',p,'--force-raw-format','--endian=little','--sign=signed',
            '--channels='+str(ch),'--sample-rate='+str(hz),'--bps=24','--input-size='+str(len(data)),
            '--seekpoint=1s','-',data=data)
        return p.read_bytes()
def pack(x):
    return np.asarray(x,dtype='<i4').view(np.uint8).reshape(-1,4)[:,:3].tobytes()
def unpack(data,ch):
    v=np.frombuffer(data,dtype=np.uint8).reshape(-1,3)
    y=v[:,0].astype(np.int32)+(v[:,1].astype(np.int32)<<8)+(v[:,2].astype(np.int32)<<16)
    return ((y<<8)>>8).reshape(-1,ch)

class Source:
    def __init__(self,data,force_pcm=False,choice=None,edit=bytes(12),anchors=bytes(2)):
        self.edit=edit
        self.anchors=anchors
        self.choice=choice
        self.bytes=0
        self.force_pcm=force_pcm
        self.fail_at=None   # from this byte on a read fails: answered with bdv's INPUT error reply
        self.refused=False   # bdv's error reply sent
        self.hint=(0,0)     # the parent's index hint for a raw stream: byte and frame number
        self.data=data
        self.sock,other=socket.socketpair(socket.AF_UNIX,socket.SOCK_SEQPACKET)
        self.sock.settimeout(15)
        self.p=sp.Popen(run+[str(other.fileno())],pass_fds=(other.fileno(),))
        other.close()
        self.seq=0
    def send(self,k,seq,b,result=0):
        self.sock.sendall(struct.pack('<IBBBBHHIiI',0x4e4c4255,1,1,k,0,0,len(b),seq,result,0)+b)
    def call(self,k,b):
        self.seq+=1
        self.send(k,self.seq,b)
        while True:
            msg=self.sock.recv(61592)
            assert len(msg)>=24,('premature EOF',self.seq)
            typ=msg[6]
            seq=struct.unpack_from('<I',msg,12)[0]
            if typ!=16:
                assert typ==k+1 and seq==self.seq
                self.result=struct.unpack_from('<i',msg,16)[0]
                return msg[24:]
            off,n=struct.unpack_from('<QI',msg,24)
            self.bytes+=n
            assert n and n<=61440 and off+n<=len(self.data)
            if self.fail_at is not None and off+n>self.fail_at:
                # bdv's answer to a failed read (hosts/bdv/audio_io.c stream_answer: an error reply, then the close);
                # the lane stays open here, so the child must end on the reply itself, never answer as at an end
                self.send(17,seq,b'',-5)
                self.refused=True
                continue
            self.send(17,seq,struct.pack('<Q',off)+self.data[off:off+n])
    def pcm(self,off,n):
        ans=self.call(12,struct.pack('<IQI',1,off,n)+self.options[:24]+struct.pack('<QQ',*self.hint))
        assert len(ans)==36+n and struct.unpack_from('<IQ',ans)==(1,off)
        self.lo,self.hi,self.end=struct.unpack_from('<qqq',ans,12)
        return ans[36:]
    def read(self,off,n):
        self.pcm(off//self.au*self.au,0)
        return b''.join(self.pcm(off+i,min(61439,n-i)) for i in range(0,n,61439))
    def __enter__(self):
        assert len(self.sock.recv(64))==40
        options=self.options=bytearray(bytes(12)+self.edit+bytes(4)+self.anchors)
        options[19]=self.force_pcm
        a=self.call(10,struct.pack('<Q',len(self.data))+options)
        self.tracks=[a[1+56*i:57+56*i] for i in range(a[0])]
        if a[0]>1:
            if self.choice is None:return self
            options[4:12]=self.tracks[self.choice][:8]
            a=self.call(10,struct.pack('<Q',len(self.data))+options)
            assert a[1:9]==options[4:12]
        assert a[0]==1
        self.pts,self.video=struct.unpack_from('<qq',a,57)
        self.ch=a[10]
        self.rate=struct.unpack_from('<I',a,53)[0]
        self.au=self.rate//200*self.ch*3
        return self
    def __exit__(self,typ,*args):
        self.sock.close()
        rc=self.rc=self.p.wait(timeout=10)
        if typ is None: assert rc==0,rc

def trim_gain(tmp):
    src=np.tile([[1000000,-2000000],[1,-5]],(150000,1))
    raw=xiph(pack(src),48000,2)
    for ms,gain in [(1,12),(-1,-24),(1234,0),(-3000,0)]:
        with Source(raw,edit=struct.pack('<ib7x',ms,gain)) as d:
            expected=np.rint(src*10**(gain/40)).astype(int)
            expected=np.pad(expected,((ms*48,0),(0,0))) if ms>0 else expected[-ms*48:]
            for frame in (0,len(expected)-3200,51000,230):
                assert d.read(frame*6,12000)==pack(expected[frame:frame+2000]),(ms,frame)
                assert d.end in (-1,(len(expected)*15+7)//8),(ms,frame,d.end)   # known once decoded there
            assert d.end==(len(expected)*15+7)//8,(ms,d.end)
    src[48000]=[8000000,-4000000]
    with Source(xiph(pack(src),48000,2),edit=struct.pack('<ib7x',0,24)) as d:
        out=unpack(d.read(0,49000*6),2)
        assert out[48000,0]==8388607 and abs(out[48000,0]+2*out[48000,1])<=1
        assert out[47998,0]<out[47760,0] and out[48480,0]<3000000
def rateset(src,disc,keep=0):
    return struct.pack('<i6B2x',0,0,src,keep,0,0,disc)

def seek_grid(tmp):
    # At 28.015 s the previous 23.976 -> 24 grid point lies more
    # than one second back at both rates. Restore must retain phase.
    for hz in (44100,88200):
        x=(3000000*np.sin(2*np.pi*440*np.arange(hz)/hz)).astype(np.int32)
        raw=xiph(pack(np.stack([x,-x],1))*31,hz,2)
        with Source(raw,edit=rateset(1,2)) as d:
            off=(28*200+3)*d.au
            cold=d.read(off,40*d.au)
        with Source(raw,edit=rateset(1,2)) as d:
            for sec in range(29):
                d.pcm(sec*200*d.au,0)
            assert any(cold) and cold==d.read(off,40*d.au),hz

def two_hours(tmp):
    # An indexed reference FLAC. Silence between widely separated markers
    # keeps a two-hour fixture small without inventing packet timestamps.
    from fractions import Fraction as Q
    hz=48000
    fps=[0,Q(24000,1001),Q(24),Q(25)]
    raw=tmp/'long.raw'
    with raw.open('wb') as f:
        f.truncate(7200*hz*2)
        tone=np.rint(15000*np.sin(2*np.pi*997*np.arange(hz)/hz)).astype('<i2')
        f.write(tone.tobytes())
        for sec in [2,3600,7199]:
            f.seek(sec*hz*2)
            f.write(struct.pack('<h',30000))
    out=tmp/'long.flac'
    cli('flac','-s','-0','--force-raw-format','--endian=little','--sign=signed','--channels=1',
        '--sample-rate=48000','--bps=16','--seekpoint=1s','-o',out,raw)
    data=out.read_bytes()
    for src in [1,2,3]:
        for disc in [1,2,3]:
            if src==disc: continue
            ratio=fps[disc]/fps[src]
            with Source(data,edit=rateset(src,disc)) as d:
                frames=math.ceil(7200*hz/ratio)
                a=unpack(d.read(0,3*42000),1)[:,0]
                ref=np.sin(2*np.pi*997*float(ratio)*np.arange(len(a))/hz)
                assert np.corrcoef(ref[128:],a[128:])[0,1]>.99999,(ratio,'pitch')
                for sec in (2,3600,7199,3600):
                    mark=round(sec*hz/ratio)
                    pulse=unpack(d.read((mark-40)*3,240),1)[:,0]
                    assert abs(np.argmax(pulse)-40)<=1 and pulse.max()>3000000,(ratio,sec,pulse)
                assert d.end==math.ceil(Q(frames*90000,hz)),(ratio,d.end,frames)
                print('2h',src,disc,ratio,frames,d.end,flush=True)
            with Source(data,edit=rateset(src,disc,1)) as d:
                a=unpack(d.read(0,3*42000),1)[:,0]
                spec=abs(np.fft.rfft(a*np.hanning(len(a)),hz*2))
                assert abs(np.argmax(spec)/2-997)<.997
                target=round(7199*hz/ratio)
                tail=unpack(d.read((target-1500)*3,9000),1)[:,0]
                assert abs(np.argmax(abs(tail))-1500)<=hz//65 and abs(tail).max()>1000000
                assert d.end==math.ceil(Q(frames*90000,hz)),(ratio,d.end,frames)
def keep_pitch(tmp):
    # A short repeating ramp puts the first window one or two samples
    # short of a full 5 ms unit. Ask for the same last unit as fill_pcm.
    for hz,ch,period,src,dst,ms in ((96000,6,343,1,3,3),(192000,2,500,3,1,4)):
        x=(np.arange(period,dtype=np.int32)-period//2)*5000
        with wave.open(str(tmp/'pitch.wav'),'wb') as f:
            f.setparams((ch,3,hz,0,'NONE',''))
            f.writeframes(pack(np.repeat(x,ch))*(2*hz//period))
        with Source((tmp/'pitch.wav').read_bytes(),True,edit=struct.pack('<i',ms)+rateset(src,dst,1)[4:]) as d:
            d.pcm(0,0)
            to=d.hi//450
            assert d.end==-1 and to>0 and any(d.pcm((to-1)*d.au,d.au))
            d.pcm(to*d.au,0)
            assert d.hi==d.end>to*450
            assert len(d.pcm(((d.end-1)//450)*d.au,d.au))==d.au
    for hz,ch in [(48000,2),(96000,8),(192000,2)]:
        # Below one 16-bit LSB. All channels must share every overlap.
        t=np.arange(hz*2)%(hz//400)   # repeat one identical period including rounding ties
        x=np.rint(47*np.sin(2*np.pi*400*t/hz)).astype(int)
        src=np.outer(x,np.arange(1,ch+1))
        data=xiph(pack(src),hz,ch)
        for source,disc,num,den in [(3,1,960,1001),(1,3,1001,960),(2,1,1000,1001),
                                   (1,2,1001,1000),(2,3,25,24),(3,2,24,25)]:
            if hz>48000 and source!=3:continue
            with Source(data,edit=rateset(source,disc,1)) as d:
                count=math.ceil(len(t)*den/num)
                first=unpack(d.read(0,hz*3*ch),ch)
                assert np.max(abs(first-src[:hz]))<=1,(hz,num,den,first[:15,0])
                assert d.read((count-1)*d.ch*3,3*ch)
                assert d.end==math.ceil(count*90000/hz)
                assert np.max(abs(unpack(d.read(0,3*ch*10000),ch)-src[:10000]))<=1
def programme(tmp):
    # Dolby's real channel-identification voice.
    speech=sample(samples,'r03.ec3').read_bytes()
    with Source(speech,True,edit=rateset(3,1,1)) as d:
        assert d.ch==6
        voiced=0
        for at in range(12):
            y=unpack(d.read(at*48000*18,48000*18),6)
            voiced+=int(np.max(abs(y))>50000)
        assert voiced>=3
    for name in ['inside.m4a','faac.aac']:
        original=reference(sample(samples,name),48000)
        with Source(sample(samples,name).read_bytes(),edit=rateset(3,1,1)) as d:
            x=unpack(original,d.ch)[:,0]
            assert len(x)>3*48000
            for second in (0,2,1,0):
                out=unpack(d.read(second*48000*(d.ch*3),48000*(d.ch*3)),d.ch)[:,0]
                start=round(second*48000*960/1001)
                ref=x[start:start+46034]
                assert np.std(out)>100 and .5<np.std(out)/np.std(ref)<2
                def spectrum(a):
                    return np.log1p(abs(np.fft.rfft(a[:45056].reshape(-1,2048))).mean(0))
                assert np.corrcoef(spectrum(out),spectrum(ref))[0,1]>.88

def cuts(tmp):
    hz=48000
    x=np.arange(hz*12,dtype=int)*3+12345
    data=xiph(pack(x),hz,1)
    anchors=[(0,120),(3000,1120),(5500,-380)]
    raw=bytes([0,len(anchors)])+b''.join(struct.pack('<Ii',*a) for a in anchors)
    expect=np.r_[np.zeros(5760),x[:138240],np.zeros(48000),x[138240:210240],x[282240:]].astype(int)
    for a in [144000,264000]:
        expect[a-240:a]=np.trunc(expect[a-240:a]*np.arange(239,-1,-1)/240)
    for a in [192000,264000]:
        expect[a:a+240]=np.trunc(expect[a:a+240]*np.arange(240)/240)
    with Source(data,anchors=raw) as d:
        for ms in [0,2500,3500,4900,8000,10500,3001,3999,5500,0]:
            pos=ms*48
            got=d.read(pos*3,144000)
            assert got==pack(expect[pos:pos+48000]),(ms,np.where(unpack(got,1)[:,0]!=expect[pos:pos+48000])[0][:6])
            assert d.end in (-1,11620*90),(ms,d.end)   # known once the decoder reached the end
        assert d.end==11620*90,d.end
    with Source(data,edit=struct.pack('<i5B3x',0,0,0,0,0,4),anchors=raw) as d:
        assert d.read(144000*3,30000)==pack(x[144000:154000])
def exact_options(tmp):
    data=xiph(pack(np.arange(96000)),48000,1)
    d=Source(data)
    try:
        d.__enter__()
        d.options[12]=1
        assert d.call(12,struct.pack('<IQI',1,0,0)+d.options[:24]+bytes(16))==b'' and d.result==-22
    finally:
        d.sock.close()
        assert d.p.wait(timeout=10)==72
    for extra in (bytes(1),bytes(8),bytes([0,65])+bytes(520)):
        d=Source(data)
        assert len(d.sock.recv(64))==40
        d.send(10,1,struct.pack('<Q',len(data))+bytes(28)+(bytes(2) if len(extra)<10 else b'')+extra)
        assert not d.sock.recv(64)
        d.sock.close()
        assert d.p.wait(timeout=10)==72

def peer_close(tmp):
    # The parent (bdv) ends a child's turn by closing the lane at any point: a newer pick revokes the call in flight
    # (hosts/bdv/audio_io.c stream_recv returns without reading, then stream_close).
    # The child exits 0 at every point, never with its failure code 72:
    #   idle       between calls (the child waits in serve)
    #   input      the child's reverse INPUT read taken and left unanswered (EOF inside input())
    #   unread     the child's INPUT request left unread in the closed end (ECONNRESET on the child's next receive)
    #   reply      the child's PCM reply left unread in the closed end
    #   gone       the lane closed before the child takes the request (stopped meanwhile): its INPUT send meets EPIPE
    import select, signal
    data=xiph(pack((np.arange(480000)*7919)%2000000-1000000),48000,1)
    rcs={}
    for point in ('idle','input','unread','reply','gone'):
        d=Source(data)
        d.__enter__()
        if point=='gone':
            d.p.send_signal(signal.SIGSTOP)
            d.seq+=1
            d.send(12,d.seq,struct.pack('<IQI',1,8*200*d.au,0)+d.options[:24]+struct.pack('<QQ',*d.hint))
            d.sock.close()
            d.p.send_signal(signal.SIGCONT)
        elif point!='idle':
            d.seq+=1
            off=0 if point=='reply' else 8*200*d.au   # 8 s ahead: the child must read the file again
            d.send(12,d.seq,struct.pack('<IQI',1,off,0)+d.options[:24]+struct.pack('<QQ',*d.hint))
            assert select.select([d.sock],[],[],15)[0],point
            if point=='input':
                msg=d.sock.recv(61592)
                assert msg[6]==16,(point,msg[6])
        if point!='gone': d.sock.close()
        rcs[point]=d.p.wait(timeout=10)
    assert all(rc==0 for rc in rcs.values()),rcs

def layouts(tmp):
    # FLAC STREAMINFO channel assignments. Distinct signed impulses also
    # cover the first and last sample and silence in every unused speaker.
    for ch,order in [(1,[0]),(2,[0,1]),(3,[0,1,2,-1,-1,-1]),(4,[0,1,-1,-1,2,3]),
                     (5,[0,1,2,-1,3,4]),(6,list(range(6))),(7,[0,1,2,3,4,4,5,6]),(8,list(range(8)))]:
        src=np.zeros((12017,ch),dtype=np.int32)
        src[0,0]=1234567; src[-1,-1]=-234567
        for c in range(ch): src[271*(c+1),c]=100000*(c+1)
        data=xiph(pack(src),48000,ch)
        raw=cli('flac','-dsc','--force-raw-format','--endian=little','--sign=signed','-',data=data)
        assert raw==pack(src)
        expect=np.column_stack([src[:,k] if k>=0 else np.zeros(len(src)) for k in order])
        if ch==7: expect[:,4:6]=np.rint(expect[:,4:6]/math.sqrt(2))
        with Source(data) as d:
            assert (d.ch,d.rate)==(len(order),48000),ch
            result=unpack(d.read(0,expect.size*3),d.ch)
            assert np.max(np.abs(result-expect))<=int(ch==7),(ch,result[1355],expect[1355])
            assert d.end==math.ceil(len(src)*90000/48000)
            off=expect.size*3
            assert not any(d.pcm(off,d.au-off%d.au))
    # The same impulses after a cold jump and +25 ms Sync, on a receiver and
    # a TV. Each surround has a separate time and sign, including side vs back.
    def wave(ch,data,mask=None):
        fmt=struct.pack('<HHIIHH',1 if mask is None else 65534,ch,48000,144000*ch,3*ch,24)
        if mask is not None:
            fmt+=struct.pack('<HHI',22,24,mask)+bytes.fromhex('0100000000001000800000aa00389b71')
        body=b'WAVEfmt '+struct.pack('<I',len(fmt))+fmt+b'data'+struct.pack('<I',len(data))+data
        return b'RIFF'+struct.pack('<I',len(body))+body
    def refused(data):
        d=Source(data,True)
        try:
            d.__enter__()
        except AssertionError as error:
            assert error.args==(('premature EOF',1),),error
        else:
            raise AssertionError('unsupported layout accepted')
        finally:
            d.sock.close()
            assert d.p.wait(timeout=10)==72
    # All named beds. One impulse per speaker, at separate times even for a shared output.
    masks=[4,12]+[3|centre|sub|pair|cs for centre in (0,4) for sub in (0,8)
                  for pair in (0,48,1536,1584) for cs in (0,256) if not (pair==1584 and cs)]
    assert len(set(masks))==30
    for mask in masks:
        bits=[1<<i for i in range(11) if mask>>i&1]
        src=np.zeros((4800,len(bits)),dtype=np.int32)
        for k in range(len(bits)):src[120+300*k,k]=100000
        for fold in (0,2):
            ch=1 if mask==4 else 2 if mask==3 or fold else 8 if mask&1584 and (mask&256 or mask&1584==1584) else 6
            want=np.zeros((len(src),ch))
            for k,bit in enumerate(bits):
                out=want[120+300*k]
                if ch==1:out[0]=100000
                elif fold and bit in (4,8,256):out[:]={4:70711,8:0,256:50000}[bit]
                elif fold:out[int(bit in (2,32,1024))]=100000 if bit<=2 else 70711
                elif bit==256:out[4:6]=70711
                elif bit<=8:out[bit.bit_length()-1]=100000
                else:
                    at=6 if ch==8 and (mask&256 or bit>=512) else 4
                    out[at+(bit in (32,1024))]=100000
            with Source(wave(len(bits),pack(src),mask),1|fold) as d:
                assert d.ch==ch and np.max(np.abs(unpack(d.read(0,want.size*3),ch)-want))<=3,(mask,fold)
    for ch in (3,4,5,7): refused(wave(ch,bytes(12000*ch)))
    for ch,mask in ((6,0x3f),(8,0x63f)):
        x=np.zeros((4800,ch),dtype=np.int32)
        for k in range(ch): x[120+450*k,k]=(-1)**k*(1200000+k*1000)
        raw=pack(x)
        for bad in (mask^1,0xff if ch==8 else 0xcf): refused(wave(ch,raw,bad))
        data=bytes(3*48000*ch*3)+raw
        named=wave(ch,data,mask)
        f=tmp/'dub.wav'
        f.write_bytes(named)
        cli('ffmpeg','-v','error','-y','-i',f,'-c:a','copy','-metadata:s:a','title='+'X'*40,'-write_crc32','0',tmp/'dub.mka')
        mka=(tmp/'dub.mka').read_bytes()
        for bits in (16,32):
            cli('ffmpeg','-v','error','-y','-i',f,'-c:a',f'pcm_s{bits}le',tmp/'other.mka')
            with Source((tmp/'other.mka').read_bytes(),True) as d:
                assert d.ch==ch and d.read(3*48000*ch*3,len(raw))==(pack(x & ~255) if bits==16 else raw)
        # An ACM wrapper can carry a real WAVE mask. Replace the title with
        # CodecPrivate and pad CodecID with Void to preserve all cue offsets.
        def acm(mask):
            header=wave(ch,b'',mask)[20:60]
            track=mka.replace(b'\x86\x8dA_PCM/INT/LIT',b'\x86\x88A_MS/ACM\xec\x83\0\0\0',1)
            assert track!=mka and b'\x53\x6e\xa8'+b'X'*40 in track
            return track.replace(b'\x53\x6e\xa8'+b'X'*40,b'\x63\xa2\xa8'+header,1)
        refused(acm(mask^1))
        cli('ffmpeg','-v','error','-y','-i',f,'-f','lavfi','-i','color=s=16x16:d=4',
            '-map','1:v','-map','0:a','-c:v','mpeg4','-c:a','copy',tmp/'dub.mkv')
        cli('ffmpeg','-v','error','-y','-i',f,'-c:a','copy','-f','w64',tmp/'dub.w64')
        w64=bytearray((tmp/'dub.w64').read_bytes())
        fmt=w64.index(b'fmt ')+24
        assert struct.unpack_from('<H',w64,fmt)[0]==65534
        struct.pack_into('<I',w64,fmt+20,0)
        fold=x[:,:2].copy()
        fold+=np.rint((x[:,2:3]+x[:,4:6]+(x[:,6:8] if ch==8 else 0))*math.sqrt(.5)).astype(np.int32)
        for audio in (named,wave(ch,data),wave(ch,data,0),w64,mka,(tmp/'dub.mkv').read_bytes()):
            for form,want in ((1,x),(3,fold)):
                with Source(audio,form,edit=struct.pack('<i8x',25)) as d:
                    assert d.ch==want.shape[1] and d.rate==48000
                    got=unpack(d.read((3*48000+1200)*d.ch*3,want.size*3),d.ch)
                    assert np.max(np.abs(got-want))<=(3 if form==3 else 0),(ch,form)
        if ch==6:
            with Source(wave(ch,raw,0x60f),True) as d: assert d.read(0,len(raw))==raw

def rates(tmp):
    for hz,ch,out in [(32000,2,48000),(44100,2,48000),(88200,2,96000),(96000,8,96000),
                      (176400,2,192000),(192000,2,192000),(192000,8,96000)]:
        n=hz*3+119
        a=np.arange(n,dtype=np.float64)
        x=np.rint(400000*np.sin(a[:,None]*np.arange(1,ch+1)*0.012)).astype(np.int32)
        x[0,0]=1376765; x[-1,-1]=-675124
        data=xiph(pack(x),hz,ch)
        f=tmp/'rate.flac'
        f.write_bytes(data)
        ref=reference(f,out)
        with Source(data) as d:
            assert d.rate==out and d.ch==ch,(hz,d.rate,d.ch)
            frames=math.ceil(n*out/hz)
            got=b''.join(d.read(i*d.au,min(150*d.au,len(ref)-i*d.au)) for i in range(0,math.ceil(len(ref)/d.au),150))
            assert abs(len(got)//(ch*3)-frames)<=1
            assert d.end==math.ceil(frames*90000/out),(hz,d.end,frames)
            diff=np.max(np.abs(unpack(got,ch)-unpack(ref,ch)))
            assert diff<=(0 if hz==out else 4),(hz,ch,diff)
            for off in [len(got)-18399,1,137,2*out*ch*3+17]:
                seek=d.read(off,11621)
                assert seek==got[off:off+11621],(hz,ch,off)

def compare(path,expected=None):
    with Source(path.read_bytes(),path.suffix in ('.ec3','.ac3','.dts','.thd','.wav')) as d:
        if expected is None: expected=8 if path.suffix=='.dts' else 6 if path.suffix in ('.thd','.ec3','.ac3') else 2
        assert d.rate==48000 and d.ch==expected,(path.name,d.rate,d.ch)
        ref=reference(path,d.rate)
        frame=d.ch*3
        frames=len(ref)//frame
        assert frames>1000
        # Establish the continuous timeline before a seek can reset it.
        step=100*d.au
        continuous=b''.join(d.read(i,min(step,len(ref)-i)) for i in range(0,len(ref),step))
        assert abs(d.end-math.ceil(frames*90000/d.rate))<=2,(path.name,d.end,frames)
        rng=random.Random(137)
        offsets=[0,frames//2,max(0,frames-10000),rng.randrange(frames-1000),0]
        ranges=[]
        for at in offsets:
            n=min(10000,frames-at)*frame
            got=d.read(at*frame,n)
            diff=np.abs(unpack(got,d.ch)-unpack(ref[at*frame:at*frame+n],d.ch))
            rms=float(np.sqrt(np.mean(diff.astype(float)**2)))
            if path.suffix in ('.thd','.dts'): assert diff.max()==0,(path.name,at,diff.max())
            assert rms<128 and diff.max()<4096,(path.name,at,rms,diff.max())
            assert got==continuous[at*frame:at*frame+n],(path.name,at,'seek')
            split=rng.randrange(1,min(9017,n))
            assert d.read(at*frame+split,n-split)==got[split:]
            ranges.append(got)
        assert ranges[0]==ranges[-1]
        assert abs(d.end-math.ceil(frames*90000/d.rate))<=2,(path.name,d.end,frames)
        print(path.name,d.rate,d.ch,frames,flush=True)

def lossy(tmp):
    wav=tmp/'tone.wav'
    n=7*48000+107
    a=np.arange(n)
    x=np.rint(8000*np.sin(a[:,None]*np.array([.032,.081]))).astype('<i2')
    with wave.open(str(wav),'wb') as f:
        f.setparams((2,2,48000,0,'NONE','')); f.writeframes(x.tobytes())
    for name,args in [('mp3',['lame','--silent']),('mp2',['twolame','--quiet']),
                      ('opus',['opusenc','--quiet']),('ogg',['oggenc','-Q'])]:
        out=tmp/('tone.'+name)
        cli(*args,*(['-o',out,wav] if name=='ogg' else [wav,out]))
        compare(out)
        if name in ('mp3','opus','ogg'):
            assert len(reference(out))==6*n
def aac(tmp):
    # A FAAC stream, HE-AAC in 5.1 and in stereo, LOAS.
    for name,ch in [('faac.aac',2),('sbr-5.1.aac',6),('sbr-2.0.aac',2),('lc.loas',2)]:
        compare(sample(samples,name),ch)
def cinema(tmp):
    # A cold seek must reproduce even the Dolby dither on a new decoder history.
    long=tmp/'seek.ac3'
    with sample(samples,'core.ac3').open('rb') as original:
        original.seek(1350*2560)
        long.write_bytes(original.read(250*2560))
    compare(long)
    for name in ['small.ac3','small.ec3','small.dts','small.thd']: compare(sample(samples,name))
def alac(tmp):
    f=sample(samples,'inside.m4a')
    info=json.loads(cli('ffprobe','-v','error','-select_streams','a:0','-show_entries','stream=extradata','-show_data','-of','json',f))
    cookie=b''.join(bytes.fromhex(l[10:49]) for l in info['streams'][0]['extradata'].splitlines() if l)
    assert len(cookie)==36
    packets=json.loads(cli('ffprobe','-v','error','-select_streams','a:0','-show_entries','packet=pos,size','-of','json',f))
    raw=f.read_bytes()
    chunks=[cookie]
    for v in packets['packets']:
        off=int(v['pos']); size=int(v['size'])
        chunks.extend([struct.pack('<I',size),raw[off:off+size]])
    assert cli(*run,'alac',data=b''.join(chunks))==reference(f,fmt='s16le')

TRACKS={'Movie':'movie.mkv','Opus':'opus.ogg','Choice':'choice.mkv','Dub':'dub.mka','Apple':'alac.m4a','AAC':'aac.m4a'}
def track_file(tag):
    return sample(samples,TRACKS[tag])
def track_source(path,choice=None):
    with path.open('rb') as f:
        return Source(mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ),choice=choice)
def original(sec):
    f=sample(samples,'stereo24.flac')
    return cli('flac','-dsc','--force-raw-format','--sign=signed','--endian=little','--skip='+str(sec*48000),'--until=+48000',f)

def movie(tmp):
    path=track_file('Movie')
    with track_source(path) as d:
        assert d.video==0 and d.pts==0 and len(d.data)>1400000000
        for sec in (0,581,539,540,659,0):
            before=d.bytes
            got=d.read(sec*288000,288000)
            size=d.bytes-before
            print('movie',sec,size,flush=True)
            assert size<2*1024*1024 and got==original(sec),(sec,size)
        assert d.end==59400000

def tracks(tmp):
    with track_source(sample(samples,'sixteen.mka'),15) as d:
        assert len(set(t[:8] for t in d.tracks))==16
    bad=track_source(sample(samples,'seventeen.mka'))
    try:
        # A seventeenth track cannot be silently dropped.
        assert len(bad.sock.recv(64))==40
        assert bad.call(10,struct.pack('<Q',len(bad.data))+bytes(30))==b'' and bad.result==-7
        assert bad.p.wait(timeout=10)==72
    finally: bad.sock.close()
    with track_source(sample(samples,'two.ogg'),1) as d:
        assert len(d.tracks)==2 and d.tracks[0][15:26]==b'Alternatywa'
        got=d.read(6*288000,288000)
        ref=reference(track_file('Opus'))[6*288000:7*288000]
        assert np.max(np.abs(unpack(got,2)-unpack(ref,2)))<4096
    with track_source(track_file('Choice'),1) as d:
        assert [(t[11:14],t[15:15+t[14]].decode()) for t in d.tracks]==[(b'eng','Original'),(b'pol','Polski lektor'),(b'pol','Komentarz reżysera')]
        assert d.tracks[2][10]&2 and d.tracks[0][10]&1
        assert d.read(0,288000)==original(0)
        assert d.read(6*288000+7,20051)==original(6)[7:20058]

def origins(tmp):
    with track_source(sample(samples,'origin.mkv')) as d:
        assert d.video==45000 and d.pts==0
        assert d.read(0,288000)==original(0)[144000:]+original(1)[:144000]
    with track_source(sample(samples,'gap.mka')) as d:
        split=12*4096*6-288000
        ref=original(1)
        assert d.read(288000,288000)==ref[:split]+bytes(144000)+ref[split:144000],'packet gap'
    with track_source(track_file('Dub')) as d:
        assert d.pts==22500 and d.video==-(1<<63)
        assert d.read(0,288000)==bytes(72000)+original(0)[:216000]
        assert d.read(288000*581+72000,288000)==original(581)
        assert d.read(288000*659+72000,288000)==original(659)
        assert d.end==59422500,d.end
    ref=reference(track_file('Opus'))
    for path,index in [(sample(samples,'delay.mka'),None),(track_file('Opus'),None),(track_file('Choice'),2)]:
        with track_source(path,index) as d:
            for sec in (0,6,44,0):
                got=d.read(288000*sec,288000)
                diff=np.abs(unpack(got,2)-unpack(ref[288000*sec:288000*(sec+1)],2))
                assert diff.max()<4096 and np.sqrt(np.mean(diff.astype(float)**2))<128,(path.name,sec,diff.max())
            assert d.end==4050000,(path.name,d.end)

def m4a(tmp):
    for tag,n in [('Apple',524277),('AAC',1485443)]:
        p=track_file(tag)
        ref=cli('ffmpeg','-v','error','-i',p,'-map','0:a:0','-af','atrim=end_sample='+str(n),'-ar','48000','-f','s24le','-')
        with track_source(p) as d:
            assert d.rate==48000 and d.ch==2 and d.pts==0
            frames=math.ceil(n*48000/44100)
            assert abs(len(ref)//6-frames)<=1
            step=288000
            whole=b''.join(d.read(x,min(step,len(ref)-x)) for x in range(0,len(ref),step))
            diff=np.abs(unpack(whole,2)-unpack(ref,2))
            assert diff.max()<=(4 if tag=='Apple' else 4096),(tag,diff.max())
            assert abs(d.end-math.ceil(frames*90000/48000))<=2,(tag,d.end,frames)
            for off in (0,6*step,len(ref)-120000,0,len(ref)-120000):
                got=d.read(off,120000)
                expected=ref[off:off+120000]
                if tag=='AAC' and off:
                    # Cold HE-AAC noise depends on the coded starting point.
                    # Compare to an independent seek with the same preroll.
                    t=off//1440*.005-1
                    grid=int((t+.2)*44100)//147
                    pos=off-grid*160*6
                    audio=cli('ffmpeg','-v','error','-ss',str(t),'-noaccurate_seek','-copyts','-i',p,
                              '-af',f'atrim=start_pts={147*grid}:end_pts={n},asetpts=PTS-STARTPTS',
                              '-ar','48000','-f','s24le','-')
                    expected=audio[pos:pos+len(got)]
                    a,b=[unpack(x,2).astype(float) for x in (got,ref[off:off+len(got)])]
                    errors=[np.mean(abs(a[4:-4]-b[4+j:len(a)-4+j])) for j in range(-2,3)]
                    assert np.argmin(errors)==2,errors
                diff=np.abs(unpack(got,2)-unpack(expected,2))
                assert diff.max()<=(4 if tag=='Apple' else 4096),(tag,off,diff.max())
                assert d.read(off+11,19567)==got[11:19578]

def seekcost(tmp):
# Measure one cold seek by the decoder alone, without the parent's index.
# Jump 100 s into a 120 s file.
    # Indexed families read a few per cent and decode at most one cue
    # interval plus a second; MP3 and raw cinema scan their packets without
    # decoding them; a stream without timestamps and without the parent's
    # hint decodes from its start.
    count=tmp/'packets'
    count.write_bytes(bytes(8))
    os.environ['UB820_PACKETS']=str(count)
    noise=['ffmpeg','-v','error','-y','-f','lavfi','-i','anoisesrc=d=120:c=pink:r=48000:a=0.1:seed=9']
    wav=tmp/'long.wav'
    cli(*noise,'-ac','2',wav)
    raw=wav.read_bytes()[44:]
    def make(name,*args):
        out=tmp/name
        cli(*noise,*args,out)
        return out
    flac=lambda name,*extra: cli('flac','-s','-f','-o',tmp/name,*extra,wav) or tmp/name
    families=[('indexed',4096,flac('table.flac','--seekpoint=1s')),
              ('indexed',4096,flac('plain.flac','--no-seektable')),
              ('indexed',1024,make('cues.mka','-ac','2','-c:a','aac','-b:a','128k')),
              ('indexed',1024,make('stbl.m4a','-ac','2','-c:a','aac','-b:a','128k')),
              ('indexed',960,make('pages.opus','-ac','2','-c:a','libopus','-b:a','128k')),
              ('linear',1152,make('xing.mp3','-ac','2','-ar','44100','-c:a','libmp3lame','-b:a','128k')),
              ('linear',1152,make('plain.mp3','-ac','2','-ar','44100','-c:a','libmp3lame','-b:a','128k','-write_xing','0')),
              ('linear',1536,make('raw.ac3','-ac','6','-c:a','ac3','-b:a','448k')),
              ('start',1024,make('raw.aac','-ac','2','-c:a','aac','-b:a','128k','-f','adts'))]
    for kind,spf,path in families:
        data=path.read_bytes()
        with Source(data,path.suffix=='.ac3') as d:
            d.pcm(0,0)
            before,packets=d.bytes,struct.unpack('<Q',count.read_bytes())[0]
            d.pcm(100*200*d.au,0)
            got=d.bytes-before
            decoded=struct.unpack('<Q',count.read_bytes())[0]-packets
            second=decoded*spf/48000
            print('seekcost',path.name,kind,'input',got,'of',len(data),'decoded',decoded,'packets',flush=True)
            if kind=='indexed': assert got<=len(data)//20+131072 and second<=10,(path.name,got,second)
            if kind=='linear': assert got>=len(data)//2 and second<=8,(path.name,got,second)
            if kind=='start': assert second>=90,(path.name,second)
    del os.environ['UB820_PACKETS']

def wav_child(tmp):
    # Signed, unsigned and float storage of the same stereo signal.
    raw=pack(np.tile(np.array([[4194304,-2097152]],dtype=np.int32),(4800,1)))
    for codec in ('u8','f64le','s16be','s24be','s32be'):
        path=tmp/('signal.aiff' if codec.endswith('be') else 'signal.wav')
        cli('ffmpeg','-v','error','-y','-f','s24le','-ar','48000','-ac','2','-i','-','-c:a','pcm_'+codec,path,data=raw)
        with Source(path.read_bytes(),True) as d:
            assert d.ch==2 and d.read(0,len(raw))==raw,codec
    # A shorter dub, including a partial final unit. The jump must not
    # read the intervening sound. A subsequent seek returns the last samples.
    hz=48000
    frames=hz*12+113
    data=pack(np.arange(frames*6,dtype=np.int32))
    fmt=struct.pack('<HHIIHHHHI',65534,6,hz,hz*18,18,24,22,24,0x3f)+bytes.fromhex('0100000000001000800000aa00389b71')
    wav=b'RIFF'+struct.pack('<I',60+len(data))+b'WAVEfmt '+struct.pack('<I',40)+fmt+b'data'+struct.pack('<I',len(data))+data
    for trim in (0,-125,375):
        with Source(wav,True,edit=struct.pack('<i8x',trim)) as d:
            before=d.bytes
            d.pcm(25*200*d.au,0)
            end=frames+trim*48
            assert d.lo==d.hi==d.end==math.ceil(end*90000/hz) and d.bytes==before,(trim,d.lo,d.hi,d.end,d.bytes-before)
            assert d.read((end-113)*18,113*18)==data[-113*18:]
            assert not any(d.pcm(end*18,127*18))
    stale=wav[:28]+struct.pack('<I',hz*9)+wav[32:]
    with Source(stale,True) as d:
        assert d.read((frames-113)*18,113*18)==data[-113*18:]
    # Footer bytes are not samples. A cut data chunk may have only
    # whole frames left, with the original size still in its header.
    tail=b'JUNK'+struct.pack('<I',17992)+bytes(17992)  # 1000 frames including the header
    tagged=wav[:4]+struct.pack('<I',len(wav)+len(tail)-8)+wav[8:]+tail
    with Source(tagged,True) as d:
        before=d.bytes
        d.pcm(25*200*d.au,0)
        assert d.end==math.ceil(frames*90000/hz) and d.bytes==before
    # An embedded cover is a stream of its own beside the sound. Of two data
    # chunks the demuxer plays the last one, so the first is not the end.
    apic=b'\0image/png\0\3\0'+bytes(501)
    tag=b'ID3\3\0\0\0\0'+bytes([(len(apic)+10)>>7,(len(apic)+10)&127])+b'APIC'+struct.pack('>I',len(apic))+b'\0\0'+apic
    with Source(wav+b'id3 '+struct.pack('<I',len(tag))+tag,True) as d:
        before=d.bytes
        d.pcm(25*200*d.au,0)
        assert d.end==math.ceil(frames*90000/hz) and d.bytes==before,('cover',d.end,d.bytes-before)
    with Source(wav+b'data'+struct.pack('<I',hz*18)+data[:hz*18],True) as d:
        d.pcm(25*200*d.au,0)
        assert d.end==90000,('two data chunks',d.end)
    # A copy stops inside an interleaved frame. Read every complete
    # sample, then only padding to the end of the last access unit.
    for missing in (hz*18,hz*18+1):
        kept=frames-(missing+17)//18
        with Source(wav[:-missing],True) as d:
            before=d.bytes
            d.pcm(25*200*d.au,0)
            assert d.end==math.ceil(kept*90000/hz) and d.bytes==before,(d.end,d.bytes-before)
            assert d.read((kept-1)*18,18)==data[(kept-1)*18:kept*18]
            assert not any(d.pcm(kept*18,18))
    for keep in (0,1):
        # 25 -> 24, then a cut which removes the remaining audio.
        edits=bytes([0,1])+struct.pack('<Ii',11000,-2500)
        with Source(wav,True,edit=rateset(3,2,keep),anchors=edits) as d:
            before=d.bytes
            d.pcm(25*200*d.au,0)
            assert d.end==11000*90 and d.bytes-before<2*hz*18,(keep,d.end,d.bytes-before)

    # WAV and Wave64 through the child (PCM asked, or a setting on the native route): 44.1 kHz resampled, 32-bit
    # float and Wave64 decoded and compared with FFmpeg's own reading.
    for name,args in (('w441.wav',['-ar','44100','-c:a','pcm_s16le']),('wf32.wav',['-c:a','pcm_f32le']),
                      ('rf64.wav',['-c:a','pcm_s24le','-rf64','always']),
                      ('w24.w64',['-c:a','pcm_s24le','-f','w64'])):
        f=tmp/name
        cli('ffmpeg','-v','error','-y','-f','lavfi','-i','sine=frequency=440:duration=8:sample_rate=48000','-ac','2',*args,f)
        compare(f)
    # A Wave64 data chunk above 4 GiB without allocating its contents.
    header=bytearray((tmp/'w24.w64').read_bytes())
    at=header.index(b'data')+24
    del header[at:]
    frames=hz*16000
    size=at+frames*6
    struct.pack_into('<Q',header,16,size)
    struct.pack_into('<Q',header,at-8,size-at+24)
    class Sparse:
        def __len__(self): return size
        def __getitem__(self,s): return header[s].ljust(s.stop-s.start,bytes(1))
    with Source(Sparse(),True) as d:
        before=d.bytes
        d.pcm((frames+hz)*6,0)
        assert d.end==16000*90000 and d.bytes==before
        assert d.read((frames-1)*6,6)==bytes(6)

    # Same six-channel extent, explicit in RF64 or wrapped in RIFF.
    low=hz*18+14
    count=(1<<32)+low
    frames=count//18
    class Large:
        def __len__(self): return size
        def __getitem__(self,s): return header[s].ljust(s.stop-s.start,b'\2' if s.start>=1<<32 else b'\1')
    ds=b'RF64\xff\xff\xff\xffWAVEds64'+struct.pack('<IQQQI',28,96+count,count,frames,0)
    for header in (ds+wav[12:64]+bytes([255])*4,b'RIFF'+struct.pack('<I',60+low)+wav[8:64]+struct.pack('<I',low)):
        size=len(header)+count
        with Source(Large(),True) as d:
            before=d.bytes
            assert before<low,(header[:4],'spurious footer scan',before)
            d.pcm((frames+hz)*18,0)
            assert d.end==math.ceil(frames*90000/hz) and d.bytes==before,(header[:4],d.end,d.bytes-before)
            assert d.read((frames-1)*18,18)==bytes([2])*18
            assert d.read(2*hz*18,18)==bytes([1])*18
    # Extra bytes beyond the restored length cannot be included as sound.
    size+=18
    with Source(Large(),True) as d:
        d.pcm(3*200*d.au,0)
        assert d.end==90000,('ambiguous length',d.end)

def damaged(tmp):
    # A damaged frame plays as silence of its length and playback goes on (the clean file's sample count kept, the
    # sound around it unchanged); a truncated tail ends where it ends; only a failed read ends the child, with
    # nothing invented after it. A seek after the end lands exactly.
    def whole(data,force,fail_at=None):
        out=b''
        whole.rc=None
        src=Source(data,force)
        whole.src=src
        try:
            with src as d:
                d.fail_at=fail_at
                while True:
                    d.pcm(len(out)//d.au*d.au,0)
                    total=-(-d.end*48000//90000)*d.ch*3 if d.end>0 else len(out)+61439
                    if total<=len(out): break
                    out+=d.pcm(len(out),min(61439,total-len(out)))
                return out,True,d.ch*3,d.read(0,min(len(out),48000*d.ch*3))
        except AssertionError:
            whole.rc=getattr(src,'rc',None)
            return out,False,0,b''
    six=['-af','pan=5.1|c0=c0|c1=c0|c2=c0|c3=c0|c4=c0|c5=c0']
    for name,args,force in (('ac3',six+['-c:a','ac3','-b:a','448k','-f','ac3'],True),
                            ('eac3',six+['-c:a','eac3','-b:a','448k','-f','eac3'],True),
                            ('flac',['-c:a','flac','-f','flac'],False),('aac',['-c:a','aac','-f','adts'],False),
                            ('mp3',['-c:a','libmp3lame','-f','mp3'],False),('ogg',['-c:a','libvorbis','-f','ogg'],False),
                            ('mkv',['-c:a','flac','-f','matroska'],False)):
        f=tmp/('dmg.'+name)
        cli('ffmpeg','-v','error','-y','-f','lavfi','-i','anoisesrc=d=10:c=pink:r=48000:a=0.1:seed=11',*args,f)
        data=f.read_bytes()
        good,ok,frame,again=whole(data,force)
        assert ok and len(good)>=9*48000*frame and again==good[:len(again)],(name,len(good))
        q=len(good)//10//frame*frame
        mid=bytearray(data); mid[len(data)//2]^=0x55
        got,ok,_,again=whole(bytes(mid),force)
        assert ok and len(got)==len(good) and got[:4*q]==good[:4*q] and got[-q:]==good[-q:],(name,'flip',ok,len(got),len(good))
        if force:   # the damaged frame is silence, never a concealed frame; the next frame's first block overlaps it
            a=np.frombuffer(got,np.uint8).reshape(-1,frame); b=np.frombuffer(good,np.uint8).reshape(-1,frame)
            rows=np.flatnonzero(np.any(a!=b,axis=1))
            assert len(rows) and rows[-1]-rows[0]<1536+256 and not a[rows[0]:rows[0]+1536].any(),(name,'flip silence',len(rows))
        cut,ok,_,_=whole(data[:-7],force)
        unit=48000*frame if name=='ogg' else 2048*frame   # a cut Ogg page fails its CRC whole: here about a second
        keep=len(cut)-unit
        assert ok and 0<=len(good)-len(cut)<=unit and cut[:keep]==good[:keep],(name,'cut',ok,len(cut),len(good))
        if force: assert len(cut)==len(good),(name,'the cut last frame plays as silence')
        lost,ok,_,_=whole(data,force,len(data)//2)
        assert not ok and len(lost)<len(good) and lost==good[:len(lost)],(name,'read',ok,len(lost))
        # bdv's error reply ends the child with its failure (72), and no end is invented from it (the end stays unknown)
        assert whole.rc==72 and whole.src.refused and getattr(whole.src,'end',-1)==-1,(name,'read end',whole.rc,getattr(whole.src,'end',None))
        if name=='ac3':
            # sync lost in the last three frames: the file ends before them; a seek back is exact
            tail=bytearray(data)
            for j in (1,2,3): tail[len(data)-1792*j:len(data)-1792*j+2]=bytes(2)
            end,ok,_,again=whole(bytes(tail),force)
            assert ok and len(end)<len(good) and end==good[:len(end)] and again==good[:len(again)],(name,'tail',ok,len(end))
        print('damaged',name,len(good),len(got),len(cut),len(lost),flush=True)
    def make(name,*args):
        f=tmp/name
        cli('ffmpeg','-v','error','-y','-f','lavfi',*args,f)
        return f.read_bytes()
    # A quiet raw FLAC: the parser bundles its small frames into one packet, so a damaged frame inside it is
    # reported when its frame is received, not when the packet is sent. Every flip keeps the sample count.
    data=make('quiet.flac','-i','sine=frequency=220:sample_rate=48000:duration=20','-af','volume=0.0488','-ac','2',
              '-sample_fmt','s16','-c:a','flac','-f','flac')
    good,ok,frame,_=whole(data,False)
    assert ok,('quiet',len(good))
    for pct in range(20,100,10):
        mid=bytearray(data); mid[len(data)*pct//100]^=0xff
        got,ok,_,_=whole(bytes(mid),False)
        assert ok and len(got)==len(good),('quiet flip',pct,ok,len(got),len(good))
    # A seek whose index hint lands on a damaged ADTS frame: the skipped frame counts once, the sound after it is
    # where the clean file's is (aligned, not equal: AAC's noise substitution draws differently after a skipped frame).
    data=make('hint.aac','-i','anoisesrc=d=10:c=pink:r=48000:a=0.1:seed=3','-ac','2','-c:a','aac','-f','adts')
    offs=[]; i=0
    while i+7<=len(data) and data[i]==0xff and data[i+1]&0xf0==0xf0:
        offs.append(i); i+=((data[i+3]&3)<<11)|(data[i+4]<<3)|(data[i+5]>>5)
    k=150; bad=bytearray(data); bad[offs[k]+40]^=0x55
    def after_seek(b):
        with Source(b) as d:
            d.hint=(offs[k],k)
            return d.read(5*48000*d.ch*3,48000*d.ch*3),d.ch*3
    clean,frame=after_seek(data); dmg,_=after_seek(bytes(bad))
    A=unpack(clean,2); B=unpack(dmg,2)
    err=lambda sh:int(np.max(np.abs(A[5000:40000]-B[5000+sh:40000+sh])))
    assert 4*err(0)<min(err(1024),err(-1024)),('hint seek',err(0),err(1024),err(-1024))
    # A raw FLAC cut at half its length ends at the cut, never at its header's length: also with Keep Pitch, and a
    # request past the cut answers the end.
    data=make('cut.flac','-i','anoisesrc=d=20:c=pink:r=48000:a=0.1:seed=7','-c:a','flac','-f','flac')
    good,ok,frame,_=whole(data,False)
    cut,ok,_,_=whole(data[:len(data)//2],False)
    assert ok and 0<len(cut)<len(good)*6//10,('half',ok,len(cut),len(good))
    with Source(data[:len(data)//2]) as d:
        d.pcm(15*48000*d.ch*3//d.au*d.au,0)
        assert 0<d.end<=math.ceil(len(cut)//frame*90000/48000)+2,('past the cut',d.end)
    with Source(data[:len(data)//2],edit=rateset(3,1,1)) as d:
        out=b''
        while True:
            d.pcm(len(out)//d.au*d.au,0)
            total=-(-d.end*48000//90000)*d.ch*3 if d.end>0 else len(out)+61439
            if total<=len(out): break
            out+=d.pcm(len(out),min(61439,total-len(out)))
        assert 0<len(out)<len(good)*7//10,('keep pitch',len(out))
    # Damage that never ends (every frame of the second half fails its CRC) ends the file there after the cap of
    # 256 damaged frames, not after minutes of silence; a packet refused before the first sound refuses the file.
    data=make('bad.ac3','-i','anoisesrc=d=20:c=pink:r=48000:a=0.1:seed=9','-c:a','ac3','-b:a','192k','-f','ac3')
    good,ok,frame,_=whole(data,True)
    bad=bytearray(data)
    for at in range(len(data)//2//768*768,len(data),768): bad[at+400]^=0x55
    end,ok,_,_=whole(bytes(bad),True)
    assert ok and len(end)<=len(good)//2+(256+2)*1536*frame,('cap',ok,len(end),len(good))
    first=bytearray(data); first[400]^=0x55
    _,ok,_,_=whole(bytes(first),True)
    assert not ok,'a damaged first frame is refused'

TONE='sine=frequency=1000:duration=3:sample_rate=48000'
SIX='volume=4,pan=5.1|c0=c0|c1=c0|c2=c0|c3=c0|c4=c0|c5=c0'
def encoded(tmp,codec,*args,layout=SIX,rate=None):
    f=tmp/('level.'+{'truehd':'thd','dca':'dts'}.get(codec,codec))
    cli('ffmpeg','-v','error','-y','-f','lavfi','-i',TONE,'-af',layout,*(['-ar',str(rate)] if rate else []),'-c:a',codec,'-strict','-2',*args,f)
    return f.read_bytes()
def loud(data,form=1):
    """The decoded middle second (every channel) and its level; form: 1 PCM, 2 our own stereo, 4 a TV's level."""
    with Source(data,form) as d:
        x=unpack(d.read(d.rate*d.ch*3,d.rate*d.ch*3),d.ch).astype(float)
        return x,float(np.sqrt(np.mean(x**2)))
def crc16(p):
    c=0
    for b in p:
        c^=b<<8
        for _ in range(8): c=(c<<1^0x2d if c&0x8000 else c<<1)&0xffff
    return c
def thd_level(data,shift,bits,level):
    """The same stream with a dialogue level in every major sync (its field ends at bit shift) and a valid checksum."""
    out=bytearray(data); at=0; n=0
    while at+8<=len(out):
        if out[at+4:at+8]==bytes.fromhex('f8726fba'):
            v=int.from_bytes(out[at+22:at+30],'big')&~(((1<<bits)-1)<<shift)|level<<shift
            out[at+22:at+30]=v.to_bytes(8,'big')
            ms=at+4; end=ms+28+(2+2*(out[ms+26]>>4) if out[ms+25]&1 else 0)
            out[end-2:end]=(crc16(out[ms:end-4])^int.from_bytes(out[end-4:end-2],'big')).to_bytes(2,'big'); n+=1
        at+=((out[at]&15)<<8|out[at+1])*2
    assert n>3
    return bytes(out)

def dialogue_level_dd(tmp):
    # The ratios stock's AC-3 and DD+ decoder gives for levels 24 and 16 (its register at every value the player
    # writes): 16906364 and 6709295 against 37953511.
    for codec in ('ac3','eac3'):
        _,full=loud(encoded(tmp,codec,'-b:a','448k','-dialnorm','-31'))
        for level,want in ((24,16906364/37953511),(16,6709295/37953511)):
            _,got=loud(encoded(tmp,codec,'-b:a','448k','-dialnorm',str(-level)))
            assert abs(got/full/want-1)<0.002,(codec,level,got/full,want)

def dialogue_level_thd(tmp):
    # Stock's TrueHD decoder: 25 is -6.00 dB, 18 is -13.00 dB, 0 counts as 31. Each presentation has its own field:
    # six channels read bits 29 to 33 of the channel meaning, two read 17 to 22; the others' levels say nothing.
    for layout,shift,bits,others in ((SIX,30,5,((14,5),(41,6))),('volume=4,pan=stereo|c0=c0|c1=c0',41,6,((14,5),(30,5)))):
        raw=encoded(tmp,'truehd',layout=layout)
        base,full=loud(thd_level(raw,shift,bits,31))
        for level,db in ((25,6),(18,13),(1,30),(0,0)):
            data=thd_level(raw,shift,bits,level)
            for s,b in others: data=thd_level(data,s,b,9)
            x,got=loud(data)
            assert abs(20*math.log10(got/full)+db)<0.005,(layout,level,20*math.log10(got/full))
            assert np.max(np.abs(x-base*10**(-db/20)))<=2,(layout,level)
    def level(channels,head): return int(cli(*run,'level',data=struct.pack('<ii',1,channels)+head))
    head=bytearray(raw[:64]); head[22:30]=(18<<14|25<<30|40<<41).to_bytes(8,'big')
    assert [level(c,bytes(head)) for c in (8,7,6,3,2,1)]==[13,13,6,6,0,0]      # 40 is above 31: never louder
    assert level(8,bytes(head[:29]))==0                                       # cut before the field's end

def dialogue_level_dts(tmp):
    # The core's low four bits of byte 12 are dB down for encoder version 7, 16 more for version 6, nothing for others.
    raw=encoded(tmp,'dca','-b:a','1536k')
    size=((raw[5]&3)<<12|raw[6]<<4|raw[7]>>4)+1
    def patch(version,code):
        out=bytearray(raw)
        for at in range(0,len(out)-15,size):
            assert out[at:at+4]==bytes.fromhex('7ffe8001')
            out[at+11]=out[at+11]&0x87|version<<3; out[at+12]=out[at+12]&0xf0|code
        return bytes(out)
    base,full=loud(patch(7,0))
    for version,code,db in ((7,5,5),(7,12,12),(6,4,20),(5,9,0)):
        _,got=loud(patch(version,code))
        assert abs(20*math.log10(got/full)+db)<0.01,(version,code,20*math.log10(got/full))
        assert loud(patch(version,code),5)[1]==got,'a TV plays DTS at its own level'

def dialogue_level_31_exact(tmp):
    # At level 31, or with none, the decoder's own samples pass unchanged.
    for layout,shift,bits in ((SIX,30,5),('volume=4,pan=stereo|c0=c0|c1=c0',41,6)):
        raw=encoded(tmp,'truehd',layout=layout)
        for data in (raw,thd_level(raw,shift,bits,31)):
            f=tmp/'exact.thd'; f.write_bytes(data)
            ref=reference(f)
            with Source(data,True) as d: assert d.read(0,d.rate*d.ch*3)==ref[:d.rate*d.ch*3]

def tv_level(tmp):
    # (FFmpeg's own steps are 6.02 dB per 6 for AC-3 and E-AC-3.)
    # A TV plays Dolby 8 dB above the player's own level: lowered that much less, never raised.
    dd={}
    for codec in ('ac3','eac3'):
        for level,plain,tv in ((31,0,0),(27,-4,0),(19,-12,-4)):
            data=encoded(tmp,codec,'-b:a','448k','-dialnorm',str(-level))
            if level==31: full=loud(data)[1]
            else: dd[codec,level]=data
            for form,db in ((1,plain),(5,tv)):
                got=20*math.log10(loud(data,form)[1]/full)
                assert abs(got-db)<0.05,(codec,level,form,got)
    # The same programme stored in swapped words keeps its TV dialogue level.
    swapped=np.frombuffer(dd['ac3',19],dtype='>u2').astype('<u2').tobytes()
    assert abs(20*math.log10(loud(swapped,5)[1]/loud(dd['ac3',19],5)[1]))<0.01
    raw=encoded(tmp,'truehd')
    full=loud(thd_level(raw,30,5,31))[1]
    for level,db in ((27,0),(19,-4)): assert abs(20*math.log10(loud(thd_level(raw,30,5,level),5)[1]/full)-db)<0.01,level

def joins(tmp):
    # 555 DTS frames put the join exactly on the limiter grid, but the
    # last unscaled decoder window can stop between two 5 ms blocks.
    def tone(ch):
        return cli('ffmpeg','-v','error','-f','lavfi','-i',
                   'aevalsrc='+'|'.join(f'.95*sin(2*PI*{200+37*i}*t)*(.55+.45*sin(2*PI*3*t))' for i in range(ch))+':s=48000:d=6',
                   '-c:a','dca','-strict','-2','-b:a','1509k','-f','dts','-')
    stereo,six=tone(2),tone(6)
    def read(raw,edit,at,n):
        with Source(raw,3,edit=edit) as d:
            assert d.ch==2
            return np.concatenate([unpack(d.read(i*288000,288000),2) for i in range(at,at+n)])
    for edit in (bytes(12),rateset(3,1,1)):
        before=read(six,edit,4,2)[:88800]
        joined=read(six+stereo,edit,4,4)
        assert np.max(abs(joined[:len(before)]-before))<=4
        after=read(stereo,edit,0,3)[48000:96000]
        assert abs(np.std(joined[-48000:])/np.std(after)-1)<.08
        # up to the join, 6 s of the file, a mix that needs more headroom changes nothing, not even what the tempo stage still holds
        end=(6.25 if edit[4+1] else 6)-4
        assert np.max(abs(read(stereo+six,edit,4,3)-read(stereo+stereo,edit,4,3))[:int(end*48000)])<=4
    frame=1+((int.from_bytes(stereo[5:8],'big')>>4)&16383)
    joined=read(stereo[:555*frame]+six,bytes(12),4,4)
    start=555*512-3*48000
    assert np.max(abs(joined[start:start+48000]-read(six,bytes(12),0,2)[48000:]))<=4

def tv_stereo(tmp):
    # L + 0.707 (C + left surrounds), the back centre at half to each side, no LFE, at the file's own level.
    s=math.sqrt(.5)
    left={'L':1,'R':0,'C':s,'F':0,'l':s,'r':0,'c':.5}; right={'L':0,'R':1,'C':s,'F':0,'l':0,'r':s,'c':.5}
    for names in ('LR','LRC','LRlr','LRClr','LRCFlr','LRCFclr','LRCFlrlr'):
        src=np.zeros((12017,len(names)),dtype=np.int32)
        for c in range(len(names)): src[271*(c+1),c]=100000*(c+1)
        want=np.rint(np.column_stack([src@np.array([g[k] for k in names]) for g in (left,right)]))
        with Source(xiph(pack(src),48000,len(names)),3) as d:
            assert d.ch==2,names
            assert np.max(np.abs(unpack(d.read(0,want.size*3),2)-want))<=3,names
    # six loud channels add up to 2.4 times full scale: turned down, not cut off
    t=np.rint(8e6*np.sin(np.arange(96000)*2*math.pi*997/48000)).astype(np.int32)
    x=loud(xiph(pack(np.column_stack([t]*6)),48000,6),3)[0][:,0]
    y=t[48000:96000].astype(float); k=x@y/(y@y)
    assert 1<k<1.05 and np.max(np.abs(x))<=8388607 and np.max(np.abs(x-k*y))<8e4,(k,np.max(np.abs(x-k*y)))

if __name__=='__main__':
    failed=False
    with tempfile.TemporaryDirectory() as t:
        for fn in [trim_gain,exact_options,peer_close,cuts,programme,keep_pitch,seek_grid,two_hours,layouts,rates,lossy,aac,cinema,alac,movie,tracks,origins,m4a,seekcost,wav_child,damaged,dialogue_level_dd,dialogue_level_thd,dialogue_level_dts,dialogue_level_31_exact,tv_level,tv_stereo,joins]:
            if cases and fn.__name__ not in cases:continue
            try:
                fn(Path(t))
                print('PASS',fn.__name__,flush=True)
            except Exception as exc:
                import traceback
                traceback.print_exc()
                print('FAIL pcm_source: case '+fn.__name__+': '+str(exc),flush=True)
                failed=True
                if failfast:break
    if failed or (cases and not cases.intersection(['trim_gain','exact_options','peer_close','cuts','programme','keep_pitch','seek_grid','two_hours','layouts','rates','lossy','aac','cinema','alac','movie','tracks','origins','m4a','seekcost','wav_child','damaged','dialogue_level_dd','dialogue_level_thd','dialogue_level_dts','dialogue_level_31_exact','tv_level','tv_stereo','joins'])):sys.exit(1)
    print('pcm_source passed')
