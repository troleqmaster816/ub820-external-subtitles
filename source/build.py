"""Build the UB820 Helper (sub/engage) from its platform and modules.

  python build.py            full build: payloads, hook trampolines, generated/*,
                             then the helper (needs the stock 1.82 executables in
                             UB820_FIRMWARE_DIR, and the 1.85 ones in
                             UB820_FIRMWARE_DIR_185 for manifests with a 1.85
                             variant)
  python build.py --helper   helper only, from the committed generated payloads;
                             module registry is refreshed (generated curl worker required)

A module is a module.json (format 2, found under platform/ and features/ at any
depth; every path in it is written from source/), its helper files linked into engage
(default: the module.c next to it) and optional payloads, each built from its "sources"
with its "defines" against its hook manifest. See CONTRIBUTING.md.

Every compile has one include root (-I source -I source/generated) and writes a dependency
file (build/deps/); build.json records per payload, asset, library, tool, OpenSubtitles worker and engage the
project files that went in ("inputs", "inputs_sha256"), the payload's "flags", and the
"toolchain".
"""
from pathlib import Path
import hashlib,io,json,os,posixpath,re,struct,subprocess,sys
ROOT=Path(__file__).resolve().parent
sys.path.insert(0,str(ROOT))
import buildkit as K
GEN=ROOT/'generated';BUILD=ROOT/'build'
# one include root: every project #include is written from source/ (or bare in its own directory)
def include_flags():return ['-I'+linux(ROOT),'-I'+linux(GEN)]
# where module.json files are found (any depth)
MODULE_DIRS=('platform','features')
# engage's own sources before the modules' helper files, and after them, in link order. The
# link order affects the output, so keep it stable across builds.
ENGAGE_PLATFORM=['platform/supervisor/audmem.c','platform/supervisor/config.c','platform/supervisor/core.c','platform/supervisor/engage_bus.c','platform/supervisor/system.c','features/subtitles/helper/disc_id.c','platform/delivery/injector.c','platform/os/linux44.c','platform/log/log.c','platform/log/line.c',
                 'features/subtitles/helper/disc_title.c','features/subtitles/helper/opensubtitles.c',
                 'platform/delivery/plan_build.c','platform/delivery/premain.c','platform/delivery/procmem.c','platform/os/sys.c','platform/os/fs.c',
                 # the one stick store, driven by engage's loop with engage.sock (platform/supervisor/engage_bus.c);
                 # the store reaps the blob lane on its tick; the style owner publishes and reads blobs
                 'platform/store/storage_set.c','platform/store/store.c','platform/store/ident.c','platform/store/engage_cfg.c','platform/bus/blob.c','platform/bus/blob_reap.c','platform/bus/server.c',
                 'platform/bus/sys.c','platform/bus/dirs.c',
                 # engage ctl dump | trace: the CTL client and the key lease reader
                 'platform/bus/ctl.c','platform/bus/client.c','platform/bus/link.c','platform/bus/json.c','platform/bus/keys.c']
ENGAGE_GENERATED=['generated/assets.c','generated/libraries.c','generated/os_curl_worker.c','generated/payloads.c','generated/registry.c','generated/tools.c']
# Directories holding the stock player executables (apl_dispsrv, apl_mgr, ...)
# per firmware: 1.82, the one every manifest is written for, and 1.85 for the
# manifests' "variants" (addresses of a program whose code changed in 1.85).
FIRM=Path(os.environ.get('UB820_FIRMWARE_DIR','firmware'))
FIRMS={'1.82':FIRM}
if os.environ.get('UB820_FIRMWARE_DIR_185'):FIRMS['1.85']=Path(os.environ['UB820_FIRMWARE_DIR_185'])
USB=ROOT.parent/'USB-CONTENTS'
CFLAGS=['-mthumb','-march=armv7-a','-mfpu=neon','-mfloat-abi=hard','-Os','-Wall','-Wextra','-Werror']
# UB820_EXPERIMENTS selects optional diagnostics by name. Release trees omit their registry
# and sources. The registry supplies the name, description, define, module folders and
# engage command line for each entry. Enabling any entry marks the generated files as
# diagnostic so --helper and genmerge reject them. The flags also contribute to the
# bus build ID. Peers from a normal build therefore reject connections from diagnostic
# builds.
PRIVATE=ROOT/K.PRIVATE_DIR
_REGISTRY=json.loads((PRIVATE/'experiments.json').read_text(encoding='utf-8'))['experiments'] if (PRIVATE/'experiments.json').is_file() else {}
EXPERIMENTS={n:e['what'] for n,e in _REGISTRY.items()}
EXPERIMENTS_ON=[e for e in os.environ.get('UB820_EXPERIMENTS','').replace(' ','').split(',') if e]
for _e in EXPERIMENTS_ON:
 if _e not in EXPERIMENTS:raise SystemExit(f'unknown experiment {_e!r}; known: {sorted(EXPERIMENTS)}')
EXPERIMENT_FLAGS=['-D'+_REGISTRY[e]['define'] for e in EXPERIMENTS_ON]
EXPERIMENT_MODULE_DIRS=tuple(d for e in EXPERIMENTS_ON for d in _REGISTRY[e].get('modules',[]))
# Additional diagnostic sources by module ID and payload name, relative to the source root.
EXPERIMENT_PAYLOAD_SOURCES={}
for _e in EXPERIMENTS_ON:
 for _k,_v in _REGISTRY[_e].get('payload_sources',{}).items():EXPERIMENT_PAYLOAD_SOURCES.setdefault(_k,[]).extend(_v)
# Children our launcher hooks start (apl_medm, apl_mgr): the only programs that
# can take pre-main delivery (platform/delivery/loader/premain.c). The others run
# before the helper and keep the one-stop ptrace transport.
CLASS_A={'apl_bdv','apl_meda_bdplay','apl_meda_dvdv','apl_setting'}

def linux(p):return K.wsl(p)
def run(args,log):
 BUILD.mkdir(exist_ok=True)
 if os.name=='nt':
  command=['wsl.exe','-d','Ubuntu','--',*args]
  cwd=None
 elif sys.platform.startswith('linux'):
  command=args
  cwd=ROOT.parent
 else:
  raise RuntimeError('build.py supports Windows with WSL or native Linux')
 r=subprocess.run(command,cwd=cwd,capture_output=True,text=True,encoding='utf-8',errors='replace')
 (BUILD/log).write_text(r.stdout+r.stderr)
 if r.returncode:raise RuntimeError((r.stdout+r.stderr)[-7000:])
 return r.stdout
def run_script(script,log):
 """A bash script holding several compiles (buildkit.parallel), in one WSL call, with
 ccache on the compilers unless UB820_CCACHE=0; script and output are kept in build/."""
 BUILD.mkdir(exist_ok=True);path=BUILD/(log[:-len('.log')]+'.sh')
 path.write_text('set -e\n'+K.ccache_prefix()+'\n'+script+'\n',newline='\n')
 return run(['bash',linux(path)],log)
def shell(args):return ' '.join(K.quote(a) for a in args)

def sha_file(p):return hashlib.sha256(Path(p).read_bytes()).hexdigest()
def depdir(name):
 """build/deps/<name>, emptied: the dependency files (gcc -MD) of one artefact's compiles."""
 import shutil
 d=BUILD/'deps'/name
 shutil.rmtree(d,ignore_errors=True);d.mkdir(parents=True)
 return d
# every dependency file this invocation wrote (build.json "dependency_files"; boundaries.py
# --build checks exactly these, never leftovers of an earlier build)
DEPFILES=[]
# the recipe every artefact is also made of
RECIPE=['build.py','buildkit.py']
def roster(directory,names):
 """The dependency files a compile must have written: exactly names in directory, none
 missing and none more (a lost or a stale record is an error, not fewer inputs)."""
 want={directory/n for n in names};have=set(directory.glob('*.d'))
 if want-have:raise ValueError(f'{directory}: missing dependency files {sorted(p.name for p in want-have)}')
 if have-want:raise ValueError(f'{directory}: unexpected dependency files {sorted(p.name for p in have-want)}')
 return sorted(want)
def inputs(depfiles,extra=(),need_deps=True):
 """build.json "inputs" (sorted "<path from source/> <sha256>") and "inputs_sha256" (of those
 lines): every project file the compiles read, from their dependency files, plus extra
 (recipe, manifest, module.json, vendored files). Toolchain headers and firmware libraries
 are not project files (they are in "toolchain" and "linked_against"). The digests are
 taken after the compile: the build assumes a checkout that does not change while it runs
 (payload sources and manifests are checked for that)."""
 root=linux(ROOT);files=set(extra)
 if need_deps and not depfiles:raise ValueError('no dependency file: the compile wrote none')
 for f in depfiles:
  DEPFILES.append(Path(f).relative_to(BUILD).as_posix())
  for p in K.depfile_paths(Path(f).read_text(encoding='utf-8',errors='surrogateescape')):
   rel=K.project_path(p,root)
   if rel is not None and rel!='build/opensubtitles_build_config.h':files.add(rel)
 lines=[f'{p} {sha_file(ROOT/p)}' for p in sorted(files)]
 return {'inputs':lines,'inputs_sha256':hashlib.sha256(('\n'.join(lines)+'\n').encode()).hexdigest()}
def banner():
 """The first line of generated/payloads.{c,h}. A build with experiments says so in it: those files
 are no release input, and a --helper build refuses them."""
 if not EXPERIMENTS_ON:return '/* Generated by build.py. Do not edit. */\n'
 return '/* Generated by build.py with UB820_EXPERIMENTS=%s: not a release input. Do not edit. */\n'%','.join(EXPERIMENTS_ON)
EXPERIMENT_BANNER='/* Generated by build.py with UB820_EXPERIMENTS='
# ---- the bus build id -----------------------------------------------------------
# Every peer of the bus checks one build id (HELLO, REPORT, the key lease). It comes from two
# digests, each SHA-256 over the sorted "<path from source/> <sha256>" lines of its files followed
# by the sorted effective flags: the bus digest (everything under platform/bus/, the body headers
# listed in platform/bus/ops.h, the flags) and the build digest (the bus digest's lines plus every
# source and header of every payload). UB_BUS_BUILD_ID is the low 32 bits of the build digest (1
# for 0). The full build writes generated/bus_build_id.h before any payload compiles; payloads and
# engage take the id from there. --helper keeps the committed file and stops when the bus digest
# no longer matches it: only an engage-only change may skip the full build.
BUS_ID=GEN/'bus_build_id.h'
BUS_ID_STALE='bus/flag inputs changed: run a full build'
def bus_body_headers(root=None):
 """The op-body and topic-body headers registered in platform/bus/ops.h (paths from source/)."""
 root=root or ROOT;f=root/'platform/bus/ops.h'
 if not f.is_file():return []
 text=re.sub(r'/\*.*?\*/|//[^\n]*','',f.read_text(encoding='utf-8'),flags=re.S)
 return re.findall(r'UB_BUS_BODY_HEADER\("([^"]+)"\)',text)
def bus_guard_paths(root=None):
 root=root or ROOT;out=set(bus_body_headers(root))
 for d,dirs,names in os.walk(root/'platform/bus'):
  dirs[:]=[x for x in dirs if x!='__pycache__']
  out|={(Path(d)/n).relative_to(root).as_posix() for n in names}
 return sorted(out)
def bus_flags():
 """The effective flags of both digests: the experiments, the defines they compile with (one changed
 for the same name changes the id), and every payload's defines."""
 out=['UB820_EXPERIMENTS='+','.join(sorted(EXPERIMENTS_ON))]+['experiment '+f for f in sorted(EXPERIMENT_FLAGS)]
 for mid,d,meta in modules():
  for q in meta.get('payloads',[]):out+=[f"{mid}_{q['name']} -D{x}" for x in q.get('defines',[])]
 return sorted(out)
def sha_text(p):
 """sha256 of a source file with CRLF line ends read as LF: the same id from a checkout of either kind."""
 return hashlib.sha256(Path(p).read_bytes().replace(b'\r\n',b'\n')).hexdigest()
def bus_digest(paths,flags,root=None):
 """(sha256, lines) of a digest: sorted "<path> <sha256>" lines (line ends normalised, sha_text),
 then the sorted flags."""
 root=root or ROOT
 lines=sorted(f'{q} {sha_text(root/q)}' for q in set(paths))+['flag '+f for f in sorted(flags)]
 return hashlib.sha256(('\n'.join(lines)+'\n').encode()).hexdigest(),lines
def bus_id_from(digest):
 return int(digest[-8:],16) or 1
def bus_payload_inputs():
 """Every project source and header of every payload, before anything compiles: the compiler
 lists them (-M -MG, each source with its payload's flags); the id's own header is left out."""
 import shutil
 d=BUILD/'deps-pre';shutil.rmtree(d,ignore_errors=True);d.mkdir(parents=True)
 cmds,files=[],[]
 for mid,dd,meta in modules():
  for q in meta.get('payloads',[]):
   flags=[*EXPERIMENT_FLAGS,*['-D'+x for x in q.get('defines',[])]]
   for i,src in enumerate(q['sources']):
    out=d/f"{mid}_{q['name']}-{i}.d";files.append(out)
    cmds.append(shell(['arm-linux-gnueabihf-gcc','-M','-MG','-fPIC',*CFLAGS,*flags,*include_flags(),linux(ROOT/src),'-MF',linux(out)]))
 run_script(K.parallel(cmds),'bus-inputs.log')
 root=linux(ROOT);found=set()
 for f in files:
  for q in K.depfile_paths(f.read_text(encoding='utf-8',errors='surrogateescape')):
   rel=K.project_path(q,root) if q.startswith('/') else posixpath.normpath(q)
   if rel and rel!='generated/bus_build_id.h':found.add(rel)
 return sorted(found)
