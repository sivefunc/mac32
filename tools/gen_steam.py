#!/usr/bin/env python3
"""Generate src/steam_ifaces.c: per Steam interface version, the methods in
vtable order with mac32 signature strings (see thunks.c), from steam_api.json.

Arg codes:  o this, B bool, i/u 32-bit, l 64-bit (incl. CSteamID), f, d,
            p pointer passed through, F function pointer (passed as NULL),
            X not bridged.
Return:     v b i u l f d, S const char*, I interface (by version string), X."""
import json
import re
import sys
from pathlib import Path

# newest first; ISteamClient has no version string in the JSON: the SDK's own
files = [('third_party/steam_api_1.65.json', 'SteamClient021'),
         ('third_party/steam_api_1.55.json', 'SteamClient020'),
         ('third_party/steam_api_1.53.json', 'SteamClient020')]
ifaces = {}          # version -> (classname, methods)
typedefs, enums, structs = {}, set(), {}
for f, client in files:
    d = json.loads(Path(f).read_text())
    for t in d['typedefs']: typedefs.setdefault(t['typedef'], t['type'])
    for e in d['enums']: enums.add(e['enumname'])
    for i in d['interfaces']:
        for e in i.get('enums', []): enums.add(e['enumname']); enums.add(i['classname'] + '::' + e['enumname'])
    for s in d['structs'] + d['callback_structs']:
        structs[s['struct']] = s
    for i in d['interfaces']:
        v = i.get('version_string') or (client if i['classname'] == 'ISteamClient' else None)
        if v and v not in ifaces: ifaces[v] = (i['classname'], i['methods'])

INT = {'int', 'signed char', 'short', 'char', 'intptr_t', 'int32', 'int16', 'int8'}
UINT = {'unsigned int', 'unsigned char', 'unsigned short', 'uint32', 'uint16', 'uint8'}
I64 = {'long long', 'unsigned long long', 'CSteamID', 'CGameID', 'int64', 'uint64'}
# typedefs that are pointer-sized on the 64-bit side but 32-bit in the guest
PTRSIZED = {'intp', 'uintp'}

def base(t):
    t = t.replace('const ', '').strip()
    seen = 0
    while t in typedefs and seen < 10 and t not in PTRSIZED:
        t = typedefs[t].replace('const ', '').strip(); seen += 1
    return t

def struct_has_pointer(name, depth=0):
    s = structs.get(name)
    if not s or depth > 4: return False
    for f in s.get('fields', []):
        ft = f['fieldtype']
        if '*' in ft: return True
        b = base(ft)
        if b in structs and struct_has_pointer(b, depth + 1): return True
    return False

def arg_code(t):
    raw = t.strip()
    if re.fullmatch(r'(const )?char \*\*', raw): return 'Q'      # out: pointer to a string Steam owns
    if raw.count('*') + raw.count('&') >= 2 or '[' in raw: return 'X'
    if '*' in raw or '&' in raw:
        pointee = base(raw.replace('*', '').replace('&', '').strip())
        if pointee.startswith('ISteam'): return 'X'          # guest C++ objects (response interfaces)
        if pointee in structs and struct_has_pointer(pointee): return 'X'
        return 'p'
    b = base(raw)
    if b == 'void *' and raw != b: return 'o'                # opaque handle (HServerListRequest): mapped
    if b.startswith(('Fn', 'F')) and (b.startswith(('Fn', 'FSteam'))) or b.endswith(('Hook_t', 'CallbackPointer')):
        return 'F'
    if b == 'bool': return 'B'
    if b in INT or b in PTRSIZED: return 'i'
    if b in UINT: return 'u'
    if b in I64: return 'l'
    if b == 'float': return 'f'
    if b == 'double': return 'd'
    if b in enums or b.split('::')[-1] in enums or b.startswith('E'): return 'i'
    return 'X'

def ret_code(t):
    raw = t.strip()
    if raw == 'void': return 'v'
    if '*' in raw:
        if 'char' in raw and raw.count('*') == 1: return 'S'
        if raw.replace('*', '').strip().startswith('ISteam') or raw.strip() == 'void *': return 'I'
        return 'X'
    c = arg_code(raw)
    return {'B': 'b', 'F': 'X'}.get(c, c)


