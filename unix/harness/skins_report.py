# Writes SKINS.txt (per skin: Manual/Shot marks kept, API gaps) and UNSUPPORTED.txt (every gap over
# all skins, most used first) into the current directory (the workspace root, next to skins_modern/).
#   python3 foo_winamp_skins/unix/harness/skins_report.py <modern_harness --batch report> [winamp_src]
# winamp_src (default winamp/Src): only read for the names of Winamp's XML attributes, to tell the
# skins' own typos (ignored by Winamp too) from attributes we lack.
import sys,re,zipfile,collections,os,glob
wa_src=sys.argv[2] if len(sys.argv)>2 else 'winamp/Src'
wa_attrs=set()
for d in ('Wasabi','Plugins/General/gen_ff'):
    for f in glob.glob(os.path.join(wa_src,d,'**','*.cpp'),recursive=True):
        for m in re.finditer(r'\{\s*[A-Z_0-9]+\s*,\s*L"([A-Za-z_0-9]+)"',open(f,encoding='latin1').read()):
            wa_attrs.add(m.group(1).lower())
# element definitions (<bitmap>, <truetypefont>, ...) are read by name in skin/skinelem.cpp
elem_tags={'bitmap','bitmapfont','truetypefont','color','cursor','elementalias'}
elem_attrs=set()
f=os.path.join(wa_src,'Wasabi','api','skin','skinelem.cpp')
if os.path.exists(f): elem_attrs={m.lower() for m in re.findall(r'L"([A-Za-z_]+)"',open(f,encoding='latin1').read())}
# attributes only one class reads (its own XML param table), so on other tags Winamp ignores them
one_class={'alphabackground':{'layout'},  # Wasabi/api/wndmgr/layout.cpp
           # xuirect.cpp (its SkinColor's group), sa.cpp, xuigradientwnd.cpp; elements: skinelem.cpp's <bitmap> and <color>
           'gammagroup':{'rect','vis','gradient','bitmap','color'}}
# tags whose whole XML param table is known: their own plus GuiObject's (anything else is ignored there)
def table(*files):
    s=set()
    for p in files:
        p=os.path.join(wa_src,p) if p.startswith('Plugins') else os.path.join(wa_src,'Wasabi',p)
        if os.path.exists(p): s|={m.lower() for m in re.findall(r'\{\s*[A-Z_0-9]+\s*,\s*L"([A-Za-z_0-9]+)"',open(p,encoding='latin1').read())}
    return s