def bus_build_id_text(bid,inputs,guard):
 return ('/* Generated by build.py. Do not edit. */\n#ifndef UB_BUS_BUILD_ID_H\n#define UB_BUS_BUILD_ID_H\n'
         f'#define UB_BUS_BUILD_ID 0x{bid:08x}u\n#define UB_BUS_INPUTS_SHA256 "{inputs}"\n#define UB_BUS_GUARD_SHA256 "{guard}"\n#endif\n')
def stamp_bus_build_id():
 """Full build, before compile_payloads(): both digests, generated/bus_build_id.h, the record."""
 guard,_=bus_digest(bus_guard_paths(),bus_flags())
 build,lines=bus_digest(set(bus_guard_paths())|set(bus_payload_inputs()),bus_flags())
 bid=bus_id_from(build)
 BUS_ID.write_text(bus_build_id_text(bid,build,guard),newline='\n')
 return {'build_id':f'0x{bid:08x}','inputs_sha256':build,'guard_sha256':guard,'inputs':lines}
def read_bus_build_id(root=None):
 """(build id, inputs sha256, guard sha256) of a committed generated/bus_build_id.h, or None."""
 f=(root or ROOT)/'generated/bus_build_id.h'
 if not f.is_file():return None
 t=f.read_text(encoding='utf-8')
 m=[re.search(r'#define %s (\S+)'%k,t) for k in ('UB_BUS_BUILD_ID','UB_BUS_INPUTS_SHA256','UB_BUS_GUARD_SHA256')]
 if not all(m):return None
 return int(m[0].group(1).rstrip('u'),16),m[1].group(1).strip('"'),m[2].group(1).strip('"')
def helper_guard(flags,root=None):
 """--helper: the committed id is valid for this tree only while its bus digest is unchanged."""
 have=read_bus_build_id(root)
 if have is None:raise SystemExit('generated/bus_build_id.h is missing or unreadable: '+BUS_ID_STALE)
 if bus_digest(bus_guard_paths(root),flags,root)[0]!=have[2]:raise SystemExit(BUS_ID_STALE)
 return {'build_id':f'0x{have[0]:08x}','inputs_sha256':have[1],'guard_sha256':have[2]}
def unstamped_sha256(data,bus):
 """sha256 of an image with every copy of the build id (4 bytes little-endian) and of the two
 digests (64 hex characters) zeroed: equal for two builds that differ only by the stamp."""
 bid=int(bus['build_id'],16)
 for pat in (bid.to_bytes(4,'little'),bus['inputs_sha256'].encode(),bus['guard_sha256'].encode()):
  data=data.replace(pat,bytes(len(pat)))
 return hashlib.sha256(data).hexdigest()

# ---- the barriers of the sequence lock in a linked payload ------------------------------------
# A sequence lock is correct on the player's SMP kernel only with its fences: dmb ish after the
# writer's odd store and before its even store, and in a reader after the copy of the words (and
# after its acquire load of the sequence). As for the bus, this is checked on the linked code of
# every payload that reads the lock's source: each named function must be a function there (a future
# inlining fails loudly, never passes blindly) with that shape. Helper has one sequence lock
# (platform/os/seqlock.h): bdplay's clock, Draw box and observer snapshots and the
# key lease's CL0/CL1 (platform/bus/keys.c) all publish and read through ub_seq_write / ub_seq_read, so
# one entry checks every user.
SEQLOCK='platform/os/seqlock.h'
BARRIERS={SEQLOCK:{'ub_seq_write':'shape','ub_seq_read':'shape'}}
def _mem(x):
 """The memory operand of a load or store ('[r0]' for '[r0, #0]'), '' when none."""
 return x[x.index('['):x.index(']')+1].replace(', #0]',']').replace(' ','') if '[' in x and ']' in x else ''
def _op(x):
 """(mnemonic without the .w/.n width, operand text) of one listing line."""
 parts=x.split(None,1)
 return parts[0].split('.')[0],(parts[1] if len(parts)>1 else '').strip()
NO_WRITE=('str','strb','strh','strd','stm','stmia','stmdb','push','cmp','cmn','tst','teq','b','bl','blx','bx','dmb','dsb','isb','it','ite','itt','ittt','itte','nop','cbz','cbnz')
def _written(m,o):
 """The registers an instruction writes (Thumb-2 listing text): every destination before its memory operand
 (ldrd and ldm write two or more), a register list of pop/ldm, and the base of a writeback access ("!" or a
 post-index "], #"); none for stores, compares, branches and fences."""
 body=o.split('@')[0]
 regs=lambda s:{x.strip() for x in re.split(r'[,{}\s]+',s) if re.fullmatch(r'r\d+|ip|lr|sl|fp|sp',x.strip())}
 w=set()
 if m.startswith(('pop','ldm')):w|=regs(body[body.find('{'):body.find('}')+1]) if '{' in body else set()
 elif m in NO_WRITE or m.startswith(('str','stm','it')) or re.fullmatch(r'b(eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)?',m):pass
 elif '[' in body:w|=regs(body[:body.index('[')])
 else:
  first=body.split(',')[0].strip()
  if re.fullmatch(r'r\d+|ip|lr|sl|fp|sp',first):w.add(first)
 if '[' in body:
  base=re.match(r'\[(r\d+|ip|lr|sl|fp|sp)',body[body.index('['):])
  if base and ('!' in body or re.search(r'\],\s*#',body)):w.add(base.group(1))
 if m.startswith(('ldm','stm')) and '!' in body.split('{')[0]:w.add(body.split(',')[0].strip().rstrip('!'))
 return w
def seqlock_shape(name,ins):
 """Failures of one function's instructions (Thumb-2 listing order) against the seqlock shape: the writer
 stores seq, dmb ish, stores the words, dmb ish, stores seq again; the reader loads seq, dmb ish, loads the
 words, dmb ish, loads seq again. The fences are exactly dmb ish (not ishst, ishld or a narrower domain); the
 sequence accesses are whole words (str/ldr, never a byte, halfword or pair access) at one address whose base
 is the first argument (r0, or a register copied from it), as ub_seq_write/ub_seq_read take seq first; or, in a
 copy the compiler specialised to its unit's one lock (every caller there passes the same seq: constant
 propagation into the body, which noclone does not forbid), one absolute address both times (listing_instructions
 writes a PC-relative base as "abs" and the address). Addressed listings check base preservation only along
 control-flow paths from the first sequence load to the second; plain instruction lists use the conservative
 linear check."""
 addresses=None
 if ins and isinstance(ins[0],tuple):
  addresses=[addr for addr,_ in ins]
  ins=[text for _,text in ins]
 ops=[_op(x) for x in ins]
 dmb=[i for i,(m,o) in enumerate(ops) if m=='dmb' and o=='ish']
 if len(dmb)<2:return [f'{name}: {len(dmb)} dmb ish']
 kind='str' if name=='ub_seq_write' else 'ldr'
 at=[i for i,(m,o) in enumerate(ops) if m==kind]
 before,between,after=[i for i in at if i<dmb[0]],[i for i in at if dmb[0]<i<dmb[-1]],[i for i in at if i>dmb[-1]]
 if not (before and between and after):
  return [f'{name}: not {kind} seq, dmb ish, {kind} words, dmb ish, {kind} seq']
 first,last=ins[before[-1]],ins[after[-1] if kind=='str' else after[0]]
 if not _mem(first) or _mem(first)!=_mem(last):
  return [f'{name}: the sequence accesses around the fences differ ({first} / {last})']
 base=_mem(first)[1:-1].split(',')[0]
 i0,i1=before[-1],(after[-1] if kind=='str' else after[0])
 if not base.startswith('abs0x'):
  if addresses:
   successors=[]
   by_address={addr:i for i,addr in enumerate(addresses)}
   conditional={'beq','bne','bcs','bhs','bcc','blo','bmi','bpl','bvs','bvc','bhi','bls','bge','blt','bgt','ble','bal'}
   for i,(m,o) in enumerate(ops):
    fallthrough=[i+1] if i+1<len(ops) else []
    branch_text=o.split(',')[-1] if m in ('cbz','cbnz') else o
    target_match=re.match(r'\s*(?:0x)?([0-9a-f]+)\b',branch_text)
    target=by_address.get(int(target_match.group(1),16)) if target_match else None
    if m=='b':successors.append([target] if target is not None else [])
    elif m in conditional or m in ('cbz','cbnz'):
     successors.append(fallthrough+([target] if target is not None else []))
    elif m=='bx' or (m.startswith(('pop','ldm')) and re.search(r'\bpc\b',o)) or (m in ('mov','ldr') and o.split(',')[0].strip()=='pc'):
     successors.append([])
    else:successors.append(fallthrough)
   predecessors=[[] for _ in ops]
   for i,nexts in enumerate(successors):
    for j in nexts:predecessors[j].append(i)
   reaches_stop={i1};todo=[i1]
   while todo:
    j=todo.pop()
    for i in predecessors[j]:
     if i not in reaches_stop:reaches_stop.add(i);todo.append(i)
   todo=[i0+1];seen=set();rewritten=False
   while todo:
    i=todo.pop()
    if i==i1 or i in seen or i not in reaches_stop:continue
    seen.add(i)
    if base in _written(*ops[i]):rewritten=True;break
    todo.extend(successors[i])
   if i0+1 not in reaches_stop:
    return [f'{name}: the second sequence access is unreachable from the first']
   if rewritten:return [f'{name}: the sequence word\'s base {base} is rewritten between its two accesses']
  elif any(base in _written(m,o) for m,o in ops[i0+1:i1]):
   return [f'{name}: the sequence word\'s base {base} is rewritten between its two accesses']
 copies={'r0'}
 for m,o in ops[:before[-1]]:
  regs=[r.strip() for r in o.split(',')]
  if m in ('mov','movs') and len(regs)==2 and regs[1] in copies:copies.add(regs[0])
 if base not in copies and not base.startswith('abs0x'):
  return [f'{name}: the sequence word is not the first argument ({first})']
 return []
def function_copies(so,name):
 """Every STT_FUNC symbol of the linked payload's .symtab named name, as (start address, size), in address
 order; and the names of its compiler clones (name.isra.0, name.constprop.0, name.part.0, ...). A static
 function used by two units is emitted once per unit: each copy is a symbol of its own, and objdump's
 --disassemble=name prints only the first, so the copies are found here and each is disassembled by its own
 address range."""
 from elftools.elf.elffile import ELFFile
 copies,clones=[],[]
 with open(so,'rb') as fh:
  st=ELFFile(fh).get_section_by_name('.symtab')
  for s in st.iter_symbols() if st else []:
   if s['st_info']['type']!='STT_FUNC' or s['st_shndx']=='SHN_UNDEF':continue
   if s.name==name:copies.append((s['st_value']&~1,s['st_size']))   # bit 0: Thumb
   elif s.name.startswith(name+'.'):clones.append(s.name)
 return sorted(set(copies)),sorted(set(clones))
def listing_instructions(listing,with_addresses=False):
 """The instruction texts of an objdump -d listing, in order. A register that holds a PC-relative address
 (Thumb: ldr rX, [pc, #k] of a literal word, then add rX, pc) is written as "abs0x<address>" in the memory
 operands that use it, so two accesses to one global through two such loads compare equal. Optionally keep each
 instruction's address for control-flow-aware checks."""
 rows,words=[],{}
 for l in listing.splitlines():
  if l.count('\t')>=2 and l.strip()[:1] in '0123456789abcdef' and ':' in l.split('\t')[0]:
   addr=int(l.split(':')[0].strip(),16);text=' '.join(x.strip() for x in l.split('\t')[2:])
   if text.startswith('.word'):words[addr]=int(text.split()[1],16)&0xffffffff;continue
   rows.append((addr,text))
 out,lit,absr=[],{},{}
 for addr,text in rows:
  m,o=_op(text);regs=[x.strip() for x in o.split('@')[0].split(',')]
  base=re.match(r'\[(r\d+|ip|lr|sl|fp)\b',_mem(text) or '')
  if base and base.group(1) in absr:text=text.replace('['+base.group(1),'[abs%#x'%absr[base.group(1)],1)
  pl=re.match(r'ldr(?:\.w)?\s+(r\d+), \[pc, #-?\d+\]\s*@ \(([0-9a-f]+)',text)
  if pl:lit[pl.group(1)]=words.get(int(pl.group(2),16));absr.pop(pl.group(1),None)
  elif m=='add' and len(regs)==2 and regs[1]=='pc' and lit.get(regs[0]) is not None:
   absr[regs[0]]=(lit.pop(regs[0])+addr+4)&0xffffffff
  else:
   for w in _written(m,o):lit.pop(w,None);absr.pop(w,None)
  out.append((addr,text) if with_addresses else text)
 return out
def barrier_failures(label,so,source):
 """[] when every function BARRIERS names for source has its barriers in the linked payload, in every
 compiled copy of it (each STT_FUNC of that name, checked on its own address range); a compiler clone of
 one fails (its shape would not be the function's)."""
 fails=[]
 for name,want in BARRIERS[source].items():
  copies,clones=function_copies(so,name)
  if clones:fails.append(f'{name}: compiler clones in the linked payload ({", ".join(clones)}): noinline, noclone')
  if not copies:fails.append(f'{name}: not a function in the linked payload (inlined?)');continue
  for k,(addr,size) in enumerate(copies):
   who=name if len(copies)==1 else f'{name} (copy {k+1} of {len(copies)} at {addr:#x})'
   out=run(['arm-linux-gnueabihf-objdump','-d',f'--start-address={addr:#x}',f'--stop-address={addr+size:#x}',linux(so)],f'{label}-barriers.log')
   ins=listing_instructions(out,with_addresses=True)
   if not ins:fails.append(f'{who}: no instructions at {addr:#x}');continue
   if want=='shape':fails+=[f.replace(name,who,1) for f in seqlock_shape(name,ins)];continue
   n=sum(1 for x in ins if x.startswith('dmb') and 'ish' in x)
   if n<want:fails.append(f'{who}: {n} dmb ish, want at least {want}')
 return fails

