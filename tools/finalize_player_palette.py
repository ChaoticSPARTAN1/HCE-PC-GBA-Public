"""Preserve the exact source armor mask when quantizing player sheets."""
import hashlib,json,sys
from pathlib import Path
from PIL import Image
ROOT=Path(__file__).resolve().parents[1];sys.path.insert(0,str(ROOT/'tools/bake'))
import sources
KEYS={(255,0,255),(192,0,192),(128,0,128)}

def main():
    base=sources.OUT;path=base/'sprites/player_palette.json';meta=json.loads(path.read_text())
    colors=[tuple(c) for c in meta['colors'] if tuple(c) not in KEYS]
    if not colors or len(colors)>93:raise ValueError('Invalid shared non-armor palette')
    carrier=Image.new('P',(1,1));table=colors+[colors[-1]]*(256-len(colors));carrier.putpalette([channel for rgb in table for channel in rgb])
    receipts={}
    for name in meta['shared_by']:
        raw_path=base/'preview'/('source_'+name+'.png');dest=base/'sprites'/(name+'.png')
        raw=Image.open(raw_path).convert('RGBA')
        quant=raw.convert('RGB').quantize(palette=carrier,dither=Image.Dither.NONE).convert('RGB')
        pixels=[p if not p[3] or p[:3] in KEYS else q+(p[3],) for p,q in zip(raw.getdata(),quant.getdata())]
        for original,final in zip(raw.getdata(),pixels):
            if bool(original[3] and original[:3] in KEYS)!=bool(final[3] and final[:3] in KEYS):
                raise ValueError('Armor mask changed during palette conversion: '+name)
        result=Image.new('RGBA',raw.size);result.putdata(pixels);result.save(dest)
        receipts[name]=dict(source_sha256=hashlib.sha256(raw_path.read_bytes()).hexdigest(),output_sha256=hashlib.sha256(dest.read_bytes()).hexdigest())
    meta.update(armor_keys_exact=True,nonarmor_palette_excludes_keys=True,mask_receipts=receipts)
    path.write_text(json.dumps(meta,indent=2)+'\n')
    print('Exact source armor masks preserved across',len(receipts),'player sheets',flush=True)

if __name__=='__main__':main()
