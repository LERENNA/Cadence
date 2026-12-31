"""Subsets Inter (SIL OFL 1.1) for the app. Usage: make_fonts.py Inter-4.1.zip third_party/inter
Digits map to Inter's tabular forms, because the UI toolkit has no OpenType feature support and
live numbers must not jitter."""
import io, sys, zipfile
from fontTools import subset
from fontTools.ttLib import TTFont

z, out = zipfile.ZipFile(sys.argv[1]), sys.argv[2]
names = {n.split("/")[-1]: n for n in z.namelist() if n.startswith("extras/ttf/")}
UNICODES = [*range(0x20, 0x7F), *range(0xA0, 0x180), *range(0x2010, 0x2028), *range(0x2190, 0x2194), 0x2212, 0x20AC, 0x2122]
for src in ("Inter-Regular", "Inter-Medium", "Inter-SemiBold", "InterDisplay-SemiBold"):
    f = TTFont(io.BytesIO(z.read(names[src + ".ttf"])))
    gsub = f["GSUB"].table
    tnum = {}
    for rec in gsub.FeatureList.FeatureRecord:
        if rec.FeatureTag == "tnum":
            for i in rec.Feature.LookupListIndex:
                for st in gsub.LookupList.Lookup[i].SubTable:
                    st = getattr(st, "ExtSubTable", st)
                    tnum.update(getattr(st, "mapping", {}))
    for t in f["cmap"].tables:
        for cp in list(t.cmap):
            if cp in range(0x30, 0x3A) or cp in (0x2E, 0x2212, 0x2013): t.cmap[cp] = tnum.get(t.cmap[cp], t.cmap[cp]) if cp != 0x2E else t.cmap[cp]
    o = subset.Options(); o.layout_features = []; o.hinting = False; o.name_IDs = [0, 1, 2, 13, 14]; o.notdef_outline = True
    s = subset.Subsetter(o); s.populate(unicodes=UNICODES); s.subset(f)
    f.save(f"{out}/{src}.ttf")
    print(src, "tabular digits:", len(tnum) > 0)
open(f"{out}/LICENSE.txt", "wb").write(z.read(next(n for n in z.namelist() if n.endswith("LICENSE.txt"))))
