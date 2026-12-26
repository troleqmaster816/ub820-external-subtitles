#!/usr/bin/env python3
"""Bounded model of the DVD subtitle lifecycle in hosts/dvdv/dvd_life.c and dvd_decide.h.
The suite runs the nav configuration with up to three disc changes. It explores title
and menu transitions, transient states, split reads and wakes. Each navigation mutant
must violate the invariant named in EXPECTED. The separate fence configuration models
PlayStop and Terminate, but its cases are outside this suite.

L denotes the lifecycle thread and G the admitted playback generation.
  - stock transient states inside a title: the state leaves DVD_Current_TT_Info's mask 0x167ffc00 while the domain
    stays 1 (Pause pending 0x08000000, libnavi 0x2a37dd60; NextPG 0x20/0x40, 0x2a378050; stop pending 0x20000000,
    0x2a378978), then settles (Pause 0x10000000, 0x2a373840) or stops (domain 0x10, 0x2a373234). Each state change
    raises a STATE callback (dvd_nv_callback 0x2a36fc84), before or after the settlement, and callbacks coalesce;
  - L's read is two getter calls (DVD_Current_State 0x2a370120, then DVD_Current_TT_Info 0x2a3703d8) with stock steps
    between them, and one classification: TITLE(t) (domain 1 and TT success with domain 1), UNKNOWN (domain 1 and TT
    refused: the mask, or 0xa0080002 when the domain moved between the calls), MENU (domain 2, 4, 8), NONE (domain 0,
    0x10, or DVD_Current_State refused: state bit 0). Only NONE, an explicit fence or a confirmed other TITLE end G;
  - the wake is consumed at the start of a read (a wake during the read makes L read again before it sleeps); L's
    first action is a read; a refused Open waits for a wake (a stock change or a fence completion), never retries;
  - the fences are independent of notification: PlayStop's fence counter is odd from before its ending until its
    original returns; a read that overlapped a fence is discarded; the Open's admission is gated under the token
    mutex (`opening` while O1 runs; PlayStop's latch and Terminate's exit latch wait for it), so no Open is admitted
    inside a fence or after the exit latch. PlayStop and Terminate may overlap.

A violation stops that path. The model checks SERIAL, ALPHABET, STALE_ON, TRUTH, NAVI_BLOCK, TERM_WAIT, EXIT, DEADLOCK and
  FALSE_END      L ends G although stock never left G's title since G was admitted (no stop, no close, no other title;
                 a menu or a transient does not count): Pause, a chapter change or a menu must not end a playback
  ON_UNCONFIRMED L posts FW On from a read that was not TITLE(lttn) with TT success
  OPEN_IN_FENCE  an Open admitted while a PlayStop fence is open or after the exit latch
  STALE_REOPEN   an Open admitted from a read taken before a fence that completed since
NAV_GOALS requires a shown title, a title change, a menu round trip, abandonment,
a transient that preserves playback, a split read and a refused Open that waits.
The split read covers a domain change between the two stock calls.
L_O1_REFUSED keeps the defensive path for a failed admission.
PROPOSED enables the adapter's checks. Each mutant disables one rule.
CONFIG selects the relevant model and EXPECTED names the violation to detect.
"""
import os
import sys
from collections import deque
from dataclasses import dataclass, replace

MAXCH = 3
MAXGEN = 4
ENDERS = True   # configuration: 'nav' (no PlayStop / Terminate) or 'fence' (both)
NAV_GOALS = ('shown', 'title_change', 'menu_dip_keeps', 'abandoned', 'transient_keeps', 'split_read', 'refused_waits')
FENCE_GOALS = ('stop_in_o2', 'exit_clean', 'ps_after_l_ending', 'fence_discard', 'ps_tm_both', 'shown')
CONFIG = {   # each mutant runs where its rule acts
    'act-on-pre-open-snapshot': 'nav', 'getter-refusal-is-stop': 'nav', 'on-from-unknown': 'nav',
    'no-token': 'fence', 'ending-without-live-check': 'fence', 'no-external-end-reset': 'fence',
    'callback-runs-ending': 'fence', 'exit-ending-only-if-live': 'fence', 'no-exit-latch': 'fence',
    'admission-ungated': 'fence', 'fence-ignored': 'fence',
}


