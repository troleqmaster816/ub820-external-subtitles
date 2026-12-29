"""Build pinned static FFmpeg libraries for External Audio and its tests under WSL."""
import fcntl, hashlib, os, shutil, subprocess, sys, tarfile, tempfile
from pathlib import Path

VERSION = '7.1.6'
SHA = 'd1406dea139dba8b99409d78222272fe25fe30cc5dad7e11c70874f45e4ed17f'
ARCHIVE = 'ffmpeg-' + VERSION + '.tar.xz'
URL = 'https://ffmpeg.org/releases/' + ARCHIVE
FLAGS = ('--disable-everything --disable-autodetect --disable-network --disable-protocols '
         '--disable-programs --disable-doc --disable-debug --disable-shared --enable-static '
         '--disable-gpl --disable-nonfree --disable-version3 --disable-avdevice --disable-avfilter '
         '--disable-swscale --enable-swresample --disable-postproc --disable-pthreads '
         '--disable-w32threads --disable-os2threads --enable-small '
         '--enable-decoder=flac,mp3float,mp2float,opus,vorbis,aac,aac_latm,alac,ac3,eac3,dca,truehd,pcm_s16le,pcm_s24le,pcm_s32le,pcm_f32le,pcm_u8,pcm_f64le,pcm_s16be,pcm_s24be,pcm_s32be '
         '--enable-demuxer=flac,mp3,ogg,aac,loas,ac3,eac3,dts,truehd,wav,w64,matroska,mov,aiff '
         '--enable-parser=flac,mpegaudio,opus,vorbis,aac,aac_latm,ac3,dca,mlp --disable-runtime-cpudetect').split()

def trim_fft(src):
    """The standalone audio decoders fit 32K transforms. The static
    tables for larger transforms count against the child's address limit."""
    notice = '/* Modified for UB820 Helper 2026-12-15: limit transforms to 32768. */\n'
    template = src/'libavutil/tx_template.c'
    lines = template.read_text().splitlines(keepends=True)
    for power in range(16, 22):
        n = 1 << power
        for prefix in (f'SR_TABLE({n})', f'DECL_SR_CODELET({n},', f'&TX_NAME(ff_tx_fft{n}_ns_def),'):
            line, = [l for l in lines if l.lstrip().startswith(prefix)]
            lines.remove(line)
    template.write_text(notice + ''.join(lines))
    # Reject oversized requests before dispatch, including sub-transforms.
    tx = src/'libavutil/tx.c'
    before, after = tx.read_text().split('    /* Unaligned codelets are compatible')
    tx.write_text(notice + before + '    if (len > 32768) return AVERROR(EINVAL);\n'
                  '    /* Unaligned codelets are compatible' + after)

