"""Bake the owned shotgun's first-person reload phases, weapon and skinned hands.

Writes weapons/shotgun_reload_<phase>_<sample>.png and weapons/reload.json.
The installer calls this after its ordinary viewmodel bake. HCE_GBA_BAKED_OUT
can stage the output under an ignored project directory without source writes.
"""
import hashlib,json,struct,sys
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools/bake'))
import bake_viewmodels as bv
import fp_hands,halo,pixel
from common import weapon_cache,weapon_fp,out_path

PHASES=(('enter','first-person enter'),('loop','first-person reload-empty'),
        ('exit_empty','first-person exit-empty'),('exit_full','first-person exit-full'))

def source_bindings(cache,weapon,graph):
    names=cache.clip_names(graph)
    rows=cache.block(graph.address+cache.fields('ModelAnimations')['first person weapons'],
        'ModelAnimationsAnimationGraphFirstPersonWeaponAnimations',8)
    if not rows:raise ValueError('Missing source first-person animation type table')
    entries=cache.block(rows[0]+cache.fields('ModelAnimationsAnimationGraphFirstPersonWeaponAnimations')['animations'],
        'ModelAnimationsFirstPersonWeapon',32)
    bindings={}
    for (phase,expected),slot in zip(PHASES,(23,7,24,25)):
        index=struct.unpack('<h',cache.read(entries[slot],2))[0]
        if not 0<=index<len(names) or names[index]!=expected:
            raise ValueError('Shotgun source animation type binding changed: '+phase)
        bindings[phase]=dict(type_slot=slot,animation_index=index,clip=names[index])
    mags=cache.block(weapon.address+cache.fields('Weapon')['magazines'],'WeaponMagazine',2)
    if len(mags)!=1:raise ValueError('Expected one source shotgun magazine')
    fields=cache.fields('WeaponMagazine');at=mags[0]
    magazine=dict(reload_seconds=struct.unpack('<f',cache.read(at+fields['reload time'],4))[0],
        rounds_reloaded=struct.unpack('<h',cache.read(at+fields['rounds reloaded'],2))[0],
        rounds_loaded_maximum=struct.unpack('<h',cache.read(at+fields['rounds loaded maximum'],2))[0])
    if magazine['rounds_reloaded']!=1:raise ValueError('Shotgun source no longer reloads one shell')
    return bindings,magazine

def main():
    cache=weapon_cache('shotgun');weapon,model,graph=weapon_fp(cache,'shotgun')
    bindings,magazine=source_bindings(cache,weapon,graph)
    parts=cache.model(model.name,material_reader=bv.material_reader)
    bv.set_view_stem('shotgun');images=[];keys=[];rows=[]
    for phase,name in PHASES:
        clip=cache.clip(graph,name)
        if isinstance(clip,halo.Overlay):raise ValueError('Expected source base reload clip: '+name)
        samples=[round(i*(clip.count-1)/3) for i in range(4)]
        files=[]
        for sample,index in enumerate(samples):
            scene=bv.posed_frame(cache,model,graph,parts,clip,index)
            _,frame=bv.render_screen(scene)
            image,mask=bv.downsample_keys(frame)
            images.append(image);keys.append(mask)
            files.append('shotgun_reload_%s_%d.png'%(phase,sample))
        rows.append(dict(phase=phase,clip=name,ticks=clip.count,frames=samples,files=files))
    quantised,palette=pixel.quantise(images,15,reserved=bv.TEAM_KEYS,key_maps=keys)
    files=[name for row in rows for name in row['files']]
    receipts={};mask_receipts={}
    armor_keys={tuple(rgb):index for index,rgb in pixel.TEAM_KEYS.items()}
    for image,original,key_map,name in zip(quantised,images,keys,files):
        expected=bytes(key if pixel_[3] else 0 for key,pixel_ in zip(key_map,original.getdata()))
        actual=bytes(armor_keys.get(pixel_[:3],0) if pixel_[3] else 0 for pixel_ in image.getdata())
        if expected!=actual:raise ValueError('Shotgun reload armor mask changed: '+name)
        path=out_path('weapons/'+name);pixel.save(image,path)
        receipts[name]=hashlib.sha256(path.read_bytes()).hexdigest()
        mask_receipts[name]=dict(mask_sha256=hashlib.sha256(expected).hexdigest(),armor_pixels=sum(bool(v) for v in expected))
    report=dict(schema='hce-gba-fp-reload-v1',weapon='shotgun',cache=cache.name,
        model=model.name,graph=graph.name,tick_hz=30,phases=rows,
        source_animation_type_bindings=bindings,source_magazine=magazine,
        hands=fp_hands.receipt(cache),palette=palette,files_sha256=receipts,
        armor_mask_exact=True,mask_receipts=mask_receipts,
        sampling='Four complete-source poses per phase including first and last frame; nearest source pose at 30 Hz',
        timing='Source weapon_get_first_person_animation_time overrides first-shell duration with enter frame count; reload-empty frame count for subsequent shells. Enter duration is not added to another insert duration. Source exits are visual and do not add an invented magazine transfer delay.',
        timing_reference=dict(file='items/weapons.c',functions=['weapon_magazine_start_reload','weapon_get_first_person_animation_time','weapon_magazine_finish_reload'],
            first_shell='first_round selects shotgun_enter and overrides timer with that clip frame count',
            subsequent_shell='first_round false selects reload-while-empty clip frame count',
            completion='state timer expiry calls magazine finish, transfers rounds_reloaded, then starts next shell with first_round false'))
    out_path('weapons/reload.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps({row['phase']:dict(ticks=row['ticks'],frames=row['frames']) for row in rows},indent=2))

if __name__=='__main__':main()