@dataclass(frozen=True)
class S:
    disc: str = 'N'        # stock: 'T1','T2' title (domain 1), 'M' menu domain, 'N' no playback (domain 0/0x10, closed)
    ttok: int = 1          # in a title: the state is inside TT_Info's mask (0: pause pending, next PG, stop pending)
    ch: int = 0
    cbp: int = 0
    core: int = 1
    ls: str = 'I'          # life record: I, O, A, E
    gen: int = 0
    job: str = 'none'
    fw: int = 0
    tok: str = ''          # ending token holder
    opening: int = 0       # L is inside the gated admission (O1)
    lpc: str = 'read'      # L starts by reading: read, read2, act, idle, tok, e1, e3, rel, o1, o1a, o2
    wake: int = 0
    lgen: int = 0
    lttn: int = 0
    shown: int = 0
    hid: int = 0
    r1: str = ''           # L's first getter: 'T','M','N'
    cls: str = ''          # L's classification: TITLE, UNKNOWN, MENU, NONE
    ct: int = 0            # the title of a TITLE classification
    fresh: int = 0         # the classification was made after L's last Open returned
    fg: int = 0            # the fence counter L saw at the start of its read
    otgt: int = 0
    ofg: int = 0           # the fence counter the Open's read saw
    fence: int = 0         # PlayStop's fence counter (odd while the fence is open)
    exiting: int = 0
    ps: str = ''           # '', latch, tok, e1, e3, rel, orig, done
    tm: str = ''           # '', latch, tok, e1, e3, rel, exit, gone
    ps_used: int = 0
    tm_used: int = 0
    tme1: int = 0
    gtitle: int = 0        # ghost: the title G was opened for
    left: int = 0          # ghost: stock left G's title (N or another title) since G was admitted
    kept: int = 0          # ghost: a shown G went through a transient
    nostart: int = 0       # ub_life_bootstrap could not start the controller at L's last Open (rc 3, no admission)
    nsused: int = 0


PROPOSED = dict(token=True, reread_after_open=True, live_check=True, reset_external=True, cb_publish_only=True,
                tm_from_any=True, exit_latch=True, unknown_keeps=True, on_needs_title=True, gated_admission=True,
                fence_discard=True)
MUTANTS = {
    'no-token': dict(token=False),
    'act-on-pre-open-snapshot': dict(reread_after_open=False),
    'ending-without-live-check': dict(live_check=False),
    'no-external-end-reset': dict(reset_external=False),
    'callback-runs-ending': dict(cb_publish_only=False),
    'exit-ending-only-if-live': dict(tm_from_any=False),
    'no-exit-latch': dict(exit_latch=False),
    'getter-refusal-is-stop': dict(unknown_keeps=False),
    'on-from-unknown': dict(on_needs_title=False),
    'admission-ungated': dict(gated_admission=False),
    'fence-ignored': dict(fence_discard=False),
}
EXPECTED = {   # invariant each mutant must violate
    'no-token': 'SERIAL',
    'act-on-pre-open-snapshot': 'STALE_ON',
    'ending-without-live-check': 'ALPHABET',
    'no-external-end-reset': 'TRUTH',
    'callback-runs-ending': 'NAVI_BLOCK',
    'exit-ending-only-if-live': 'EXIT',
    'no-exit-latch': 'EXIT',
    'getter-refusal-is-stop': 'FALSE_END',
    'on-from-unknown': 'ON_UNCONFIRMED',
    'admission-ungated': 'OPEN_IN_FENCE',
    'fence-ignored': 'STALE_REOPEN',
}
GOALS = ('shown', 'title_change', 'menu_dip_keeps', 'stop_in_o2', 'abandoned', 'exit_clean',
         'ps_after_l_ending', 'transient_keeps', 'split_read', 'fence_discard', 'ps_tm_both', 'refused_waits')


def live(s):
    return s.ls in ('O', 'A')


def visible(s):
    return s.ls == 'A' and s.job == 'decided' and s.fw


def tno(d):
    return int(d[1]) if d.startswith('T') else 0


def stock_set(s, disc=None, ttok=None):
    """a stock change; the ghost `left` follows G's title"""
    d = s.disc if disc is None else disc
    t = s.ttok if ttok is None else ttok
    left = s.left
    if s.gtitle and (d == 'N' or (d.startswith('T') and tno(d) != s.gtitle)):
        left = 1
    kept = s.kept
    if s.gtitle and s.shown and d.startswith('T') and tno(d) == s.gtitle and not t:
        kept = 1
    return replace(s, disc=d, ttok=t, left=left, kept=kept)


