"""Reproducible vehicle assets from owned media; Blender runs headless.

prepare: source metadata, tuned complete meshes, detail tiers and sprite sheets.
audit: palette-aware source comparisons after the selected worlds are cooked.
Generated work, checkpoints and receipts stay under assets-local/baked/.
"""
import argparse,hashlib,json,os,shutil,subprocess,sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
HERE=Path(__file__).resolve().parent;ROOT=HERE.parents[1];PIPE=HERE/'vehicle_pipeline'
sys.path.insert(0,str(HERE))
import sources
KEYS=['warthog','ghost','scorpion','banshee','rwarthog','turret','wraith']

def digest(path):return hashlib.sha256(Path(path).read_bytes()).hexdigest()

def fingerprint(blender,maps,vehicles):
    paths=list(HERE.rglob('*.py'))+list((PIPE/'params').glob('*.json'))
    paths += [ROOT/'tools/extract/mapcache.py',ROOT/'tools/simplify_mesh.py']
    paths += [sources.cache_path(n) for n in sorted(set(maps)|{'bloodgulch','deathisland','dangercanyon'})]
    paths += [sources.PC_CAMPAIGN_MAPS/p for p in ('a50.map','bitmaps.map')]
    paths += sorted(sources.DEFINITIONS.glob('*.json'))
    paths += [sources.DEFINITIONS.parents[3]/'include/invader/hek/fourcc.hpp']
    records={str(p):digest(p) for p in paths}
    binary=Path(blender);stat=binary.stat();records[str(binary)]=[stat.st_size,stat.st_mtime_ns]
    code=hashlib.sha256(json.dumps(dict(files=records,maps=maps,vehicles=vehicles),sort_keys=True).encode()).hexdigest()
    return code,records