# ---- one owner for each stateful header, per payload -----------------------------------------
# A header-only module with state (a static object at file scope, or a static local of one of its
# functions) is written for exactly one translation unit: a second unit of the same payload that uses it
# gets its own silent copy. A header is stateful in a payload when one of its units
# defines a mutable variable with static storage declared in that header (at file scope even when -Os
# elided its storage; a function's static or thread-local by its location): read from what the compiler
# emitted, each unit compiled again with the payload's own flags plus -O0 -g (never linked, so the payload's
# bytes do not change; at -O0 every static the unit's code reaches keeps its storage, so a header function's
# static local that -Os would elide in a unit that only writes it, and in one that only reads it, is still
# seen in both), DW_AT_decl_file naming the header; const objects are exempt (a
# copy of an immutable table is no second state). Each stateful header is read by exactly one unit of the
# payload, by the units' own dependency files: an include that does not use the state fails as well.
STATE_FLAGS=['-O0','-g']   # the evidence's compile: no static the unit reaches is elided; debug information
DW_OP_ADDR,DW_TLS_OPS=0x03,(0x9b,0xe0)   # DW_OP_addr; DW_OP_form_tls_address, DW_OP_GNU_push_tls_address
def _dw_files(dw,cu):
 """{file index: absolute path} of one compile unit's line program (DWARF 2-5)."""
 lp=dw.line_program_for_CU(cu);v5=lp.header['version']>=5
 top=cu.get_top_DIE().attributes
 comp=top['DW_AT_comp_dir'].value.decode() if 'DW_AT_comp_dir' in top else ''
 dirs=[d.decode() if isinstance(d,bytes) else d for d in lp['include_directory']]
 out={}
 for i,f in enumerate(lp['file_entry']):
  n=f.name.decode() if isinstance(f.name,bytes) else f.name;di=f.dir_index
  d=(dirs[di] if di<len(dirs) else '') if v5 else (comp if di==0 else dirs[di-1])
  out[i if v5 else i+1]=posixpath.normpath(posixpath.join(comp,d,n))
 return out
def _dw_origin(die,attr):
 """An attribute of a variable, through its abstract origin or specification."""
 seen=0
 while die is not None and seen<4:
  if attr in die.attributes:return die,die.attributes[attr]
  ref=next((a for a in ('DW_AT_abstract_origin','DW_AT_specification') if a in die.attributes),None)
  die=die.get_DIE_from_attribute(ref) if ref else None;seen+=1
 return None,None
def _dw_const(die):
 """1 when the object's own type is const (an array of const, a const struct, a const pointer)."""
 t=die.get_DIE_from_attribute('DW_AT_type') if 'DW_AT_type' in die.attributes else None
 while t is not None:
  if t.tag=='DW_TAG_const_type':return 1
  if t.tag not in ('DW_TAG_typedef','DW_TAG_volatile_type','DW_TAG_array_type','DW_TAG_atomic_type','DW_TAG_restrict_type'):return 0
  t=t.get_DIE_from_attribute('DW_AT_type') if 'DW_AT_type' in t.attributes else None
 return 0
def header_state(obj,wroot):
 """{(header, variable)} of one -g object: the mutable variables with static storage it defines whose
 declaration is in a project header (a path from source/ that is not a .c file). A variable at file scope
 counts whether or not it kept storage: under -Os a header static that one unit only writes and another only
 reads is elided in both, and each still names it (its DIE, no location). A static local (or thread-local)
 of a function counts by its location (DW_OP_addr, or a TLS operation last). The DWARF sections are read
 unrelocated: only operation codes and file indices are looked at, and ARM32 TLS relocations
 (R_ARM_TLS_LDO32) are not ones pyelftools applies."""
 from elftools.elf.elffile import ELFFile
 out=set()
 with open(obj,'rb') as fh:
  dw=ELFFile(fh).get_dwarf_info(relocate_dwarf_sections=False)
  for cu in dw.iter_CUs():
   files=_dw_files(dw,cu);top=cu.get_top_DIE()
   for die in cu.iter_DIEs():
    if die.tag!='DW_TAG_variable' or 'DW_AT_declaration' in die.attributes:continue
    loc=die.attributes['DW_AT_location'].value if 'DW_AT_location' in die.attributes else None
    static=isinstance(loc,(list,bytes)) and bool(loc) and (loc[0]==DW_OP_ADDR or loc[-1] in DW_TLS_OPS)
    if not static and die.get_parent()!=top:continue
    tdie,_=_dw_origin(die,'DW_AT_type')
    if tdie is not None and _dw_const(tdie):continue
    _,f=_dw_origin(die,'DW_AT_decl_file');_,n=_dw_origin(die,'DW_AT_name')
    path=files.get(f.value) if f is not None else None
    p=K.project_path(path,wroot) if path and path.startswith('/') else None
    if p and not p.endswith('.c'):out.add((p,n.value.decode() if n is not None else '?'))
 return out
def state_owner_failures(units):
 """units: [(source, -g object, dependency file)] of one payload. [] when every header that is stateful in
 the payload is read by one unit only, else one line per such header: its variables and its readers."""
 wroot=K.wsl(ROOT);state={};readers={}
 for _,obj,_ in units:
  for h,n in header_state(obj,wroot):state.setdefault(h,set()).add(n)
 for src,_,dep in units:
  for path in K.depfile_paths(Path(dep).read_text(encoding='utf-8',errors='replace')):
   p=K.project_path(path,wroot)
   if p in state and src not in readers.setdefault(p,[]):readers[p].append(src)
 return [f'{h} ({", ".join(sorted(state[h]))}) read by {", ".join(readers[h])}' for h in sorted(readers) if len(readers[h])>1]

def labels(mods):
 """Every payload, asset and patch-set label (<module id>_<name>) exactly once: the labels
 name build outputs and generated symbols."""
 seen={}
 for mid,d,meta in mods:
  for kind in ('payloads','assets','patches'):
   for x in meta.get(kind,[]):
    label=f"{mid}_{x['name']}"
    if label in seen:raise ValueError(f'{d/"module.json"}: {kind[:-1]} label {label!r} is also {seen[label]}')
    seen[label]=f'{kind[:-1]} of {mid}'
def toolchain():
 """The compiler and linker every ARM artefact is built with (first line of --version)."""
 out=run(['bash','-c','arm-linux-gnueabihf-gcc --version | head -n 1; arm-linux-gnueabihf-ld --version | head -n 1'],'toolchain.log').splitlines()
 return {'gcc':out[0].strip() if out else '','ld':out[1].strip() if len(out)>1 else ''}

def modules():
 """[(id, directory, module.json)] of every module (a module.json under MODULE_DIRS), in run
 order: "order", then id. module.json format 2: every path in it is relative to source/;
 a payload {"name", "sources": [...], "manifest", "defines": [...]}, an asset {"name",
 "sources": [...], "libraries": [...], "needed": [...]}, a patch set {"name", "manifest"}, and "helper": the
 files linked into engage (default: the module.c next to module.json)."""
 found=[];ids={}
 for top in (*MODULE_DIRS,*EXPERIMENT_MODULE_DIRS):   # include modules selected for a diagnostic build
  for path in sorted((ROOT/top).rglob('module.json')) if (ROOT/top).is_dir() else []:
   meta=json.loads(path.read_text())
   if meta.get('format')!=2:raise ValueError(f'{path}: module.json must be format 2 (paths from source/)')
   mid=meta['id']
   if mid in ids:raise ValueError(f'{path}: module id {mid!r} is also {ids[mid]}')
   ids[mid]=path
   for payload in meta.get('payloads',[]):payload['sources']=[*payload['sources'],*EXPERIMENT_PAYLOAD_SOURCES.get(mid+'/'+payload['name'],[])]
   for rel in module_helpers(path.parent,meta):
    if not (ROOT/rel).is_file():raise ValueError(f'{path}: missing {rel}')
   found.append((meta.get('order',1000),mid,path.parent,meta))
 return [(n,d,m) for _,n,d,m in sorted(found)]

def module_helpers(d,meta):
 """The module's files linked into engage, relative to source/."""
 return meta.get('helper',[(d/'module.c').relative_to(ROOT).as_posix()])

def helper_sources():
 """engage's sources in link order (the one list; tests/run_tests.py sys_check uses it too)."""
 return [ROOT/p for p in ENGAGE_PLATFORM]+[ROOT/h for _,d,m in modules() for h in module_helpers(d,m)]+[ROOT/p for p in ENGAGE_GENERATED]

CURL_VERSION='7.49.1'
CURL_ARCHIVE='curl-'+CURL_VERSION+'.tar.gz'
CURL_SHA256='ff3e80c1ca6a068428726cd7dd19037a47cc538ce58ef61c59587191039b2ca6'

def build_os_curl_worker():
 """Build the dynamic libcurl worker against the firmware runtime and embed its ELF in engage."""
 import shutil
 root_text=os.environ.get('UB820_FIRMWARE_ROOT')
 if not root_text:
  raise SystemExit('OpenSubtitles libcurl worker requires UB820_FIRMWARE_ROOT (the extracted firmware root)')
 root=Path(root_text)
 target_usr=root/'rootfs'/'usr_root'/'lib'
 target_lib=root/'rootfs'/'lib'
 required=(target_usr/'libcurl.so.4',target_usr/'libssl.so.1.0.0',
           target_usr/'libcrypto.so.1.0.0',target_lib/'ld-linux-armhf.so.3')
 missing=[str(p) for p in required if not p.exists()]
 if missing:raise SystemExit('firmware root is missing required libcurl runtime files: '+', '.join(missing))

 sources=[ROOT/'features/subtitles/helper/opensubtitles.c',
          ROOT/'features/subtitles/helper/http_curl.c',
          ROOT/'features/subtitles/helper/time_sync.c',
          ROOT/'features/subtitles/helper/opensubtitles_worker.c']
 out=BUILD/'os_curl_worker';full=BUILD/'os_curl_worker.full'
 deps=depdir('os_curl_worker')
 flags=['-std=gnu11',*CFLAGS,'-U_FILE_OFFSET_BITS','-U_TIME_BITS',
        '-fno-pie','-fno-stack-protector','-ffunction-sections','-fdata-sections',
        '-Wno-deprecated-declarations']
 usr=linux(target_usr);lib=linux(target_lib)
 startfiles=' '.join('$(arm-linux-gnueabihf-gcc -print-file-name=%s)'%n
                     for n in ('crt1.o','crti.o','crtbegin.o'))
 link_flags=shell(['-no-pie','-nostdlib','-Wl,--dynamic-linker=/lib/ld-linux-armhf.so.3',
                   '-Wl,--disable-new-dtags',
                   '-Wl,-rpath=/usr/X11R6/lib:/usr/dtvrec/lib:/lib:/usr/lib:/usr/local/lib',
                   '-Wl,-rpath-link='+usr,'-Wl,-rpath-link='+lib,
                   '-Wl,--hash-style=sysv','-Wl,--build-id=none',
                   '-Wl,--allow-shlib-undefined','-Wl,-z,norelro'])+' '+startfiles
 libs=' '.join([shell(['-L'+usr,'-L'+lib,'-Wl,-l:libcurl.so.4','-Wl,-l:libc.so.6',
                       '-Wl,-l:ld-linux-armhf.so.3']),
                '$(arm-linux-gnueabihf-gcc -print-file-name=libgcc.a)',
                '$(arm-linux-gnueabihf-gcc -print-file-name=crtend.o)',
                '$(arm-linux-gnueabihf-gcc -print-file-name=crtn.o)'])
 header_root=BUILD/'curl-headers'
 shutil.rmtree(header_root,ignore_errors=True)
 header_root.mkdir(parents=True)
 run_script('cache="$HOME/.cache/ub820-flac"\n'
            'mkdir -p "$cache"\n'
            'archive="$cache"/'+shell([CURL_ARCHIVE])+'\n'
            'work=$(mktemp -d "$cache/.curl-headers.XXXXXX"); trap \'rm -rf "$work"\' EXIT\n'
            'if [ ! -f "$archive" ]; then\n'
            '  curl -fsSL --proto =https '+shell(['https://curl.se/download/'+CURL_ARCHIVE])+' -o "$work/archive"\n'
            '  printf "%s  %s\\n" '+shell([CURL_SHA256])+' "$work/archive" | sha256sum -c -\n'
            '  mv "$work/archive" "$archive"\n'
            'fi\n'
            'printf "%s  %s\\n" '+shell([CURL_SHA256])+' "$archive" | sha256sum -c -\n'
            'tar -xzf "$archive" -C "$work"\n'
            'cd "$work"/'+shell(['curl-'+CURL_VERSION])+'\n'
            'CC=arm-linux-gnueabihf-gcc ./configure --host=arm-linux-gnueabihf '
            '--without-ssl --without-zlib --without-libidn --without-librtmp --disable-ldap\n'
            'cp -R include/curl '+shell([linux(header_root/'curl')]),
            'opensubtitles-curl-headers.log')
 cmd=K.cc_link('arm-linux-gnueabihf-gcc',shell([*flags,'-I'+linux(header_root),*include_flags()]),
               [linux(s) for s in sources],linux(full),link_flags=link_flags,libs=libs,
               objdir='"$o"',depdir=linux(deps))
 run_script('o=$(mktemp -d); trap \'rm -rf "$o"\' EXIT\n'+cmd+
            '\n'+shell(['arm-linux-gnueabihf-strip','-o',linux(out),linux(full)]),
            'opensubtitles-curl-worker-compile.log')

 dynamic=run(['arm-linux-gnueabihf-readelf','-d',linux(out)],'opensubtitles-curl-worker-dynamic.log')
 needed=set(re.findall(r'\(NEEDED\).*?\[(.*?)\]',dynamic))
 if 'libcurl.so.4' not in needed:raise SystemExit('OpenSubtitles worker does not link to firmware libcurl')
 versions=run(['arm-linux-gnueabihf-readelf','-V',linux(out)],'opensubtitles-curl-worker-versions.log')
 glibc_versions={tuple(int(x) for x in v.split('.')) for v in re.findall(r'Name: GLIBC_([0-9.]+)',versions)}
 if any(v>(2,20) for v in glibc_versions):
  raise SystemExit('OpenSubtitles worker needs a newer glibc than firmware 1.85 provides')

 for firmware,firm in FIRMS.items():
  fwroot=firm.parents[2]
  fwusr=fwroot/'rootfs'/'usr_root'/'lib'
  fwlib=fwroot/'rootfs'/'lib'
  if not (fwusr/'libcurl.so.4').is_file() or not (fwlib/'ld-linux-armhf.so.3').is_file():
   raise SystemExit(f'firmware {firmware} is missing the libcurl runtime')
  run_script('q=$(mktemp -d); trap \'rm -rf "$q"\' EXIT\n'
             'mkdir -p "$q/usr" "$q/tmp"\n'
             'ln -s '+shell([linux(fwlib)])+' "$q/lib"\n'
             'ln -s '+shell([linux(fwusr)])+' "$q/usr/lib"\n'
             'ln -s '+shell([linux(fwroot/'appfs'/'dtvrec')])+' "$q/usr/dtvrec"\n'
             'qemu-arm -L "$q" '+shell([linux(out),'--selftest']),
             f'opensubtitles-curl-worker-selftest-{firmware}.log')

 image=out.read_bytes()
 generated=['#include <stddef.h>','const unsigned char ub_os_curl_worker_elf[]={']
 generated.extend(','.join('0x%02x'%b for b in image[i:i+16])+','
                  for i in range(0,len(image),16))
 generated.extend(['};','const size_t ub_os_curl_worker_elf_size=sizeof(ub_os_curl_worker_elf);',''])
 (GEN/'os_curl_worker.c').write_text('\n'.join(generated),newline='\n')
 worker_inputs=inputs(roster(deps,K.depfile_names(sources)),['build.py','buildkit.py'])
 linked={}
 for p in required:
  linked[p.name]={'path':str(p.relative_to(root)),'sha256':sha_file(p.resolve())}
 return {'file':out.name,'sha256':sha_file(out),'bytes':out.stat().st_size,
         'needed':sorted(needed),'glibc_versions':['.'.join(map(str,v)) for v in sorted(glibc_versions)],
         'linked_against':linked,'selftest':'passed','selftest_firmwares':sorted(FIRMS),
         'headers':{'version':CURL_VERSION,'archive':CURL_ARCHIVE,'sha256':CURL_SHA256},
         'inputs':worker_inputs['inputs'],'inputs_sha256':worker_inputs['inputs_sha256']}