class Model:
    def __init__(self, pol):
        self.p = pol

    def e1(self, s, who, exitend=False):
        if s.ls == 'E':
            return s, 'SERIAL', ()
        if s.ls == 'I' and not exitend:
            return s, 'ALPHABET', ()
        goals = ('stop_in_o2',) if who in ('PS', 'TM') and s.lpc == 'o2' and s.job in ('posted', 'claimed') else ()
        return replace(s, ls='E', job='invalid' if s.job in ('posted', 'claimed') else s.job), None, goals

    def take(self, s, who):
        if not self.p['token']:
            return s, True
        if s.tok:
            return s, False
        return replace(s, tok=who), True

    def succ(self, s):
        out = []
        p = self.p

        def add(label, ns, viol=None, goals=()):
            out.append((label, ns, viol, goals))
        # ---- stock --------------------------------------------------------------------------------------------
        if s.ch < MAXCH and s.core and not s.tm:   # stock may change at any time before the exit (also during PS)
            for x in ('T1', 'T2', 'M', 'N'):
                if x != s.disc or (x.startswith('T') and not s.ttok):
                    if x == s.disc:
                        add(f'SETTLE_{x}', replace(stock_set(s, ttok=1), ch=s.ch + 1, cbp=1))
                    else:
                        add(f'STOCK_{x}', replace(stock_set(s, disc=x, ttok=1), ch=s.ch + 1, cbp=1))
            if s.disc.startswith('T') and s.ttok:   # pause pending / next PG / stop pending: still domain 1
                add('TRANSIENT', replace(stock_set(s, ttok=0), ch=s.ch + 1, cbp=1))
        # ---- notify callback ----------------------------------------------------------------------------------
        if s.cbp and s.core:
            if not p['cb_publish_only'] and s.tok:
                add('CB_BLOCKS', s, 'NAVI_BLOCK')
            else:
                add('CB', replace(s, cbp=0, wake=1))
        # ---- controller ---------------------------------------------------------------------------------------
        if s.ls == 'O' and s.job == 'posted':
            add('CLAIM', replace(s, job='claimed'))
        if s.ls == 'O' and s.job == 'claimed':
            add('DECIDE', replace(s, ls='A', job='decided'))
        self.l_steps(s, add)
        self.ender(s, add, 'PS')
        self.ender(s, add, 'TM')
        return out

    def l_steps(self, s, add):
        p = self.p
        if s.tm == 'gone':
            return
        if s.lpc == 'idle' and s.wake:
            add('L_WAKE', replace(s, lpc='read'))
        if s.lpc == 'read':   # the wake is consumed here: one during the read makes L read again
            r1 = 'T' if s.disc.startswith('T') else s.disc
            ns = replace(s, wake=0, r1=r1, fg=s.fence, lpc='read2' if r1 == 'T' else 'act',
                         cls='' if r1 == 'T' else ('MENU' if r1 == 'M' else 'NONE'), fresh=1)
            if p['reset_external'] and ns.lgen and not (live(ns) and ns.gen == ns.lgen):
                ns = replace(ns, lgen=0, lttn=0, shown=0, hid=0)
            add('L_READ1', ns)
        if s.lpc == 'read2':
            if s.disc.startswith('T') and s.ttok:
                add('L_READ2_TITLE', replace(s, cls='TITLE', ct=tno(s.disc), lpc='act'))
            else:
                g = ('split_read',) if not s.disc.startswith('T') else ()
                add('L_READ2_REFUSED', replace(s, cls='UNKNOWN', ct=0, lpc='act'), goals=g)
        if s.lpc == 'act':
            self.act(s, add)
        if s.lpc == 'tok':
            ns, ok = self.take(s, 'L')
            if ok:
                add('L_TOK', replace(ns, lpc='e1'))
        if s.lpc == 'e1':
            if (not p['live_check']) or (live(s) and s.gen == s.lgen):
                v = None
                if live(s) and s.gen == s.lgen and s.gtitle and not s.left:
                    v = 'FALSE_END'
                ns, v2, g = self.e1(s, 'L')
                add('L_E1', replace(ns, lpc='e3'), v or v2, g)
            else:
                add('L_SKIP', replace(s, lpc='rel'))
        if s.lpc == 'e3':
            add('L_E3', replace(s, ls='I', lpc='rel'))
        if s.lpc == 'rel':
            add('L_REL', replace(s, tok='' if s.tok == 'L' else s.tok, lgen=0, lttn=0, shown=0, hid=0, lpc='read',
                                 gtitle=0, left=0, kept=0))
        if s.lpc == 'o1':   # the gated admission check (under the token mutex)
            blocked = (s.exiting and p['exit_latch']) or (p['fence_discard'] and s.fence != s.ofg) or (s.fence % 2)
            if not p['gated_admission']:
                blocked = (s.exiting and p['exit_latch']) or (p['fence_discard'] and s.fence != s.ofg)
            if blocked:
                add('L_O1_DISCARD', replace(s, lpc='read' if s.fence % 2 == 0 else 'idle'), goals=('fence_discard',))
            else:
                add('L_O1_CHECK', replace(s, lpc='o1a', opening=1 if p['gated_admission'] else 0))
        if s.lpc == 'o1a':
            if s.ls == 'E':
                add('L_O1_REFUSED', replace(s, lpc='idle', opening=0), goals=('refused_open', 'refused_waits'))
            elif live(s):
                add('L_O1_LIVE', s, 'ALPHABET')
            else:
                v = 'OPEN_IN_FENCE' if (s.fence % 2 or s.exiting) else ('STALE_REOPEN' if s.fence != s.ofg else None)
                gone = 1 if (s.disc == 'N' or (s.disc.startswith('T') and tno(s.disc) != s.otgt)) else 0
                add('L_O1', replace(s, ls='O', gen=s.gen + 1, job='posted', fw=0, lpc='o2', opening=0,
                                    gtitle=s.otgt, left=gone, kept=0, nostart=0), v)
                if not s.nsused:   # life_record.c: no controller, rc 3 before O1; L waits for a wake
                    add('L_O1_NOCTL', replace(s, lpc='idle', opening=0, nostart=1, nsused=1), goals=('refused_waits',))
        if s.lpc == 'o2':
            ends = []
            if s.job in ('decided', 'invalid', 'abandoned'):
                ends.append(('L_O3', s, ()))
            if s.job in ('posted', 'claimed') and s.ls == 'O':
                ends.append(('L_O3_DEADLINE', replace(s, job='abandoned', ls='A'), ('abandoned',)))
            for lab, ns, g in ends:
                ns = replace(ns, lgen=ns.gen, lttn=ns.otgt, shown=0, hid=0, fresh=0, otgt=0)
                add(lab, replace(ns, lpc='read' if p['reread_after_open'] else 'act'), None, g)

    def act(self, s, add):
        p = self.p
        cls = s.cls
        if p['fence_discard'] and (s.fence != s.fg or s.fence % 2):   # the read overlapped a fence: discard
            add('L_DISCARD', replace(s, lpc='idle' if s.fence % 2 else 'read'), goals=('fence_discard',))
            return
        if s.exiting and p['exit_latch']:
            add('L_EXITING', replace(s, lpc='idle'))
            return
        if cls == 'UNKNOWN' and not p['unknown_keeps']:
            cls = 'NONE'      # mutant: a refused TT_Info read as a stop
        if cls == 'UNKNOWN' and not p['on_needs_title']:
            cls, ct = 'TITLE', s.lttn   # mutant: a refused read taken as the same title
        else:
            ct = s.ct
        if s.lgen and (cls == 'NONE' or (cls == 'TITLE' and ct != s.lttn)):
            add('L_END', replace(s, lpc='tok'), goals=('title_change',) if cls == 'TITLE' else ())
        elif s.lgen and cls == 'MENU':
            ns = replace(s, lpc='idle')
            if s.shown:
                ns = replace(ns, shown=0, hid=1, fw=0 if (live(s) and s.gen == s.lgen) else s.fw)
            add('L_HIDE', ns)
        elif s.lgen and cls == 'TITLE' and ct == s.lttn and not s.shown:
            v = None if s.fresh else 'STALE_ON'
            if s.cls != 'TITLE':
                v = v or 'ON_UNCONFIRMED'
            fw = 1 if (live(s) and s.gen == s.lgen) else s.fw
            goals = ('shown',) if fw and s.job == 'decided' else ()
            if s.hid:
                goals += ('menu_dip_keeps',)
            add('L_SHOW', replace(s, shown=1, hid=0, fw=fw, lpc='idle'), v, goals)
        elif not s.lgen and cls == 'TITLE' and s.gen < MAXGEN:
            add('L_OPEN', replace(s, lpc='o1', otgt=ct, ofg=s.fg))
        else:
            g = ('transient_keeps',) if (s.lgen and s.shown and s.kept and cls == 'TITLE' and ct == s.lttn) else ()
            add('L_IDLE', replace(s, lpc='idle'), goals=g)

    def ender(self, s, add, who):
        p = self.p
        pc = s.ps if who == 'PS' else s.tm
        used = s.ps_used if who == 'PS' else s.tm_used

        def setpc(st, v):
            return replace(st, ps=v) if who == 'PS' else replace(st, tm=v)
        if s.tm == 'gone' or not ENDERS:
            return
        if pc == '' and not used:
            if who == 'PS' and s.core:
                g = ('ps_after_l_ending',) if s.lpc in ('e1', 'e3') else ()
                g += ('ps_tm_both',) if s.tm not in ('',) else ()
                add('PS_START', setpc(replace(s, ps_used=1), 'latch'), goals=g)
            if who == 'TM':
                g = ('ps_tm_both',) if s.ps not in ('', 'done') else ()
                add('TM_START', setpc(replace(s, tm_used=1), 'latch'), goals=g)
        if pc == 'latch':   # under the token mutex: waits while L is inside the gated admission
            if s.opening and p['gated_admission']:
                pass
            elif who == 'PS':
                add('PS_LATCH', setpc(replace(s, fence=s.fence + 1), 'tok'))
            else:
                add('TM_LATCH', setpc(replace(s, exiting=1 if p['exit_latch'] else 0), 'tok'))
        if pc == 'tok':
            if who == 'TM' and s.tok == 'L' and s.lpc == 'o2':
                add('TM_WAITS_O2', s, 'TERM_WAIT')
            ns, ok = self.take(s, who)
            if ok:
                add(f'{who}_TOK', setpc(ns, 'e1'))
        if pc == 'e1':
            if live(s) or (who == 'TM' and p['tm_from_any']):
                ns, v, g = self.e1(s, who, exitend=(who == 'TM'))
                if who == 'TM':
                    ns = replace(ns, tme1=1)
                add(f'{who}_E1', setpc(ns, 'e3'), v, g)
            else:
                add(f'{who}_SKIP', setpc(s, 'rel'))
        if pc == 'e3':
            add(f'{who}_E3', setpc(replace(s, ls='I'), 'rel'))
        if pc == 'rel':
            add(f'{who}_REL', setpc(replace(s, tok='' if s.tok == who else s.tok), 'orig' if who == 'PS' else 'exit'))
        if who == 'PS' and pc == 'orig':
            # the original (Disc_Close / Player_Close / Core_Exit, dvdv 0x239c0): no playback, a callback or none;
            # on stock's error path (UOP_Stop failed, close skipped) the disc may still report its state; then the
            # fence closes and wakes L in every case (independent of any notification)
            end = dict(fence=s.fence + 1, wake=1)
            add('PS_ORIG_CB', setpc(replace(stock_set(s, disc='N', ttok=1), cbp=1 if s.disc != 'N' else s.cbp, **end), 'done'))
            add('PS_ORIG_CORE_GONE', setpc(replace(stock_set(s, disc='N', ttok=1), core=0, **end), 'done'))
            add('PS_ORIG_UNCHANGED', setpc(replace(s, **end), 'done'))
        if who == 'TM' and pc == 'exit':
            v = None if (s.tme1 and s.tok != 'TM' and s.ls == 'I') else 'EXIT'
            add('TM_EXIT', setpc(s, 'gone'), v, ('exit_clean',) if not v else ())

    def quiet(self, s):
        return (s.lpc == 'idle' and not s.wake and not (s.cbp and s.core) and s.ps in ('', 'done') and not s.tm
                and s.job not in ('posted', 'claimed') and not s.fence % 2)

    def truth(self, s):
        if s.tm == 'gone':
            return None
        if not self.quiet(s):
            return None
        d = s.disc
        if d.startswith('T') and s.ttok:
            if s.gen >= MAXGEN and not (live(s) and s.lgen == s.gen):
                return None
            if s.nostart and not live(s):
                return None   # fail closed: the controller could not start; nothing is shown
            ok = live(s) and s.gen == s.lgen and s.lttn == tno(d) and s.fw
            return None if ok else 'TRUTH'
        if d.startswith('T'):   # a transient: nothing may have been ended on it (FALSE_END covers that); no new On
            return None
        if d == 'M':
            return 'TRUTH' if visible(s) else None
        return 'TRUTH' if live(s) else None