_tgb=os.path.join(wa_src,'Wasabi','api/skin/widgets/tgbutton.cpp')
nstates_own={m.lower() for m in re.findall(r'\{\s*NSTATESTGBUTTON_[A-Z_0-9]+\s*,\s*L"([A-Za-z_0-9]+)"',open(_tgb,encoding='latin1').read())} if os.path.exists(_tgb) else set()
closed={'edit':table('api/skin/widgets/edit.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'eqvis':table('api/skin/widgets/seqvis.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        # Group's own table and GuiObject's (others reach only the group's scripts: onSetXuiParam, as ours)
        'group':table('api/skin/widgets/group.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        # ScriptList's, ListWnd's (its ScrlBkgWnd and LabelWnd read none) and GuiObject's
        'list':table('api/skin/widgets/xuilist.cpp','api/wnd/wndclass/listwnd.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        # Button's (ButtonWnd reads none) and GuiObject's; ToggleButton's own on top
        'button':table('api/skin/widgets/button.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        # tgbutton.cpp also holds NStatesButton's own table (NSTATESTGBUTTON_*: nstates, autoElements, cfgVals): not
        # ToggleButton's
        'togglebutton':table('api/skin/widgets/tgbutton.cpp','api/skin/widgets/button.cpp','api/wnd/wndclass/guiobjwnd.cpp')-nstates_own,
        'nstatesbutton':table('api/skin/widgets/tgbutton.cpp','api/skin/widgets/button.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'text':table('api/skin/widgets/text.cpp','api/skin/widgets/textbase.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'layer':table('api/skin/widgets/layer.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'animatedlayer':table('api/skin/widgets/animlayer.cpp','api/skin/widgets/layer.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'albumart':table('Plugins/General/gen_ff/AlbumArt.cpp','api/skin/widgets/layer.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        # Layout is a Group (the rest reaches the layout's scripts, as ours)
        'layout':table('api/wndmgr/layout.cpp','api/skin/widgets/group.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'slider':table('api/skin/widgets/pslider.cpp','api/wnd/wndclass/slider.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'vis':table('api/skin/widgets/sa.cpp','api/wnd/wndclass/qpaintwnd.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'componentbucket':table('api/skin/widgets/compbuck2.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'gradient':table('api/skin/widgets/xuigradientwnd.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'rect':table('api/skin/widgets/xuirect.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'grid':table('api/skin/widgets/xuigrid.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'progressgrid':table('api/skin/widgets/xuiprogressgrid.cpp','api/skin/widgets/xuigrid.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'colorthemes:list':table('api/skin/widgets/xuithemeslist.cpp','api/wnd/wndclass/listwnd.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        # ScriptFrame's (FrameWnd reads none) and GuiObject's: jump= isn't one (old Wasabi, Bento's frames)
        'wasabi:frame':table('api/skin/widgets/xuiframe.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'wasabi:checkbox':table('api/skin/widgets/xuicheckbox.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        # an EmbeddedXuiObject: what it doesn't take goes to its Wasabi:Text dropdownlist.text (a notifier's default=)
        'wasabi:dropdownlist':table('api/skin/widgets/xuidropdownlist.cpp','api/skin/widgets/dropdownlist.cpp','api/wnd/wndclass/guiobjwnd.cpp',
                                    'api/skin/widgets/group.cpp','api/skin/widgets/text.cpp','api/skin/widgets/textbase.cpp'),
        'wasabi:combobox':table('api/skin/widgets/xuicombobox.cpp','api/skin/widgets/combobox.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'wasabi:historyeditbox':table('api/skin/widgets/xuihistoryedit.cpp','api/skin/widgets/historyeditbox.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'wasabi:tabsheet':table('api/skin/widgets/xuitabsheet.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'wasabi:titlebox':table('api/skin/widgets/xuititlebox.cpp','api/skin/widgets/titlebox.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        # Winamp's XML-made ones (freeform/xml/wasabi/xml/xui): the group's params, the rest to its embed_xui object
        'wasabi:hslider':table('api/skin/widgets/group.cpp','api/skin/widgets/pslider.cpp','api/wnd/wndclass/slider.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'wasabi:vslider':table('api/skin/widgets/group.cpp','api/skin/widgets/pslider.cpp','api/wnd/wndclass/slider.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'wasabi:titlebar':table('api/skin/widgets/group.cpp','api/skin/widgets/text.cpp','api/skin/widgets/textbase.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'wasabi:text':table('api/skin/widgets/group.cpp','api/skin/widgets/text.cpp','api/skin/widgets/textbase.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        'wasabi:button':table('api/skin/widgets/group.cpp','api/skin/widgets/button.cpp','api/wnd/wndclass/guiobjwnd.cpp'),
        # skin/skinelem.cpp: Font::installBitmapFont's arguments
        'bitmapfont':{'id','file','charwidth','charheight','hspacing','vspacing','allowmapping'}}
# XUI tags Winamp itself defines: C++ (XuiObjectStr) and its own XML (freeform/xml, xuitag=); a tag with a
# prefix it doesn't define is the skin's own group (xuitag=), which gets the params as ours does
winamp_xui=set()
for d in ('Wasabi','Plugins/General/gen_ff'):
    for f in glob.glob(os.path.join(wa_src,d,'**','*.cpp'),recursive=True)+glob.glob(os.path.join(wa_src,d,'**','*.h'),recursive=True):
        winamp_xui|={m.lower() for m in re.findall(r'XuiObjectStr\[\]\s*=\s*L"([^"]+)"',open(f,encoding='latin1').read())}
for f in glob.glob(os.path.join(wa_src,'resources','data','freeform','**','*.xml'),recursive=True):
    winamp_xui|={m.lower() for m in re.findall(r'xuitag="([^"]+)"',open(f,encoding='latin1').read(),re.I)}
# Gaps Winamp 5 has no effect for either (gen_ff, Wasabi as built for it: Plugins/General/gen_ff/wasabicfg.h):
# listed as "inert" with the reason, not counted in SKINS.txt
def inert(kind,item):
    i=item.lower()
    if kind=='object':
        if i in ('<querydrag>','<queryline>','<queryresults>','<filterlist>'): return 'a media library database widget, not built into Winamp 5 (no WASABI_COMPILE_METADB)'
        if i=='<svc>': return 'SvcWnd, not built into Winamp 5'
        if i=='<winamp:browser>': return "no such tag in Winamp (its browser is <browser>)"
        if i=='<layoutstatu>': return 'no such tag in Winamp (LayoutStatus misspelt)'
        if i.startswith('<_'): return 'no such XUI object in Winamp (a tag turned off with a leading underscore)'
        if re.match(r'<(sc|centro|classicpro2):',i) or i in ('<modernsongticker>','<medialibrary:addmusic>','<shoutcast:add>'): return "a plug-in's object, not Winamp's"
    elif kind=='method':
        if i=='wac.sendcommand': return 'a dummy in Winamp 5 (wacobj.cpp)'
        if i=='system.getwac': return 'null in Winamp 5 (no WASABI_COMPILE_COMPONENTS)'
        if i=='system.setmenutransparency': return 'Winamp 3 only (WA3COMPATIBILITY)'
    elif kind=='script':
        if i.endswith("(winamp's too)"): return 'the skin\'s scripts call objects it lacks; Winamp\'s are null as well'
    elif kind=='noop':
        if i in ('slider.lock','slider.unlock'): return 'empty in Winamp (PSliderWnd::lock)'
    elif kind=='event':
        if i=='system.oncurrenttrackrated': return 'in std.mi, but Winamp neither exports nor fires it'
        if i=='system.onquit': return 'nothing in Winamp 5 calls SystemObject::onQuit: never fired'
        if i=='queryList.onresetquery'.lower(): return 'no QueryList in Winamp 5'
        if i.endswith('.init'): return 'a method, never fired as an event'
    elif kind in ('config','value'):
        if i=='playlist;repeat': return 'no Winamp item is named "playlist" (gen_ff\'s is "Playlist Editor")'
        if re.search(r'\{(b66f7ce8|149aef68)-',i): return 'no such Winamp config item'
        if kind=='config': return None
        if re.search(r'\.action=mute$',i): return 'commented out in gen_ff (wa2coreactions.cpp)'
        if re.search(r'button\.action=volume$',i): return 'a slider action: buttons do nothing with it'
        if i.endswith('.action=doublesize'): return 'Winamp 3 only (WA3COMPATIBILITY)'
        if re.search(r'\.param=menu:',i): return 'gen_ff\'s menu action opens only "presets"'
        if re.search(r'\.param=toggle:(guid:)?eq$',i): return 'no "eq" container: Winamp toggles nothing either (SkinParser::toggleContainer)'
        if re.search(r'\.param=toggle:(guid:)?\{(6a17d510|5daadb6f)-',i): return 'no Winamp window has this GUID'
        # guid:<name> of no Winamp alias (nsGUID::fromCharW: INVALID_GUID) and no container of that id: the engine
        # reports only those (Engine::note_toggle_gaps); audio_style_by_baal_dev's guid:Equalizer
        if re.search(r'\.param=toggle:guid:[^{]',i): return 'not a GUID (nsGUID::fromCharW) nor a container id: Winamp toggles nothing either'
        m=re.match(r'songticker\.ticker=(.*)$',i)
        if m and m.group(1) not in ('bounce','scroll','off'): return 'Winamp knows bounce, scroll, off'
        for a,ok in (('bandwidth',('wide','thin')),('coloring',('fire','normal','line')),('oscstyle',('dots','solid','lines'))):
            m=re.match(r'vis\.'+a+r'=(.*)$',i)
            if m and m.group(1) not in ok: return 'Winamp knows '+', '.join(ok)
        if i.startswith('vis.setmode='): return "no such attribute in Winamp (it's mode=)"
        if re.match(r'text\.v?align=',i): return "Winamp doesn't handle this value either (SkinParser::getAlign)"
        if re.search(r'\.sysregion=(3|4)$',i): return 'no such region operation in Winamp'
    return None
def typo(item):
    # tag.attr[=value]: a plain tag's attribute Winamp doesn't know either (wasabi:* objects come from
    # Winamp's XML and scripts, which take more)
    tag,_,rest=item.partition('.')
    owner=one_class.get(rest.split('=')[0])
    # ColorThemes:List (ListWnd's and its own NOHSCROLL) and Wasabi:Button (wasabi.button.group: GuiObject's, then the
    # embedded <button>'s) read no gammagroup either
    if owner and (':' not in tag or tag in ('colorthemes:list','wasabi:button')): return tag not in owner
    if tag in closed and closed[tag]: return rest.split('=')[0] not in closed[tag]
    if ':' in tag and winamp_xui and tag not in winamp_xui: return True
    known=elem_attrs if tag in elem_tags else wa_attrs
    return bool(wa_attrs) and ':' not in tag and rest.split('=')[0] not in known
def split_entry(e):
    # a report line as (kind, item), the kinds of UNSUPPORTED.txt
    m=re.match(r'param (unknown|value|ignored|config): (.*)$',e)
    if m: return ('typo' if m.group(1)=='unknown' and typo(m.group(2)) else m.group(1),m.group(2))
    for p,k in (('ignored: ','ignored'),('warn: unsupported object ','object'),('not implemented: ','method'),('no-op: ','noop'),
                ('event not fired: ','event'),('plugin: ','plugin'),('feature: ','feature')):
        if e.startswith(p): return (k,e[len(p):])
    # the engine marks the nulls Winamp gives too ("(Winamp's too)"): a lookup that finds nothing, an unset variable
    if 'called on a null object' in e: return ('script','script errors'+(" (Winamp's too)" if "(Winamp's too)" in e else ''))
    return None
def inert_entry(e):
    ki=split_entry(e)
    return ki is not None and inert(*ki) is not None
skins={};cur=None
for l in open(sys.argv[1],encoding='utf-8',errors='replace'):
    m=re.match(r'^(\S.*?\.wal): (shown=|FAILED)',l,re.I)
    if m:
        cur=m.group(1); skins[cur]=[]
        if m.group(2)=='FAILED': skins[cur].append('load failed')
        continue
    if cur and l.startswith('  '): skins[cur].append(l.strip())
# objects drawn as empty placeholders (albumart: no longer, it hosts the Album Art element)
stubs={'tree':'tree','mouseredir':'mouseredir'}  # Wasabi:Frame and GroupXFade are implemented
rx={k:re.compile(r'<\s*(?:'+v+r')[\s/>]',re.I) for k,v in stubs.items()}
# keep the Manual/Shot marks of an existing SKINS.txt (columns located by its header line)
manual=set();shot=set()
try:
    lines=open('SKINS.txt',encoding='utf-8').read().splitlines()
    hi=next(i for i,l in enumerate(lines) if l.startswith('Skin ') and 'Manual' in l)
    cm=lines[hi].index('Manual');cs=lines[hi].index('Shot')
    for l in lines[hi+2:]:
        n=l[:cm].rstrip()
        if l[cm:cm+3]=='yes': manual.add(n)
        if l[cs:cs+3]=='yes': shot.add(n)
except (FileNotFoundError,StopIteration,ValueError): pass
rows=[]
for s in sorted(skins,key=str.lower):
    items=[];seen=set()
    def add(x):
        if x not in seen: seen.add(x); items.append(x)
    for e in skins[s]:
        if inert_entry(e): continue
        if e.startswith('warn: unsupported object'): add(e[len('warn: unsupported object '):])
        elif e.startswith('not implemented: '): add(e[len('not implemented: '):])
        elif 'called on a null object' in e: add('script errors')
        elif 'unsupported MAKI version' in e: add('old MAKI')
        elif e=='load failed': add('load failed')
        elif e.startswith('param unknown: ') and not typo(e[len('param unknown: '):]): add(e[len('param unknown: '):])
        elif e.startswith('param value: '): add(e[len('param value: '):])
        elif e.startswith('param config: '): add('config '+e[len('param config: '):])
        elif e.startswith('no-op: '): add(e[len('no-op: '):]+' (no-op)')
        elif e.startswith('event not fired: '): add(e[len('event not fired: '):]+' (event)')
        elif e.startswith('plugin: '): add(e[len('plugin: '):]+' plugin')
        elif e.startswith('feature: '): add(e[len('feature: '):])
    try:
        z=zipfile.ZipFile('skins_modern/'+s);found=set()
        for n in z.namelist():
            if n.lower().endswith('.xml'):
                t=re.sub(r'<!--.*?-->','',z.read(n).decode('latin1'),flags=re.S)  # commented-out tags aren't used
                for k,r in rx.items():
                    if r.search(t): found.add(k)
        for k in stubs:
            if k in found: add(k+' (stub)')
    except Exception: pass
    rows.append((s[:-4],', '.join(items) or 'ok'))
w=max(len(r[0]) for r in rows)
ok=sum(1 for r in rows if r[1]=='ok')
hdr=["Modern skin status","",
f"All {len(rows)} sample skins from skins_modern/, checked with modern_harness --batch",
"and a scan of their XML.",
f"{ok} have API ok.","",
"Manual   clicked through in foobar2000 (yes/blank)",
"Shot     compared with Winamp captures: winamp_capture, then",
"         modern_harness --compare (see foo_winamp_skins/BUILD.md) (yes/blank)",
"API      ok, or what the skin uses that isn't implemented:",
"           <tag>          unsupported XML object",
"           Class.method   script function not implemented",
"           Class.method (no-op)  script function accepted but does nothing (or a made-up value)",
"           Class.onX (event)     script event the skin handles that we never fire",
"           config {guid};name    Winamp config item a script reads/sets (kept, not applied)",
"           name (stub)    object accepted but drawn as an empty placeholder",
"           script errors  the skin's scripts call methods on null objects of ours (an object or",
"                          function we lack; those Winamp's are null too aren't listed)",
"           old MAKI       a script in a MAKI version we can't run",
"           tag.attribute  XML attribute not implemented",
"           tag.attr=value attribute value not handled",
"         UNSUPPORTED.txt lists all of these by how many skins use them.",
"         Declined and not listed: crossfading (foobar2000 has none);",
"         the web browser's script API (Browser.*, System.navigateUrlBrowser...: shown as its",
"         address only). Neither are skin typos and what Winamp 5 does nothing with either",
"         (UNSUPPORTED.txt: typo, inert).","",
f"{'Skin':<{w}}  Manual  Shot  API",
f"{'-'*w}  ------  ----  ---"]
out=hdr+[f"{n:<{w}}  {'yes' if n in manual else '':<6}  {'yes' if n in shot else '':<4}  {a}" for n,a in rows]
open('SKINS.txt','w',newline='\r\n').write('\n'.join(out)+'\n')
print(len(rows),ok)

# UNSUPPORTED.txt: each gap with the number of skins using it.
kinds=collections.OrderedDict([('unknown','attribute'),('value','value'),('ignored','ignored')])
use=collections.defaultdict(set)
for s,es in skins.items():
    for e in es:
        ki=split_entry(e)
        if not ki: continue
        why=inert(*ki)
        use[('inert',ki[1]+' ('+why+')') if why else ki].add(s)
labels={'feature':'feature','plugin':'plugin','object':'object','method':'method','noop':'no-op','event':'event','config':'config','unknown':'attribute','value':'value','ignored':'ignored','inert':'inert','typo':'typo','script':'script'}
last={'ignored':1,'inert':2,'typo':3}
items=sorted(use.items(),key=lambda kv:(last.get(kv[0][0],0),-len(kv[1]),kv[0][1].lower()))
u=["Unsupported in modern skins","",
f"From modern_harness --batch over the {len(skins)} skins in skins_modern/ (regenerate with",
"foo_winamp_skins/unix/harness/skins_report.py). Most used first; ignored, inert ones and typos last.","",
"feature    Winamp feature the skin offers that we don't",
"plugin     Winamp plugin whose skin part (XML, scripts) the skin loads from the plugin's folder",
"object     XML object not supported",
"method     script function not implemented",
"no-op      script function accepted but does nothing (or returns a made-up value)",
"script     the skin's scripts call methods on null objects of ours (from an object or function we lack)",
"event      script event the skin handles that we never fire (by name; scripts may still call it)",
"config     Winamp config item a script reads or sets ({guid};name): kept for the skin, not applied",
"attribute  XML attribute not implemented (set in XML or by setXmlParam)",
"value      attribute known, this value not handled (cfgattrib=: the control stays as it is)",
"ignored    attribute, script function or event skipped by decision (reason in parentheses)",
"inert      Winamp 5 does nothing with it either (reason in parentheses; not counted in SKINS.txt)",
"typo       attribute Winamp doesn't know either (a skin's mistake; not counted in SKINS.txt): Wasabi",
"           ignores it (XmlObjectI::setXmlParam); a group or layout hands it to its scripts'",
"           onSetXuiParam, as we do","",
"Declined (not listed here or in SKINS.txt): crossfading - foobar2000 has none, the controls stay",
"as they are (declined_feature in src/modern/engine.cpp); the web browser's script API - Browser.*, System.navigateUrlBrowser,",
"popMainBrowser, getMainBrowser: the browser is shown as its address only (declined_script).","",
"Not per skin (every skin with TrueType text; the batch can't see it):",
"  font renderer  Skins older than format 1.3 get FreeType as in Winamp; right-to-left runs",
"                 (Winamp reverses them) are drawn left to right. Format 1.3+ skins get GDI as",
"                 Winamp's Win32 TextOut renderer (ClearType when Windows uses it, as there).",
"                 Winamp's font options (renderer, character mapping, font mapper) aren't offered.","",
"Not copied (a Winamp bug; the batch can't see it):",
"  time width     A time Text without w is as wide as its text. Winamp's leaves out the minutes'",
"                 last character (Text::getPreferences copies them with a count that holds the",
"                 terminator), so a centred time starts left of its box and is cut off at its edges.",
"  songartist,    Shown from the track's tags. Winamp 5 leaves these Texts empty: only Wasabi's",
"  songalbum      metadb fills them, and its modern skin plug-in (gen_ff) is built without one.","",
"Skins  Kind       Item",
"-----  ---------  ----"]
u+=[f"{len(v):>5}  {labels[k]:<9}  {i}" for (k,i),v in items]
open('UNSUPPORTED.txt','w',newline='\r\n').write('\n'.join(u)+'\n')
print(len(items),'gaps')