def payload_sources(mid,name):
 """The sources of one payload (module id, payload name), relative to source/."""
 for m,_,meta in modules():
  for p in meta.get('payloads',[]) if m==mid else []:
   if p['name']==name:return list(p['sources'])
 raise KeyError(f'no payload {mid}_{name}')

def module_sources():
 """Every module's helper files (module order), relative to source/."""
 return [h for _,d,m in modules() for h in module_helpers(d,m)]

# ---- the build's identity for the log ------------------------------------
# generated/build_info.h: UB_HELPER_VERSION from source/VERSION and UB_BUILD_ID, the bus build id.
# engage's identity line in the RAM log names both. Written by every build (also --helper): it is
# a function of VERSION alone; tests/platform/log/build_info_test.py checks the committed copy.
BUILD_INFO=GEN/'build_info.h'
OPENSUBTITLES_BUILD_CONFIG=BUILD/'opensubtitles_build_config.h'
def helper_version(root=None):
 v=((root or ROOT)/'VERSION').read_text(encoding='utf-8').strip()
 if not re.fullmatch(r'[0-9A-Za-z][0-9A-Za-z.+~-]{0,31}',v):raise SystemExit(f'source/VERSION: {v!r} is not a version (letters, digits, . + ~ -; at most 32)')
 return v
def build_info_text(version):
 return ('/* Generated by build.py from source/VERSION. Do not edit. */\n#ifndef UB_BUILD_INFO_H\n#define UB_BUILD_INFO_H\n'
         '#include "generated/bus_build_id.h"\n'
         f'#define UB_HELPER_VERSION "{version}"\n#define UB_BUILD_ID UB_BUS_BUILD_ID\n#endif\n')
def write_build_info():
 GEN.mkdir(exist_ok=True)
 text=build_info_text(helper_version())
 if not BUILD_INFO.is_file() or BUILD_INFO.read_text(encoding='utf-8')!=text:BUILD_INFO.write_text(text,newline='\n')
def write_opensubtitles_build_config():
 key=os.environ.get('OPENSUBTITLES_API_KEY','')
 if len(key)>256 or any(not (c.isascii() and (c.isalnum() or c in '-_.')) for c in key):
  raise SystemExit('OPENSUBTITLES_API_KEY must contain at most 256 ASCII letters, digits, ".", "_" or "-"; the value is not shown')
 BUILD.mkdir(exist_ok=True)
 fd=os.open(OPENSUBTITLES_BUILD_CONFIG,os.O_WRONLY|os.O_CREAT|os.O_TRUNC,0o600)
 with os.fdopen(fd,'w',encoding='ascii',newline='\n') as config:
  if os.name!='nt':os.fchmod(config.fileno(),0o600)
  config.write('#define UB_OS_BUILD_API_KEY '+json.dumps(key)+'\n')
def build_registry():
 """Honor module order for full builds and --helper builds alike."""
 registry='/* Generated by build.py. Do not edit. */\n#include "platform/supervisor/ub.h"\n'
 registry+=''.join(f'extern struct ub_module ub_module_{m};\n' for m,_,_ in modules())
 registry+='struct ub_module *const ub_modules[]={'+''.join(f'&ub_module_{m},' for m,_,_ in modules())+'0};\n'
 GEN.mkdir(exist_ok=True)
 (GEN/'registry.c').write_text(registry,newline='\n')

def check_embedded_elf_alignment(binary,generated):
 """Check embedded ELF addresses in the final ARM executable after linking."""
 images=re.findall(r'static const unsigned char (\w+_elf)\[\]=\{([^}]*)\};',generated)
 if not images:raise ValueError('No embedded ELF images found in generated payloads')
 if binary[:6]!=b'\x7fELF\x01\x01':raise ValueError('Expected a little-endian ELF32 helper')
 phoff=struct.unpack_from('<I',binary,28)[0]
 entry_size,count=struct.unpack_from('<HH',binary,42)
 loads=[]
 for index in range(count):
  kind,offset,address,_,size=struct.unpack_from('<IIIII',binary,phoff+index*entry_size)
  if kind==1:loads.append((offset,address,size))
 for name,text in images:
  image=bytes(int(byte,16) for byte in text.split(','))
  offset=binary.find(image)
  if offset<0:raise ValueError(f'{name}: embedded ELF missing from helper')
  address=next((va+offset-at for at,va,size in loads if at<=offset and offset+len(image)<=at+size),None)
  if address is None:raise ValueError(f'{name}: embedded ELF outside a loadable segment')
  shoff=struct.unpack_from('<I',image,32)[0]
  if address%8 or (address+shoff)%4:
   raise ValueError(f'{name}: unaligned ELF at {address:#x}, section table at {address+shoff:#x}')
  phoff=struct.unpack_from('<I',image,28)[0]
  phsize,phnum,shsize,shnum=struct.unpack_from('<HHHH',image,42)
  if phnum and (phoff%4 or phsize!=32 or phoff+phsize*phnum>len(image)):
   raise ValueError(f'{name}: invalid program header table')
  if shsize!=40 or shoff+shsize*shnum>len(image):
   raise ValueError(f'{name}: invalid section header table')
  entries={2:16,4:12,5:4,6:8,9:8,11:16}
  for i in range(shnum):
   fields=struct.unpack_from('<10I',image,shoff+i*shsize)
   kind,at,size,entry=fields[1],fields[4],fields[5],fields[9]
   if kind!=8 and (at>len(image) or size>len(image)-at):
    raise ValueError(f'{name}: section {i} outside image')
   if kind in entries and (at%4 or size%entries[kind] or entry!=entries[kind]):
    raise ValueError(f'{name}: unaligned or malformed structured section {i}')
 return len(images)

def check_embedded_libraries(binary,generated):
 """The libraries engage writes to RAM (generated/libraries.c), in the final ARM
 executable: present once, in a loadable segment, 8-byte aligned, and the bytes
 there hash to the digest the helper publishes them under."""
 found=re.findall(r'const unsigned char (ub_library_\w+)\[\]=\{([^}]*)\};',generated)
 shas=dict(re.findall(r'const char (ub_library_\w+)_sha256\[\]="([0-9a-f]{64})";',generated))
 phoff=struct.unpack_from('<I',binary,28)[0]
 entry_size,count=struct.unpack_from('<HH',binary,42)
 loads=[]
 for index in range(count):
  kind,offset,address,_,size=struct.unpack_from('<IIIII',binary,phoff+index*entry_size)
  if kind==1:loads.append((offset,address,size))
 for name,text in found:
  data=bytes(int(byte,16) for byte in text.split(','))
  if hashlib.sha256(data).hexdigest()!=shas.get(name):raise ValueError(f'{name}: generated bytes do not match their digest')
  offset=binary.find(data)
  if offset<0 or binary.find(data,offset+1)>=0:raise ValueError(f'{name}: library not embedded exactly once')
  address=next((va+offset-at for at,va,size in loads if at<=offset and offset+len(data)<=at+size),None)
  if address is None or address%8:raise ValueError(f'{name}: library outside a loadable segment or unaligned')
 return len(found)

def check_linked_syscalls(artifacts,log):
 """linux44_check.py on linked ARM files with their symbols, [(label, path, needs sites)]:
 no call of a syscall the player's Linux 4.4 lacks (each would print a register dump).
 The disassembly stays next to each file (<file>.dis); a finding fails the build."""
 import linux44_check as L44
 run_script(K.parallel('arm-linux-gnueabihf-objdump -d --no-show-raw-insn %s > %s'%(K.quote(linux(p)),K.quote(linux(p)+'.dis')) for _,p,_ in artifacts),log)
 lines=[L44.check(Path(str(p)+'.dis').read_text(encoding='utf-8',errors='replace'),p.read_bytes(),label,required) for label,p,required in artifacts]
 (BUILD/log).write_text('\n'.join(lines)+'\n')
 return lines

def embedded_images():
 """[(name, bytes)] of every ELF engage carries: payload variants, assets, libraries."""
 found=[]
 for gen,pattern in (('payloads.c',r'static const unsigned char (\w+_elf)\[\]=\{([^}]*)\};'),
                     ('assets.c',r'const unsigned char (ub_asset_\w+)\[\]=\{([^}]*)\};'),
                     ('libraries.c',r'const unsigned char (ub_library_\w+)\[\]=\{([^}]*)\};')):
  if (GEN/gen).exists():
   found+=[(name,bytes(int(b,16) for b in text.split(','))) for name,text in re.findall(pattern,(GEN/gen).read_text())]
 if not found:raise ValueError('no embedded ELF image found in generated/')
 return found