def explore(pol):
    """Breadth-first over every interleaving within the bounds: (states, {invariant: witness}, goals reached)."""
    m = Model(pol)
    s0 = S()
    parent = {s0: None}
    q = deque([s0])
    viols, goals = {}, set()
    while q:
        s = q.popleft()
        t = m.truth(s)
        if t and t not in viols:
            viols[t] = trace(parent, s)
        succ = m.succ(s)
        if not succ and s.tm != 'gone' and not m.quiet(s) and 'DEADLOCK' not in viols:   # a quiet end of the horizon is not one
            viols['DEADLOCK'] = trace(parent, s)
        for lab, ns, v, g in succ:
            goals.update(g)
            if v:
                if v not in viols:
                    viols[v] = trace(parent, s) + [lab]
                continue
            if ns not in parent:
                parent[ns] = (s, lab)
                q.append(ns)
    return len(parent), viols, goals


def trace(parent, s):
    out = []
    while parent.get(s):
        s, lab = parent[s]
        out.append(lab)
    return list(reversed(out))


def configure(cfg, maxch=0, maxgen=3):
    global MAXCH, MAXGEN, ENDERS
    ENDERS = cfg == 'fence'
    MAXCH = maxch or (3 if cfg == 'nav' else 2)
    MAXGEN = maxgen


