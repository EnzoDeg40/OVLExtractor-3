#!/usr/bin/env python3
"""Generate extractors/src/TxsStyleTable.inc from the game's rct3.dgf.

The `txs` symbols a mesh names (SIOpaque, SIAlphaMaskLow, SIOpaqueChrome…)
are not data in any OVL: Main.common.ovl only imports them. The game defines
every one of them in Assets/rct3.dgf, a text file of TextureStyle → Shader →
Pass / TextureStage blocks (D3D fixed-function states plus a few vertex /
pixel programs). This script reads the variant the game uses for a plain
scenery item (the last, unconditioned `Downgrade`: no `_alpha`, no
`_alphaFromParam`) of every `SI*` TextureStyle (and BillboardStandard) and writes one row per style:

    blend       SrcBlend/DestBlend of the first pass
    test, ref   AlphaTestEnable and AlphaRef (AlphaRefSI = 0xD0, …Low = 0x64)
    lit         Lighting (false = the *Unlit / *Text styles)
    spec, pow   SpecularEnable → Specular colour (0 when disabled), power
    gloss_spec  the specular is scaled by the texture alpha (SIGlossSpecular)
    env         which env stage: add (SIReflection), gloss (SIGlossReflection,
                × texture alpha), chrome (SIChrome, replaces the texture),
                chrome_mod (SIChrome × texture), glass (ShapeGlass), water
    env_map     the global bitmap the stage samples (ShinyEnvMap → the
                EnvMapShiny:tex of Main, ChromeEnvMap → EnvMapChrome:tex…)
    tex         the style samples the mesh's own texture (Chrome, Water and
                FillZ do not: their ftx is a placeholder name)
    emissive    texture × texture alpha added after lighting (SIEmissiveMask)
    caustics    an extra additive pass of the animated CausticsBitmap
    depth_only  SrcBlend=Zero DestBlend=One: writes depth, no colour (FillZ)
    two_sided   default CullMode of the style is none (*DS)

Usage:  python3 scripts/txs_table.py "$ASSETS/rct3.dgf" > extractors/src/TxsStyleTable.inc
Standard library only.
"""

import re
import sys

STAGES = {
    'ModulateTile', 'ModulateTileBias', 'ModulateAlphaTile', 'SIReflection', 'SIGlossReflection',
    'SIChrome', 'SIChromePassAlpha', 'ShapeGlass', 'ModulateAlphaAddColourTile',
}
ENV_MAPS = {'ShinyEnvMap': 'EnvMapShiny', 'ChromeEnvMap': 'EnvMapChrome', 'WaterEnvMap': 'EnvMapWater'}


def blocks(text, kind):
    out = {}
    for m in re.finditer(r'^%s\s+(\w+)\s*\(([^)]*)\)[^{]*\{' % kind, text, re.M):
        i, depth = m.end(), 1
        while depth:
            depth += (text[i] == '{') - (text[i] == '}')
            i += 1
        out.setdefault(m.group(1), (m.group(2), text[m.end():i - 1]))
    return out


def iter_blocks(text, kind):
    for m in re.finditer(r'\b%s\b[^{]*\{' % kind, text):
        i, depth = m.end(), 1
        while depth:
            depth += (text[i] == '{') - (text[i] == '}')
            i += 1
        yield m.start(), text[m.end():i - 1]


def first_pass(body):
    m = re.search(r'\bPass\b[^{]*\{', body)
    if not m:
        return ''
    i, depth = m.end(), 1
    while depth:
        depth += (body[i] == '{') - (body[i] == '}')
        i += 1
    return body[m.end():i - 1]


def strip_comments(t):
    return re.sub(r'//[^\n]*', '', t)