def build_helper():
 out=BUILD/'engage'
 # engage.full: the same link with its symbols (the linked-syscall check reads them, and a
 # PC from a device dump resolves against it); engage is that file stripped.
 full=BUILD/'engage.full'
 deps=depdir('engage')
 # 64-bit off_t is required (/proc/<pid>/mem offsets >= 0x80000000); do not
 # depend on the cross compiler's default (Ubuntu's armhf gcc predefines it).
 flags=['-std=gnu11','-static',*CFLAGS,*EXPERIMENT_FLAGS,'-D_FILE_OFFSET_BITS=64','-D_TIME_BITS=64','-fno-strict-aliasing','-ffunction-sections','-fdata-sections','-Wl,--gc-sections','-Wno-unused-function']
 # External Audio's decoder child (features/audio/decoder) links the pinned static FFmpeg subset
 # (third_party/ffmpeg/build.py; LGPL 2.1, licenses/README.md and THIRD-PARTY-NOTICES.txt)
 recipe='third_party/ffmpeg/build.py'
 ff=linux(BUILD/'ffmpeg')
 run(['python3',linux(ROOT/recipe),'arm',ff],'ffmpeg.log')
 flags+=['-I'+ff+'/include']
 libs=shell(['-Wl,--wrap=av_usleep','-L'+ff+'/lib','-lavformat','-lavcodec','-lswresample','-lavutil','-lm'])
 RECIPE.extend([recipe,*['build/ffmpeg/lib/lib'+n+'.a' for n in ('avformat','avcodec','swresample','avutil')]])
 # `gcc <flags> <sources> -o engage` as its two halves: one object per source, compiled in
 # parallel (and cached), linked in the same order (objects in a WSL temporary directory)
 write_opensubtitles_build_config()
 try:
  compile_flags=shell([*flags,'-include',linux(OPENSUBTITLES_BUILD_CONFIG),*include_flags()])
  run_script('o=$(mktemp -d); trap \'rm -rf "$o"\' EXIT\n'+K.cc_link('arm-linux-gnueabihf-gcc',compile_flags,
             [linux(s) for s in helper_sources()],linux(full),libs=libs,link_flags=shell([*flags,*K.LINUX44_LDFLAGS]),objdir='"$o"',depdir=linux(deps))+'\n'+shell(['arm-linux-gnueabihf-strip','-o',linux(out),linux(full)]),'helper-compile.log')
 finally:
  OPENSUBTITLES_BUILD_CONFIG.unlink()
 # engage, and every library it carries into the player's processes exactly as embedded
 # (payloads, assets, libubsubtext from generated/*.c: a --helper build checks the same bytes)
 embedded=[]
 import shutil
 shutil.rmtree(BUILD/'embedded',ignore_errors=True);(BUILD/'embedded').mkdir()
 for name,data in embedded_images():
  path=BUILD/'embedded'/(name+'.so');path.write_bytes(data);embedded.append((name,path,False))
 linux44=check_linked_syscalls([('engage',full,True),*embedded],'helper-linux44.log')
 checked=check_embedded_elf_alignment(out.read_bytes(),(GEN/'payloads.c').read_text())
 libs=check_embedded_libraries(out.read_bytes(),(GEN/'libraries.c').read_text()) if (GEN/'libraries.c').exists() else 0
 (BUILD/'helper-alignment.log').write_text(f'{checked} embedded ELF images aligned in final ARM executable; {libs} embedded libraries aligned with matching digests\n')
 smoke=run(['qemu-arm',linux(out),'--selftest'],'helper-selftest.log')
 listing=run(['qemu-arm',linux(out),'--modules'],'helper-modules.log')
 # Exercise file hashing using a generated text fixture, independent of media.
 fixture=BUILD/'hash-selftest.txt'
 fixture.write_bytes(b'UB820 helper SHA-256 self-test\n')
 digest=run(['qemu-arm',linux(out),'--hash',linux(fixture)],'helper-hash-test.log').strip()
 assert digest==hashlib.sha256(fixture.read_bytes()).hexdigest()
 # engage ctl dump answers as a CTL client before any start (no engage runs here: every section
 # "unavailable", exit 1) and never takes the helper's lock
 # (a script, not sh -c: wsl.exe hands its arguments to a shell that would expand $? first)
 ctl=run_script(f'rc=0; qemu-arm {K.quote(linux(out))} ctl dump all || rc=$?; echo "exit $rc"\n','helper-ctl.log')
 if '"format":"ub820-ctl","version":1' not in ctl or 'exit 1' not in ctl:raise SystemExit('engage ctl dump: '+ctl[-500:])
 # A public build rejects diagnostic commands with usage and exit code 2.
 # Each registered diagnostic can supply its command and expected reply when engage is absent.
 diag=run_script(f'rc=0; qemu-arm {K.quote(linux(out))} ctl diag native-ev on || rc=$?; echo "exit $rc"\n','helper-ctl-diag.log')
 code=re.findall(r'^exit (\d+)\s*$',diag,re.M)
 checks=[_REGISTRY[e]['check'] for e in EXPERIMENTS_ON if 'check' in _REGISTRY[e]]
 for c in checks:
  if not (all(w in diag for w in c['contains']) and code==[str(c['exit'])]):raise SystemExit('engage ctl diag (diagnostic build): '+diag[-500:])
 if not checks and not ('usage:' in diag and 'diag' not in diag.split('usage:',1)[1].split('exit',1)[0] and code==['2']):raise SystemExit('engage ctl diag (public build): '+diag[-500:])
 # engage's inputs: what its compiles read, and the module.json files that chose its helper sources
 used=inputs(roster(deps,K.depfile_names(helper_sources())),[*RECIPE,'hook_codegen.py',*[(d/'module.json').relative_to(ROOT).as_posix() for _,d,_ in modules()]])
 return out,smoke.strip(),listing,linux44,used

# ufs v3, the stick store's tool (platform/store/ufs_abi.h): its sources, and every symbol it may
# import from the player (tests/platform/store/ufs3_arm_link.sh checks the same set:
# UFS_Stat; the folder handle calls of the list op alone)
UFS_SOURCES=['platform/store/writer.c','platform/store/block_io.c','tools/ufs/ufs3.c','tools/ufs/ufs3_disk.c','platform/store/tie.c','platform/store/raw.c','tools/ufs/ufs3_os.c','platform/store/volume.c','platform/store/ident.c']
UFS_IMPORTS={'UFS_Close','UFS_CloseDir','UFS_GetMediaInfo','UFS_Init','UFS_MkDir','UFS_Open','UFS_OpenDir','UFS_Read','UFS_ReadDir','UFS_Rename','UFS_Stat','UFS_SyncMedia','UFS_Unlink','UFS_Write',
             '__errno_location','__sprintf_chk','close','dl_iterate_phdr','flock','memcmp','memcpy','memset','mprotect',
             'open','open64','pread64','readlink','rename','signal','strcmp','strrchr','syscall','unlink'}
def build_tool():
 """tools/ufs (ufs v3), linked against the stock 1.82 libc 2.20 and libufs.so (see
 tools/ufs/ufs3.c). Embedded in the helper as generated/tools.c; the store writes it to
 /tmp/.ub820/store/ufs and runs it."""
 libufs=FIRM.parent/'lib'/'libufs.so'
 libc=Path(os.environ.get('UB820_ROOTFS_LIB',FIRM.parents[2]/'rootfs'/'lib'))/'libc-2.20-2014.11.so'
 out=BUILD/'ufs';full=BUILD/'ufs.full';deps=depdir('ufs')
 flags=['-std=gnu11',*CFLAGS,'-fno-stack-protector','-fno-builtin','-ffreestanding','-DUB_UFS_TOOL']
 link=[*flags,'-nostdlib','-nostartfiles','-Wl,--dynamic-linker=/lib/ld-linux-armhf.so.3','-Wl,--disable-new-dtags',
       '-Wl,-rpath=/usr/X11R6/lib:/usr/dtvrec/lib:/lib:/usr/lib:/usr/local/lib','-Wl,--hash-style=sysv','-Wl,--build-id=none',
       '-Wl,--allow-shlib-undefined','-Wl,-z,norelro']
 run_script('o=$(mktemp -d); trap \'rm -rf "$o"\' EXIT\n'+K.cc_link('arm-linux-gnueabihf-gcc',shell([*flags,*include_flags()]),
            [linux(ROOT/s) for s in UFS_SOURCES],linux(full),link_flags=shell(link),libs=shell([linux(libc),linux(libufs),'-lgcc']),
            objdir='"$o"',depdir=linux(deps))+'\n'+shell(['arm-linux-gnueabihf-strip','-o',linux(out),linux(full)]),'tool-ufs-compile.log')
 versions=run(['arm-linux-gnueabihf-readelf','-V',linux(out)],'tool-ufs-versions.log')
 import re
 assert set(re.findall(r'Name: (GLIBC_[0-9.]+)',versions))<={'GLIBC_2.4'},'ufs tool needs a newer libc than the player has'
 syms=run(['arm-linux-gnueabihf-readelf','--dyn-syms','-W',linux(out)],'tool-ufs-imports.log')
 imports={f[7].split('@')[0] for f in (l.split() for l in syms.splitlines()) if len(f)>=8 and f[6]=='UND' and f[7]}
 exports={f[7] for f in (l.split() for l in syms.splitlines()) if len(f)>=8 and f[3:6]==['FUNC','GLOBAL','DEFAULT'] and f[6]!='UND'}
 if not {'read','write','fsync'} <= exports:raise SystemExit('ufs missing block transfer exports')
 if imports!=UFS_IMPORTS:raise SystemExit(f'ufs tool imports differ: extra {sorted(imports-UFS_IMPORTS)}, missing {sorted(UFS_IMPORTS-imports)}')
 linux44=check_linked_syscalls([('ufs',full,True)],'tool-ufs-linux44.log')
 data=out.read_bytes()
 # Vendored, prebuilt tools embedded as-is (see tools/<name>/ for the recipe).
 # ssh/dropbear is a static musl binary; tools/ssh/README.md has the build steps.
 vendored=[('dropbear',ROOT/'tools'/'ssh'/'bin'/'dropbear'),
           ('dropbearkey',ROOT/'tools'/'ssh'/'bin'/'dropbearkey'),
           ('busybox',ROOT/'tools'/'ssh'/'bin'/'busybox'),
           ('sftp_server',ROOT/'tools'/'ssh'/'bin'/'sftp-server'),
           ('scp',ROOT/'tools'/'ssh'/'bin'/'scp'),
           ('dbclient',ROOT/'tools'/'ssh'/'bin'/'dbclient')]
 event_tool=build_event_tool(libc)
 checker=build_fontcheck(libc)
 sftp=build_sftp_tool(libc)
 blobs=[('ufs',data),('events',event_tool['data']),('fontcheck',checker['data']),('sftp',sftp['data'])]
 # This pinned kernel module is inert until the optional CPU module receives
 # an explicit On. Verify the frozen artifact before embedding it unchanged.
 cpu_dir=ROOT/'features/cpu/kernel'
 cpu_meta=json.loads((cpu_dir/'manifest.json').read_text())['artifact']
 if cpu_meta['file']!='ub820_cpu_wait_v15.ko':raise ValueError('Unexpected CPU artifact name')
 cpu_data=(cpu_dir/cpu_meta['file']).read_bytes()
 if len(cpu_data)!=cpu_meta['bytes'] or hashlib.sha256(cpu_data).hexdigest()!=cpu_meta['sha256']:
  raise ValueError('CPU artifact differs from reviewed manifest')
 blobs.append(('cpu_wait',cpu_data))
 for name,path in vendored:
  if not path.is_file():raise SystemExit(f'Missing required SSH tool {path}; see tools/ssh/README.md')
  blobs.append((name,path.read_bytes()))
 decls=''.join('extern const unsigned char ub_tool_%s[];\nextern const size_t ub_tool_%s_size;\n'%(n,n) for n,_ in blobs)
 defs=''.join('const unsigned char ub_tool_%s[]={%s};\nconst size_t ub_tool_%s_size=sizeof ub_tool_%s;\n'%(n,','.join('0x%02x'%x for x in b),n,n) for n,b in blobs)
 (GEN/'tools.h').write_text('/* Generated by build.py. Do not edit. */\n#ifndef UB_TOOLS_H\n#define UB_TOOLS_H\n#include <stddef.h>\n'+decls+'#endif\n',newline='\n')
 (GEN/'tools.c').write_text('/* Generated by build.py. Do not edit. */\n#include "tools.h"\n'+defs,newline='\n')
 return {'tool':'ufs','abi':3,'sha256':hashlib.sha256(data).hexdigest(),'bytes':len(data),'linux44':linux44,
         **inputs(roster(deps,K.depfile_names(UFS_SOURCES)),RECIPE),
         'linked_against':{str(p.name):hashlib.sha256(p.read_bytes()).hexdigest() for p in (libc,libufs)},
         'events':{k:v for k,v in event_tool.items() if k!='data'},
         'fontcheck':{k:v for k,v in checker.items() if k!='data'},
         'sftp':{k:v for k,v in sftp.items() if k!='data'},
         'vendored':{n:{'bytes':len(b),'sha256':hashlib.sha256(b).hexdigest()} for n,b in blobs if n not in ('ufs','events','fontcheck','sftp')},
         # the files the vendored blobs come from, with the CPU module's verification manifest
         'vendored_inputs':inputs([],[*RECIPE,*[path.relative_to(ROOT).as_posix() for _,path in vendored],
                                      (cpu_dir/'manifest.json').relative_to(ROOT).as_posix(),(cpu_dir/cpu_meta['file']).relative_to(ROOT).as_posix()],need_deps=False)['inputs']}

def build_fontcheck(libc):
 """tools/fontcheck, the font checker engage's user-font owner runs once per font from the stick: built by its
 recipe (tools/fontcheck/fontcheck_build.py) against the player's libc and libdl 2.20, held to its link gates
 (NEEDED libc, libdl and ld.so only, BIND_NOW, GLIBC <= 2.20, the pinned imports, no W+X) and linux44_check.
 Embedded in the helper as generated/tools.c (ub_tool_fontcheck)."""
 import re
 sys.path.insert(0,str(ROOT/'tools'/'fontcheck'))
 import fontcheck_build as FB
 full=BUILD/'fontcheck.full';out=BUILD/'fontcheck';deps=depdir('fontcheck')
 run([*FB.link_args(CFLAGS,include_flags(),linux(ROOT/FB.SOURCE),linux(libc.parent),linux(full)),'-MD','-MF',linux(deps/'fontcheck.d')],'tool-fontcheck-compile.log')
 run(['arm-linux-gnueabihf-strip','-o',linux(out),linux(full)],'tool-fontcheck-strip.log')
 reports=[run(['arm-linux-gnueabihf-readelf',*o.split(),linux(out)],'tool-fontcheck-readelf-%d.log'%i) for i,o in enumerate(('-dW','--dyn-syms -W','-V','-lW'))]
 target=set(re.findall(r'Name: (GLIBC_[0-9.]+)',run(['arm-linux-gnueabihf-readelf','-V',linux(libc)],'tool-fontcheck-libc-versions.log')))
 gates=FB.check_elf(*reports,target)
 if gates:raise SystemExit('the font checker fails its link gates: '+'; '.join(gates))
 linux44=check_linked_syscalls([('fontcheck',full,False)],'tool-fontcheck-linux44.log')
 data=out.read_bytes()
 libdl=libc.parent/FB.LIBDL
 return {'data':data,'sha256':hashlib.sha256(data).hexdigest(),'bytes':len(data),'linux44':linux44,
         **inputs([deps/'fontcheck.d'],[*RECIPE,'tools/fontcheck/fontcheck_build.py']),
         'linked_against':{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in (libc,libdl)}}