# ---- the suite's cases (UB820_TEST_CASE: comma-separated names, empty = all; UB820_TEST_FAILFAST) ----
def case_proposed_nav():
    """the adapter's rules (dvd_life.c, dvd_decide.h) over stock navigation, 3 disc changes: no invariant broken, every goal"""
    configure('nav')
    n, v, g = explore(PROPOSED)
    miss = [x for x in NAV_GOALS if x not in g]
    assert not v and not miss, f'{n} states, violations {sorted(v)}, goals missing {miss}: ' + '; '.join(f'{k}: {" ".join(t)}' for k, t in v.items())
    return f'{n} states, {len(NAV_GOALS)}/{len(NAV_GOALS)} goals'


def mutant_case(name):
    def run():
        configure(CONFIG.get(name) or 'nav')
        n, v, g = explore(dict(PROPOSED, **MUTANTS[name]))
        assert EXPECTED[name] in v, f'{name}: {n} states, violations {sorted(v)}, expected {EXPECTED[name]}'
        return f'{name} caught by {EXPECTED[name]} ({n} states)'
    run.__doc__ = f'the rule {name} removes is needed: {EXPECTED[name]}'
    return run


# Only navigation cases run here. The fence configuration has a separate set of goals.
CASES = {'proposed_nav': case_proposed_nav,
         **{'mutant_' + m.replace('-', '_'): mutant_case(m) for m in MUTANTS if (CONFIG.get(m) or 'nav') == 'nav'}}


def main():
    want = [c for c in os.environ.get('UB820_TEST_CASE', '').split(',') if c]
    failfast = os.environ.get('UB820_TEST_FAILFAST', '') not in ('', '0')
    unknown = [c for c in want if c not in CASES]
    if unknown:
        print(f'FAIL dvd_life_model_test: no case {unknown}')
        return 1
    bad = ran = 0
    for name, fn in CASES.items():
        if want and name not in want:
            continue
        ran += 1
        try:
            print(f'dvd_life_model_test: {name}: {fn()}')
        except AssertionError as e:
            bad += 1
            print(f'FAIL dvd_life_model_test: case {name}: {e}')
            if failfast:
                break
    if bad:
        print(f'dvd_life_model_test FAILED: {bad} of {ran} cases')
        return 1
    print(f'dvd_life_model_test passed: {ran} cases (the bounded model over the adapter\'s rules, nav configuration)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