def skip_blocks(src):
    """FFmpeg 7.1.6. Discard Matroska payload before EBML_BIN allocates it."""
    path=src/'libavformat/matroskadec.c'
    text=path.read_text()
    key='static int ebml_read_binary(AVIOContext *pb, int length,'
    before,rest=text.split(key)
    _,rest=rest.split('    ret = av_buffer_realloc(&bin->buf, length + AV_INPUT_BUFFER_PADDING_SIZE);',1)
    text=before+"""/* Modified for UB820 Helper 2026-12-15. */
static MatroskaTrack *matroska_find_track_by_num(MatroskaDemuxContext *, uint64_t);
static int ebml_read_binary(MatroskaDemuxContext *m, uint32_t id, AVIOContext *pb,
                            int length, int64_t pos, EbmlBin *bin)
{
    int ret, n = 0;
    uint64_t num;
    if (id == MATROSKA_ID_SIMPLEBLOCK || id == MATROSKA_ID_BLOCK) {
        MatroskaTrack *track;
        if (length < 4 || (n = ebml_read_num(m, pb, FFMIN(8,length-3), &num, 1)) < 1 ||
            !num || !(track = matroska_find_track_by_num(m, num)))
            return AVERROR_INVALIDDATA;
        if (track->stream && track->stream->discard == AVDISCARD_ALL) {
            int direct = pb->direct;
            int64_t start = avio_tell(pb), end;
            if (start < 0 || start > INT64_MAX - length) return AVERROR_INVALIDDATA;
            if (length-n > pb->buf_end-pb->buf_ptr) pb->direct = 1;
            end = avio_skip(pb, length-n);
            pb->direct = direct;
            av_buffer_unref(&bin->buf);
            *bin = (EbmlBin){0};
            return end == start + length-n ? 0 : AVERROR_INVALIDDATA;
        }
    }
    ret = av_buffer_realloc(&bin->buf, length + AV_INPUT_BUFFER_PADDING_SIZE);""" + rest
    text=text.replace('if ((ret = avio_read(pb, bin->data, length)) != length) {',
                      """if (n) {
        num |= UINT64_C(1) << (7*n);
        for (int i = n-1; i >= 0; --i, num >>= 8) bin->data[i] = num;
    }
    if ((ret = avio_read(pb, bin->data+n, length-n)) != length-n) {""")
    text=text.replace('ebml_read_binary(pb, length, pos_alt, data)','ebml_read_binary(matroska, id, pb, length, pos_alt, data)')
    text=text.replace('ret = matroska_resync(matroska, matroska->resync_pos);',
                      'return AVERROR_INVALIDDATA;')
    path.write_text(text)

def build(arm):
    cache = Path.home()/'.cache/ub820-flac'
    cache.mkdir(parents=True, exist_ok=True)
    cc = 'arm-linux-gnueabihf-gcc' if arm else 'gcc'
    recipe = Path(__file__).read_bytes() + subprocess.check_output([cc, '--version'])
    dest = cache / (cc+'-'+hashlib.sha256(recipe).hexdigest()[:20])
    archive = cache/ARCHIVE
    with (cache/'build.lock').open('w') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if not archive.exists():
            subprocess.run(['curl','-fsS','--proto','=https','-o',str(archive)+'.part',URL],check=True)
            Path(str(archive)+'.part').replace(archive)
        if hashlib.sha256(archive.read_bytes()).hexdigest()!=SHA:
            raise SystemExit('FFmpeg release checksum mismatch')
        if dest.exists():
            return dest
        with tempfile.TemporaryDirectory(dir=cache) as tmp:
            with tarfile.open(archive) as tf:
                if any(Path(m.name).name.lower()=='loader.mkv' for m in tf):
                    raise SystemExit('unexpected release member')
                tf.extractall(tmp,filter='data')
            src=Path(tmp)/('ffmpeg-'+VERSION)
            trim_fft(src)
            skip_blocks(src)
            flags = ['--disable-x86asm'] if not arm else [
                '--enable-cross-compile','--cross-prefix=arm-linux-gnueabihf-','--arch=arm',
                '--target-os=linux','--cpu=cortex-a9','--enable-neon','--enable-thumb']
            env=dict(os.environ,LC_ALL='C',SOURCE_DATE_EPOCH='0')
            # No path or local configure banner in the linked image.
            for cmd in (['./configure','--prefix=/ff','--extra-cflags=-ffunction-sections -fdata-sections',
                         *FLAGS,*flags], ['make','-s','-j6'], ['make','-s','install','DESTDIR='+tmp]):
                subprocess.run(cmd,cwd=src,env=env,check=True,stdout=sys.stderr)
            for lib in ('avformat','avcodec','swresample','avutil'):
                if not (Path(tmp)/'ff/lib'/('lib'+lib+'.a')).is_file():
                    raise SystemExit('missing static FFmpeg library')
            (Path(tmp)/'ff').rename(dest)
    return dest

if __name__=='__main__':
    prefix=build(sys.argv[1]=='arm')
    if len(sys.argv)>2:
        for directory in ('include','lib'):
            shutil.copytree(prefix/directory,Path(sys.argv[2])/directory,dirs_exist_ok=True)
    else:
        print(prefix)