def build_sftp_tool(libc):
 """tools/sftp/ub-sftp-ufs, the [sftp] module's session server: built by its recipe (tools/sftp/sftp_build.py)
 against the player's libc 2.20 and libufs.so, held to its link gates (NEEDED libc, libufs and ld.so only,
 BIND_NOW, GLIBC <= 2.20, the pinned imports, no W+X) and linux44_check. Embedded in the helper as
 generated/tools.c (ub_tool_sftp); engage's [sftp] writes it to UB_BUS_SFTP_TOOL."""
 import re
 sys.path.insert(0,str(ROOT/'tools'/'sftp'))
 import sftp_build as SB
 libufs=FIRM.parent/'lib'/'libufs.so'
 full=BUILD/'sftp.full';out=BUILD/'sftp';deps=depdir('sftp')
 flags=['-std=gnu11',*CFLAGS,*SB.CFLAGS]
 run_script('o=$(mktemp -d); trap \'rm -rf "$o"\' EXIT\n'+K.cc_link('arm-linux-gnueabihf-gcc',shell([*flags,*include_flags()]),
            [linux(ROOT/s) for s in SB.SOURCES],linux(full),link_flags=shell([*flags,*SB.LDFLAGS]),
            libs=shell([linux(libc),linux(libufs),'-lgcc']),objdir='"$o"',depdir=linux(deps)),'tool-sftp-compile.log')
 run(['arm-linux-gnueabihf-strip','-o',linux(out),linux(full)],'tool-sftp-strip.log')
 reports=[run(['arm-linux-gnueabihf-readelf',*o.split(),linux(out)],'tool-sftp-readelf-%d.log'%i) for i,o in enumerate(('-dW','--dyn-syms -W','-V','-lW'))]
 target=set(re.findall(r'Name: (GLIBC_[0-9.]+)',run(['arm-linux-gnueabihf-readelf','-V',linux(libc)],'tool-sftp-libc-versions.log')))
 gates=SB.check_elf(*reports,target,SB.IMPORTS)
 if gates:raise SystemExit('the SFTP server fails its link gates: '+'; '.join(gates))
 linux44=check_linked_syscalls([('sftp',full,True)],'tool-sftp-linux44.log')
 data=out.read_bytes()
 return {'data':data,'sha256':hashlib.sha256(data).hexdigest(),'bytes':len(data),'linux44':linux44,
         'imports':sorted(SB.imports_of(reports[1])),
         **inputs(roster(deps,K.depfile_names(SB.SOURCES)),[*RECIPE,'tools/sftp/sftp_build.py']),
         'linked_against':{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in (libc,libufs)}}

def build_event_tool(libc):
 """One-shot EV producer. Its only native API is EV_send_message, never UFS."""
 import re
 libev=FIRM.parent/'lib'/'libev.so'
 out=BUILD/'events'
 run(['arm-linux-gnueabihf-gcc','-std=gnu11',*CFLAGS,'-fno-stack-protector','-fno-builtin',
      '-ffreestanding','-nostdlib','-nostartfiles',*include_flags(),
      '-Wl,--dynamic-linker=/lib/ld-linux-armhf.so.3','-Wl,--disable-new-dtags',
      '-Wl,-rpath=/usr2/dtvrec/lib:/usr/dtvrec/lib:/lib:/usr/lib:/usr/local/lib',
      '-Wl,--hash-style=sysv','-Wl,--build-id=none','-Wl,--allow-shlib-undefined',
      '-MD','-MF',linux(depdir('events')/'events.d'),linux(ROOT/'tools/events/events.c'),linux(libc),linux(libev),'-lgcc','-o',linux(out)],'tool-events-compile.log')
 run(['arm-linux-gnueabihf-strip',linux(out)],'tool-events-strip.log')
 versions=run(['arm-linux-gnueabihf-readelf','-V',linux(out)],'tool-events-versions.log')
 needed=set(re.findall(r'Name: (GLIBC_[0-9.]+)',versions))
 if not needed<={'GLIBC_2.4'}:raise ValueError('events tool needs newer libc than the player')
 data=out.read_bytes()
 return {'data':data,'sha256':hashlib.sha256(data).hexdigest(),'bytes':len(data),**inputs([BUILD/'deps'/'events'/'events.d'],RECIPE),
         'linked_against':{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in (libc,libev)}}

def manifest_variants(manifest,path):
 """The manifest's firmware variants: first the one it is written for (1.82),
 then each entry of "variants", which must give the address of every hook (by
 replacement) and every binding (by symbol): nothing is carried over."""
 hooks,bindings=manifest['hooks'],manifest.get('bindings',[])
 out=[{'firmware':manifest.get('firmware','1.82'),'sha256':manifest['sha256'],'hooks':hooks,'bindings':bindings}]
 for var in manifest.get('variants',[]):
  th,tb=var.get('hooks',{}),var.get('bindings',{})
  if set(th)!={h['replacement'] for h in hooks} or set(tb)!={b['symbol'] for b in bindings}:
   raise SystemExit(f'{path}: the {var["firmware"]} variant must give every hook and binding, and only those')
  out.append({'firmware':var['firmware'],'sha256':var['sha256'],
              'hooks':[{**h,'target':th[h['replacement']]} for h in hooks],
              'bindings':[{**b,'value':tb[b['symbol']]} for b in bindings]})
 return out

def build_assets():
 """Embed module DSOs loaded in the player's processes (the native loader; the DVD presenter's
 X bridge), separately from injections. An asset's "needed" are firmware libraries (paths from
 the firmware root) it is linked against so that its DT_NEEDED names exactly them, in that order:
 checked on the linked file."""
 from elftools.elf.elffile import ELFFile
 import re
 libc=Path(os.environ.get('UB820_ROOTFS_LIB',FIRM.parents[2]/'rootfs'/'lib'))/'libc-2.20-2014.11.so'
 target_versions=set(re.findall(r'Name: (GLIBC_[0-9.]+)',run(['arm-linux-gnueabihf-readelf','-V',linux(libc)],'asset-libc-versions.log')))
 header='/* Generated by build.py. Do not edit. */\n#ifndef UB_ASSETS_H\n#define UB_ASSETS_H\n#include <stddef.h>\n'
 body='/* Generated by build.py. Do not edit. */\n#include "assets.h"\n'
 reports=[]
 for mid,d,meta in modules():
  for asset in meta.get('assets',[]):
   label=mid+'_'+asset['name'];symbol='ub_asset_'+label
   out=BUILD/(label+'.so')
   libraries=[libc.parent/('lib'+name+'-2.20-2014.11.so') for name in asset.get('libraries',[])]
   needed=[libc.parents[2]/rel for rel in asset.get('needed',[])]   # the firmware root: <root>/rootfs/lib/libc
   if any(not n.is_file() for n in needed):raise ValueError(f'{label}: needed library absent from the firmware: {[str(n) for n in needed if not n.is_file()]}')
   # one compile and link: one source (its dependency file is that compile's)
   if len(asset['sources'])!=1:raise ValueError(f'{label}: an asset is built from one source')
   dep=depdir(label)/(label+'.d')
   # 64-bit off_t explicitly, as build_helper: the loader writes /proc/self/mem
   # at offsets >= 0x80000000; never rely on the compiler default.
   run(['arm-linux-gnueabihf-gcc','-std=gnu11','-shared','-fPIC','-nostdlib','-fno-stack-protector',*CFLAGS,'-D_FILE_OFFSET_BITS=64',
        '-Wl,--hash-style=sysv','-Wl,--build-id=none','-Wl,-z,defs',*include_flags(),
        '-MD','-MF',linux(dep),'-o',linux(out),linux(ROOT/asset['sources'][0]),
        *(['-Wl,--no-as-needed',*[linux(n) for n in needed],'-Wl,--as-needed'] if needed else []),*[linux(p) for p in libraries],linux(libc),'-lgcc'],label+'-compile.log')
   blob=out.read_bytes();sha=hashlib.sha256(blob).hexdigest()
   elf=ELFFile(io.BytesIO(blob));dynsym=elf.get_section_by_name('.dynsym')
   dt_needed=[t.needed for t in elf.get_section_by_name('.dynamic').iter_tags() if t.entry.d_tag=='DT_NEEDED']
   if needed:
    sonames=[next(t.soname for t in ELFFile(io.BytesIO(n.read_bytes())).get_section_by_name('.dynamic').iter_tags() if t.entry.d_tag=='DT_SONAME') for n in needed]
    if dt_needed!=sonames:raise ValueError(f'{label}: DT_NEEDED {dt_needed} is not the declared {sonames}')
   imports=sorted(s.name for s in dynsym.iter_symbols() if s.name and s['st_shndx']=='SHN_UNDEF')
   version_report=run(['arm-linux-gnueabihf-readelf','-V',linux(out)],label+'-versions.log')
   versions=sorted(set(re.findall(r'Name: (GLIBC_[0-9.]+)',version_report)))
   assert set(versions)<=target_versions,label+': asset needs versions absent from target libc: '+str(versions)
   body+='const unsigned char %s[]={%s};\n'%(symbol,','.join('0x%02x'%b for b in blob))
   body+='const size_t %s_size=sizeof %s;\nconst char %s_sha256[]="%s";\n'%(symbol,symbol,symbol,sha)
   header+='extern const unsigned char %s[];\nextern const size_t %s_size;\nextern const char %s_sha256[];\n'%(symbol,symbol,symbol)
   reports.append({'asset':label,'sha256':sha,'bytes':len(blob),'undefined_imports':imports,'version_requirements':versions,
                   **inputs([dep],[*RECIPE,(d/'module.json').relative_to(ROOT).as_posix()]),
                   'linked_against':{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in [libc,*libraries,*needed]},
                   **({'needed':dt_needed} if needed else {})})
 (GEN/'assets.h').write_text(header+'#endif\n',newline='\n')
 (GEN/'assets.c').write_text(body,newline='\n')
 return reports

def build_subtext():
 """libubsubtext-<sha16>.so, the subtitle text engine (lib/subtext), for the BD and DVD payloads:
 built by the recipe in lib/subtext/subtext_build.py against the player's own libc-2.20,
 then held to its link gates (one export, NEEDED, GLIBC <= 2.20, SYMBOLIC and BIND_NOW,
 no code at load, W^X). The name carries the first 16 hex digits of its SHA-256 so a
 new version never replaces a file a live player has mapped. Reported in
 build.json and embedded in engage (generated/libraries.c, embed_libraries): the
 external_subtitles module publishes it for TEXT mode (features/subtitles/engines/text_handoff.h)."""
 import re
 sys.path.insert(0,str(ROOT/'lib'/'subtext'))
 import subtext_build as SB
 libc_dir=Path(os.environ.get('UB820_ROOTFS_LIB',FIRM.parents[2]/'rootfs'/'lib'))
 libc=libc_dir/'libc-2.20-2014.11.so';ld=libc_dir/'ld-2.20-2014.11.so'
 out=BUILD/'subtext';BUILD.mkdir(exist_ok=True)
 for old in out.glob('*.d') if out.is_dir() else []:old.unlink()
 run_script(SB.arm_so_script(linux(ROOT),linux(out),linux(libc_dir),par=K.parallel,deps=True),'subtext-compile.log')
 so=linux(out/'libubsubtext.so')
 reports=[run(['arm-linux-gnueabihf-readelf',*o.split(),so],'subtext-readelf-%d.log'%i) for i,o in enumerate(('-dW','--dyn-syms -W','-V','-lW'))]
 target=set(re.findall(r'Name: (GLIBC_[0-9.]+)',run(['arm-linux-gnueabihf-readelf','-V',linux(libc)],'subtext-libc-versions.log')))
 gates=SB.check_elf(*reports,target)
 if gates:raise SystemExit('libubsubtext.so fails its link gates: '+'; '.join(gates))
 data=(out/'libubsubtext.so').read_bytes();sha=hashlib.sha256(data).hexdigest()
 name='libubsubtext-%s.so'%sha[:16]
 (BUILD/name).write_bytes(data)
 return {'file':name,'sha256':sha,'bytes':len(data),'exports':['ub_subtext_get_api'],**inputs(roster(out,[posixpath.basename(s)[:-2]+'.d' for s in SB.CORE_SOURCES+SB.FT_GLUE+SB.FT_SOURCES]),[*RECIPE,SB.MAP,'lib/subtext/subtext_build.py']),
         'needed':re.findall(r'Shared library: \[([^\]]+)\]',reports[0]),
         'glibc':sorted(set(re.findall(r'Name: (GLIBC_[0-9.]+)',reports[2]))),
         'freetype':'2.13.3 (third_party/freetype, lib/subtext/ftcfg)',
         'linked_against':{p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in (libc,ld)}}

def embed_libraries(lib):
 """generated/libraries.{c,h}: the libraries engage carries as bytes (libubsubtext for
 TEXT mode), 8-byte aligned, with SHA-256 and published file name. The helper writes
 them to RAM itself (features/subtitles/module.c); --helper builds keep the
 committed copy."""
 data=(BUILD/lib['file']).read_bytes()
 assert hashlib.sha256(data).hexdigest()==lib['sha256']
 header=('/* Generated by build.py. Do not edit. */\n#ifndef UB_LIBRARIES_H\n#define UB_LIBRARIES_H\n#include <stddef.h>\n'
         'extern const unsigned char ub_library_subtext[];\nextern const size_t ub_library_subtext_size;\n'
         'extern const char ub_library_subtext_sha256[];\nextern const char ub_library_subtext_file[];\n#endif\n')
 body=('/* Generated by build.py. Do not edit. */\n#include "libraries.h"\n'
       '_Alignas(8) const unsigned char ub_library_subtext[]={'+','.join('0x%02x'%b for b in data)+'};\n'
       'const size_t ub_library_subtext_size=sizeof ub_library_subtext;\n'
       'const char ub_library_subtext_sha256[]="%s";\nconst char ub_library_subtext_file[]="%s";\n'%(lib['sha256'],lib['file']))
 (GEN/'libraries.h').write_text(header,newline='\n');(GEN/'libraries.c').write_text(body,newline='\n')