# Private (STEAM_PRIVATE_API) vtable slots the JSON leaves out, by exact
# interface version and slot. Everything else is placed at runtime by probing
# the game's own libsteam_api flat wrappers (steam.c).
PRIVATE = {
    'SteamClient020': {20: ('RunFrame', 'v:o', 0), 25: ('DEPRECATED_GetISteamUnifiedMessages', 'I:oiip', 3),
                       32: ('DEPRECATED_Set_SteamAPI_CPostAPIResultInProcess', 'v:oF', 0),
                       33: ('DEPRECATED_Remove_SteamAPI_CPostAPIResultInProcess', 'v:oF', 0),
                       34: ('Set_SteamAPI_CCheckCallbackRegisteredInProcess', 'v:oF', 0),
                       41: ('DestroyAllInterfaces', 'v:o', 0)},
    # 021 (SDK 1.58+) dropped GameSearch/AppList/MusicRemote from the public list;
    # slots measured from Portal's 2024 libsteam_api
    'SteamClient021': {19: ('DEPRECATED_GetISteamGameSearch', 'I:oiip', 3), 20: ('RunFrame', 'v:o', 0),
                       30: ('DEPRECATED_Set_SteamAPI_CPostAPIResultInProcess', 'v:oF', 0),
                       31: ('DEPRECATED_Remove_SteamAPI_CPostAPIResultInProcess', 'v:oF', 0),
                       32: ('Set_SteamAPI_CCheckCallbackRegisteredInProcess', 'v:oF', 0),
                       39: ('DestroyAllInterfaces', 'v:o', 0)},
    'SteamUtils010': {7: ('GetCSERIPPort', 'b:opp', 0), 14: ('RunFrame', 'v:o', 0)},
    'SteamGameServer014': {0: ('InitGameServer', 'b:ouuuuup', 0)},
    'SteamGameServer015': {0: ('InitGameServer', 'b:ouuuuup', 0)},
}

out = ['// Generated by tools/gen_steam.py from third_party/steam_api_*.json. Do not edit.',
       '#include "steam.h"', '']
names = []
for v, (cls, methods) in sorted(ifaces.items()):
    sym = re.sub(r'\W', '_', v)
    rows = []
    for m in methods:
        args = ''.join(arg_code(p['paramtype']) for p in m['params'])
        ver = next((j for j, p in enumerate(m['params']) if p['paramname'] in ('pchVersion', 'version')), -1)
        rows.append(f'\t{{ "{m["methodname"]}", "{m["methodname_flat"]}", "{ret_code(m["returntype"])}:o{args}", {ver + 1 if ver >= 0 else 0}, -1 }},')
    for idx, (name, sig, ver) in sorted(PRIVATE.get(v, {}).items()):
        rows.append(f'\t{{ "{name}", NULL, "{sig}", {ver}, {idx} }},')
    out.append(f'static const struct smethod m_{sym}[] = {{\n' + '\n'.join(rows) + '\n};')
    names.append(f'\t{{ "{cls}", "{v}", {len(rows)}, m_{sym}, 0 }},')
# interfaces not in the JSON, from the public Steamworks headers (fixed layouts)
out.append('''static const struct smethod m_SteamGameCoordinator001[] = {
	{ "SendMessage", NULL, "i:oupu", 0, 0 },
	{ "IsMessageAvailable", NULL, "b:op", 0, 1 },
	{ "RetrieveMessage", NULL, "i:oppup", 0, 2 },
};
static const struct smethod m_SteamGameStats001[] = {
	{ "GetNewSession", NULL, "l:oiiiu", 0, 0 },
	{ "EndSession", NULL, "l:olui", 0, 1 },
	{ "AddSessionAttributeInt", NULL, "i:olpi", 0, 2 },
	{ "AddSessionAttributeString", NULL, "i:olpp", 0, 3 },
	{ "AddSessionAttributeFloat", NULL, "i:olpf", 0, 4 },
	{ "AddNewRow", NULL, "i:oplp", 0, 5 },
	{ "CommitRow", NULL, "i:ol", 0, 6 },
	{ "CommitOutstandingRows", NULL, "i:ol", 0, 7 },
	{ "AddRowAttributeInt", NULL, "i:olpi", 0, 8 },
	{ "AddRowAtributeString", NULL, "i:olpp", 0, 9 },
	{ "AddRowAttributeFloat", NULL, "i:olpf", 0, 10 },
	{ "AddSessionAttributeInt64", NULL, "i:olpl", 0, 11 },
	{ "AddRowAttributeInt64", NULL, "i:olpl", 0, 12 },
};''')
names.append('\t{ "ISteamGameCoordinator", "SteamGameCoordinator001", 3, m_SteamGameCoordinator001, 0 },')
names.append('\t{ "ISteamGameStats", "SteamGameStats001", 13, m_SteamGameStats001, 0 },')
out.append('const struct siface steam_ifaces[] = {\n' + '\n'.join(names) + '\n\t{ NULL, NULL, 0, NULL, 0 }\n};')
Path('src/steam_ifaces.c').write_text('\n'.join(out) + '\n')
print(f'{len(names)} interfaces written', file=sys.stderr)
