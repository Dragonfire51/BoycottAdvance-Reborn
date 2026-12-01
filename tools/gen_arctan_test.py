import struct, math
CASES = [(0,1),(1,0),(0,-1),(-1,0),(1,1),(-1,-1),(100,1),(1,100)]

# --- emision lineal: LDR r2,lit ; (LDR r0,x; LDR r1,y; SWI 0Ah; STR r0,[r2,#4i])... ; B . ; pool
code = []                     # (word, kind, arg)  kind: 'lit' = necesita literal
def emit(w, kind=None, arg=None): code.append([w, kind, arg])

emit(0xE59F2000, 'lit', 'dst')          # LDR r2,[pc,#imm]  -> 0x03000000
for i,(x,y) in enumerate(CASES):
    emit(0xE59F0000, 'lit', ('x',i))     # LDR r0,[pc,#imm]
    emit(0xE59F1000, 'lit', ('y',i))     # LDR r1,[pc,#imm]
    emit(0xEF00000A)                     # SWI 0x0A
    emit(0xE5820000 | (4*i))             # STR r0,[r2,#4i]
emit(0xEAFFFFFE)                         # B .

pool_addr = 0x08000000 + 4*len(code)
literals = [0x03000000] + [v for xy in CASES for v in (xy[0] & 0xFFFF, xy[1] & 0xFFFF)]
lit_off = {}
for k,val in enumerate(literals):
    lit_off[('dst' if k==0 else None)] = lit_off.get(None)  # placeholder
# mapa: 'dst' -> 0 ; ('x',i)/('y',i) -> indice en literals
idx = {'dst': 0}
for i in range(len(CASES)):
    idx[('x',i)] = 1 + 2*i
    idx[('y',i)] = 2 + 2*i
words = []
for pos, (w, kind, arg) in enumerate(code):
    if kind == 'lit':
        target = pool_addr + 4*idx[arg]
        pcv = 0x08000000 + 4*pos + 8
        off = target - pcv
        assert 0 <= off <= 4095, (arg, off)
        w |= off
    words.append(w)
rom = b''.join(struct.pack('<I', w) for w in words) + b''.join(struct.pack('<I', v) for v in literals)
rom += b'\x00' * (0xC0 - len(rom))
open('arctan_test.gba','wb').write(rom)
print('ROM %d bytes, %d casos' % (len(rom), len(CASES)))
print('esperado (GBATEK: 4000h = 90 grados):')
for (x,y) in CASES:
    a = math.degrees(math.atan2(y,x)) % 360
    print('   (%6d,%6d) -> %04X  (%.1f grados)' % (x,y,int(round(a/360*65536)) & 0xFFFF, a))