def target_exports(firm,program,cache):
 """Dynamic symbols defined by a firmware program and its DT_NEEDED closure.
 Libraries are found by DT_SONAME in the extracted copies of the player's
 search path (/usr/dtvrec/lib, /lib, /usr/lib, /usr/X11R6/lib), since the
 extracted trees carry no symlinks. Returns (names, missing sonames)."""
 from elftools.elf.elffile import ELFFile
 from elftools.elf.dynamic import DynamicSection
 root=firm.parents[1].parent
 key=str(firm)
 if key not in cache:
  index={}
  for d in [firm.parent/'lib',root/'rootfs'/'lib',root/'rootfs'/'usr_root'/'lib',root/'rootfs'/'usr_root'/'X11R6'/'lib']:
   if not d.is_dir():continue
   for f in sorted(d.iterdir()):
    if not f.is_file() or '.so' not in f.name:continue
    try:
     with open(f,'rb') as h:
      if h.read(4)!=b'\x7fELF':continue
     elf=ELFFile(io.BytesIO(f.read_bytes()))
    except Exception:continue
    names={f.name}
    for s in elf.iter_sections():
     if isinstance(s,DynamicSection):
      names|={t.soname for t in s.iter_tags() if t.entry.d_tag=='DT_SONAME'}
    for n in names:index.setdefault(n,elf)
  cache[key]=index
 index=cache[key]
 def needed(elf):
  for s in elf.iter_sections():
   if isinstance(s,DynamicSection):
    for t in s.iter_tags():
     if t.entry.d_tag=='DT_NEEDED':yield t.needed
 def defined(elf):
  sym=elf.get_section_by_name('.dynsym')
  return {s.name for s in sym.iter_symbols() if s.name and s['st_shndx']!='SHN_UNDEF' and s['st_info']['bind'] in ('STB_GLOBAL','STB_WEAK')} if sym else set()
 # a library's exports, read once per build (every payload variant walks the same libraries)
 lib_defined=cache.setdefault(('defined',key),{})
 seen=set();missing=set();names=defined(program);todo=list(needed(program))
 while todo:
  n=todo.pop()
  if n in seen:continue
  seen.add(n)
  # A link-time name (libz.so) is the unversioned file of a versioned library.
  if n not in index:n=next((k for k in sorted(index) if k.startswith(n+'.')),n)
  if n not in index:missing.add(n);continue
  lib=index[n]
  if id(lib) not in lib_defined:lib_defined[id(lib)]=defined(lib)
  names|=lib_defined[id(lib)];todo.extend(needed(lib))
 return names,missing

def full_build():
 from hook_codegen import hook_prefix,hook_trampoline
 from elftools.elf.elffile import ELFFile
 from capstone import Cs,CS_ARCH_ARM,CS_MODE_THUMB
 from keystone import Ks,KS_ARCH_ARM,KS_MODE_THUMB
 ks=Ks(KS_ARCH_ARM,KS_MODE_THUMB);cs=Cs(CS_ARCH_ARM,CS_MODE_THUMB);cs.detail=True
 def elf_bytes(path):
  data=path.read_bytes();return data,ELFFile(io.BytesIO(data))
 def readva(elf,addr,n):
  for s in elf.iter_segments():
   if s['p_type']=='PT_LOAD' and s['p_vaddr']<=addr and addr+n<=s['p_vaddr']+s['p_filesz']:
    return s.data()[addr-s['p_vaddr']:addr-s['p_vaddr']+n]
  raise ValueError(hex(addr))
 def asm(s):return bytes(ks.asm(s)[0])
 def make_hook(elf,raw):
  addr=int(raw.get('target',raw.get('target_hex')),0)
  assert addr%4==0
  minimum=raw.get('minimum',4)
  if not isinstance(minimum,int) or minimum<4 or minimum>32 or minimum%2:raise ValueError('Invalid hook prefix minimum')
  ins,_=hook_prefix(cs,readva(elf,addr,32),addr,minimum=minimum)
  size=sum(x.size for x in ins)
  assert size<=32
  expected=readva(elf,addr,size)
  # copied, literal loads and conditional branches relocated, every other PC use refused (hook_codegen)
  tramp,rel,branches=hook_trampoline(ins,addr,lambda a:struct.unpack('<I',readva(elf,a,4))[0],asm)
  return {'target':addr,'length':size,'replacement':raw['replacement'],'original_pointer':raw['original_pointer'],
          'expected':expected,'trampoline':tramp,'relocated_literals':rel,**({'relocated_branches':branches} if branches else {}),
          'decoded':[{'address':hex(x.address),'mnemonic':x.mnemonic,'operands':x.op_str} for x in ins]}
 def cblob(name,data):return '_Alignas(8) static const unsigned char '+name+'[]={'+','.join('0x%02x'%b for b in data)+'};\n'
 def compile_payloads(mods):
  """Every payload .so at once (one WSL call, in parallel); each keeps its own log. Returns
  {label: (.so path, {source: sha256}, manifest sha256, flags, dependency directory, [(source, -g
  object)])}, the digests taken before compiling. The -g objects (the payload's flags plus -g, never
  linked; -O0 so that no static the unit reaches is elided) are state_owner_failures' evidence."""
  jobs={}
  for mid,d,meta in mods:
   for p in meta.get('payloads',[]):
    label=f"{mid}_{p['name']}"
    out=BUILD/f'{label}.so';log=BUILD/f'{label}-compile.log';deps=depdir(label)
    flags=['-std=gnu11',*EXPERIMENT_FLAGS,*['-D'+x for x in p.get('defines',[])]]
    cflags=['-shared','-fPIC','-nostdlib','-fno-stack-protector',*CFLAGS,*flags]
    c=K.cc_link('arm-linux-gnueabihf-gcc',shell([*cflags,'-Wl,--hash-style=sysv','-Wl,--build-id=none',*include_flags()]),
                [linux(ROOT/s) for s in p['sources']],linux(out),objdir=f'"$o"/{label}',depdir=linux(deps))
    sdir=BUILD/'state'/label
    if sdir.is_dir():
     for old in sdir.glob('*.o'):old.unlink()
    sobjs=[(s,sdir/f'{i}.o') for i,s in enumerate(p['sources'])]
    g='mkdir -p '+K.quote(linux(sdir))+' && '+K.parallel(shell(['arm-linux-gnueabihf-gcc',*cflags,*STATE_FLAGS,*include_flags(),'-c',linux(ROOT/s),'-o',linux(o)]) for s,o in sobjs)
    jobs[label]=(out,{x:sha_file(ROOT/x) for x in p['sources']},sha_file(ROOT/p['manifest']),flags,deps,sobjs,
                 'set +e; { '+c+' && '+g+'; } > '+K.quote(linux(log))+' 2>&1; s=$?; cat '+K.quote(linux(log))+'; exit $s')
  run_script('o=$(mktemp -d); trap \'rm -rf "$o"\' EXIT\n'+K.parallel(j[6] for j in jobs.values()),'payloads-compile.log')
  return {k:j[:6] for k,j in jobs.items()}

 BUILD.mkdir(exist_ok=True);GEN.mkdir(exist_ok=True)
 body='#include "payloads.h"\n';decls=[];programs={};reports=[];claimed={};export_cache={}
 mods=modules();compiled=compile_payloads(mods)
 for mid,d,meta in mods:
  for p in meta.get('payloads',[]):
   label=f"{mid}_{p['name']}";so,source_hashes,manifest_hash,flags,deps,sobjs=compiled[label]
   payload_source_hash=source_hashes[p['sources'][0]]
   twice=state_owner_failures([(s,o,deps/n) for (s,o),n in zip(sobjs,K.depfile_names(p['sources']))])
   if twice:raise SystemExit(f'{label}: a stateful header is read by more than one unit of the payload (one owner each): '+'; '.join(twice))
   mpath=ROOT/p['manifest']
   if any(sha_file(ROOT/x)!=h for x,h in source_hashes.items()):raise ValueError(f'{label}: a payload source changed during compilation')
   manifest=json.loads(mpath.read_text());program=manifest['program']
   delivery=manifest.get('delivery','stop')
   if delivery not in ('premain','stop'):raise ValueError(f'{mpath}: delivery must be "premain" or "stop"')
   # a Class A child is never stopped (platform/delivery/injector.c): its code only reaches it before main
   if delivery!='premain' and program in CLASS_A:raise ValueError(f'{mpath}: {program} is a Class A child, never stopped: its payloads need "delivery": "premain"')
   if delivery=='premain' and program not in CLASS_A:raise ValueError(f'{mpath}: {program} is started before the helper (Class B); only Class A children ({sorted(CLASS_A)}) take pre-main delivery')
   if sha_file(mpath)!=manifest_hash:raise ValueError('Payload manifest changed during compilation')
   blob,plugin=elf_bytes(so);sym={s.name:s for s in plugin.get_section_by_name('.dynsym').iter_symbols()}
   relocs=set()
   for s in plugin.iter_sections():
    if s['sh_type']=='SHT_REL':
     for r in s.iter_relocations():assert r['r_info_type'] in (0,2,21,22,23);relocs.add(r['r_info_type'])
   body+=cblob(label+'_elf',blob)
   vreports=[]
   for vi,var in enumerate(manifest_variants(manifest,mpath)):
    firm=FIRMS.get(var['firmware'])
    if firm is None:raise SystemExit(f'{label}: {mpath} has a {var["firmware"]} variant; set UB820_FIRMWARE_DIR_185 to that firmware\'s executables')
    data,elf=elf_bytes(firm/program);sha=hashlib.sha256(data).hexdigest()
    assert sha==var['sha256'],f'{program} {var["firmware"]}: firmware hash differs from {mpath}'
    if vi==0 and programs.setdefault(program,sha)!=sha:raise ValueError(program+': two manifests pin different hashes')
    # Every strong import must exist in the target process's own libraries
    # (glibc 2.20 and the vendor DSOs): host headers can quietly emit a
    # symbol (time64, __isoc23_*, a newer _chk) that the player does not have.
    exports,missing_libs=target_exports(firm,elf,export_cache)
    absent=sorted(n for n,s in sym.items() if n and s['st_shndx']=='SHN_UNDEF' and s['st_info']['bind']!='STB_WEAK' and n not in exports)
    if absent:raise ValueError(f'{label} {var["firmware"]}: imports absent from {program} and its libraries: {absent}'+(f' (libraries not found: {sorted(missing_libs)})' if missing_libs else ''))
    hooks=[];images={}
    for raw in var['hooks']:
     source_image=raw.get('source_image')
     hook_elf=elf;hook_source_hash=None
     if source_image:
      if Path(source_image).name!=source_image or not source_image.endswith('.so'):
       raise ValueError('source_image must be one explicit library basename')
      expected_image_hash=raw.get('source_sha256',{}).get(var['firmware'])
      if not expected_image_hash:raise ValueError('Missing per-firmware source image hash')
      image_data,hook_elf=elf_bytes(firm.parent/'lib'/source_image)
      hook_source_hash=hashlib.sha256(image_data).hexdigest()
      if hook_source_hash!=expected_image_hash:raise ValueError(source_image+': hook source image hash differs')
     hook=make_hook(hook_elf,raw)
     if source_image:hook.update(source_image=source_image,source_sha256=hook_source_hash)
     hooks.append(hook);images.setdefault((source_image,hook_source_hash),hook_elf)
    # A pre-main payload's hooks lie in the program and at most one library of it: the plan names that
    # library by identity and hash (ub_payload_variant module) and the loader places its hooks at
    # its load address (prelinked, bias 0); a hook without source_image lies in the program (its
    # spec's in_program). A ptrace payload keeps absolute addresses per hook.
    module=module_sha=None
    libs={k:e for k,e in images.items() if k[0]} if delivery=='premain' else {}
    if libs:
     if len(libs)!=1:raise ValueError(f'{mpath}: the hooks of a pre-main payload lie in the program and one library (one source_image)')
     ((image,module_sha),image_elf),=libs.items()
     module='/usr/dtvrec/lib/'+image
     # the gateway page: a gap of that library, else the loader's own scan of the gaps near it
     lib_segments=sorted([(s['p_vaddr']&~4095,(s['p_vaddr']+s['p_memsz']+4095)&~4095) for s in image_elf.iter_segments() if s['p_type']=='PT_LOAD'])
     lib_gap=next((end for (_,end),(start,_) in zip(lib_segments,lib_segments[1:]) if start-end>=4096),0)
    for h in hooks:
     where=module if (module and h.get('source_image')) else program   # a ptrace payload's library hooks keep the program's key
     for (other,start,end) in claimed.get((where,var['firmware']),[]):
      if h['target']<end and start<h['target']+h['length']:raise ValueError(f'{label} hooks {where} {var["firmware"]}:{h["target"]:#x}, already hooked by {other}')
     claimed.setdefault((where,var['firmware']),[]).append((label,h['target'],h['target']+h['length']))
    v=f'{label}_v{vi}'
    for i,h in enumerate(hooks):
     assert h['replacement'] in sym and h['original_pointer'] in sym
     body+=cblob(f'{v}_expected_{i}',h['expected'])+cblob(f'{v}_trampoline_{i}',h['trampoline'])
    body+=f'static const struct ub_hook_spec {v}_hooks[]={{\n'
    for i,h in enumerate(hooks):body+='{0x%x,%d,"%s","%s",%s_expected_%d,%s_trampoline_%d,%d,%d},\n'%(h['target'],h['length'],h['replacement'],h['original_pointer'],v,i,v,i,len(h['trampoline']),int(bool(module) and not h.get('source_image')))
    body+='};\n'
    bindings=var['bindings']
    if 'ub_aud_bind_current_mode' in sym:
     mode=[int(b['value'],0) for b in bindings if b['symbol']=='ub_aud_bind_current_mode']
     if mode!=[{'1.82':0xb3a358,'1.85':0xb3a448}.get(var['firmware'])]:
      raise ValueError(f"{mpath}: missing or wrong primary mode binding for {var['firmware']}")
    body+=f'static const struct ub_binding {v}_bindings[]={{\n'
    for b in bindings:
     assert b['symbol'] in sym
     body+='{"%s",%su},\n'%(b['symbol'],b['value'])
    if not bindings:body+='{0,0},\n'
    body+='};\n'
    segments=sorted([(s['p_vaddr']&~4095,(s['p_vaddr']+s['p_memsz']+4095)&~4095) for s in elf.iter_segments() if s['p_type']=='PT_LOAD'])
    supplied_hint=manifest.get('gateway_hint')
    if module:gateway_hint=lib_gap   # 0: the loader scans the gaps near the hooks
    else:gateway_hint=int(supplied_hint,0) if supplied_hint is not None else next(end for (_,end),(start,_) in zip(segments,segments[1:]) if start-end>=4096)
    if (gateway_hint<=0 and not module) or gateway_hint<0 or gateway_hint>0xfffff000 or gateway_hint%4096:raise ValueError('Gateway hint must be a 32-bit page address')
    vreports.append({'firmware':var['firmware'],'sha256':sha,'gateway_hint':hex(gateway_hint),'bindings':bindings,'module':module,'module_sha256':module_sha,
                     'hooks':[{**h,'expected':h['expected'].hex(),'trampoline':h['trampoline'].hex()} for h in hooks],
                     'c':'{"%s","%s",%s_hooks,%d,%s_bindings,%d,0x%x%s}'%(var['firmware'],sha,v,len(hooks),v,len(bindings),gateway_hint,
                                                                       f',"{module}","{module_sha}"' if module else ',0,0')})
   body+=f'static const struct ub_payload_variant {label}_variants[]={{\n'+''.join(r.pop('c')+',\n' for r in vreports)+'};\n'
   body+=f'const struct ub_payload ub_payload_{label}={{"{program}","{vreports[0]["sha256"]}",{label}_elf,sizeof({label}_elf),{label}_variants,{len(vreports)},"{label}",{int(delivery=="premain")}}};\n'
   decls.append(f'extern const struct ub_payload ub_payload_{label};')
   rep_inputs=inputs(roster(deps,K.depfile_names(p['sources'])),[*RECIPE,p['manifest'],(d/'module.json').relative_to(ROOT).as_posix()])
   read={x.split(' ')[0] for x in rep_inputs['inputs']}
   for source in sorted(set(BARRIERS)&read):
    bad=barrier_failures(label,so,source)
    if bad:raise SystemExit(f'{label}: barriers missing in the linked payload ({source}): '+'; '.join(bad))
    print(f'{label}: barriers of {source} in the linked '+', '.join(BARRIERS[source]))
   reports.append({'payload':label,'program':program,'delivery':delivery,'source_sha256':payload_source_hash,'manifest_sha256':manifest_hash,'payload_sha256':hashlib.sha256(blob).hexdigest(),
                   'flags':flags,**rep_inputs,
                   'relocation_types':sorted(relocs),
                   'undefined_imports':sorted(n for n,s in sym.items() if s['st_shndx']=='SHN_UNDEF' and n),
                   'variants':vreports})
 # Patch manifests: closed lists of code replacements, delivered by the plan.
 for mid,d,meta in modules():
  for ps in meta.get('patches',[]):
   label=f"{mid}_{ps['name']}";path=ROOT/ps['manifest'];manifest=json.loads(path.read_text());program=manifest['program']
   if manifest.get('format')!='ub820-patches-v1':raise ValueError(f'{path}: format must be ub820-patches-v1')
   if manifest.get('delivery')!='premain' or program not in CLASS_A:raise ValueError(f'{path}: patch sets are pre-main deliveries to Class A children')
   sites=manifest['sites'];names=[x['name'] for x in sites]
   if len(set(names))!=len(names) or not sites or len(sites)>64:raise ValueError(f'{path}: site names must be unique, 1..64 sites')
   # "module": the sites lie in this library of the program (an absolute
   # path; the plan names it by identity), each variant pinning its hash.
   module=manifest.get('module')
   # library roots on the player and in a firmware extract (<fw>/appfs/dtvrec/bin is FIRMS[fw])
   lib_roots={'/usr/dtvrec/lib':lambda f:f.parent/'lib','/usr/lib':lambda f:f.parents[2]/'rootfs'/'usr_root'/'lib','/lib':lambda f:f.parents[2]/'rootfs'/'lib'}
   if module is not None and (not re.fullmatch(r'(/usr/dtvrec/lib|/usr/lib|/lib)/[A-Za-z0-9_.+-]+\.so[0-9.]*',module) or 'module_sha256' not in manifest):raise ValueError(f'{path}: module must be /usr/dtvrec/lib, /usr/lib or /lib/<name>.so with module_sha256')
   variants=[{'firmware':manifest.get('firmware','1.82'),'sha256':manifest['sha256'],'module_sha256':manifest.get('module_sha256'),'addresses':{x['name']:x['target'] for x in sites}}]
   for var in manifest.get('variants',[]):
    if set(var.get('sites',{}))!=set(names):raise SystemExit(f'{path}: the {var["firmware"]} variant must give every site, and only those')
    if module is not None and 'module_sha256' not in var:raise SystemExit(f'{path}: the {var["firmware"]} variant must pin module_sha256')
    variants.append({'firmware':var['firmware'],'sha256':var['sha256'],'module_sha256':var.get('module_sha256'),'addresses':var['sites']})
   vreports=[];vc=[]
   for vi,var in enumerate(variants):
    firm=FIRMS.get(var['firmware'])
    if firm is None:raise SystemExit(f'{label}: {path} has a {var["firmware"]} variant; set UB820_FIRMWARE_DIR_185 to that firmware\'s executables')
    data,elf=elf_bytes(firm/program);sha=hashlib.sha256(data).hexdigest()
    assert sha==var['sha256'],f'{program} {var["firmware"]}: firmware hash differs from {path}'
    if vi==0 and programs.setdefault(program,sha)!=sha:raise ValueError(program+': manifests pin different hashes')
    target,where=program,program
    if module is not None:
     mdata,elf=elf_bytes(lib_roots[module.rsplit('/',1)[0]](firm)/Path(module).name);msha=hashlib.sha256(mdata).hexdigest()
     if msha!=var['module_sha256']:raise ValueError(f'{module} {var["firmware"]}: hash {msha} differs from {path}')
     target,where=module,f'{program} ({module})'
    v=f'{label}_v{vi}';srows=[]
    for i,x in enumerate(sites):
     addr=int(var['addresses'][x['name']],0);expected=bytes.fromhex(x['expected']);choices=x['choices']
     if not expected or len(expected)>32:raise ValueError(f'{path}: {x["name"]}: 1..32 bytes')
     seg=[sg for sg in elf.iter_segments() if sg['p_type']=='PT_LOAD' and sg['p_vaddr']<=addr and addr+len(expected)<=sg['p_vaddr']+sg['p_filesz']]
     if not seg or not seg[0]['p_flags']&1:raise ValueError(f'{path}: {x["name"]} {addr:#x} is not in an executable segment of {where} {var["firmware"]}')
     if readva(elf,addr,len(expected))!=expected:raise ValueError(f'{path}: {x["name"]} {addr:#x} holds {readva(elf,addr,len(expected)).hex()} in {where} {var["firmware"]}, manifest expects {x["expected"]}')
     if not choices or any(len(bytes.fromhex(c))!=len(expected) for c in choices.values()):raise ValueError(f'{path}: {x["name"]}: every choice must have the expected length')
     for (other,start,end) in claimed.get((target,var['firmware']),[]):
      if addr<end and start<addr+len(expected):raise ValueError(f'{label} patches {where} {var["firmware"]}:{addr:#x}, already claimed by {other}')
     claimed.setdefault((target,var['firmware']),[]).append((label,addr,addr+len(expected)))
     body+=cblob(f'{v}_expected_{i}',expected)
     cn=sorted(choices)
     for k,c in enumerate(cn):body+=cblob(f'{v}_choice_{i}_{k}',bytes.fromhex(choices[c]))
     body+=f'static const char *const {v}_names_{i}[]={{'+','.join(f'"{c}"' for c in cn)+'};\n'
     body+=f'static const unsigned char *const {v}_choices_{i}[]={{'+','.join(f'{v}_choice_{i}_{k}' for k in range(len(cn)))+'};\n'
     srows.append('{"%s",0x%x,%d,%s_expected_%d,%s_names_%d,%s_choices_%d,%d}'%(x['name'],addr,len(expected),v,i,v,i,v,i,len(cn)))
    body+=f'static const struct ub_patch_site {v}_sites[]={{\n'+',\n'.join(srows)+'\n};\n'
    vc.append('{"%s","%s",%s_sites,%d,%s,%s}'%(var['firmware'],sha,v,len(sites),f'"{module}"' if module else '0',f'"{var["module_sha256"]}"' if module else '0'))
    vreports.append({'firmware':var['firmware'],'sha256':sha,'module':module,'module_sha256':var.get('module_sha256'),'sites':{x['name']:var['addresses'][x['name']] for x in sites}})
   body+=f'static const struct ub_patch_variant {label}_variants[]={{\n'+',\n'.join(vc)+'\n};\n'
   body+=f'const struct ub_patch_set ub_patches_{label}={{"{label}","{program}",{label}_variants,{len(vc)}}};\n'
   decls.append(f'extern const struct ub_patch_set ub_patches_{label};')
   reports.append({'patches':label,'program':program,'manifest_sha256':hashlib.sha256(path.read_bytes()).hexdigest(),'variants':vreports})
 header=banner()+'#ifndef UB_PAYLOADS_H\n#define UB_PAYLOADS_H\n#include "platform/delivery/injector.h"\n'
 # Both menu processes use the same libctk skin layout. Never widen the accepted set on rebuild.
 for fw,pin in [('1.82','f4b0d75f37f49880c45a9bdd1be113d172c922df58d8b2e3c437abfc214fe991'),
                ('1.85','1ac31bbdde463ea755684d5f4995040ffa2e496accc3a6f6841b6005a34f25e5')]:
  if sha_file(FIRMS[fw].parent/'lib/libctk.so')!=pin:raise ValueError(f'libctk.so {fw}: unknown build')
  header+=f'#define UB_CTK_{fw.replace(".","")} "{pin}"\n'
 header+=''.join(f'#define UB_SHA256_{p.upper()} "{s}"\n' for p,s in sorted(programs.items()))
 header+='\n'.join(decls)+'\n#endif\n'
 (GEN/'payloads.h').write_text(header,newline='\n');(GEN/'payloads.c').write_text(banner()+body,newline='\n')
 build_registry()
 return reports