def main():
    text = strip_comments(open(sys.argv[1], encoding='latin-1').read().replace('\r', ''))
    globals_ = dict(re.findall(r'^global int (\w+)\s*=\s*(\w+)', text, re.M))
    shaders = blocks(text, 'Shader')
    shaders.update({k: v for k, v in blocks(text, 'Downgrade').items() if k not in shaders})
    styles = blocks(text, 'TextureStyle')
    rows = []
    for name in sorted(styles):
        if not (name.startswith('SI') or name == 'BillboardStandard'):
            continue
        params, body = styles[name]
        # Variants are tried in order; the last `Downgrade { … }` (or the last
        # call, for styles that list them bare) is the one with no condition.
        # Inside a block, the first shader is the best the hardware runs.
        dgs = [b for _, b in iter_blocks(body, 'Downgrade')]
        scope = dgs[-1] if dgs else body
        calls = re.findall(r'^\s*(\w+)\((.*)\)\s*(:.*)?$', scope, re.M)
        plain = [c for c in calls if not c[2] and c[0] not in STAGES]
        inline = None
        if plain:
            sh, args = plain[0][0], plain[0][1]
            sbody = shaders.get(sh, ('', ''))[1]
        else:   # a style that writes its shader inline (the Caustics ones)
            sh, args, sbody = '(inline)', '', body
            inline = True
        p = first_pass(sbody) or sbody
        get = lambda k, d='': (re.search(r'^\s*%s\s*=\s*([^\n]+)' % k, p, re.M) or [None, d])[1].strip()
        src, dst = get('SrcBlend', 'One'), get('DestBlend', 'Zero')
        test = get('AlphaTestEnable', 'false') == 'true'
        ref = get('AlphaRef', '0')
        ref = int(globals_.get(ref, ref), 16) if test else 0
        lit = get('Lighting', 'true') != 'false'
        spec_on = get('SpecularEnable', 'false') == 'true'
        spec_s = get('Specular', 'RGB(0,0,0)')
        power = float(get('SpecularPower', '0') or 0)
        gloss_spec = 'ModulateAlphaAddColour(Current,Specular)' in p.replace(' ', '')
        if gloss_spec:   # SIOpaqueGlossSpecular(_flic, _cull, _diffuse, _specular, …)
            cols = re.findall(r'RGBA?\([^)]*\)', args)
            spec_s = cols[-1] if cols else spec_s
            spec_on = True
        m = re.search(r'RGBA?\(\s*([\d.]+)', spec_s)
        spec = float(m.group(1)) if (spec_on and m) else 0.0
        used = re.findall(r'^\s*(\w+)\(', p, re.M)
        stages = [u for u in used if u in STAGES]
        env = ''
        if 'SIReflection' in stages: env = 'add'
        if 'SIGlossReflection' in stages: env = 'gloss'
        if 'ShapeGlass' in stages: env = 'glass'
        if 'SIChrome' in stages or 'SIChromePassAlpha' in stages:
            env = 'chrome_mod' if any(s.startswith('Modulate') for s in stages) and 'SIChromePassAlpha' not in stages else 'chrome'
        if sh == 'SimpleWater': env = 'water'
        env_map = ''
        for g, tex in ENV_MAPS.items():
            if g in body or g in args:
                env_map = tex
        if env == 'water': env_map = 'EnvCubemap'
        tex = ('_tx' in sbody or 'StandardFlic' in sbody or '_baseBitmap' in sbody) and env not in ('chrome', 'water')
        if 'SIChromePassAlpha' in stages: tex = True     # alpha of the texture, colour of the env
        emissive = 'ModulateAlphaAddColourTile' in stages
        caustics = 'CausticsBitmap' in sbody or 'CausticsBitmap' in body
        depth_only = src == 'Zero' and dst == 'One'
        two_sided = bool(re.search(r'_cull\s*=\s*none', params, re.I))
        # AlphaBlendEnable=_alphaBlend: the parameter is false for the plain
        # variant (SIOpaqueGlossSpecular, the Caustics passes write false).
        if get('AlphaBlendEnable', 'true') != 'true' and not depth_only:
            src, dst = 'One', 'Zero'
        blend = 'blend' if src == 'SrcAlpha' else 'premul' if (src, dst) == ('One', 'InvSrcAlpha') else \
                'none' if depth_only else 'opaque'
        rows.append((name, blend, test, ref, lit, spec, power, gloss_spec, env, env_map, tex, emissive,
                     caustics, depth_only, two_sided, sh))
    print('// Generated by scripts/txs_table.py from the game\'s Assets/rct3.dgf. Do not edit.')
    print('// name, blend, alpha_test, alpha_ref, lit, specular, specular_power, gloss_specular,')
    print('// env, env_map, uses_texture, emissive_mask, caustics, depth_only, two_sided   // shader')
    for r in rows:
        (name, blend, test, ref, lit, spec, power, gs, env, env_map, tex, em, ca, dz, ds, sh) = r
        b = lambda v: 'true' if v else 'false'
        envc = {'': 'None', 'add': 'Add', 'gloss': 'Gloss', 'chrome': 'Chrome', 'chrome_mod': 'ChromeModulate',
                'glass': 'Glass', 'water': 'Water'}[env]
        print('{"%s", TxsBlend::%s, %s, 0x%02X, %s, %.2ff, %.1ff, %s, TxsEnv::%s, "%s", %s, %s, %s, %s, %s},  // %s'
              % (name, {'blend': 'Alpha', 'premul': 'Premultiplied', 'none': 'DepthOnly', 'opaque': 'Opaque'}[blend],
                 b(test), ref, b(lit), spec, power, b(gs), envc, env_map, b(tex), b(em), b(ca), b(dz), b(ds), sh))


if __name__ == '__main__':
    main()