def main(argv=None):
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--blender',required=True);ap.add_argument('--phase',choices=('prepare','audit'),default='prepare')
    ap.add_argument('--maps',nargs='+',required=True);ap.add_argument('--vehicles',nargs='+',choices=KEYS,default=KEYS)
    ap.add_argument('--jobs',type=int,choices=(1,2,3,4),default=2,help='independent vehicle bakes at once; two Blender threads each')
    a=ap.parse_args(argv);identity,records=fingerprint(a.blender,a.maps,a.vehicles)
    work=sources.OUT/'vehicle_work'/identity[:16];work.mkdir(parents=True,exist_ok=True)
    (work/'inputs.json').write_text(json.dumps(dict(identity=identity,inputs=records),indent=2)+'\n')
    shutil.copytree(PIPE/'params',work/'params',dirs_exist_ok=True)
    env=dict(os.environ,HCE_BV_ROOT=str(work),HCE_VEH_PROJ=str(ROOT),HCE_VEH_SUBDIR='vehicles',
             PYTHONDONTWRITEBYTECODE='1',PYTHONUNBUFFERED='1',OPENBLAS_NUM_THREADS='2',OMP_NUM_THREADS='2')
    env.pop('SPRITE_LIMIT',None);env.pop('HCE_NEAR_TRIS',None)
    done=work/'completed';done.mkdir(exist_ok=True)
    def run(label,command):
        stamp=done/(label+'.json')
        if stamp.is_file():print('Vehicle cache:',label,flush=True);return
        print('Vehicle stage:',label,flush=True)
        subprocess.run([str(x) for x in command],cwd=ROOT,env=env,check=True,
                       stdout=sys.stdout,stderr=subprocess.STDOUT,
                       creationflags=getattr(subprocess,'CREATE_NO_WINDOW',0))
        stamp.write_text(json.dumps(dict(stage=label,input_identity=identity))+'\n')
    def py(label,script,*args):run(label,[sys.executable,'-B','-W','ignore',script,*args])
    def bpy(label,phase,key):run(label,[a.blender,'--background','--factory-startup','--threads','2','--python-exit-code','1','--python',PIPE/'run_blender.py','--',phase,key])
    target=sources.OUT/'vehicles';target.mkdir(exist_ok=True)
    original=[k for k in a.vehicles if k!='wraith']
    if a.phase=='prepare':
        py('metadata',HERE/'bake_vehicle_metadata.py',*a.maps)
        if original:
            py('tune',HERE/'vehicle_fidelity.py','tune',*original)
            py('base',HERE/'bake_vehicles.py',*original)
            py('extract',PIPE/'extract_source.py',*original)
        if 'wraith' in a.vehicles:
            py('wraith-source',PIPE/'pc_source.py');py('wraith-base',PIPE/'cinematic_wraith.py')
            sys.path.insert(0,str(PIPE));os.environ['HCE_BV_ROOT']=str(work)
            import pc_source,bake_vehicle_metadata
            reader=pc_source.Reader();vehicle=reader.c.tag('vehi',pc_source.VEHI)
            model=reader.c.dependency(vehicle.address+reader.f('Vehicle')['model'])
            (target/'wraith_spheres.json').write_text(json.dumps(bake_vehicle_metadata.spheres(reader.c,vehicle,reader.nodes(model)),indent=2)+'\n')
        py('cinematic-parts',PIPE/'cinematic_plus.py',*a.vehicles)
        def render_type(key):
            bpy('tiers-'+key,'tiers',key)
            bpy('sprites-'+key,'sprites',key)
            py('sheet-'+key,PIPE/'sprite_sheet.py',key)
            py('detail-source-'+key,PIPE/'detail_source.py',key)
            bpy('details-'+key,'details',key)
            py('detail-sheet-'+key,PIPE/'detail_sheet.py',key)
            if key in ('warthog','rwarthog'):
                bpy('tyres-'+key,'tyres',key);py('tyre-sheet-'+key,PIPE/'tyre_sheet.py',key)
        with ThreadPoolExecutor(max_workers=a.jobs) as pool:
            list(pool.map(render_type,a.vehicles))
        for key in a.vehicles:
            for suffix in ('.json','_far.json'):
                shutil.copy2(work/'out'/(key+'_cinematic'+suffix),target/(key+suffix))
            source=work/'work/cinematic'/(key+'_atlas_refl.png')
            if not source.is_file():source=work/'work/cinematic'/(key+'_atlas.png')
            shutil.copy2(source,target/(key+'_atlas.png'))
            for tier in ('high','medium'):
                folder=target/'tiers'/tier;folder.mkdir(parents=True,exist_ok=True)
                for suffix in ('.json','_far.json','_atlas.png'):
                    shutil.copy2(work/'out'/(key+'_'+tier+suffix),folder/(key+suffix))
        shutil.copytree(work/'sprites',target/'sprites',dirs_exist_ok=True)
        (target/'pipeline-prepare.json').write_text(json.dumps(dict(identity=identity,work=str(work),vehicles=a.vehicles,maps=a.maps),indent=2)+'\n')
    else:
        prepared=json.loads((target/'pipeline-prepare.json').read_text())
        if prepared['identity']!=identity:raise ValueError('Vehicle inputs changed; run the prepare phase again')
        env['HCE_BV_DEFAULT_PALETTE']=a.maps[0]
        # Palette files can change independently of mesh work, so audit is rerun.
        subprocess.run([sys.executable,'-B',str(PIPE/'fidelity.py'),*a.vehicles],cwd=ROOT,env=env,check=True)
        models={}
        for key in a.vehicles:
            record=json.loads((work/'fidelity'/(key+'.json')).read_text());models[key]={}
            for tier in ('high','medium'):
                models[key][tier]=dict(geometry_sha256=digest(target/'tiers'/tier/(key+'.json')),
                    near_min=record['tiers'][tier]['near_min'],sprite_parts=record['tiers'][tier]['sprite_parts'])
        (target/'tiers/fidelity.json').write_text(json.dumps(dict(input_identity=identity,whole_vehicle_goal=.95,models=models),indent=2)+'\n')
        shutil.copytree(work/'fidelity',target/'tiers/review',dirs_exist_ok=True)
    print('Vehicle pipeline:',a.phase,'complete;',work,flush=True)

if __name__=='__main__':main()