def main():
 helper_only='--helper' in sys.argv[1:]
 if helper_only and any((GEN/n).read_text().startswith(EXPERIMENT_BANNER) for n in ('payloads.c','payloads.h')):
  raise SystemExit('generated/payloads.* come from a build with experiments: run a full build without UB820_EXPERIMENTS first')
 if helper_only and not (GEN/'os_curl_worker.c').is_file():
      raise SystemExit('generated/os_curl_worker.c is missing: run a full build with UB820_FIRMWARE_ROOT first')
 labels(modules())
 write_build_info()
 if helper_only:bus=helper_guard(bus_flags());build_registry();reports,assets,subtext,tool=[],[],None,None;worker_report=None
 else:
  # the build id first: every payload and engage read it
  bus=stamp_bus_build_id()
  GEN.mkdir(exist_ok=True)
  # The independent producers share no file; engage links them after all finish.
  # they run at the same time, the helper after all of them
  from concurrent.futures import ThreadPoolExecutor
  with ThreadPoolExecutor(5) as pool:
   steps=[pool.submit(step) for step in (full_build,build_assets,build_subtext,build_tool,build_os_curl_worker)]
   reports,assets,subtext,tool,worker_report=[s.result() for s in steps]
 if subtext:embed_libraries(subtext)
 out,smoke,listing,linux44,engage_inputs=build_helper()
 if EXPERIMENTS_ON and helper_only:raise SystemExit('experiments live in the payloads: run a full build')
 report={'target_firmware':sorted(FIRMS),'experiments':{e:EXPERIMENTS[e] for e in EXPERIMENTS_ON},
         'mode':'helper' if helper_only else 'full','dependency_files':sorted(DEPFILES),
         'modules':[m for m,_,_ in modules()],'payloads':reports,'assets':assets,'libraries':[subtext] if subtext else [],'tool':tool,
         'opensubtitles_worker':worker_report,
         'helper_sha256':hashlib.sha256(out.read_bytes()).hexdigest(),'helper_bytes':out.stat().st_size,
         'helper_inputs':engage_inputs['inputs'],'helper_inputs_sha256':engage_inputs['inputs_sha256'],'toolchain':toolchain(),
         'linux44':linux44,'selftest':smoke,'module_listing':listing.splitlines(),'USB_written':False,'hardware_executed':False}
 # every image's digest with the build id stamp masked
 for r in report['payloads']:
  if 'payload' in r:r['payload_unstamped_sha256']=unstamped_sha256((BUILD/(r['payload']+'.so')).read_bytes(),bus)
 for r in report['assets']:r['unstamped_sha256']=unstamped_sha256((BUILD/(r['asset']+'.so')).read_bytes(),bus)
 for r in report['libraries']:r['unstamped_sha256']=unstamped_sha256((BUILD/r['file']).read_bytes(),bus)
 report['helper_unstamped_sha256']=unstamped_sha256(out.read_bytes(),bus)
 report['bus']=bus
 (BUILD/'build.json').write_text(json.dumps(report,indent=2)+'\n')
 # the boundaries with the build's evidence: dependency files, imports, dynamic tags (boundaries.py)
 r=subprocess.run([sys.executable,str(ROOT/'boundaries.py'),'--build'],capture_output=True,text=True)
 (BUILD/'boundaries.log').write_text(r.stdout+r.stderr)
 if r.returncode:raise SystemExit('boundaries.py --build failed:\n'+r.stdout+r.stderr)
 # the summary on the console: without the payloads and the input lists (both in build.json)
 brief=lambda v:{k:brief(x) for k,x in v.items() if k!='inputs'} if isinstance(v,dict) else [brief(x) for x in v] if isinstance(v,list) else v
 print(json.dumps(brief({k:v for k,v in report.items() if k not in ('payloads','helper_inputs','bus')}),indent=2))
 print('bus build id',bus['build_id'])
if __name__=='__main__':main()
